#include "m5_tab5_camera.h"

#ifdef USE_ESP32

#include "esphome/core/log.h"

#include <cstring>
#include <algorithm>
#include <cerrno>
#include <utility>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <linux/videodev2.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <driver/jpeg_encode.h>
#include <driver/ledc.h>
#include <driver/ppa.h>
#include <esp_video_device.h>
#include <esp_video_ioctl.h>
#include <esp_video_isp_ioctl.h>

// IDF private header for getting existing I2C bus handle (IDF v5.4+)
#include <esp_private/i2c_platform.h>
// MIPI-CSI+V4L2 video init (pulled by BSP espr::m5stack_tab5)
#include <esp_video_init.h>
#include <esp_ipa.h>

namespace esphome::m5_tab5_camera {

static const char *const TAG = "m5_tab5_camera";

// Diagnostics counters (mirrored for the web /debug endpoint).
std::atomic<uint8_t> M5Tab5Camera::stat_requesters_{0};
std::atomic<uint32_t> M5Tab5Camera::stat_frames_{0};
std::atomic<uint32_t> M5Tab5Camera::stat_failures_{0};

static uint32_t esphome_quality_to_hw_quality(uint8_t quality) {
  // ESPHome camera quality uses 6(best)..63(worst).
  // ESP32-P4 hardware JPEG uses 1..100 with larger = better quality.
  uint32_t clamped = std::min<uint32_t>(63, std::max<uint32_t>(6, quality));
  return 95U - ((clamped - 6U) * 65U / 57U);
}

// esp_video ignores O_NONBLOCK for ioctl(): DQBUF waits on the stream's
// ready semaphore with the *device* timeout, which defaults to portMAX_DELAY
// (wait forever). So a non-blocking DQBUF never returns EAGAIN - it simply
// blocks until the next sensor frame. That is why all capture happens in the
// encoder task with an explicit, bounded timeout instead of in loop().
static constexpr uint32_t kDqbufTimeoutMs = 200;

static void requeue_frame(int fd, uint32_t index) {
  v4l2_buffer buf;
  memset(&buf, 0, sizeof(buf));
  buf.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  buf.memory = V4L2_MEMORY_MMAP;
  buf.index  = index;
  ioctl(fd, VIDIOC_QBUF, &buf);
}

// ---------------------------------------------------------------------------
// M5Tab5CameraImage
// ---------------------------------------------------------------------------

M5Tab5CameraImage::M5Tab5CameraImage(uint8_t *data, size_t length, uint8_t requesters, Releaser releaser)
    : data_(data), length_(length), requesters_(requesters), releaser_(std::move(releaser)) {}

M5Tab5CameraImage::~M5Tab5CameraImage() {
  if (releaser_) {
    releaser_(this);
  }
}

uint8_t *M5Tab5CameraImage::get_data_buffer() { return data_; }

size_t M5Tab5CameraImage::get_data_length() { return length_; }

bool M5Tab5CameraImage::was_requested_by(camera::CameraRequester requester) const {
  return (requesters_ & (1U << requester)) != 0;
}

// ---------------------------------------------------------------------------
// M5Tab5CameraImageReader
// ---------------------------------------------------------------------------

void M5Tab5CameraImageReader::set_image(std::shared_ptr<camera::CameraImage> image) {
  this->image_ = std::static_pointer_cast<M5Tab5CameraImage>(std::move(image));
  this->offset_ = 0;
}

size_t M5Tab5CameraImageReader::available() const {
  if (!this->image_) return 0;
  return this->image_->get_data_length() - this->offset_;
}

uint8_t *M5Tab5CameraImageReader::peek_data_buffer() {
  if (!this->image_) return nullptr;
  return this->image_->get_data_buffer() + this->offset_;
}

void M5Tab5CameraImageReader::consume_data(size_t consumed) { this->offset_ += consumed; }

void M5Tab5CameraImageReader::return_image() { this->image_.reset(); }

// ---------------------------------------------------------------------------
// M5Tab5Camera
// ---------------------------------------------------------------------------

M5Tab5Camera::M5Tab5Camera() : camera::Camera() {}

M5Tab5Camera::~M5Tab5Camera() = default;

void M5Tab5Camera::setup() {
  ESP_LOGCONFIG(TAG, "Setting up M5Stack Tab5 camera (SC202CS via MIPI-CSI)...");
  if (!init_camera_sensor_()) {
    ESP_LOGE(TAG, "Camera sensor init failed");
    this->mark_failed();
    return;
  }
  ESP_LOGCONFIG(TAG, "Camera initialised");
}

void M5Tab5Camera::loop() {
  if (!camera_started_) {
    return;
  }

  // Drain completed JPEG frames FIRST. If the queue is left full the encoder
  // task cannot deliver and the slot handoff would be lost. Capture, rotation
  // and JPEG encoding all happen in encoder_task_loop_(): loop() never touches
  // V4L2, so a 30 fps sensor cannot stall the UI, audio or the API socket.
  EncodedFrame ef;
  while (xQueueReceive(jpeg_queue_, &ef, 0) == pdTRUE) {
    if (ef.data == nullptr || ef.length == 0) {
      // Nothing usable: return the slot to the free list.
      xQueueSend(image_pool_free_q_, &ef.slot, 0);
      continue;
    }
    frames_published_++;
    stat_frames_ = frames_published_;
    const uint32_t slot = ef.slot;
    auto releaser = [this, slot](M5Tab5CameraImage *img) {
      (void) img;
      // Slot goes back to the free list only when the last owner (the API
      // connection or current_image_) drops the image, so the encoder can
      // never overwrite a frame that is still being transmitted.
      xQueueSend(this->image_pool_free_q_, &slot, 0);
    };
    publish_frame_(ef.data, ef.length, std::move(releaser));
  }

  uint8_t active = single_requesters_.load() | stream_requesters_.load();
  stat_requesters_ = active;

  // Periodic counters: frames encoded, encode failures, drops, and how many
  // JPEG pool slots are free. pool_free glued to 0 means the network cannot
  // keep up with the configured framerate/quality, not the camera pipeline.
  static uint32_t last_diag_ms = 0;
  uint32_t now = millis();
  if (now - last_diag_ms >= (active == 0 ? 30000U : 10000U)) {
    last_diag_ms = now;
    ESP_LOGI(TAG, "stats: requesters=%u frames=%u failures=%u drops=%u pool_free=%u free_psram=%u",
             static_cast<unsigned>(active), static_cast<unsigned>(frames_published_),
             static_cast<unsigned>(capture_failures_), static_cast<unsigned>(drops_queue_full_),
             static_cast<unsigned>(uxQueueMessagesWaiting(image_pool_free_q_)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    if (active != 0) {
      log_ipa_diagnostics_();
    }
  }
}

void M5Tab5Camera::log_ipa_diagnostics_() {
  if (isp_fd_ < 0 || !isp_diag_ok_) {
    return;
  }
  // What the IPA last applied to the ISP white balance block.
  esp_video_isp_wb_t wb = {};
  {
    struct v4l2_ext_control ctrl = {};
    struct v4l2_ext_controls ctrls = {};
    ctrl.id = V4L2_CID_USER_ESP_ISP_WB;
    ctrl.size = sizeof(wb);
    ctrl.p_u8 = (uint8_t *) &wb;
    ctrls.ctrl_class = V4L2_CTRL_CLASS_USER;
    ctrls.count = 1;
    ctrls.controls = &ctrl;
    if (ioctl(isp_fd_, VIDIOC_G_EXT_CTRLS, &ctrls) == 0) {
      // Exposure the AE chose, in 100 us units per the V4L2 spec.
      int32_t exposure = -1;
      struct v4l2_ext_control ectrl = {};
      struct v4l2_ext_controls ectrls = {};
      ectrl.id = V4L2_CID_EXPOSURE_ABSOLUTE;
      ectrls.ctrl_class = V4L2_CTRL_CLASS_USER;
      ectrls.count = 1;
      ectrls.controls = &ectrl;
      bool exp_ok = ioctl(camera_fd_, VIDIOC_G_EXT_CTRLS, &ectrls) == 0;
      exposure = exp_ok ? ectrl.value : -1;
      ESP_LOGI(TAG, "ipa: wb_enable=%d red_gain=%.3f blue_gain=%.3f exposure_100us=%d",
               (int) wb.enable, (double) wb.red_gain, (double) wb.blue_gain, (int) exposure);
    } else {
      ESP_LOGW(TAG, "IPA WB readback failed: %s (diagnostics disabled)", strerror(errno));
      isp_diag_ok_ = false;
    }
  }
}

void M5Tab5Camera::dump_config() {
  ESP_LOGCONFIG(TAG, "M5Stack Tab5 Camera:");
  ESP_LOGCONFIG(TAG, "  Frame size enum: %u", (unsigned) frame_size_);
  ESP_LOGCONFIG(TAG, "  Stream size: %dx%d", stream_width_, stream_height_);
  ESP_LOGCONFIG(TAG, "  JPEG quality: %u", jpeg_quality_);
  ESP_LOGCONFIG(TAG, "  Framerate: %u fps", framerate_);
  ESP_LOGCONFIG(TAG, "  Driver fps: %u", (unsigned) driver_fps_);
  ESP_LOGCONFIG(TAG, "  Stream rotation: %d° via %s", stream_rotation_.load(),
                ppa_ready_ ? "PPA (hardware)" : "CPU fallback");
}

void M5Tab5Camera::set_stream_rotation(int degrees) {
  int rot = degrees % 360;
  if (rot < 0) {
    rot += 360;
  }
  if (rot != 0 && rot != 180) {
    // 90/270 would swap the output width/height and stream_size is landscape
    // only - silently ignored, the panel auto-rotation never asks for them.
    return;
  }
  const int prev = stream_rotation_.exchange(rot);
  if (prev != rot) {
    ESP_LOGI(TAG, "stream rotation %d° -> %d°", prev, rot);
  }
}

camera::CameraImageReader *M5Tab5Camera::create_image_reader() {
  return new M5Tab5CameraImageReader();
}

void M5Tab5Camera::request_image(camera::CameraRequester requester) {
  single_requesters_.fetch_or(1U << requester);
}

void M5Tab5Camera::start_stream(camera::CameraRequester requester) {
  stream_requesters_.fetch_or(1U << requester);
}

void M5Tab5Camera::stop_stream(camera::CameraRequester requester) {
  stream_requesters_.fetch_and(~(1U << requester));
}

// ---------------------------------------------------------------------------
// Resolution mapping helper
// ---------------------------------------------------------------------------

static void get_frame_dimensions(M5Tab5CameraFrameSize fs, int *w, int *h) {
  switch (fs) {
    case M5_TAB5_CAMERA_SIZE_400X296:    *w = 400;  *h = 296;  break;
    case M5_TAB5_CAMERA_SIZE_640X480:    *w = 640;  *h = 480;  break;
    case M5_TAB5_CAMERA_SIZE_800X600:    *w = 800;  *h = 600;  break;
    case M5_TAB5_CAMERA_SIZE_1024X768:   *w = 1024; *h = 768;  break;
    case M5_TAB5_CAMERA_SIZE_1280X720:   *w = 1280; *h = 720;  break;
    case M5_TAB5_CAMERA_SIZE_1280X960:   *w = 1280; *h = 960;  break;
    case M5_TAB5_CAMERA_SIZE_1600X1200:  *w = 1600; *h = 1200; break;
    default: *w = 800; *h = 600; break;
  }
}

// ---------------------------------------------------------------------------
// Camera sensor init
// ---------------------------------------------------------------------------
// Follows BSP camera init pattern but avoids creating a second I2C bus:
//   1. Enable camera power via IO expander (ESPHome GPIO pin on pi4ioe1 pin 6)
//   2. Wait 100 ms for sensor to stabilise
//   3. Get ESPHome's I2C handle via i2c_master_get_bus_handle (IDF v5.4+)
//   4. Call esp_video_init() directly — NO bsp_i2c_init, NO bsp_feature_enable
//   5. Open V4L2 device, configure format, request buffers, start streaming

bool M5Tab5Camera::init_camera_sensor_() {
  get_frame_dimensions(frame_size_, &frame_width_, &frame_height_);

  // Camera power is handled by camera_power_enable switch (ALWAYS_ON).
  // Wait for sensor to fully power up and stabilise.
  vTaskDelay(pdMS_TO_TICKS(300));

  // Provide 24 MHz master clock to SC202CS via LEDC on GPIO36.
  // Without this clock the sensor PLL may produce wrong pixel timing,
  // affecting ISP colour processing.
  {
    const ledc_timer_config_t timer_conf = {
      .speed_mode      = LEDC_LOW_SPEED_MODE,
      .duty_resolution = LEDC_TIMER_1_BIT,
      .timer_num       = LEDC_TIMER_0,
      .freq_hz         = 24000000,
      .clk_cfg         = LEDC_AUTO_CLK,
      .deconfigure     = false,
    };
    ledc_timer_config(&timer_conf);
    const ledc_channel_config_t ch_conf = {
      .gpio_num   = 36,
      .speed_mode = LEDC_LOW_SPEED_MODE,
      .channel    = LEDC_CHANNEL_0,
      .intr_type  = LEDC_INTR_DISABLE,
      .timer_sel  = LEDC_TIMER_0,
      .duty       = 1,
      .hpoint     = 0,
      .sleep_mode = LEDC_SLEEP_MODE_KEEP_ALIVE,
    };
    ledc_channel_config(&ch_conf);
    ESP_LOGI(TAG, "Camera 24 MHz clock started on GPIO36 via LEDC");
  }
  vTaskDelay(pdMS_TO_TICKS(50));  // Let PLL stabilise before SCCB access

  // 3. Get ESPHome's I2C bus handle (ESPHome assigns HP ports from I2C_NUM_0)
  i2c_master_bus_handle_t i2c_handle = NULL;
  esp_err_t ret = i2c_master_get_bus_handle(0, &i2c_handle);
  if (ret != ESP_OK) {
    ESP_LOGW(TAG, "I2C handle not on port 0, trying port 1...");
    ret = i2c_master_get_bus_handle(1, &i2c_handle);
  }
  if (ret != ESP_OK || i2c_handle == NULL) {
    ESP_LOGE(TAG, "Cannot obtain I2C bus handle — camera init aborted");
    return false;
  }
  ESP_LOGI(TAG, "Got shared I2C handle — SCCB will reuse ESPHome's bus");

  // 4. Initialise MIPI-CSI + V4L2 bridge via esp_video_init
  const esp_video_init_csi_config_t csi_cfg = {
    .sccb_config = {
      .init_sccb = false,
      .i2c_handle = i2c_handle,
      .freq       = 400000,
    },
    .reset_pin = GPIO_NUM_NC,
    .pwdn_pin  = GPIO_NUM_NC,
  };
  esp_video_init_config_t cam_cfg = {};
  cam_cfg.csi = &csi_cfg;

  ret = esp_video_init(&cam_cfg);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "esp_video_init failed: %s", esp_err_to_name(ret));
    return false;
  }
  ESP_LOGI(TAG, "esp_video_init succeeded (MIPI-CSI + V4L2 bridge)");
  // Log the IPA tuning actually compiled into THIS firmware, so a stale-flash
  // (old binary still on the device) is immediately obvious from the boot log.
  {
    const esp_ipa_config_t *ipa_cfg =
        (const esp_ipa_config_t *) esp_ipa_pipeline_get_config("SC202CS");
    if (ipa_cfg != nullptr && ipa_cfg->acc != nullptr && ipa_cfg->acc->ccm != nullptr) {
      const esp_ipa_acc_ccm_config_t *ccm = ipa_cfg->acc->ccm;
      // Fingerprint of the tuning compiled into THIS firmware. The Tab5
      // calibration has one CCM table entry with rows summing to 1.0; the
      // stock (broken) file had 19 entries whose rows do not, so a log line
      // with ccm_table_size=19 immediately means a stale binary.
      ESP_LOGI(TAG, "camera-tuning: ccm model=%d table_size=%u low_luma_threshold=%.1f gain_lut=%d",
               (int) ccm->model, (unsigned) ccm->ccm_table_size, (double) ccm->luma_low_threshold,
               (int) ccm->gain_lut_enable);
      for (uint32_t i = 0; ccm->ccm_table != nullptr && i < ccm->ccm_table_size; i++) {
        const esp_ipa_ccm_t *m = &ccm->ccm_table[i].ccm;
        ESP_LOGI(TAG, "  ccm_ct=%u [%.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f]",
                 (unsigned) ccm->ccm_table[i].color_temp,
                 (double) m->matrix[0][0], (double) m->matrix[0][1], (double) m->matrix[0][2],
                 (double) m->matrix[1][0], (double) m->matrix[1][1], (double) m->matrix[1][2],
                 (double) m->matrix[2][0], (double) m->matrix[2][1], (double) m->matrix[2][2]);
      }
      if (ipa_cfg->acc->sat_table != nullptr && ipa_cfg->acc->sat_table_size > 0) {
        ESP_LOGI(TAG, "  saturation=%u (ct=%u)", (unsigned) ipa_cfg->acc->sat_table[0].saturation,
                 (unsigned) ipa_cfg->acc->sat_table[0].color_temp);
      }
      if (ipa_cfg->awb != nullptr) {
        const esp_ipa_awb_range_t *r = &ipa_cfg->awb->range;
        ESP_LOGI(TAG, "  awb model=%d range rg=[%.3f,%.3f] bg=[%.3f,%.3f] green=[%u,%u]",
                 (int) ipa_cfg->awb->model, (double) r->rg_min, (double) r->rg_max,
                 (double) r->bg_min, (double) r->bg_max, (unsigned) r->green_min,
                 (unsigned) r->green_max);
      }
    } else {
      ESP_LOGW(TAG, "camera-tuning: SC202CS IPA config not found");
    }
  }
  // The tuning logged above is the SC202CS file shipped in this component
  // (components/m5_tab5_camera/sc202cs_default.json), compiled into the
  // firmware via CONFIG_CAMERA_SC202CS_CUSTOMIZED_IPA_JSON_CONFIGURATION_FILE.
  // All ESP-IDF forwarded logs are filtered to WARN via logger.logs
  // "esp-idf:" in the YAML.

  // 5. V4L2 capture setup
  // BSP_CAMERA_DEVICE = ESP_VIDEO_MIPI_CSI_DEVICE_NAME = "/dev/video0"
  // O_NONBLOCK is kept on the fd for the descriptor itself, but esp_video does
  // NOT honour it on DQBUF: the wait uses the device-wide timeout, which
  // defaults to portMAX_DELAY. A bounded timeout is set below so the encoder
  // task can wait for the next frame without being able to hang forever.
  camera_fd_ = open("/dev/video0", O_RDWR | O_NONBLOCK);
  if (camera_fd_ < 0) {
    ESP_LOGE(TAG, "Cannot open /dev/video0: %s", strerror(errno));
    return false;
  }
  ESP_LOGI(TAG, "Opened /dev/video0 (fd=%d)", camera_fd_);

  {
    struct timeval tv;
    tv.tv_sec  = kDqbufTimeoutMs / 1000;
    tv.tv_usec = (kDqbufTimeoutMs % 1000) * 1000;
    if (ioctl(camera_fd_, VIDIOC_S_DQBUF_TIMEOUT, &tv) == 0) {
      ESP_LOGI(TAG, "VIDIOC_DQBUF timeout set to %u ms", (unsigned) kDqbufTimeoutMs);
    } else {
      ESP_LOGW(TAG, "VIDIOC_S_DQBUF_TIMEOUT failed: %s (DQBUF will block until a frame arrives)",
               strerror(errno));
    }
  }

  // Query capabilities
  {
    v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (ioctl(camera_fd_, VIDIOC_QUERYCAP, &cap) < 0) {
      ESP_LOGW(TAG, "VIDIOC_QUERYCAP failed: %s", strerror(errno));
    } else {
      ESP_LOGI(TAG, "V4L2 driver: %s card: %s", cap.driver, cap.card);
    }
  }

  // Official esp_video flow (simple_video_server example): G_FMT first. The
  // sensor/ISP pipeline already runs the sdkconfig-selected sensor mode (MIPI
  // RAW8 1280x720@30) and hands out the driver default format, with IPA
  // processing (AWB/CCM/LSC from the official json) applied in hardware.
  // S_FMT is only used to (a) normalise byte-swapped RGB565X to RGB565 and
  // (b) apply a non-default user resolution; otherwise the driver default
  // is kept untouched, exactly like the official example.
  v4l2_format fmt;
  memset(&fmt, 0, sizeof(fmt));
  fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (ioctl(camera_fd_, VIDIOC_G_FMT, &fmt) < 0) {
    ESP_LOGE(TAG, "VIDIOC_G_FMT failed: %s", strerror(errno));
    return false;
  }
  if (fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_RGB565X) {
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
    if (ioctl(camera_fd_, VIDIOC_S_FMT, &fmt) < 0) {
      ESP_LOGW(TAG, "VIDIOC_S_FMT RGB565X->RGB565 failed: %s", strerror(errno));
    }
  }
  if (frame_width_ != (int) fmt.fmt.pix.width || frame_height_ != (int) fmt.fmt.pix.height) {
    fmt.fmt.pix.width = frame_width_;
    fmt.fmt.pix.height = frame_height_;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(camera_fd_, VIDIOC_S_FMT, &fmt) < 0) {
      ESP_LOGW(TAG, "VIDIOC_S_FMT %dx%d failed: %s (keeping driver default)", frame_width_, frame_height_,
               strerror(errno));
      memset(&fmt, 0, sizeof(fmt));
      fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
      if (ioctl(camera_fd_, VIDIOC_G_FMT, &fmt) < 0) {
        ESP_LOGE(TAG, "VIDIOC_G_FMT failed: %s", strerror(errno));
        return false;
      }
    }
  }
  frame_width_  = (int)fmt.fmt.pix.width;
  frame_height_ = (int)fmt.fmt.pix.height;
  {
    uint32_t pf = fmt.fmt.pix.pixelformat;
    char fourcc[5] = {(char)(pf&0xFF),(char)((pf>>8)&0xFF),(char)((pf>>16)&0xFF),(char)((pf>>24)&0xFF),0};
    ESP_LOGI(TAG, "Driver format: %dx%d %s stride=%u", frame_width_, frame_height_, fourcc, (unsigned) fmt.fmt.pix.bytesperline);
  }

  // Stream (JPEG) size. The SC202CS driver only exposes 1280x720 and 1600x1200
  // modes and the ISP has no scaler, so a smaller stream is produced by the PPA
  // in the same pass as the 180° rotation. This is what makes the frame rate
  // reachable: PPA SRM and the JPEG encoder both spend time proportional to the
  // pixel count, so 960x540 costs 56% of 720p in the encoder.
  if (!has_stream_size_ || stream_width_ <= 0 || stream_height_ <= 0) {
    stream_width_ = frame_width_;
    stream_height_ = frame_height_;
  }
  stream_width_ = std::min<int>(stream_width_, frame_width_) & ~1;   // PPA/DMA: even width
  stream_height_ = std::min<int>(stream_height_, frame_height_) & ~1;
  if (stream_width_ <= 0 || stream_height_ <= 0) {
    stream_width_ = frame_width_;
    stream_height_ = frame_height_;
  }
  stream_scale_x_ = (float) stream_width_ / (float) frame_width_;
  stream_scale_y_ = (float) stream_height_ / (float) frame_height_;
  stream_frame_bytes_ = (uint32_t) stream_width_ * (uint32_t) stream_height_ * 2U;
  ESP_LOGI(TAG, "Stream output: %dx%d (PPA scale %.3f x %.3f, %u bytes/frame RGB565)",
           stream_width_, stream_height_, (double) stream_scale_x_, (double) stream_scale_y_,
           (unsigned) stream_frame_bytes_);

  // Read the driver's actual frame rate via VIDIOC_G_PARM, mirroring the
  // official simple_video_server example (video->frame_rate = denom/num).
  // This reveals whether the firmware is running at the sensor's native fps
  // so any mismatch vs the configured framerate_ is visible, instead of us
  // throttling to a guessed value.
  {
    struct v4l2_streamparm sparm;
    memset(&sparm, 0, sizeof(sparm));
    sparm.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(camera_fd_, VIDIOC_G_PARM, &sparm) == 0) {
      struct v4l2_fract *tp = &sparm.parm.capture.timeperframe;
      if (tp->numerator != 0) {
        driver_fps_ = (uint32_t)(tp->denominator / tp->numerator);
        ESP_LOGI(TAG, "Driver frame rate: %u fps (configured framerate=%u)", (unsigned) driver_fps_,
                 (unsigned) framerate_);
      } else {
        ESP_LOGW(TAG, "VIDIOC_G_PARM returned invalid timeperframe; cannot read driver fps");
      }
    } else {
      ESP_LOGW(TAG, "VIDIOC_G_PARM failed: %s (driver fps unknown)", strerror(errno));
    }
  }

  // NOTE on orientation: the sensor is deliberately left UNFLIPPED. The
  // ESP32-P4 ISP demosaic phase is fixed at stream start from the sensor
  // format table (esp_cam_sensor SC202CS -> ESP_CAM_SENSOR_BAYER_BGGR); a
  // sensor-level mirror/vflip permutes the Bayer pattern (180° = BGGR ->
  // RGGB) and the ISP has no API to compensate, so flipped sensors produce a
  // colour cast plus zipper/maze edge artifacts. The M5Stack factory
  // firmware (M5Tab5-UserDemo hal_camera.cpp) does exactly the same: keep the
  // sensor native and mirror/rotate the demosaiced RGB565 frame afterwards
  // (they use the PPA 2D engine; we do the same in the encoder task).

  // Request buffers
  v4l2_requestbuffers req;
  memset(&req, 0, sizeof(req));
  req.count  = 4;
  req.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  req.memory = V4L2_MEMORY_MMAP;

  if (ioctl(camera_fd_, VIDIOC_REQBUFS, &req) < 0) {
    ESP_LOGE(TAG, "VIDIOC_REQBUFS failed: %s", strerror(errno));
    return false;
  }
  num_buffers_ = req.count;
  ESP_LOGI(TAG, "V4L2 buffers granted: %u", (unsigned) num_buffers_);

  v4l2_buffers_ = new V4L2Buffer[num_buffers_];
  for (uint32_t i = 0; i < num_buffers_; i++) {
    v4l2_buffer buf;
    memset(&buf, 0, sizeof(buf));
    buf.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index  = i;

    if (ioctl(camera_fd_, VIDIOC_QUERYBUF, &buf) < 0) {
      ESP_LOGE(TAG, "VIDIOC_QUERYBUF[%u] failed: %s", (unsigned) i, strerror(errno));
      return false;
    }
    v4l2_buffers_[i].length = buf.length;
    v4l2_buffers_[i].start  = mmap(nullptr, buf.length, PROT_READ | PROT_WRITE, MAP_SHARED, camera_fd_, buf.m.offset);
    if (v4l2_buffers_[i].start == MAP_FAILED) {
      ESP_LOGE(TAG, "mmap[%u] failed: %s", (unsigned) i, strerror(errno));
      return false;
    }

    if (ioctl(camera_fd_, VIDIOC_QBUF, &buf) < 0) {
      ESP_LOGE(TAG, "VIDIOC_QBUF[%u] failed: %s", (unsigned) i, strerror(errno));
      return false;
    }
  }

  v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (ioctl(camera_fd_, VIDIOC_STREAMON, &type) < 0) {
    ESP_LOGE(TAG, "VIDIOC_STREAMON failed: %s", strerror(errno));
    return false;
  }
  ESP_LOGI(TAG, "V4L2 streaming started (%u buffers)", (unsigned) num_buffers_);

  // IPA diagnostics: read back what the ISP pipeline actually applied (white
  // balance gains) so any residual colour cast is visible as a number in the
  // log instead of a guess.
  isp_fd_ = open(ESP_VIDEO_ISP1_DEVICE_NAME, O_RDWR | O_NONBLOCK);
  if (isp_fd_ < 0) {
    ESP_LOGW(TAG, "IPA diagnostics unavailable: cannot open %s: %s", ESP_VIDEO_ISP1_DEVICE_NAME, strerror(errno));
  }

  // 6. Init hardware JPEG encoder
  {
    jpeg_encode_engine_cfg_t enc_cfg = {.intr_priority = 0, .timeout_ms = 40};
    ret = jpeg_new_encoder_engine(&enc_cfg, &jpeg_enc_);
    if (ret != ESP_OK) {
      ESP_LOGE(TAG, "jpeg_new_encoder_engine failed: %s", esp_err_to_name(ret));
      return false;
    }
    // Allocate a PSRAM-backed output buffer close to raw frame size to avoid
    // truncation warnings from the hardware encoder (YUV422 is ~2/3 of raw).
    jpeg_out_buf_size_ = std::max<uint32_t>(262144, (uint32_t)(stream_width_ * stream_height_ * 2));
    size_t allocated_size = 0;
    jpeg_encode_memory_alloc_cfg_t mem_cfg = {
      .buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER,
    };
    jpeg_out_buf_ = (uint8_t *)jpeg_alloc_encoder_mem(jpeg_out_buf_size_, &mem_cfg, &allocated_size);
    jpeg_out_buf_size_ = (uint32_t)allocated_size;
    if (jpeg_out_buf_ == nullptr) {
      ESP_LOGE(TAG, "malloc JPEG outbuf (%u bytes) failed", (unsigned) jpeg_out_buf_size_);
      return false;
    }
    // The sensor stays native, so every frame is rotated 180° after the ISP.
    // Preferred path is the PPA 2D-DMA engine (same as the M5Stack factory
    // firmware): zero CPU cost. PPA requires the output buffer in external
    // memory to be aligned to both L1 and L2 cache line sizes -> 128 bytes.
    // The buffer is sized for the *capture* frame because the CPU fallback
    // rotates at capture resolution; the PPA only writes stream_frame_bytes_.
    const size_t convert_buf_bytes = std::max<size_t>((size_t) frame_width_ * (size_t) frame_height_ * 2U,
                                                      (size_t) stream_frame_bytes_);
    rgb565_convert_buf_ = (uint8_t *) heap_caps_aligned_alloc(128, convert_buf_bytes,
                                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT | MALLOC_CAP_DMA);
    if (rgb565_convert_buf_ == nullptr) {
      ESP_LOGE(TAG, "malloc RGB565 convert buf failed");
      return false;
    }
    {
      ppa_client_config_t ppa_cfg = {
        .oper_type = PPA_OPERATION_SRM,
        .max_pending_trans_num = 1,
      };
      if (ppa_register_client(&ppa_cfg, &ppa_client_) == ESP_OK) {
        ppa_ready_ = true;
        ESP_LOGI(TAG, "180° rotation + scale via PPA hardware engine");
      } else {
        ESP_LOGW(TAG, "PPA client registration failed - falling back to CPU rotation");
      }
    }
   ESP_LOGI(TAG, "JPEG encoder ready, outbuf=%u bytes", (unsigned) jpeg_out_buf_size_);
  }

  // Start the dedicated encoder task + JPEG delivery pool.
  if (!init_encoder_task_()) {
    ESP_LOGE(TAG, "encoder task init failed");
    return false;
  }

  camera_started_ = true;
  ESP_LOGI(TAG, "Camera sensor initialised and streaming at %dx%d", frame_width_, frame_height_);
  return true;
}

// ---------------------------------------------------------------------------
// Capture + JPEG encode
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Dedicated encoder task
// ---------------------------------------------------------------------------

void M5Tab5Camera::encoder_task_entry_(void *arg) {
  static_cast<M5Tab5Camera *>(arg)->encoder_task_loop_();
}

void M5Tab5Camera::encoder_task_loop_() {
  ESP_LOGI(TAG, "encoder task started (capture + rotate + hardware JPEG)");
  uint32_t stat_frames = 0;
  uint32_t stat_bytes = 0;
  uint32_t stat_ppa_ms = 0;
  uint32_t stat_jpeg_ms = 0;
  uint32_t stat_since = millis();

  for (;;) {
    if (encoder_quit_) {
      vTaskDelete(nullptr);
    }

    // Nobody wants a picture: leave the driver's buffers queued and idle, so
    // the ISP pipeline does not spin while the camera is closed in HA.
    if ((single_requesters_.load() | stream_requesters_.load()) == 0) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    // One blocking, bounded DQBUF per sensor interval. Doing this here (and
    // not in loop()) means the ESPHome main loop never waits on the sensor:
    // UI, audio and the API socket keep running while the camera streams.
    v4l2_buffer buf;
    memset(&buf, 0, sizeof(buf));
    buf.type   = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    buf.memory = V4L2_MEMORY_MMAP;
    if (ioctl(camera_fd_, VIDIOC_DQBUF, &buf) < 0) {
      if (errno == ETIMEDOUT) {
        continue;  // no frame within the timeout - wait for the next one
      }
      uint32_t tm = millis();
      if (tm - last_capture_error_log_ > 5000U) {
        ESP_LOGW(TAG, "VIDIOC_DQBUF failed: %s", strerror(errno));
        last_capture_error_log_ = tm;
      }
      continue;
    }

    const uint32_t now = millis();
    const uint32_t min_interval = 1000U / std::max<uint32_t>(1, framerate_);

    uint8_t *raw = (uint8_t *)v4l2_buffers_[buf.index].start;
    if (raw == nullptr || buf.bytesused == 0) {
      requeue_frame(camera_fd_, buf.index);
      continue;
    }

    // Rate limit: a frame that arrives before the configured interval is
    // requeued untouched instead of being held back. No raw backlog builds up,
    // so the picture stays fresh and the intervals stay evenly spaced.
    if (last_encode_ms_ != 0 && now - last_encode_ms_ < min_interval) {
      requeue_frame(camera_fd_, buf.index);
      continue;
    }
    last_encode_ms_ = now;

    // Rotate 180° post-ISP (sensor is native) and scale down to the stream
    // size in the same PPA pass. PPA first, CPU loop fallback.
    uint8_t *enc_src;
    uint32_t enc_src_len;
    const int64_t t_ppa0 = esp_timer_get_time();
    if (ppa_ready_) {
      ppa_srm_oper_config_t srm = {};
      srm.in.buffer             = raw;
      srm.in.pic_w              = frame_width_;
      srm.in.pic_h              = frame_height_;
      srm.in.block_w            = frame_width_;
      srm.in.block_h            = frame_height_;
      srm.in.block_offset_x     = 0;
      srm.in.block_offset_y     = 0;
      srm.in.srm_cm             = PPA_SRM_COLOR_MODE_RGB565;
      srm.out.buffer            = rgb565_convert_buf_;
      srm.out.buffer_size       = (uint32_t) frame_width_ * (uint32_t) frame_height_ * 2U;
      srm.out.pic_w             = stream_width_;
      srm.out.pic_h             = stream_height_;
      srm.out.block_offset_x    = 0;
      srm.out.block_offset_y    = 0;
      srm.out.srm_cm            = PPA_SRM_COLOR_MODE_RGB565;
      srm.rotation_angle        = stream_rotation_.load(std::memory_order_relaxed) == 0
                                      ? PPA_SRM_ROTATION_ANGLE_0
                                      : PPA_SRM_ROTATION_ANGLE_180;
      srm.scale_x               = stream_scale_x_;
      srm.scale_y               = stream_scale_y_;
      srm.mirror_x              = false;
      srm.mirror_y              = false;
      srm.mode                  = PPA_TRANS_MODE_BLOCKING;
      if (ppa_do_scale_rotate_mirror(ppa_client_, &srm) == ESP_OK) {
        enc_src     = rgb565_convert_buf_;
        enc_src_len = stream_frame_bytes_;
      } else {
        // PPA failure: drop this frame instead of publishing a mis-sized,
        // unrotated JPEG (the stream keeps the previous picture).
        static uint32_t ppa_err_log_ms = 0;
        uint32_t tm = millis();
        if (tm - ppa_err_log_ms > 5000U) {
          ESP_LOGW(TAG, "ppa_do_scale_rotate_mirror failed - dropping frame");
          ppa_err_log_ms = tm;
        }
        requeue_frame(camera_fd_, buf.index);
        continue;
      }
    } else {
      // CPU fallback: 0/180° rotation + nearest-neighbour downscale to the
      // stream size, using 16.16 fixed point source stepping.
      const bool rotate180 = stream_rotation_.load(std::memory_order_relaxed) != 0;
      uint16_t *src16 = (uint16_t *)raw;
      uint16_t *dst16 = (uint16_t *)rgb565_convert_buf_;
      const uint32_t sx_step = ((uint32_t) frame_width_ << 16) / (uint32_t) stream_width_;
      const uint32_t sy_step = ((uint32_t) frame_height_ << 16) / (uint32_t) stream_height_;
      const uint32_t sx_start = sx_step / 2U;
      const uint32_t sy_start = sy_step / 2U;
      for (int oy = 0; oy < stream_height_; oy++) {
        uint32_t sy = (sy_start + (uint32_t) oy * sy_step) >> 16;
        if (sy >= (uint32_t) frame_height_) {
          sy = (uint32_t) frame_height_ - 1;
        }
        const uint32_t src_row = rotate180 ? ((uint32_t) frame_height_ - 1U - sy) : sy;
        const uint16_t *row_src = src16 + src_row * (uint32_t) frame_width_;
        uint16_t *row_dst = dst16 + (uint32_t) oy * (uint32_t) stream_width_;
        for (int ox = 0; ox < stream_width_; ox++) {
          uint32_t sx = (sx_start + (uint32_t) ox * sx_step) >> 16;
          if (sx >= (uint32_t) frame_width_) {
            sx = (uint32_t) frame_width_ - 1;
          }
          row_dst[ox] = rotate180 ? row_src[(uint32_t) frame_width_ - 1U - sx] : row_src[sx];
        }
      }
      enc_src     = rgb565_convert_buf_;
      enc_src_len = stream_frame_bytes_;
    }
    const int64_t t_enc0 = esp_timer_get_time();

    uint32_t jpeg_len = 0;
    jpeg_encode_cfg_t enc_cfg = {};
    enc_cfg.height        = (uint32_t)stream_height_;
    enc_cfg.width         = (uint32_t)stream_width_;
    enc_cfg.src_type      = JPEG_ENCODE_IN_FORMAT_RGB565;
    enc_cfg.sub_sample    = JPEG_DOWN_SAMPLING_YUV422;
    enc_cfg.image_quality = esphome_quality_to_hw_quality(jpeg_quality_);

    esp_err_t ret = jpeg_encoder_process(jpeg_enc_, &enc_cfg, enc_src, enc_src_len,
                                         jpeg_out_buf_, jpeg_out_buf_size_, &jpeg_len);
    const int64_t t_enc1 = esp_timer_get_time();

    // Encoding done (success or not) - safe to return the V4L2 buffer now.
    requeue_frame(camera_fd_, buf.index);

    if (ret != ESP_OK || jpeg_len == 0) {
      capture_failures_++;
      stat_failures_ = capture_failures_;
      uint32_t tm = millis();
      if (tm - last_capture_error_log_ > 5000U) {
        ESP_LOGW(TAG, "jpeg_encoder_process failed: ret=%s len=%u", esp_err_to_name(ret), (unsigned) jpeg_len);
        last_capture_error_log_ = tm;
      }
      continue;
    }

    // Take a *free* pool slot from the free list. A slot still owned by a
    // CameraImage that the API is transmitting is not in the list, so it can
    // never be overwritten mid-transfer (that showed up as torn frames).
    uint32_t slot = 0;
    if (xQueueReceive(image_pool_free_q_, &slot, 0) != pdTRUE) {
      drops_queue_full_++;
      uint32_t tm = millis();
      if (tm - last_capture_error_log_ > 5000U) {
        ESP_LOGW(TAG, "image pool exhausted - dropping frame (total drops=%u)", (unsigned) drops_queue_full_);
        last_capture_error_log_ = tm;
      }
      continue;
    }

    EncodedFrame ef;
    ef.data   = image_pool_ + (size_t) slot * image_pool_slot_size_;
    ef.length = jpeg_len;
    ef.slot   = slot;
    memcpy(ef.data, jpeg_out_buf_, jpeg_len);
    if (xQueueSend(jpeg_queue_, &ef, 0) != pdTRUE) {
      // Main loop has not drained the queue: hand the slot straight back.
      xQueueSend(image_pool_free_q_, &slot, 0);
      drops_queue_full_++;
      continue;
    }

    stat_frames++;
    stat_bytes += jpeg_len;
    stat_ppa_ms += (uint32_t) ((t_enc0 - t_ppa0) / 1000);
    stat_jpeg_ms += (uint32_t) ((t_enc1 - t_enc0) / 1000);
    if (millis() - stat_since >= 10000U && stat_frames > 0) {
      const uint32_t span = millis() - stat_since;
      ESP_LOGI(TAG, "stream: %u frames / %u ms = %.1f fps, avg frame %u B, avg rotate+scale %u ms, avg jpeg %u ms, pool_free=%u",
               (unsigned) stat_frames, (unsigned) span, (double) stat_frames * 1000.0 / (double) span,
               (unsigned) (stat_bytes / stat_frames), (unsigned) (stat_ppa_ms / stat_frames),
               (unsigned) (stat_jpeg_ms / stat_frames), (unsigned) uxQueueMessagesWaiting(image_pool_free_q_));
      stat_frames = 0;
      stat_bytes = 0;
      stat_ppa_ms = 0;
      stat_jpeg_ms = 0;
      stat_since = millis();
    }
  }
}

bool M5Tab5Camera::init_encoder_task_() {
  image_pool_slot_size_ = jpeg_out_buf_size_;  // each slot must fit the largest JPEG
  image_pool_ = (uint8_t *)heap_caps_malloc((size_t)image_pool_slot_size_ * kImagePoolSize,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (image_pool_ == nullptr) {
    ESP_LOGE(TAG, "malloc image pool (%u x %u bytes) failed", (unsigned)kImagePoolSize,
             (unsigned)image_pool_slot_size_);
    return false;
  }
  image_pool_free_q_ = xQueueCreate(kImagePoolSize, sizeof(uint32_t));
  if (image_pool_free_q_ == nullptr) {
    ESP_LOGE(TAG, "image pool free-list create failed");
    return false;
  }
  for (uint32_t slot = 0; slot < kImagePoolSize; slot++) {
    xQueueSend(image_pool_free_q_, &slot, 0);
  }
  jpeg_queue_ = xQueueCreate(2, sizeof(EncodedFrame));
  if (jpeg_queue_ == nullptr) {
    ESP_LOGE(TAG, "jpeg queue create failed");
    return false;
  }

  // Core 1 keeps the capture/rotate/encode path off the ESPHome main loop
  // core, same core assignment as the M5Stack factory camera task.
  BaseType_t ok = xTaskCreatePinnedToCore(encoder_task_entry_, "m5tab5_jpeg",
                                          8192, this, 5, &encoder_task_, 1);
  if (ok != pdPASS) {
    ESP_LOGE(TAG, "encoder task create failed");
    return false;
  }
  ESP_LOGI(TAG, "encoder task created (priority 5, core 1)");
  return true;
}

void M5Tab5Camera::publish_frame_(uint8_t *data, size_t length, M5Tab5CameraImage::Releaser releaser) {
  uint8_t requesters = single_requesters_.load() | stream_requesters_.load();
  current_image_ = std::make_shared<M5Tab5CameraImage>(data, length, requesters, std::move(releaser));

  for (auto *listener : listeners_) {
    listener->on_camera_image(current_image_);
  }
  // Clear only the single-image requests this frame satisfied; a request that
  // arrived while the frame was being published stays pending for the next one.
  single_requesters_.fetch_and((uint8_t) ~requesters);
}

}  // namespace esphome::m5_tab5_camera

#endif  // USE_ESP32
