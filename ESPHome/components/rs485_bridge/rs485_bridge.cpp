#include "rs485_bridge.h"
#include "rs485_page.h"

#ifdef USE_ESP32
#if defined(USE_ESP_IDF)

#include "esphome/core/log.h"
#include "esphome/core/application.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/components/api/api_server.h"
#include "esphome/components/m5_tab5_camera/m5_tab5_camera.h"
#include "esphome/components/network/util.h"

#include <esp_heap_caps.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace esphome {
namespace rs485_bridge {

static const char *const TAG = "rs485_bridge";

// ---------------------------------------------------------------------------
// UART (RS485 half-duplex)
// ---------------------------------------------------------------------------

bool Rs485Bridge::write_bytes_val(const uint8_t *data, size_t len) {
  if (len == 0)
    return true;
  int written = uart_write_bytes(this->uart_num_, data, len);
  if (written < 0) {
    ESP_LOGW(TAG, "UART write failed: %d", written);
    return false;
  }
  this->tx_total_ += written;
  return true;
}

// Config validation shared by the httpd task (request_config) - pure fixed
// buffer work, no std::string / logging / uart calls: the httpd task stack is
// only 4096+256 bytes and overflowing it reboots the device.
static bool validate_config(uint32_t baud, float stop_bits, int data_bits, const char *parity,
                            uart_word_length_t *db, uart_stop_bits_t *sb, uart_parity_t *par,
                            char *error, size_t error_len) {
  auto fail = [&](const char *msg) {
    if (error != nullptr && error_len > 0)
      snprintf(error, error_len, "%s", msg);
    return false;
  };
  switch (data_bits) {
    case 5: *db = UART_DATA_5_BITS; break;
    case 6: *db = UART_DATA_6_BITS; break;
    case 7: *db = UART_DATA_7_BITS; break;
    case 8: *db = UART_DATA_8_BITS; break;
    default: return fail("data_bits must be 5/6/7/8");
  }
  if (stop_bits == 1.0f) {
    *sb = UART_STOP_BITS_1;
  } else if (stop_bits == 1.5f) {
    *sb = UART_STOP_BITS_1_5;
  } else if (stop_bits == 2.0f) {
    *sb = UART_STOP_BITS_2;
  } else {
    return fail("stop_bits must be 1/1.5/2");
  }
  std::string_view p = parity ? parity : "";
  if (p == "NONE") {
    *par = UART_PARITY_DISABLE;
  } else if (p == "EVEN") {
    *par = UART_PARITY_EVEN;
  } else if (p == "ODD") {
    *par = UART_PARITY_ODD;
  } else {
    return fail("parity must be NONE/EVEN/ODD");
  }
  if (baud < 1200 || baud > 3000000)
    return fail("baud_rate out of range (1200..3000000)");
  return true;
}

// Called from the httpd task: validate and hand over to the main loop task.
bool Rs485Bridge::request_config(uint32_t baud, float stop_bits, int data_bits,
                                 const char *parity, char *error, size_t error_len) {
  uart_word_length_t db;
  uart_stop_bits_t sb;
  uart_parity_t par;
  if (!validate_config(baud, stop_bits, data_bits, parity, &db, &sb, &par, error, error_len))
    return false;
  if (this->cfg_mutex_ == nullptr) {
    if (error != nullptr && error_len > 0)
      snprintf(error, error_len, "%s", "not ready");
    return false;
  }
  if (xSemaphoreTake(this->cfg_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
    if (error != nullptr && error_len > 0)
      snprintf(error, error_len, "%s", "busy");
    return false;
  }
  this->pending_cfg_.baud_rate = baud;
  this->pending_cfg_.stop_bits = stop_bits;
  this->pending_cfg_.data_bits = data_bits;
  snprintf(this->pending_cfg_.parity, sizeof(this->pending_cfg_.parity), "%s",
           parity ? parity : "NONE");
  this->pending_cfg_valid_ = true;
  xSemaphoreGive(this->cfg_mutex_);
  return true;
}

// Called from the main loop task only: real uart_set_* calls + logging are
// far too stack-hungry for the httpd task (4096+256 bytes).
bool Rs485Bridge::apply_config_now(uint32_t baud, float stop_bits, int data_bits,
                                   const char *parity, char *error, size_t error_len) {
  uart_word_length_t db;
  uart_stop_bits_t sb;
  uart_parity_t par;
  if (!validate_config(baud, stop_bits, data_bits, parity, &db, &sb, &par, error, error_len))
    return false;
  esp_err_t ret;
  if ((ret = uart_set_word_length(this->uart_num_, db)) != ESP_OK ||
      (ret = uart_set_stop_bits(this->uart_num_, sb)) != ESP_OK ||
      (ret = uart_set_parity(this->uart_num_, par)) != ESP_OK ||
      (ret = uart_set_baudrate(this->uart_num_, baud)) != ESP_OK) {
    if (error != nullptr && error_len > 0)
      snprintf(error, error_len, "%s", esp_err_to_name(ret));
    return false;
  }
  this->baud_rate_ = baud;
  this->data_bits_ = db;
  this->stop_bits_ = sb;
  this->parity_ = par;
  return true;
}

void Rs485Bridge::apply_pending_config_() {
  if (!this->pending_cfg_valid_)
    return;
  if (xSemaphoreTake(this->cfg_mutex_, 0) != pdTRUE)
    return;
  PendingUartConfig cfg = this->pending_cfg_;
  this->pending_cfg_valid_ = false;
  xSemaphoreGive(this->cfg_mutex_);

  char error[64] = {0};
  if (this->apply_config_now(cfg.baud_rate, cfg.stop_bits, cfg.data_bits, cfg.parity, error,
                             sizeof(error))) {
    ESP_LOGI(TAG, "Runtime config applied: %u baud, %d data bits, %.1f stop bits, parity %s",
             static_cast<unsigned>(cfg.baud_rate), cfg.data_bits,
             static_cast<double>(cfg.stop_bits), cfg.parity);
  } else {
    ESP_LOGW(TAG, "Runtime config rejected: %s", error);
  }
}

void Rs485Bridge::push_rx(const uint8_t *data, size_t len) {
  if (len == 0)
    return;
  if (xSemaphoreTake(this->rx_mutex_, portMAX_DELAY) != pdTRUE)
    return;
  if (this->rx_ring_.size() + len > this->rx_hold_) {
    size_t drop = this->rx_ring_.size() + len - this->rx_hold_;
    if (drop >= this->rx_ring_.size()) {
      this->rx_ring_.clear();
    } else {
      this->rx_ring_.erase(this->rx_ring_.begin(), this->rx_ring_.begin() + drop);
    }
  }
  this->rx_ring_.insert(this->rx_ring_.end(), data, data + len);
  this->rx_waiting_ = this->rx_ring_.size();
  xSemaphoreGive(this->rx_mutex_);
}

// ---------------------------------------------------------------------------
// Web handler (registered on ESPHome's web_server; runs on the httpd task)
// ---------------------------------------------------------------------------

// Extract the value of a JSON string field into a fixed buffer. Pure C, no
// allocations - safe for the ~4 KB httpd task stack.
static bool json_field(const char *body, const char *key, char *out, size_t out_len) {
  char pat[32];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(body, pat);
  if (p == nullptr)
    return false;
  p = strchr(p + strlen(pat), '"');
  if (p == nullptr)
    return false;
  p++;
  const char *e = strchr(p, '"');
  if (e == nullptr || static_cast<size_t>(e - p) >= out_len)
    return false;
  memcpy(out, p, e - p);
  out[e - p] = '\0';
  return true;
}

// WebRequestHandler: routes /rs485/* endpoints on the shared web server.
class Rs485WebHandler : public AsyncWebHandler {
 public:
  explicit Rs485WebHandler(Rs485Bridge *bridge) : bridge_(bridge) {}

  bool canHandle(AsyncWebServerRequest *request) const override {
    const auto method = request->method();
    if (method != HTTP_GET && method != HTTP_POST)
      return false;
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);
    return url == "/rs485" || strncmp(url.c_str(), "/rs485/", 7) == 0;
  }

  void handleRequest(AsyncWebServerRequest *request) override {
    const auto method = request->method();
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);

    if (method == HTTP_GET && (url == "/rs485" || url == "/rs485/")) {
      request->send(request->beginResponse(200, "text/html", (const uint8_t *) kPageHtml,
                                           strlen(kPageHtml)));
      return;
    }
    if (method == HTTP_GET && url == "/rs485/status") {
      this->handle_status(*request);
      return;
    }
    if (method == HTTP_GET && url == "/debug") {
      this->handle_debug(*request);
      return;
    }
    if (method == HTTP_GET && url == "/rs485/rx") {
      this->handle_rx(*request);
      return;
    }
    if (method == HTTP_POST && url == "/rs485/tx") {
      // Body chunks were streamed to the bus by handleBody(); reply now.
      char body[80];
      snprintf(body, sizeof(body), "{\"written\":%u,\"ok\":true,\"overflow\":%s}",
               static_cast<unsigned>(this->tx_written_), this->tx_overflow_ ? "true" : "false");
      request->send(200, "application/json", body);
      this->tx_written_ = 0;
      this->tx_overflow_ = false;
      return;
    }
    if (method == HTTP_POST && url == "/rs485/config") {
      this->handle_config(*request);
      this->config_body_.clear();
      return;
    }
    request->send(404, "text/plain", "not found");
  }

  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                  size_t total) override {
    // Sequential chunks for a single request; stream straight to the bus.
    if (len == 0)
      return;
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);

    if (url == "/rs485/config") {
      // Config payloads are tiny; accumulate and parse in handleRequest().
      if (this->config_body_.size() + len > 512) {
        this->config_body_.clear();  // discard oversized/ambiguous body
        return;
      }
      this->config_body_.append(reinterpret_cast<const char *>(data), len);
      return;
    }
    if (url != "/rs485/tx")
      return;
    if (total > 4096) {
      // Refuse oversized TX bodies instead of silently eating them.
      ESP_LOGW(TAG, "POST /rs485/tx body too large (%u bytes), rejected",
               static_cast<unsigned>(total));
      this->tx_overflow_ = true;
      return;
    }
    ESP_LOGD(TAG, "POST /rs485/tx -> UART: %u bytes", static_cast<unsigned>(len));
    if (this->bridge_->write_bytes_val(data, len))
      this->tx_written_ += len;
  }

 protected:
  // Validate + queue a new UART configuration. Body (string fields):
  // {"baud_rate":"115200","data_bits":"8","stop_bits":"1","parity":"NONE"}
  // The actual uart_set_* application happens on the main loop task
  // (apply_pending_config_); the httpd task stack is far too small for it.
  void handle_config(AsyncWebServerRequest &request) {
    const char *body = this->config_body_.c_str();
    char baud_s[16] = "";
    char data_s[8] = "";
    char stop_s[8] = "";
    char parity_s[8] = "";
    json_field(body, "baud_rate", baud_s, sizeof(baud_s));
    json_field(body, "data_bits", data_s, sizeof(data_s));
    json_field(body, "stop_bits", stop_s, sizeof(stop_s));
    json_field(body, "parity", parity_s, sizeof(parity_s));
    if (!baud_s[0] && !data_s[0] && !stop_s[0] && !parity_s[0]) {
      request.send(400, "application/json",
                   "{\"ok\":false,\"error\":\"empty or unparsed body\"}");
      return;
    }
    auto *b = this->bridge_;
    uint32_t baud = b->baud_rate_;
    int data_bits = b->data_bits_ == UART_DATA_5_BITS  ? 5
                    : b->data_bits_ == UART_DATA_6_BITS ? 6
                    : b->data_bits_ == UART_DATA_7_BITS ? 7
                                                        : 8;
    float stop_bits = b->stop_bits_ == UART_STOP_BITS_1_5 ? 1.5f
                      : b->stop_bits_ == UART_STOP_BITS_2 ? 2.0f
                                                          : 1.0f;
    const char *parity = b->parity_ == UART_PARITY_EVEN   ? "EVEN"
                         : b->parity_ == UART_PARITY_ODD ? "ODD"
                                                          : "NONE";
    if (baud_s[0])
      baud = static_cast<uint32_t>(strtoul(baud_s, nullptr, 10));
    if (data_s[0])
      data_bits = atoi(data_s);
    if (stop_s[0])
      stop_bits = strtof(stop_s, nullptr);
    if (parity_s[0])
      parity = parity_s;

    char error[64] = {0};
    bool ok = b->request_config(baud, stop_bits, data_bits, parity, error, sizeof(error));
    char resp[160];
    snprintf(resp, sizeof(resp),
             "{\"ok\":%s,\"error\":\"%s\",\"baud_rate\":%u,\"data_bits\":%d,\"stop_bits\":%s,"
             "\"parity\":\"%s\"}",
             ok ? "true" : "false", error, static_cast<unsigned>(baud), data_bits,
             stop_bits == 1.5f ? "1.5" : (stop_bits == 2.0f ? "2" : "1"), parity);
    request.send(ok ? 200 : 400, "application/json", resp);
  }

  // Full device diagnostics as JSON (browser-friendly: open http://<ip>/debug).
  void handle_debug(AsyncWebServerRequest &request) {
    bool api_ok = api::global_api_server != nullptr && api::global_api_server->is_connected();
    char body[512];
    snprintf(body, sizeof(body),
             "{\"uptime_s\":%u,"
             "\"free_heap\":%u,\"min_free_heap\":%u,\"free_psram\":%u,"
             "\"cam_requesters\":%u,\"cam_frames\":%u,\"cam_failures\":%u,"
             "\"api_connected\":%s,\"network_connected\":%s}",
             static_cast<unsigned>(millis() / 1000U),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(m5_tab5_camera::M5Tab5Camera::stat_requesters_.load()),
             static_cast<unsigned>(m5_tab5_camera::M5Tab5Camera::stat_frames_.load()),
             static_cast<unsigned>(m5_tab5_camera::M5Tab5Camera::stat_failures_.load()),
             api_ok ? "true" : "false",
             network::is_connected() ? "true" : "false");
    request.send(200, "application/json", body);
  }

  void handle_status(AsyncWebServerRequest &request) const {
    auto *self = this->bridge_;
    uint32_t rx_waiting = 0;
    if (xSemaphoreTake(self->rx_mutex_, portMAX_DELAY) == pdTRUE) {
      rx_waiting = static_cast<uint32_t>(self->rx_ring_.size());
      xSemaphoreGive(self->rx_mutex_);
    }
    char body[384];
    snprintf(body, sizeof(body),
             "{\"baud_rate\":%u,\"tx_pin\":%u,\"rx_pin\":%u,\"dir_pin\":%u,"
             "\"data_bits\":%u,\"stop_bits\":%u,\"parity\":%u,"
             "\"rx_waiting\":%u,\"tx_total\":%u,\"rx_total\":%u}",
             static_cast<unsigned>(self->baud_rate_),
             static_cast<unsigned>(self->tx_pin_), static_cast<unsigned>(self->rx_pin_),
             static_cast<unsigned>(self->dir_pin_), static_cast<unsigned>(self->data_bits_),
             static_cast<unsigned>(self->stop_bits_), static_cast<unsigned>(self->parity_),
             static_cast<unsigned>(rx_waiting), static_cast<unsigned>(self->tx_total_),
             static_cast<unsigned>(self->rx_total_));
    request.send(200, "application/json", body);
  }

  void handle_rx(AsyncWebServerRequest &request) {
    auto *self = this->bridge_;
    bool clear = true;
    bool raw = false;
    if (request.hasParam("clear"))
      clear = request.getParam("clear")->value() != "0";
    if (request.hasParam("raw"))
      raw = request.getParam("raw")->value() == "1";

    std::vector<uint8_t> snapshot;
    if (xSemaphoreTake(self->rx_mutex_, portMAX_DELAY) == pdTRUE) {
      snapshot = self->rx_ring_;
      if (clear)
        self->rx_ring_.clear();
      self->rx_waiting_ = self->rx_ring_.size();
      xSemaphoreGive(self->rx_mutex_);
    }

    if (raw) {
      if (snapshot.empty()) {
        request.send(200, "application/octet-stream", "");
      } else {
        request.send(request.beginResponse(200, "application/octet-stream", snapshot.data(),
                                           snapshot.size()));
      }
      return;
    }

    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(snapshot.size() * 2 + 32);
    for (uint8_t b : snapshot) {
      hex.push_back(kHex[(b >> 4) & 0x0f]);
      hex.push_back(kHex[b & 0x0f]);
    }
    std::string body = "{\"n\":" + std::to_string(snapshot.size()) + ",\"hex\":\"" + hex + "\"}";
    request.send(200, "application/json", body.c_str());
  }

  Rs485Bridge *bridge_;
  uint32_t tx_written_{0};
  bool tx_overflow_{false};
  std::string config_body_;
};

// ---------------------------------------------------------------------------
// setup / loop
// ---------------------------------------------------------------------------

void Rs485Bridge::setup() {
  ESP_LOGI(TAG, "Setting up RS485 bridge (TX=%d RX=%d DIR=%d baud=%u ch=%d)",
           this->tx_pin_, this->rx_pin_, this->dir_pin_,
           static_cast<unsigned>(this->baud_rate_), static_cast<int>(this->uart_num_));

  this->rx_mutex_ = xSemaphoreCreateMutex();
  this->cfg_mutex_ = xSemaphoreCreateMutex();

  // --- UART in native RS485 half-duplex mode (SIT3088 DE/RE driven by RTS) ---
  uart_config_t uart_config = {};
  uart_config.baud_rate = this->baud_rate_;
  uart_config.data_bits = this->data_bits_;
  uart_config.parity = this->parity_;
  uart_config.stop_bits = this->stop_bits_;
  uart_config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  uart_config.rx_flow_ctrl_thresh = 0;
  uart_config.source_clk = UART_SCLK_DEFAULT;

  esp_err_t ret = uart_param_config(this->uart_num_, &uart_config);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "uart_param_config failed: %s", esp_err_to_name(ret));
    this->mark_failed();
    return;
  }
  ret = uart_set_pin(this->uart_num_, this->tx_pin_, this->rx_pin_, this->dir_pin_,
                     UART_PIN_NO_CHANGE);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "uart_set_pin failed: %s", esp_err_to_name(ret));
    this->mark_failed();
    return;
  }
  ret = uart_driver_install(this->uart_num_, this->rx_buffer_, this->tx_buffer_, 0, nullptr, 0);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "uart_driver_install failed: %s", esp_err_to_name(ret));
    this->mark_failed();
    return;
  }
  ret = uart_set_mode(this->uart_num_, UART_MODE_RS485_HALF_DUPLEX);
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "uart_set_mode failed: %s", esp_err_to_name(ret));
    this->mark_failed();
    return;
  }
  ESP_LOGI(TAG, "RS485 UART configured in half-duplex mode");
}

void Rs485Bridge::loop() {
  // Lazily attach to ESPHome's web server once it is up (avoids setup-order
  // coupling); the handler only claims /rs485* URLs. WebServerBase::init()
  // creates the AsyncWebServer, so a non-null get_server() means it started.
  if (this->web_handler_ == nullptr) {
    auto *base = web_server_base::global_web_server_base;
    if (base != nullptr) {
      AsyncWebServer *server = base->get_server();
      if (server != nullptr) {
        this->web_handler_ = new Rs485WebHandler(this);  // NOLINT
        server->addHandler(this->web_handler_);
        ESP_LOGI(TAG, "RS485 web endpoints attached to ESPHome web server: http://<ip>/rs485/");
      }
    }
  }

  uint8_t buf[512];
  int n = uart_read_bytes(this->uart_num_, buf, sizeof(buf), 0);
  if (n > 0) {
    this->rx_total_ += n;
    this->push_rx(buf, static_cast<size_t>(n));
  } else if (n < 0) {
    ESP_LOGW(TAG, "uart_read_bytes failed: %d", n);
  }

  // Apply any config the httpd task queued (uart_set_* runs here on the main
  // loop task - it must never run on the tiny httpd stack).
  this->apply_pending_config_();
}

void Rs485Bridge::dump_config() {
  ESP_LOGCONFIG(TAG, "Rs485Bridge:");
  ESP_LOGCONFIG(TAG, "  UART channel %d, pins TX=%d RX=%d DIR=%d", this->uart_num_,
                this->tx_pin_, this->rx_pin_, this->dir_pin_);
  ESP_LOGCONFIG(TAG, "  RS485 half-duplex, %u baud", static_cast<unsigned>(this->baud_rate_));
  ESP_LOGCONFIG(TAG, "  Web: /rs485/* on the ESPHome web_server (http://<ip>/rs485/)");
}

}  // namespace rs485_bridge
}  // namespace esphome

#endif  // USE_ESP_IDF
#endif  // USE_ESP32
