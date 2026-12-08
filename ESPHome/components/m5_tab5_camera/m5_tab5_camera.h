#pragma once

#ifdef USE_ESP32

#include <atomic>
#include <functional>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/components/camera/camera.h"
#include "esphome/core/helpers.h"

struct jpeg_encoder_t;
typedef struct jpeg_encoder_t *jpeg_encoder_handle_t;
struct ppa_client_t;
typedef struct ppa_client_t *ppa_client_handle_t;

namespace esphome::m5_tab5_camera {

class M5Tab5Camera;

/* A JPEG output buffer in the fixed pool. Freed automatically when the
 * CameraImage that owns it is destroyed (returned to the pool). */
class M5Tab5CameraImage : public camera::CameraImage {
 public:
  using Releaser = std::function<void(M5Tab5CameraImage *)>;

  M5Tab5CameraImage(uint8_t *data, size_t length, uint8_t requester, Releaser releaser = {});
  ~M5Tab5CameraImage() override;

  uint8_t *get_data_buffer() override;
  size_t get_data_length() override;
  bool was_requested_by(camera::CameraRequester requester) const override;

 protected:
  uint8_t *data_{nullptr};
  size_t length_{0};
  uint8_t requesters_{0};
  Releaser releaser_;
};

enum M5Tab5CameraFrameSize {
  M5_TAB5_CAMERA_SIZE_400X296,
  M5_TAB5_CAMERA_SIZE_640X480,
  M5_TAB5_CAMERA_SIZE_800X600,
  M5_TAB5_CAMERA_SIZE_1024X768,
  M5_TAB5_CAMERA_SIZE_1280X720,
  M5_TAB5_CAMERA_SIZE_1280X960,
  M5_TAB5_CAMERA_SIZE_1600X1200,
};

/* ---------- V4L2 mapped buffer ---------- */
struct V4L2Buffer {
  void *start;
  size_t length;
};

/* Message returned from the encoder task to the main loop. */
struct EncodedFrame {
  uint8_t *data;        // pointer into the fixed image pool
  size_t   length;      // JPEG byte length
  uint32_t slot;        // pool slot index, returned to the free list on destruction
};

/* ---------------- CameraImageReader class ---------------- */
class M5Tab5CameraImageReader : public camera::CameraImageReader {
 public:
  void set_image(std::shared_ptr<camera::CameraImage> image) override;
  size_t available() const override;
  uint8_t *peek_data_buffer() override;
  void consume_data(size_t consumed) override;
  void return_image() override;

 protected:
  std::shared_ptr<M5Tab5CameraImage> image_;
  size_t offset_{0};
};

/* ---------------- M5Tab5Camera class ---------------- */
class M5Tab5Camera : public camera::Camera {
 public:
  /// Live counters for out-of-component diagnostics (web /debug endpoint).
  static std::atomic<uint32_t> stat_frames_;
  static std::atomic<uint32_t> stat_failures_;
  static std::atomic<uint8_t> stat_requesters_;
  /// Software white balance trim (static so the web console can reach the
  /// singleton without a component-layer dependency).
  static void set_trim(float trim_r, float trim_b);
  static float trim_r();
  static float trim_b();
 public:
  M5Tab5Camera();
  ~M5Tab5Camera() override;

  /* setters */
  void set_frame_size(M5Tab5CameraFrameSize size) { frame_size_ = size; }
  void set_stream_size(int width, int height) {
    stream_width_ = width;
    stream_height_ = height;
    has_stream_size_ = true;
  }
  void set_jpeg_quality(uint8_t quality) { jpeg_quality_ = quality; }
  void set_framerate(uint8_t fps) { framerate_ = fps; }
  /// Runtime stream rotation in degrees. Only 0 and 180 are supported
  /// (90/270 would swap the JPEG dimensions and stream_size is landscape
  /// only); other values keep the previous rotation. Driven from
  /// scripts-orientation.yaml so the Home Assistant stream shows the scene
  /// the way the user is looking at the panel.
  void set_stream_rotation(int degrees);

  /* public API (derived) */
  void setup() override;
  void loop() override;
  void dump_config() override;

  /* public API (specific) */
  void start_stream(camera::CameraRequester requester) override;
  void stop_stream(camera::CameraRequester requester) override;
  void request_image(camera::CameraRequester requester) override;

  void add_listener(camera::CameraListener *listener) override { listeners_.push_back(listener); }
  camera::CameraImageReader *create_image_reader() override;

  static void encoder_task_entry_(void *arg);
  void encoder_task_loop_();
  bool init_encoder_task_();

 protected:
  /* internals */
  bool init_camera_sensor_();
  void publish_frame_(uint8_t *data, size_t length, M5Tab5CameraImage::Releaser releaser);
  void log_ipa_diagnostics_();
  void set_trim_impl_(float trim_r, float trim_b, bool persist);
  void rebuild_luts_();
  void apply_trim_inplace_(uint8_t *buf, uint32_t len);
  void load_trim_();

  /* configuration */
  M5Tab5CameraFrameSize frame_size_{M5_TAB5_CAMERA_SIZE_800X600};
  /* Size actually delivered to Home Assistant. The sensor only has 720p/1600p
   * modes and the ISP can only crop, so a smaller stream is produced by the
   * PPA in the same pass as the 180° rotation. 0 = same as the capture size. */
  int stream_width_{0};
  int stream_height_{0};
  bool has_stream_size_{false};
  uint8_t jpeg_quality_{12};
  uint8_t framerate_{10};

  /* Stream orientation in degrees, applied post-ISP (the sensor stays
   * native): 180 = normal panel pose (M5Stack factory behaviour), 0 = panel
   * upside down. Follows the panel auto-rotation via set_stream_rotation().
   * Atomic: written from the main loop, read per frame in the encoder task. */
  std::atomic<int> stream_rotation_{180};

  /* runtime state */
  std::shared_ptr<M5Tab5CameraImage> current_image_;
  std::atomic<uint8_t> single_requesters_{0};
  std::atomic<uint8_t> stream_requesters_{0};
  std::vector<camera::CameraListener *> listeners_;
   uint32_t last_capture_error_log_{0};
   uint32_t frames_published_{0};
   uint32_t capture_failures_{0};
   uint32_t drops_queue_full_{0};   // frames dropped because raw queue / pool full
   uint32_t driver_fps_{0};         // fps reported by the driver via VIDIOC_G_PARM
   bool camera_started_{false};

  /* V4L2 capture state */
  int camera_fd_{-1};
  int isp_fd_{-1};                 // /dev/video20, read-only IPA diagnostics
  bool isp_diag_ok_{true};
  uint32_t last_ipa_diag_ms_{0};
  V4L2Buffer *v4l2_buffers_{nullptr};
  uint32_t num_buffers_{0};
  int frame_width_{800};
  int frame_height_{600};
  /* Capture size is set by the sensor mode; stream_width_/height_ is what the
   * PPA produces and what the JPEG encoder consumes (scaled + rotated). */
  float stream_scale_x_{1.0f};
  float stream_scale_y_{1.0f};
  uint32_t stream_frame_bytes_{0};
  // The sensor must stay UNFLIPPED: esp_video configures the ISP demosaic
  // phase once at stream start from the sensor format table (SC202CS = BGGR)
  // and has no way to compensate a sensor-level mirror/vflip, which permutes
  // the Bayer pattern (180° flip turns BGGR into RGGB). Flipping in the
  // sensor therefore yields wrong colours plus zipper/maze edge artifacts.
  // Orientation is instead corrected AFTER the ISP on the RGB565 frame, in
  // hardware (PPA) when available, with a CPU loop as fallback.
  ppa_client_handle_t ppa_client_{nullptr};
  bool ppa_ready_{false};
  uint8_t *rgb565_convert_buf_{nullptr};

  /* JPEG encoder */
  jpeg_encoder_handle_t jpeg_enc_{nullptr};
  uint8_t *jpeg_out_buf_{nullptr};
  uint32_t jpeg_out_buf_size_{0};

  /* Dedicated capture+encoder task: it dequeues V4L2 frames, rotates them and
   * runs the hardware JPEG encoder, so neither the ESPHome main loop nor the
   * UI/network ever blocks on the sensor. */
  TaskHandle_t encoder_task_{nullptr};
  QueueHandle_t jpeg_queue_{nullptr};   // encoder -> main: EncodedFrame
  int encoder_quit_{0};
  uint32_t last_encode_ms_{0};          // last frame handed to the encoder

  /* Fixed JPEG delivery pool. The free list holds the indices of the slots
   * that are actually available, so a slot still owned by a CameraImage that
   * the API is transmitting can never be handed out again (doing so produced
   * torn JPEGs: half of one frame, half of the next). */
  static constexpr uint32_t kImagePoolSize = 3;
  uint8_t *image_pool_{nullptr};
  size_t image_pool_slot_size_{0};
  QueueHandle_t image_pool_free_q_{nullptr};
};

}  // namespace esphome::m5_tab5_camera

#endif
