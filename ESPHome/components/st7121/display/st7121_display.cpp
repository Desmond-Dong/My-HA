#ifdef USE_ESP32_VARIANT_ESP32P4

#include <cstring>
#include <utility>

#include "esp_heap_caps.h"
#include "esphome/core/helpers.h"
#include "st7121_display.h"

namespace {
static constexpr size_t SWAP_BUF_ALIGN = 64;
// Bytes handed to esp_lcd_panel_draw_bitmap() per call.
//
// The panel is a MIPI-DSI video mode panel: the bridge streams the frame buffer
// out of PSRAM continuously and only buffers a line or two, so a single long
// DMA burst that hogs the PSRAM bus starves it. When that happens the bridge
// keeps scanning out with no data and the panel goes solid blue for that period
// (see the ESP-IDF comment in esp_lcd_panel_dpi.c: "when an underrun happens,
// the LCD display may already becomes blue").
//
// The official M5Stack BSP hands esp_lvgl_port a 40-row buffer, i.e. 720 * 40 *
// 2 = 57.6 KB per transfer on this panel. Stay in the same ballpark instead of
// inventing a value: 48 KB is ~19 rows at 1280 px wide in RGB565, and the
// conversion is already finished when we get here, so the transfers are pure
// copies.
static constexpr size_t PUSH_BAND_BYTES = 48 * 1024;

static uint8_t *swap_buf_{nullptr};
static size_t swap_buf_cap_{0};

// Returns a scratch buffer of at least `bytes`, or nullptr if it cannot be
// provided. The buffer is kept between calls and only ever grows. A failed
// allocation leaves any existing (smaller) buffer in place.
//
// Internal RAM is preferred: the band is written by the CPU and read straight
// back by the DMA, so keeping it in L2 avoids a PSRAM round trip per frame.
static uint8_t *ensure_swap_buf(size_t bytes) {
  if (bytes == 0) return nullptr;
  if (swap_buf_ != nullptr && swap_buf_cap_ >= bytes) return swap_buf_;
  uint8_t *buf = static_cast<uint8_t *>(heap_caps_aligned_alloc(SWAP_BUF_ALIGN, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  if (buf == nullptr) {
    buf = static_cast<uint8_t *>(heap_caps_aligned_alloc(SWAP_BUF_ALIGN, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  }
  if (buf == nullptr) {
    buf = static_cast<uint8_t *>(heap_caps_aligned_alloc(SWAP_BUF_ALIGN, bytes, MALLOC_CAP_8BIT));
  }
  if (buf == nullptr) return nullptr;
  if (swap_buf_ != nullptr) heap_caps_free(swap_buf_);
  swap_buf_ = buf;
  swap_buf_cap_ = bytes;
  return swap_buf_;
}

static bool notify_refresh_ready(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user_ctx) {
  auto sem = static_cast<SemaphoreHandle_t>(user_ctx);
  BaseType_t need_yield = pdFALSE;
  xSemaphoreGiveFromISR(sem, &need_yield);
  return (need_yield == pdTRUE);
}
}  // namespace

namespace esphome {
namespace st7121 {

size_t ST7121Display::get_bytes_per_pixel_() const {
  return this->color_depth_ == display::COLOR_BITNESS_888 ? 3 : 2;
}

uint16_t ST7121Display::pack_color_565_(uint8_t r, uint8_t g, uint8_t b) const {
  if (this->color_mode_ == display::COLOR_ORDER_BGR) {
    std::swap(r, b);
  }
  const uint8_t hi = static_cast<uint8_t>(r & 0xF8) | (g >> 5);
  const uint8_t lo = static_cast<uint8_t>((g & 0x1C) << 3) | (b >> 3);
  return static_cast<uint16_t>(lo | (hi << 8));
}

void ST7121Display::pack_color_888_(uint8_t r, uint8_t g, uint8_t b, uint8_t *dst) const {
  if (this->color_mode_ == display::COLOR_ORDER_BGR) {
    dst[0] = b;
    dst[1] = g;
    dst[2] = r;
  } else {
    dst[0] = r;
    dst[1] = g;
    dst[2] = b;
  }
}

uint16_t ST7121Display::swap_rgb565_rb_(uint16_t value) {
  const uint8_t r = static_cast<uint8_t>((value >> 11) & 0x1F);
  const uint8_t g = static_cast<uint8_t>((value >> 5) & 0x3F);
  const uint8_t b = static_cast<uint8_t>(value & 0x1F);
  return static_cast<uint16_t>((b << 11) | (g << 5) | r);
}

static const uint8_t CMD_60_0[] = {0x71, 0x21, 0xA2};
static const uint8_t CMD_60_1[] = {0x71, 0x21, 0xA3};
static const uint8_t CMD_60_2[] = {0x71, 0x21, 0xA4};
static const uint8_t CMD_78[] = {0x21};
static const uint8_t CMD_79[] = {0xEF};
static const uint8_t CMD_A4[] = {0x31};
static const uint8_t CMD_B7[] = {0x00, 0x00, 0x5F, 0x5F, 0x44, 0x1A};
static const uint8_t CMD_B0[] = {0x22, 0x6B, 0x11, 0x89, 0x25, 0x43, 0x43};
static const uint8_t CMD_BF[] = {0xA7, 0xA7};
static const uint8_t CMD_A5[] = {0xF0, 0x03};
static const uint8_t CMD_D7[] = {0x10, 0x2C, 0x14, 0x2A, 0x80, 0x80};
static const uint8_t CMD_90[] = {0x71, 0x23, 0x5A, 0x20, 0x24, 0x11, 0x21};
static const uint8_t CMD_A3[] = {0x80, 0x01, 0x8C, 0xFF, 0x45, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x00, 0x00, 0x1E, 0x5C, 0x1E, 0x80, 0x10, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46, 0x00, 0x00, 0x1E, 0x5C, 0x1E, 0x80, 0x10, 0xEF, 0x58, 0x00, 0x00, 0x00, 0xFF};
static const uint8_t CMD_A6[] = {0x0A, 0x00, 0x24, 0x71, 0x36, 0x00, 0x00, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x00, 0x24, 0x71, 0x37, 0x00, 0x00, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x00, 0x24, 0x71, 0x00, 0x00, 0x00, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x00, 0x2C, 0x71, 0x00, 0x01, 0x00, 0x00, 0x68, 0x68, 0xFF, 0xFF, 0x00, 0x08, 0x80, 0x08, 0x80, 0x06, 0x00, 0x00, 0x00, 0x00};
static const uint8_t CMD_A7[] = {0x1A, 0x1A, 0xC0, 0x64, 0x40, 0x04, 0x15, 0x40, 0x00, 0x40, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x08, 0x80, 0x64, 0x40, 0x26, 0x37, 0x40, 0x00, 0x00, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x08, 0x80, 0x64, 0x40, 0x8C, 0x9D, 0x40, 0x00, 0x00, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x08, 0x80, 0x64, 0x40, 0xAE, 0xBF, 0x00, 0x00, 0x20, 0x00, 0x68, 0x68, 0x91, 0xFF, 0x08, 0x80, 0x79};
static const uint8_t CMD_AC[] = {0x1D, 0x18, 0x19, 0x1D, 0x18, 0x19, 0x04, 0x1C, 0x1D, 0x08, 0x0A, 0x10, 0x12, 0x0C, 0x0E, 0x14, 0x16, 0x00, 0x1D, 0x1D, 0x1D, 0x1D, 0x1D, 0x18, 0x19, 0x1D, 0x18, 0x19, 0x06, 0x1C, 0x1D, 0x09, 0x0B, 0x11, 0x13, 0x0D, 0x0F, 0x15, 0x17, 0x02, 0x1D, 0x1D, 0x1D, 0x1D};
static const uint8_t CMD_AD[] = {0x0C, 0x40, 0x46, 0x00, 0x07, 0x4B, 0x4B, 0xFF, 0xFF, 0xF0, 0x40, 0x0E, 0x01, 0x07, 0x42, 0x42, 0xFF, 0xFF, 0x01, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
static const uint8_t CMD_AE[] = {0xF0, 0xFF, 0x03, 0xF0, 0xFF, 0x03, 0x00};
static const uint8_t CMD_B2[] = {0x15, 0x19, 0x05, 0x23, 0x49, 0x2D, 0x03, 0x2E, 0x5C, 0xD2, 0xFF, 0x10, 0x60, 0xFD, 0x20, 0xC0, 0x00};
static const uint8_t CMD_E8[] = {0x20, 0x60, 0x04, 0x8E, 0x8E, 0x3E, 0x04, 0xDC, 0xDC, 0x3E, 0x06, 0xFA, 0x26, 0x3E};
static const uint8_t CMD_75[] = {0x03, 0x04};
static const uint8_t CMD_E7[] = {0x4B, 0x00, 0x00, 0xBE, 0x4B, 0x8C, 0x20, 0x1A, 0xF0, 0x7D, 0x14, 0x7D, 0x14, 0x7D, 0x14, 0x7D, 0x14, 0xFF, 0x00, 0x32, 0x30, 0x73, 0x00, 0x00, 0xC8, 0x6A, 0xFF, 0x5A, 0x64, 0x38, 0x88, 0x15, 0xB1, 0x01, 0x01, 0x64, 0x01, 0x01, 0x7C, 0xFF, 0x1A, 0x51};
static const uint8_t CMD_E1[] = {0x0C, 0x0C};
static const uint8_t CMD_EA[] = {0x15, 0x00, 0x01};
static const uint8_t CMD_C8[] = {0x00, 0x00, 0x04, 0x08, 0x10, 0x00, 0x1F, 0x01, 0x39, 0x3E, 0x00, 0x78, 0x06, 0xE2, 0x02, 0x11, 0x33, 0x01, 0x7A, 0x0D, 0x21, 0xC4, 0x0B, 0x19, 0x08, 0x32, 0xA0, 0x08, 0x1A, 0x0A, 0xF3, 0x7F, 0x0E, 0xC5, 0xE8, 0x03, 0xFF};
static const uint8_t CMD_C9[] = {0x00, 0x00, 0x04, 0x08, 0x10, 0x00, 0x1F, 0x01, 0x39, 0x3E, 0x00, 0x78, 0x06, 0xE2, 0x02, 0x11, 0x33, 0x01, 0x7A, 0x0D, 0x21, 0xC4, 0x0B, 0x19, 0x08, 0x32, 0xA0, 0x08, 0x1A, 0x0A, 0xF3, 0x7F, 0x0E, 0xC5, 0xE8, 0x03, 0xFF};
static const uint8_t CMD_60_END[] = {0x71, 0x21, 0x00};
static const uint8_t CMD_35[] = {0x00};

static const ST7121Display::InitCmd INIT_CMDS[] = {
    {0x60, CMD_60_0, sizeof(CMD_60_0), 0}, {0x60, CMD_60_1, sizeof(CMD_60_1), 0},
    {0x60, CMD_60_2, sizeof(CMD_60_2), 0}, {0x78, CMD_78, sizeof(CMD_78), 0},
    {0x79, CMD_79, sizeof(CMD_79), 0},     {0xA4, CMD_A4, sizeof(CMD_A4), 0},
    {0xB7, CMD_B7, sizeof(CMD_B7), 0},     {0xB0, CMD_B0, sizeof(CMD_B0), 0},
    {0xBF, CMD_BF, sizeof(CMD_BF), 0},     {0xA5, CMD_A5, sizeof(CMD_A5), 0},
    {0xD7, CMD_D7, sizeof(CMD_D7), 0},     {0x90, CMD_90, sizeof(CMD_90), 0},
    {0xA3, CMD_A3, sizeof(CMD_A3), 0},     {0xA6, CMD_A6, sizeof(CMD_A6), 0},
    {0xA7, CMD_A7, sizeof(CMD_A7), 0},     {0xAC, CMD_AC, sizeof(CMD_AC), 0},
    {0xAD, CMD_AD, sizeof(CMD_AD), 0},     {0xAE, CMD_AE, sizeof(CMD_AE), 0},
    {0xB2, CMD_B2, sizeof(CMD_B2), 0},     {0xE8, CMD_E8, sizeof(CMD_E8), 0},
    {0x75, CMD_75, sizeof(CMD_75), 0},     {0xE7, CMD_E7, sizeof(CMD_E7), 0},
    {0xE1, CMD_E1, sizeof(CMD_E1), 0},     {0xEA, CMD_EA, sizeof(CMD_EA), 0},
    {0xC8, CMD_C8, sizeof(CMD_C8), 0},     {0xC9, CMD_C9, sizeof(CMD_C9), 0},
    {0x60, CMD_60_END, sizeof(CMD_60_END), 0},
    {0x11, nullptr, 0, 80},
    {0x29, nullptr, 0, 800},
    {0x35, CMD_35, sizeof(CMD_35), 0},
};

void ST7121Display::smark_failed(const LogString *message, esp_err_t err) {
  ESP_LOGE(TAG, "%s: %s", LOG_STR_ARG(message), esp_err_to_name(err));
  this->mark_failed(message);
}

void ST7121Display::setup() {
  for (auto *pin : this->enable_pins_) {
    pin->setup();
    pin->digital_write(true);
  }
  delay(10);

  esp_lcd_dsi_bus_config_t bus_config = {.bus_id = 0, .num_data_lanes = this->lanes_, .phy_clk_src = MIPI_DSI_PHY_CLK_SRC_DEFAULT, .lane_bit_rate_mbps = this->lane_bit_rate_};
  auto err = esp_lcd_new_dsi_bus(&bus_config, &this->bus_handle_);
  if (err != ESP_OK) return this->smark_failed(LOG_STR("lcd_new_dsi_bus failed"), err);

  esp_lcd_dbi_io_config_t dbi_config = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
  err = esp_lcd_new_panel_io_dbi(this->bus_handle_, &dbi_config, &this->io_handle_);
  if (err != ESP_OK) return this->smark_failed(LOG_STR("new_panel_io_dbi failed"), err);

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
  auto color_format = this->color_depth_ == display::COLOR_BITNESS_888 ? LCD_COLOR_FMT_RGB888 : LCD_COLOR_FMT_RGB565;
  esp_lcd_dpi_panel_config_t dpi_config = {
      .virtual_channel = 0,
      .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
      .dpi_clock_freq_mhz = this->pclk_frequency_,
      .in_color_format = color_format,
#else
  auto pixel_format = this->color_depth_ == display::COLOR_BITNESS_888 ? LCD_COLOR_PIXEL_FORMAT_RGB888 : LCD_COLOR_PIXEL_FORMAT_RGB565;
  esp_lcd_dpi_panel_config_t dpi_config = {
      .virtual_channel = 0,
      .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
      .dpi_clock_freq_mhz = this->pclk_frequency_,
      .pixel_format = pixel_format,
#endif
      .num_fbs = 1,
      .video_timing = {.h_size = this->width_, .v_size = this->height_, .hsync_pulse_width = this->hsync_pulse_width_, .hsync_back_porch = this->hsync_back_porch_, .hsync_front_porch = this->hsync_front_porch_, .vsync_pulse_width = this->vsync_pulse_width_, .vsync_back_porch = this->vsync_back_porch_, .vsync_front_porch = this->vsync_front_porch_},
      .flags = {
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
          .use_dma2d = true,
#endif
      }};

  err = esp_lcd_new_panel_dpi(this->bus_handle_, &dpi_config, &this->handle_);
  if (err != ESP_OK) return this->smark_failed(LOG_STR("esp_lcd_new_panel_dpi failed"), err);

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
  err = esp_lcd_dpi_panel_enable_dma2d(this->handle_);
  if (err != ESP_OK) return this->smark_failed(LOG_STR("esp_lcd_dpi_panel_enable_dma2d failed"), err);
#endif

  if (this->reset_pin_ != nullptr) {
    this->reset_pin_->setup();
    this->reset_pin_->digital_write(true);
    delay(5);
    this->reset_pin_->digital_write(false);
    delay(10);
    this->reset_pin_->digital_write(true);
    delay(120);
  } else {
    err = esp_lcd_panel_io_tx_param(this->io_handle_, LCD_CMD_SWRESET, nullptr, 0);
    if (err != ESP_OK) return this->smark_failed(LOG_STR("lcd swreset failed"), err);
    delay(120);
  }

  for (const auto &cmd : INIT_CMDS) {
    err = esp_lcd_panel_io_tx_param(this->io_handle_, cmd.cmd, cmd.data, cmd.data_bytes);
    if (err != ESP_OK) return this->smark_failed(LOG_STR("lcd panel init cmd failed"), err);
    if (cmd.delay_ms > 0) delay(cmd.delay_ms);
    delay(5);
  }

  err = esp_lcd_panel_init(this->handle_);
  if (err != ESP_OK) return this->smark_failed(LOG_STR("esp_lcd_init failed"), err);
  // MIPI-DPI panels do not implement invert/mirror (they return
  // ESP_ERR_NOT_SUPPORTED by design; inversion is done by the panel's own init
  // commands). Keep the calls for RGB panels but do not log them as warnings -
  // they fire on every boot and are not actionable.
  err = esp_lcd_panel_invert_color(this->handle_, false);
  if (err != ESP_OK) {
    ESP_LOGD(TAG, "esp_lcd_panel_invert_color unsupported: %s", esp_err_to_name(err));
  }
  err = esp_lcd_panel_mirror(this->handle_, false, false);
  if (err != ESP_OK) {
    ESP_LOGD(TAG, "esp_lcd_panel_mirror unsupported: %s", esp_err_to_name(err));
  }

  this->io_lock_ = xSemaphoreCreateBinary();
  esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_color_trans_done = notify_refresh_ready};
  err = esp_lcd_dpi_panel_register_event_callbacks(this->handle_, &cbs, this->io_lock_);
  if (err != ESP_OK) return this->smark_failed(LOG_STR("Failed to register callbacks"), err);
}

void ST7121Display::set_display_on(bool on) {
  if (this->io_handle_ == nullptr) return;
  if (on == this->display_on_) return;
  const int command = on ? LCD_CMD_DISPON : LCD_CMD_DISPOFF;
  esp_err_t err = esp_lcd_panel_io_tx_param(this->io_handle_, command, nullptr, 0);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "DCS 0x%02X (display %s) failed: %s", command, on ? "on" : "off", esp_err_to_name(err));
    return;
  }
  this->display_on_ = on;
  ESP_LOGI(TAG, "panel display %s (DCS 0x%02X)", on ? "on" : "off", command);
}

void ST7121Display::update() {
  if (this->auto_clear_enabled_) this->clear();
  if (this->show_test_card_) this->test_card();
  else if (this->page_ != nullptr) this->page_->get_writer()(*this);
  else if (this->writer_.has_value()) (*this->writer_)(*this);
  else this->stop_poller();
  if (this->buffer_ == nullptr || this->x_low_ > this->x_high_ || this->y_low_ > this->y_high_) return;
  int w = this->x_high_ - this->x_low_ + 1;
  int h = this->y_high_ - this->y_low_ + 1;
  this->write_to_display_(this->x_low_, this->y_low_, w, h, this->buffer_, this->x_low_, this->y_low_, this->width_ - w - this->x_low_);
  this->x_low_ = this->width_;
  this->y_low_ = this->height_;
  this->x_high_ = 0;
  this->y_high_ = 0;
}

void ST7121Display::draw_pixels_at(int x_start, int y_start, int w, int h, const uint8_t *ptr, display::ColorOrder order, display::ColorBitness bitness, bool big_endian, int x_offset, int y_offset, int x_pad) {
  if (w <= 0 || h <= 0) return;
  const size_t dst_bpp = this->get_bytes_per_pixel_();
  const size_t row_bytes = static_cast<size_t>(w) * dst_bpp;
  const size_t line_stride = static_cast<size_t>(x_offset + w + x_pad);

  // Convert and push one short band at a time.
  //
  // Two reasons for a band instead of one big scratch buffer:
  //  * The scratch stays small enough to live in internal RAM / L2 cache, so the
  //    conversion pass adds no PSRAM traffic. A full screen scratch (1.8 MB at
  //    16 bit) would also have to be read back from PSRAM by the DMA on top of
  //    reading the source.
  //  * Each DMA2D burst stays in the same size range as the official BSP's
  //    40-row LVGL buffer (see PUSH_BAND_BYTES), which is short enough that the
  //    panel's DSI stream never starves.
  size_t band_rows = PUSH_BAND_BYTES / row_bytes;
  if (band_rows < 1) band_rows = 1;
  if (band_rows > static_cast<size_t>(h)) band_rows = static_cast<size_t>(h);
  uint8_t *const dst = ensure_swap_buf(row_bytes * band_rows);
  if (dst == nullptr) return;

  // LVGL hands us RGB565 words in the byte order configured for this display
  // (`byte_order` in the lvgl block, passed in as `big_endian`). The panel wants
  // the same byte order - the official BSP hands LVGL's native little-endian
  // RGB565 straight to the DSI (`BSP_LCD_BIGENDIAN 0`,
  // `data_endian = LCD_RGB_DATA_ENDIAN_LITTLE`) - so no byte swap is needed
  // here. What is left is the element order: `color_order: BGR` means the
  // 16-bit word is B5/G6/R5 instead of R5/G6/B5, i.e. a field swap, not a byte
  // swap.
  const bool fast_565 = bitness == display::COLOR_BITNESS_565 &&
                        this->color_depth_ == display::COLOR_BITNESS_565 &&
                        order == display::COLOR_ORDER_RGB;
  const bool swap_rb = this->color_mode_ == display::COLOR_ORDER_BGR;

  // Reads one row of the source block and writes `dst_bpp` bytes per pixel.
  auto convert_rows = [&](size_t first_row, int rows, uint8_t *out_base) {
    if (fast_565) {
      for (int y = 0; y != rows; y++) {
        const size_t row_byte_offset =
            ((static_cast<size_t>(y_offset + first_row + y) * line_stride) + x_offset) * 2;
        const uint8_t *src = ptr + row_byte_offset;
        uint8_t *out = out_base + static_cast<size_t>(y) * row_bytes;
        for (int x = 0; x != w; x++) {
          uint16_t value = big_endian ? static_cast<uint16_t>((src[x * 2 + 0] << 8) | src[x * 2 + 1])
                                      : static_cast<uint16_t>((src[x * 2 + 1] << 8) | src[x * 2 + 0]);
          if (swap_rb) value = swap_rgb565_rb_(value);
          const uint8_t msb = static_cast<uint8_t>(value >> 8);
          const uint8_t lsb = static_cast<uint8_t>(value & 0xFF);
          out[x * 2 + 0] = big_endian ? msb : lsb;
          out[x * 2 + 1] = big_endian ? lsb : msb;
        }
      }
      return;
    }
    for (int y = 0; y != rows; y++) {
      size_t source_idx = static_cast<size_t>(y_offset + first_row + y) * line_stride + x_offset;
      uint8_t *out = out_base + static_cast<size_t>(y) * row_bytes;
      for (int x = 0; x != w; x++, source_idx++) {
        uint32_t color_value;
        switch (bitness) {
          default:
            color_value = ptr[source_idx];
            break;
          case display::COLOR_BITNESS_565: {
            const size_t idx = source_idx * 2;
            if (big_endian) {
              color_value = (static_cast<uint32_t>(ptr[idx]) << 8) + ptr[idx + 1];
            } else {
              color_value = static_cast<uint32_t>(ptr[idx]) + (static_cast<uint32_t>(ptr[idx + 1]) << 8);
            }
            break;
          }
          case display::COLOR_BITNESS_888: {
            const size_t idx = source_idx * 3;
            if (big_endian) {
              color_value =
                  (static_cast<uint32_t>(ptr[idx]) << 16) + (static_cast<uint32_t>(ptr[idx + 1]) << 8) + ptr[idx + 2];
            } else {
              color_value = static_cast<uint32_t>(ptr[idx]) + (static_cast<uint32_t>(ptr[idx + 1]) << 8) +
                            (static_cast<uint32_t>(ptr[idx + 2]) << 16);
            }
            break;
          }
        }
        // The ColorOrder overload of to_color() is deprecated (packed colors are
        // always RGB), so unpack as RGB and apply the order separately. In
        // practice `order` is always COLOR_ORDER_RGB - Display uses that for
        // every packed source - and the panel's element order is handled by
        // pack_color_565_()/pack_color_888_() via `color_order:`, not here.
        auto color = display::ColorUtil::to_color(color_value, bitness);
        if (order != display::COLOR_ORDER_RGB)
          color = display::apply_color_order(color, order);
        if (this->color_depth_ == display::COLOR_BITNESS_565) {
          const uint16_t value = this->pack_color_565_(color.r, color.g, color.b);
          if (big_endian) {
            out[x * 2 + 0] = static_cast<uint8_t>(value >> 8);
            out[x * 2 + 1] = static_cast<uint8_t>(value & 0xFF);
          } else {
            out[x * 2 + 0] = static_cast<uint8_t>(value & 0xFF);
            out[x * 2 + 1] = static_cast<uint8_t>(value >> 8);
          }
        } else {
          this->pack_color_888_(color.r, color.g, color.b, &out[x * 3]);
        }
      }
    }
  };
  auto push_rows = [&](int row_start, int rows, const uint8_t *src) -> esp_err_t {
    esp_err_t e = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y_start + row_start, x_start + w,
                                            y_start + row_start + rows, src);
    if (e == ESP_OK) xSemaphoreTake(this->io_lock_, portMAX_DELAY);
    return e;
  };

  esp_err_t err = ESP_OK;
  for (int band_start = 0; band_start < h && err == ESP_OK; band_start += static_cast<int>(band_rows)) {
    int band_h = h - band_start;
    if (static_cast<size_t>(band_h) > band_rows) band_h = static_cast<int>(band_rows);
    convert_rows(static_cast<size_t>(band_start), band_h, dst);
    err = push_rows(band_start, band_h, dst);
  }
  if (err != ESP_OK) ESP_LOGE(TAG, "lcd_panel_draw_bitmap failed: %s", esp_err_to_name(err));
}

void ST7121Display::write_to_display_(int x_start, int y_start, int w, int h, const uint8_t *ptr, int x_offset, int y_offset, int x_pad) {
  esp_err_t err = ESP_OK;
  auto bytes_per_pixel = this->get_bytes_per_pixel_();
  auto stride = (x_offset + w + x_pad) * bytes_per_pixel;
  ptr += y_offset * stride + x_offset * bytes_per_pixel;
  const uint8_t *const region_ptr = ptr;
  if (this->color_depth_ == display::COLOR_BITNESS_565) {
    // `buffer_` already holds the final 16-bit word of every pixel
    // (pack_color_565_ applies the BGR swap itself) and the panel reads the
    // words little-endian, so the bytes only need copying into the aligned,
    // contiguous line buffer - no channel or byte reordering is left to do.
    // This is the legacy update()/draw_pixel_at() path; LVGL goes through
    // draw_pixels_at() instead.
    const size_t line_bytes = static_cast<size_t>(w) * 2;
    uint8_t *const line_buf = ensure_swap_buf(line_bytes);
    if (line_buf != nullptr) {
      for (int y = 0; y != h; y++) {
        const uint8_t *src_row = region_ptr + static_cast<size_t>(y) * stride;
        memcpy(line_buf, src_row, line_bytes);
        err = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y + y_start, x_start + w, y + y_start + 1, line_buf);
        if (err != ESP_OK) break;
        xSemaphoreTake(this->io_lock_, portMAX_DELAY);
      }
      if (err != ESP_OK) ESP_LOGE(TAG, "lcd_panel_draw_bitmap failed: %s", esp_err_to_name(err));
      return;
    }
  }
  if (this->color_depth_ == display::COLOR_BITNESS_888) {
    const size_t line_bytes = static_cast<size_t>(w) * 3;
    uint8_t *const line_buf = ensure_swap_buf(line_bytes);
    if (line_buf != nullptr) {
      for (int y = 0; y != h; y++) {
        const uint8_t *src_row = region_ptr + y * stride;
        for (int col = 0; col < w; col++) {
          line_buf[col * 3 + 0] = src_row[col * 3 + 0];
          line_buf[col * 3 + 1] = src_row[col * 3 + 1];
          line_buf[col * 3 + 2] = src_row[col * 3 + 2];
        }
        err = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y + y_start, x_start + w, y + y_start + 1, line_buf);
        if (err != ESP_OK) break;
        xSemaphoreTake(this->io_lock_, portMAX_DELAY);
      }
      if (err != ESP_OK) ESP_LOGE(TAG, "lcd_panel_draw_bitmap failed: %s", esp_err_to_name(err));
      return;
    }
  }
  ptr = region_ptr;
  if (x_offset == 0 && x_pad == 0) {
    err = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y_start, x_start + w, y_start + h, ptr);
    xSemaphoreTake(this->io_lock_, portMAX_DELAY);
  } else {
    for (int y = 0; y != h; y++) {
      err = esp_lcd_panel_draw_bitmap(this->handle_, x_start, y + y_start, x_start + w, y + y_start + 1, ptr);
      if (err != ESP_OK) break;
      ptr += stride;
      xSemaphoreTake(this->io_lock_, portMAX_DELAY);
    }
  }
  if (err != ESP_OK) ESP_LOGE(TAG, "lcd_panel_draw_bitmap failed: %s", esp_err_to_name(err));
}

bool ST7121Display::check_buffer_() {
  if (this->is_failed()) return false;
  if (this->buffer_ != nullptr) return true;
  auto bytes_per_pixel = this->get_bytes_per_pixel_();
  RAMAllocator<uint8_t> allocator;
  this->buffer_ = allocator.allocate(this->height_ * this->width_ * bytes_per_pixel);
  if (this->buffer_ == nullptr) {
    this->mark_failed(LOG_STR("Could not allocate buffer for display!"));
    return false;
  }
  return true;
}

void ST7121Display::draw_pixel_at(int x, int y, Color color) {
  if (!this->get_clipping().inside(x, y)) return;
  switch (this->rotation_) {
    case display::DISPLAY_ROTATION_90_DEGREES: std::swap(x, y); x = this->width_ - x - 1; break;
    case display::DISPLAY_ROTATION_180_DEGREES: x = this->width_ - x - 1; y = this->height_ - y - 1; break;
    case display::DISPLAY_ROTATION_270_DEGREES: std::swap(x, y); y = this->height_ - y - 1; break;
    default: break;
  }
  if (x >= this->get_width_internal() || x < 0 || y >= this->get_height_internal() || y < 0) return;
  if (!this->check_buffer_()) return;
  size_t pos = (y * this->width_) + x;
  if (this->color_depth_ == display::COLOR_BITNESS_565) {
    auto *ptr_16 = reinterpret_cast<uint16_t *>(this->buffer_);
    uint16_t new_color = this->pack_color_565_(color.r, color.g, color.b);
    if (ptr_16[pos] == new_color) return;
    ptr_16[pos] = new_color;
  } else if (this->color_depth_ == display::COLOR_BITNESS_888) {
    auto *ptr_24 = this->buffer_ + (pos * 3);
    uint8_t new_color[3];
    this->pack_color_888_(color.r, color.g, color.b, new_color);
    if (ptr_24[0] == new_color[0] && ptr_24[1] == new_color[1] && ptr_24[2] == new_color[2]) return;
    ptr_24[0] = new_color[0];
    ptr_24[1] = new_color[1];
    ptr_24[2] = new_color[2];
  }
  if (x < this->x_low_) this->x_low_ = x;
  if (y < this->y_low_) this->y_low_ = y;
  if (x > this->x_high_) this->x_high_ = x;
  if (y > this->y_high_) this->y_high_ = y;
}

void ST7121Display::fill(Color color) {
  if (!this->check_buffer_()) return;
  if (this->get_clipping().is_set()) return Display::fill(color);
  if (this->color_depth_ == display::COLOR_BITNESS_565) {
    auto *ptr_16 = reinterpret_cast<uint16_t *>(this->buffer_);
    uint16_t new_color = this->pack_color_565_(color.r, color.g, color.b);
    std::fill_n(ptr_16, this->width_ * this->height_, new_color);
  } else if (this->color_depth_ == display::COLOR_BITNESS_888) {
    uint8_t new_color[3];
    this->pack_color_888_(color.r, color.g, color.b, new_color);
    for (size_t pos = 0; pos < this->width_ * this->height_; pos++) {
      auto *ptr_24 = this->buffer_ + (pos * 3);
      ptr_24[0] = new_color[0];
      ptr_24[1] = new_color[1];
      ptr_24[2] = new_color[2];
    }
  }
}

int ST7121Display::get_width() { return (this->rotation_ == display::DISPLAY_ROTATION_90_DEGREES || this->rotation_ == display::DISPLAY_ROTATION_270_DEGREES) ? this->get_height_internal() : this->get_width_internal(); }
int ST7121Display::get_height() { return (this->rotation_ == display::DISPLAY_ROTATION_90_DEGREES || this->rotation_ == display::DISPLAY_ROTATION_270_DEGREES) ? this->get_width_internal() : this->get_height_internal(); }

void ST7121Display::dump_config() {
  ESP_LOGCONFIG(TAG, "ST7121 Dedicated LCD\n  Width: %u\n  Height: %u\n  Rotation: %d degrees", this->width_, this->height_, this->rotation_);
  LOG_PIN("  Reset Pin ", this->reset_pin_);
}

}  // namespace st7121
}  // namespace esphome

#endif
