#include "ble_debug.h"
#include "ble_page.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "esphome/components/web_server_base/web_server_base.h"

#include <esp_mac.h>
#include <esp_system.h>

// ---- 兼容层：ESPHome 2026.x 起 esphome::str_sprintf 被移除，此处提供同签名兜底实现 ----
// 旧版 ESPHome 仍保留 esphome::str_sprintf 时，未限定调用会优先命中官方实现，本兜底自动闲置。
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>
[[maybe_unused]] static std::string str_sprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
[[maybe_unused]] static std::string str_sprintf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  va_list ap2;
  va_copy(ap2, ap);
  int n = vsnprintf(nullptr, 0, fmt, ap);
  va_end(ap);
  std::string out;
  if (n > 0) {
    std::vector<char> buf((size_t) n + 1);
    vsnprintf(buf.data(), buf.size(), fmt, ap2);
    out.assign(buf.data(), (size_t) n);
  }
  va_end(ap2);
  return out;
}
// ---- 兼容层结束 ----

namespace esphome::ble_debug {

static const char *const TAG = "ble_debug";

static const char HEX_CHARS[] = "0123456789ABCDEF";

// 互斥锁 RAII 保护（web 异步任务与主循环共享状态）
class MutexGuard {
 public:
  explicit MutexGuard(SemaphoreHandle_t m) : m_(m) {
    if (m_ != nullptr)
      xSemaphoreTake(m_, portMAX_DELAY);
  }
  ~MutexGuard() {
    if (m_ != nullptr)
      xSemaphoreGive(m_);
  }
  MutexGuard(const MutexGuard &) = delete;
  MutexGuard &operator=(const MutexGuard &) = delete;

 private:
  SemaphoreHandle_t m_;
};

// 常见透传服务 UUID（发送目标优先级更高，与 ble.doiot.cn 一致）
static const char *const NUS_SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e";

static std::string get_param_str(AsyncWebServerRequest *request, const char *name) {
  if (request->hasParam(name)) {
    auto v = request->getParam(name)->value();
    return std::string(v.c_str(), v.size());
  }
  return "";
}

// ---------------------------------------------------------------------------
// Web 处理器（挂在 ESPHome 共享 web 服务器上，运行于 httpd 任务）
// ---------------------------------------------------------------------------

class BleWebHandler : public AsyncWebHandler {
 public:
  explicit BleWebHandler(BleDebugTool *tool) : tool_(tool) {}

  bool canHandle(AsyncWebServerRequest *request) const override {
    const auto method = request->method();
    if (method != HTTP_GET && method != HTTP_POST)
      return false;
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);
    return url == "/ble" || strncmp(url.c_str(), "/ble/", 5) == 0;
  }

  void handleRequest(AsyncWebServerRequest *request) override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);

    if (url == "/ble" || url == "/ble/") {
      auto *resp = request->beginResponse(200, "text/html", (const uint8_t *) kPageHtml,
                                          strlen(kPageHtml));
      resp->addHeader("Cache-Control", "no-store, must-revalidate");
      request->send(resp);
      return;
    }
    if (url == "/ble/status") {
      this->handle_status_(*request);
      return;
    }
    if (url == "/ble/log") {
      this->handle_log_(*request);
      return;
    }
    if (url == "/ble/scanlist") {
      std::string out;
      {
        MutexGuard lock(this->tool_->state_mutex_);
        out = this->tool_->scan_json_;
      }
      request->send(200, "application/json", out.c_str());
      return;
    }
    if (url == "/ble/svcs") {
      std::string out;
      {
        MutexGuard lock(this->tool_->state_mutex_);
        out = this->tool_->services_json_;
      }
      request->send(200, "application/json", out.c_str());
      return;
    }
    if (url == "/ble/scan") {
      bool on = get_param_str(request, "on") == "1";
      {
        MutexGuard lock(this->tool_->state_mutex_);
        this->tool_->cmd_scan_start_ = on;
        this->tool_->cmd_scan_stop_ = !on;
      }
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/connect") {
      std::string a = get_param_str(request, "a");
      if (!a.empty()) {
        MutexGuard lock(this->tool_->state_mutex_);
        this->tool_->cmd_addr_ = a;
      }
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/disconnect") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_disconnect_ = true;
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/read") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_read_ = true;
      this->tool_->cmd_read_svc_ = get_param_str(request, "svc");
      this->tool_->cmd_read_chr_ = get_param_str(request, "chr");
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/notify") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_notify_ = get_param_str(request, "on") == "1" ? 1 : -1;
      this->tool_->cmd_notify_svc_ = get_param_str(request, "svc");
      this->tool_->cmd_notify_chr_ = get_param_str(request, "chr");
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/clear") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_clear_ = true;
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/reset") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_reset_stats_ = true;
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/pair") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_pair_ = true;
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/restart") {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_restart_ = true;
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (url == "/ble/mtu") {
      auto v = get_param_str(request, "v");
      uint16_t mtu = 0;
      auto parsed = parse_number<uint16_t>(v);
      if (parsed.has_value())
        mtu = *parsed;
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_mtu_req_ = true;
      this->tool_->cmd_mtu_val_ = mtu;
      request->send(200, "application/json", "{\"ok\":true}");
      return;
    }
    request->send(404, "text/plain", "not found");
  }

  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                  size_t total) override {
    if (total > 512)
      return;  // 限长，防止内存耗尽
    if (index == 0)
      this->body_buf_.clear();
    this->body_buf_.insert(this->body_buf_.end(), data, data + len);
    if (index + len >= total) {
      MutexGuard lock(this->tool_->state_mutex_);
      this->tool_->cmd_send_data_ = this->body_buf_;
      this->tool_->cmd_send_ = true;
      this->tool_->cmd_send_svc_ = get_param_str(request, "svc");
      this->tool_->cmd_send_chr_ = get_param_str(request, "chr");
    }
  }

 protected:
  void handle_status_(AsyncWebServerRequest &request) {
    bool conn = this->tool_->state() == espbt::ClientState::ESTABLISHED;
    bool scan = this->tool_->scan_flag_;
    bool notify = !this->tool_->notify_handles_.empty();
    std::string st, addr, name, mac;
    uint32_t rx = 0, tx = 0;
    {
      MutexGuard lock(this->tool_->state_mutex_);
      st = this->tool_->status_text_;
      addr = this->tool_->address_str();
      name = this->tool_->connected_name_;
      rx = this->tool_->rx_total_;
      tx = this->tool_->tx_total_;
      mac = this->tool_->local_mac_;
    }
    std::string body = "{\"st\":\"" + json_escape(st) + "\",\"c\":" + (conn ? "true" : "false") +
                       ",\"sc\":" + (scan ? "true" : "false") +
                       ",\"nt\":" + (notify ? "true" : "false") + ",\"a\":\"" + json_escape(addr) +
                       "\",\"nm\":\"" + json_escape(name) + "\",\"m\":" +
                       std::to_string(this->tool_->mtu_) + ",\"rx\":" + std::to_string(rx) +
                       ",\"tx\":" + std::to_string(tx) + ",\"mac\":\"" + json_escape(mac) +
                       "\",\"up\":" + std::to_string(millis() / 1000) + ",\"heap\":" +
                       std::to_string(esp_get_free_heap_size()) + ",\"rsi\":" +
                       std::to_string((int) this->tool_->conn_rssi_) + "}";
    request.send(200, "application/json", body.c_str());
  }

  void handle_log_(AsyncWebServerRequest &request) {
    uint32_t since = 0;
    auto since_str = get_param_str(&request, "since");
    if (!since_str.empty()) {
      auto parsed = parse_number<uint32_t>(since_str);
      if (parsed.has_value())
        since = *parsed;
    }
    std::vector<LogEvent> snap;
    uint32_t total = 0;
    {
      MutexGuard lock(this->tool_->state_mutex_);
      snap = this->tool_->log_events_;  // 拷贝快照
      total = this->tool_->log_event_count_;
    }
    uint32_t start = total - (uint32_t) snap.size();
    bool reset = since < start || since > total;
    size_t from = reset ? 0 : (since - start);
    static const char HX[] = "0123456789abcdef";
    std::string body = "{\"t\":" + std::to_string(total) + ",\"r\":" + (reset ? "true" : "false") +
                       ",\"e\":[";
    bool first = true;
    for (size_t i = from; i < snap.size(); i++) {
      auto &e = snap[i];
      if (!first)
        body += ',';
      first = false;
      body += "{\"d\":";
      body += std::to_string(e.dir);
      body += ",\"h\":";
      body += std::to_string(e.handle);
      body += ",\"b\":\"";
      for (uint8_t b : e.data) {
        body.push_back(HX[(b >> 4) & 0x0F]);
        body.push_back(HX[b & 0x0F]);
      }
      body += "\"}";
    }
    body += "]}";
    request.send(200, "application/json", body.c_str());
  }

  static std::string json_escape(const std::string &s) { return BleDebugTool::json_escape_(s); }

  BleDebugTool *tool_;
  std::vector<uint8_t> body_buf_;
};

// ---------------------------------------------------------------------------
// setup / loop
// ---------------------------------------------------------------------------

void BleDebugTool::setup() {
  this->state_mutex_ = xSemaphoreCreateMutex();
  BLEClientBase::setup();

  {
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    this->local_mac_ = str_sprintf("%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3],
                                   mac[4], mac[5]);
  }

  if (this->status_sensor_ != nullptr)
    this->status_sensor_->publish_state("就绪（未连接）");

  this->log_buffer_ =
      "=== BLE 调试工具就绪 ===\n"
      "使用步骤:\n"
      "1. 打开 http://<设备IP>/ble/ 调试页面\n"
      "2. 点击[开始扫描], 点击设备行连接\n";
  this->flush_log_();
}

void BleDebugTool::loop() {
  BLEClientBase::loop();
  // 基类在空闲时会 disable_loop()，本组件需要保持心跳逻辑运行
  this->enable_loop();

  this->attach_web_handler_();
  this->process_pending_commands_();

  uint32_t now = millis();

  // 扫描超时自动停止
  if (this->scan_flag_ && now - this->scan_started_ms_ > BLE_DEBUG_SCAN_TIMEOUT) {
    this->sys_log_("扫描超时，已自动停止");
    this->stop_scan_cmd();
  }

  // 扫描结果节流刷新（1s）
  if (this->scan_dirty_ && now - this->scan_last_publish_ms_ > 1000)
    this->publish_scan_results_();

  // 日志节流刷新（200ms）
  if (this->log_dirty_ && now - this->log_last_flush_ms_ > 200)
    this->flush_log_();

  // BLE 栈就绪后一次性设置安全参数（IO 能力：仅显示，支持 Passkey 配对）
  if (!this->sec_params_set_ && esp32_ble::global_ble != nullptr && esp32_ble::global_ble->is_active()) {
    uint8_t iocap = ESP_IO_CAP_OUT;
    esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, sizeof(iocap));
    this->sec_params_set_ = true;
  }

  // 连接后每 2 秒读取远端 RSSI
  if (this->state() == espbt::ClientState::ESTABLISHED && now - this->last_rssi_ms_ > 2000) {
    this->last_rssi_ms_ = now;
    esp_ble_gap_read_rssi(this->remote_bda_);
  }
}

void BleDebugTool::gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  BLEClientBase::gap_event_handler(event, param);
  switch (event) {
    case ESP_GAP_BLE_READ_RSSI_COMPLETE_EVT:
      if (memcmp(param->read_rssi_cmpl.remote_addr, this->remote_bda_, 6) == 0 &&
          param->read_rssi_cmpl.status == ESP_BT_STATUS_SUCCESS)
        this->conn_rssi_ = param->read_rssi_cmpl.rssi;
      break;

    case ESP_GAP_BLE_PASSKEY_NOTIF_EVT:
      this->sys_log_(str_sprintf("配对密钥(Passkey): %06u —— 请在对方设备上输入",
                                 (unsigned) param->ble_security.key_notif.passkey));
      break;

    case ESP_GAP_BLE_NC_REQ_EVT:
      this->sys_log_("数值比较请求 —— 已自动接受");
      esp_ble_confirm_reply(param->ble_security.ble_req.bd_addr, true);
      break;

    case ESP_GAP_BLE_PASSKEY_REQ_EVT:
      this->sys_log_("对方请求输入 Passkey（本机无键盘，请使用固定密钥模式）");
      break;

    case ESP_GAP_BLE_AUTH_CMPL_EVT:
      if (param->ble_security.auth_cmpl.success)
        this->sys_log_("配对/加密完成");
      else
        this->sys_log_(str_sprintf("配对/加密失败 (reason=0x%X)",
                                   (unsigned) param->ble_security.auth_cmpl.fail_reason));
      break;

    default:
      break;
  }
}

void BleDebugTool::dump_config() {
  ESP_LOGCONFIG(TAG, "BLE 调试工具");
  ESP_LOGCONFIG(TAG, "  地址: %s", this->address_str());
  ESP_LOGCONFIG(TAG, "  状态: %s", espbt::client_state_to_string(this->state()));
  ESP_LOGCONFIG(TAG, "  Web: /ble/* 控制台 (http://<ip>/ble/)");
}

// ---------------------------------------------------------------------------
// Web 控制台
// ---------------------------------------------------------------------------

void BleDebugTool::attach_web_handler_() {
  if (this->web_handler_ != nullptr)
    return;
  auto *base = web_server_base::global_web_server_base;
  if (base == nullptr)
    return;
  AsyncWebServer *server = base->get_server();
  if (server == nullptr)
    return;
  this->web_handler_ = new BleWebHandler(this);  // NOLINT
  server->addHandler(this->web_handler_);
  ESP_LOGI(TAG, "BLE 调试控制台已挂载: http://<ip>/ble/");
}

void BleDebugTool::process_pending_commands_() {
  bool scan_start = false, scan_stop = false, disconnect = false;
  bool read = false, send = false, clear = false, reset_stats = false;
  int8_t notify = 0;
  std::string addr, read_svc, read_chr, notify_svc, notify_chr, send_svc, send_chr;
  std::vector<uint8_t> send_data;
  {
    MutexGuard lock(this->state_mutex_);
    scan_start = this->cmd_scan_start_; this->cmd_scan_start_ = false;
    scan_stop = this->cmd_scan_stop_; this->cmd_scan_stop_ = false;
    disconnect = this->cmd_disconnect_; this->cmd_disconnect_ = false;
    read = this->cmd_read_; this->cmd_read_ = false;
    send = this->cmd_send_; this->cmd_send_ = false;
    clear = this->cmd_clear_; this->cmd_clear_ = false;
    notify = this->cmd_notify_; this->cmd_notify_ = 0;
    addr.swap(this->cmd_addr_);
    read_svc.swap(this->cmd_read_svc_);
    read_chr.swap(this->cmd_read_chr_);
    notify_svc.swap(this->cmd_notify_svc_);
    notify_chr.swap(this->cmd_notify_chr_);
    send_svc.swap(this->cmd_send_svc_);
    send_chr.swap(this->cmd_send_chr_);
    send_data.swap(this->cmd_send_data_);
  }
  bool pair = false, restart = false, mtu_req = false;
  uint16_t mtu_val = 0;
  {
    MutexGuard lock(this->state_mutex_);
    pair = this->cmd_pair_; this->cmd_pair_ = false;
    restart = this->cmd_restart_; this->cmd_restart_ = false;
    mtu_req = this->cmd_mtu_req_; this->cmd_mtu_req_ = false;
    mtu_val = this->cmd_mtu_val_;
  }
  if (scan_start)
    this->start_scan_cmd();
  if (scan_stop)
    this->stop_scan_cmd();
  if (!addr.empty())
    this->request_connect(addr);
  if (disconnect)
    this->request_disconnect();
  if (clear)
    this->clear_log();
  {
    MutexGuard lock(this->state_mutex_);
    if (this->cmd_reset_stats_) {
      this->cmd_reset_stats_ = false;
      this->rx_total_ = 0;
      this->tx_total_ = 0;
    }
  }
  if (read)
    this->read_characteristic_cmd(read_svc, read_chr);
  if (notify != 0)
    this->set_notify_cmd(notify == 1, notify_svc, notify_chr);
  if (send && !send_data.empty())
    this->do_send_(std::move(send_data), send_svc, send_chr);
  if (mtu_req && mtu_val >= 23 && mtu_val <= 517) {
    esp_ble_gatt_set_local_mtu(mtu_val);
    this->sys_log_(str_sprintf("本地 MTU 已设置为 %d（下次连接协商生效）", mtu_val));
  }
  if (pair) {
    auto st = this->state();
    if (st == espbt::ClientState::CONNECTED || st == espbt::ClientState::ESTABLISHED) {
      this->sys_log_("发起配对/加密请求...");
      esp_ble_set_encryption(this->remote_bda_, ESP_BLE_SEC_ENCRYPT);
    } else {
      this->sys_log_("请先连接设备再配对");
    }
  }
  if (restart) {
    this->sys_log_("设备重启中...");
    delay(100);
    esp_restart();
  }
}

std::string BleDebugTool::json_escape_(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if ((unsigned char) c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", (unsigned char) c);
          out += buf;
        } else {
          out += c;
        }
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// 扫描
// ---------------------------------------------------------------------------

void BleDebugTool::start_scan_cmd() {
  auto *tracker = espbt::global_esp32_ble_tracker;
  if (tracker == nullptr)
    return;
  if (tracker->scan_running()) {
    this->sys_log_("扫描已在进行中");
    return;
  }
  this->scan_entries_.clear();
  this->scan_dirty_ = true;
  this->scan_flag_ = true;
  this->scan_started_ms_ = millis();
  this->scan_last_publish_ms_ = 0;
  tracker->start_scan();
  this->publish_status_("扫描中...");
  this->sys_log_("开始扫描（45秒后自动停止）");
}

void BleDebugTool::stop_scan_cmd() {
  auto *tracker = espbt::global_esp32_ble_tracker;
  this->scan_flag_ = false;
  if (tracker != nullptr && tracker->scan_running())
    tracker->stop_scan();
  this->publish_scan_results_();
  this->publish_status_("已停止扫描");
}

bool BleDebugTool::parse_device(const espbt::ESPBTDevice &device) {
  if (this->scan_flag_)
    this->record_scan_entry_(device);
  bool matched = BLEClientBase::parse_device(device);
  if (matched) {
    this->scan_flag_ = false;
    auto *tracker = espbt::global_esp32_ble_tracker;
    if (tracker != nullptr && tracker->scan_running())
      tracker->stop_scan();
    this->publish_scan_results_();
    this->publish_status_("发现目标设备，连接中...");
  }
  return matched;
}

void BleDebugTool::on_scan_end() {
  this->scan_flag_ = false;
  this->publish_scan_results_();
  if (this->state() == espbt::ClientState::IDLE) {
    this->publish_status_(str_sprintf("扫描完成（%d 台设备）", (int) this->scan_entries_.size()));
    if (this->scan_entries_.empty())
      this->sys_log_("未发现设备，请确认设备已开机且靠近本机");
  }
}

void BleDebugTool::record_scan_entry_(const espbt::ESPBTDevice &device) {
  uint64_t address = device.address_uint64();
  ScanEntry *entry = nullptr;
  for (auto &e : this->scan_entries_) {
    if (e.address == address) {
      entry = &e;
      break;
    }
  }
  if (entry == nullptr) {
    if (this->scan_entries_.size() >= BLE_DEBUG_SCAN_MAX)
      return;  // 列表已满
    this->scan_entries_.push_back(ScanEntry{});
    entry = &this->scan_entries_.back();
    entry->address = address;
  }
  entry->addr_type = device.get_address_type();
  entry->rssi = device.get_rssi();
  entry->count++;
  entry->last_seen = millis();
  const std::string &name = device.get_name();
  if (!name.empty())
    entry->name = name;

  std::string svcs;
  for (const auto &uuid : device.get_service_uuids()) {
    std::string s = uuid_short_str_(uuid);
    if (svcs.find(s) == std::string::npos) {
      if (!svcs.empty())
        svcs += ",";
      svcs += s;
    }
  }
  if (!svcs.empty())
    entry->service_uuids = svcs;

  // 厂商自定义数据（第一个，截断 24 字节）
  entry->manuf.clear();
  entry->extra.clear();
  for (const auto &md : device.get_manufacturer_datas()) {
    if (md.data.empty())
      continue;
    size_t n = std::min(md.data.size(), (size_t) 24);
    for (size_t i = 0; i < n; i++) {
      entry->manuf.push_back(HEX_CHARS[(md.data[i] >> 4) & 0x0F]);
      entry->manuf.push_back(HEX_CHARS[md.data[i] & 0x0F]);
      if (i + 1 < n)
        entry->manuf.push_back(' ');
    }
    break;
  }
  // iBeacon 解析
  auto beacon = device.get_ibeacon();
  if (beacon.has_value()) {
    entry->extra = str_sprintf("iBeacon %s Major:%u Minor:%u @%ddBm",
                               uuid_short_str_(beacon->get_uuid()).c_str(), beacon->get_major(),
                               beacon->get_minor(), (int) beacon->get_signal_power());
  } else if (!device.get_tx_powers().empty()) {
    entry->extra = str_sprintf("TX功率 %ddBm", (int) device.get_tx_powers().back());
  }
  this->scan_dirty_ = true;
}

void BleDebugTool::publish_scan_results_() {
  this->scan_dirty_ = false;
  this->scan_last_publish_ms_ = millis();

  std::vector<const ScanEntry *> sorted;
  sorted.reserve(this->scan_entries_.size());
  for (const auto &e : this->scan_entries_)
    sorted.push_back(&e);
  std::stable_sort(sorted.begin(), sorted.end(),
                   [](const ScanEntry *a, const ScanEntry *b) { return a->rssi > b->rssi; });

  // 文本传感器
  std::string text = str_sprintf("共 %d 台设备（按信号强度排序）:\n", (int) sorted.size());
  // Web JSON 快照
  std::string json = "{\"sc\":" + std::string(this->scan_flag_ ? "true" : "false") + ",\"n\":" +
                     std::to_string(sorted.size()) + ",\"l\":[";
  int index = 1;
  for (const auto *e : sorted) {
    text += str_sprintf("[%d] %ddBm %s %s", index++, e->rssi, mac_str_(e->address).c_str(),
                        e->name.empty() ? "(未命名)" : e->name.c_str());
    if (!e->service_uuids.empty())
      text += "  服务:" + e->service_uuids;
    if (!e->extra.empty())
      text += "  " + e->extra;
    if (!e->manuf.empty())
      text += "  厂商:" + e->manuf;
    text += "\n";

    json += "{\"m\":\"" + json_escape_(mac_str_(e->address)) + "\",\"n\":\"" +
            json_escape_(e->name) + "\",\"r\":" + std::to_string(e->rssi) + ",\"s\":\"" +
            json_escape_(e->service_uuids) + "\",\"mf\":\"" + json_escape_(e->manuf) +
            "\",\"ib\":\"" + json_escape_(e->extra) + "\"},";
    if (text.size() > 2800) {
      text += "...\n";
      break;
    }
  }
  if (!sorted.empty() && json.back() == ',')
    json.pop_back();
  json += "]}";

  {
    MutexGuard lock(this->state_mutex_);
    this->scan_json_ = json;
  }
  if (this->scan_sensor_ != nullptr)
    this->scan_sensor_->publish_state(text);
}

// ---------------------------------------------------------------------------
// 连接管理
// ---------------------------------------------------------------------------

void BleDebugTool::request_connect(const std::string &address) {
  auto st = this->state();
  if (st == espbt::ClientState::CONNECTING || st == espbt::ClientState::CONNECTED ||
      st == espbt::ClientState::ESTABLISHED) {
    this->sys_log_("当前已连接，请先点击[断开连接]");
    return;
  }
  if (st == espbt::ClientState::DISCONNECTING || st == espbt::ClientState::DISCOVERED) {
    this->sys_log_("正在处理连接，请稍候");
    return;
  }
  if (st == espbt::ClientState::INIT) {
    this->sys_log_("蓝牙栈初始化中，请稍候重试");
    return;
  }

  uint64_t addr = 0;
  bool ok = false;
  // 支持输入扫描列表序号（1~N）
  bool all_digits = !address.empty() && address.size() <= 3;
  for (char c : address)
    if (c < '0' || c > '9')
      all_digits = false;
  if (all_digits) {
    auto idx_opt = parse_number<int>(address);
    if (idx_opt.has_value() && *idx_opt >= 1 && *idx_opt <= (int) this->scan_entries_.size()) {
      int idx = *idx_opt;
      std::vector<const ScanEntry *> sorted;
      for (const auto &e : this->scan_entries_)
        sorted.push_back(&e);
      std::stable_sort(sorted.begin(), sorted.end(),
                       [](const ScanEntry *a, const ScanEntry *b) { return a->rssi > b->rssi; });
      const ScanEntry *e = sorted[idx - 1];
      addr = e->address;
      this->set_remote_addr_type(e->addr_type);
      ok = true;
    }
  }
  if (!ok) {
    if (!parse_mac_(address, &addr)) {
      this->sys_log_("MAC格式错误: '" + address + "'（应为 AA:BB:CC:DD:EE:FF 或扫描列表序号）");
      return;
    }
  }

  this->set_address(addr);
  this->set_auto_connect(true);  // 由基类在扫描到该设备时自动发起连接
  this->intentional_disconnect_ = false;
  this->publish_status_("连接中 " + mac_str_(addr) + " ...");
  this->sys_log_("开始连接 " + mac_str_(addr) + "，扫描查找设备...");

  auto *tracker = espbt::global_esp32_ble_tracker;
  if (tracker != nullptr && !tracker->scan_running()) {
    this->scan_flag_ = true;
    this->scan_started_ms_ = millis();
    tracker->start_scan();
  }
}

void BleDebugTool::request_disconnect() {
  auto st = this->state();
  if (st != espbt::ClientState::CONNECTING && st != espbt::ClientState::CONNECTED &&
      st != espbt::ClientState::ESTABLISHED && st != espbt::ClientState::DISCOVERED) {
    this->sys_log_("当前未连接");
    return;
  }
  this->intentional_disconnect_ = true;
  this->set_auto_connect(false);
  this->unconditional_disconnect();
  this->publish_status_("断开中...");
  this->sys_log_("主动断开连接");
}

// ---------------------------------------------------------------------------
// GATT 事件
// ---------------------------------------------------------------------------

bool BleDebugTool::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                       esp_ble_gattc_cb_param_t *param) {
  if (!BLEClientBase::gattc_event_handler(event, gattc_if, param))
    return false;

  switch (event) {
    case ESP_GATTC_CONNECT_EVT:
      if (param->connect.conn_id == this->conn_id_)
        this->publish_status_("链路已建立，正在发现服务...");
      break;

    case ESP_GATTC_CFG_MTU_EVT:
      if (param->cfg_mtu.conn_id == this->conn_id_)
        this->sys_log_(str_sprintf("MTU 协商完成: %d 字节", param->cfg_mtu.mtu));
      break;

    case ESP_GATTC_SEARCH_CMPL_EVT:
      if (param->search_cmpl.conn_id == this->conn_id_ &&
          this->state() == espbt::ClientState::ESTABLISHED)
        this->on_established_();
      break;

    case ESP_GATTC_READ_CHAR_EVT:
      if (param->read.conn_id == this->conn_id_) {
        if (param->read.status == ESP_GATT_OK)
          this->append_read_(param->read.handle, param->read.value, param->read.value_len);
        else
          this->sys_log_(str_sprintf("读取失败 (status=0x%X)", param->read.status));
      }
      break;

    case ESP_GATTC_NOTIFY_EVT:
      if (param->notify.conn_id == this->conn_id_ && param->notify.value_len > 0)
        this->append_log_h_("RX<<", param->notify.handle, param->notify.value, param->notify.value_len);
      break;

    case ESP_GATTC_WRITE_CHAR_EVT:
      if (param->write.conn_id == this->conn_id_) {
        if (param->write.status != ESP_GATT_OK) {
          this->sys_log_(str_sprintf("写入失败 (status=0x%X)", param->write.status));
          this->tx_pending_.clear();
        } else if (this->tx_write_type_ == ESP_GATT_WRITE_TYPE_RSP && !this->tx_pending_.empty() &&
                   this->tx_offset_ < this->tx_pending_.size()) {
          this->write_next_chunk_();  // 有应答写入：等待确认后继续下一分片
        } else if (this->tx_offset_ >= this->tx_pending_.size()) {
          this->tx_pending_.clear();
        }
      }
      break;

    case ESP_GATTC_REG_FOR_NOTIFY_EVT:
      if (std::find(this->notify_handles_.begin(), this->notify_handles_.end(),
                    param->reg_for_notify.handle) != this->notify_handles_.end())
        this->sys_log_(str_sprintf("通知已开启 (句柄 0x%04X)", param->reg_for_notify.handle));
      break;

    case ESP_GATTC_UNREG_FOR_NOTIFY_EVT: {
      auto it = std::find(this->notify_handles_.begin(), this->notify_handles_.end(),
                          param->unreg_for_notify.handle);
      if (it != this->notify_handles_.end()) {
        this->notify_handles_.erase(it);
        if (this->notify_handles_.empty() && this->notify_switch_ != nullptr)
          this->notify_switch_->publish_state(false);
        this->sys_log_("通知订阅已关闭");
        this->publish_services_();  // 刷新监听高亮
      }
      break;
    }

    case ESP_GATTC_DISCONNECT_EVT:
      this->tx_pending_.clear();
      this->notify_handles_.clear();
      this->conn_rssi_ = 127;
      if (this->notify_switch_ != nullptr)
        this->notify_switch_->publish_state(false);
      if (this->services_sensor_ != nullptr)
        this->services_sensor_->publish_state("");
      {
        MutexGuard lock(this->state_mutex_);
        this->services_json_ = "{\"s\":[]}";
        this->services_text_ = "（未连接）";
      }
      if (this->intentional_disconnect_) {
        this->publish_status_("已断开");
      } else {
        this->publish_status_("连接意外断开");
        if (this->auto_connect_) {
          this->sys_log_("连接断开，自动扫描重连...");
          auto *tracker = espbt::global_esp32_ble_tracker;
          if (tracker != nullptr && !tracker->scan_running()) {
            this->scan_flag_ = true;
            this->scan_started_ms_ = millis();
            tracker->start_scan();
          }
        }
      }
      break;

    default:
      break;
  }
  return true;
}

void BleDebugTool::on_established_() {
  const ScanEntry *entry = this->find_scan_entry_(this->get_address());
  this->connected_name_ = entry != nullptr ? entry->name : "";

  this->publish_services_();
  std::string name_part = this->connected_name_.empty() ? "" : " [" + this->connected_name_ + "]";
  this->publish_status_("已连接 " + std::string(this->address_str()) + name_part);
  this->sys_log_(str_sprintf("服务发现完成，共 %d 个服务", (int) this->services_.size()));

  // 与 ble.doiot.cn 一致：自动订阅第一个支持 Notify/Indicate 的特征
  auto *chr = this->find_characteristic_("", "",
                                         ESP_GATT_CHAR_PROP_BIT_NOTIFY | ESP_GATT_CHAR_PROP_BIT_INDICATE);
  if (chr != nullptr) {
    esp_err_t err = this->register_for_notify(chr->handle);
    if (err == ESP_OK) {
      this->notify_handles_.push_back(chr->handle);
      this->sys_log_("自动订阅通知: " + uuid_short_str_(chr->uuid) +
                     str_sprintf(" (句柄 0x%04X)", chr->handle));
      if (this->notify_switch_ != nullptr)
        this->notify_switch_->publish_state(true);
    }
  }
}

// ---------------------------------------------------------------------------
// 读 / 写 / Notify
// ---------------------------------------------------------------------------

BLECharacteristic *BleDebugTool::find_characteristic_(const std::string &service_uuid,
                                                      const std::string &char_uuid,
                                                      uint8_t required_props) {
  if (this->state() != espbt::ClientState::ESTABLISHED || this->services_.empty())
    return nullptr;

  espbt::ESPBTUUID svc_filter;
  bool has_svc = parse_uuid_(service_uuid, &svc_filter);
  espbt::ESPBTUUID chr_filter;
  bool has_chr = parse_uuid_(char_uuid, &chr_filter);

  BLECharacteristic *best = nullptr;
  int best_score = -1;
  for (auto *svc : this->services_) {
    if (!svc->parsed)
      svc->parse_characteristics();  // 懒解析：枚举该服务下的特征
    if (has_svc && !(svc->uuid == svc_filter))
      continue;
    int svc_bonus = is_known_uart_uuid_(svc->uuid) ? 10 : 0;
    for (auto *chr : svc->characteristics) {
      if (has_chr && !(chr->uuid == chr_filter))
        continue;
      if ((chr->properties & required_props) == 0)
        continue;
      int score = svc_bonus + (has_chr ? 100 : 0);
      if (score > best_score) {
        best_score = score;
        best = chr;
      }
    }
  }
  return best;
}

void BleDebugTool::send_data(const std::string &content, bool hex_mode, const std::string &newline,
                             const std::string &service_uuid, const std::string &char_uuid) {
  if (this->state() != espbt::ClientState::ESTABLISHED) {
    this->sys_log_("发送失败: 设备未连接");
    return;
  }

  std::vector<uint8_t> data;
  if (hex_mode) {
    if (!parse_hex_bytes_(content, &data)) {
      this->sys_log_("HEX格式错误: 请输入偶数个十六进制字符，如 AA 01 FF");
      return;
    }
  } else {
    data.assign(content.begin(), content.end());
    if (newline == "CRLF") {
      if (!ends_with_(content, "\r\n"))
        data.push_back('\r'), data.push_back('\n');
    } else if (newline == "CR") {
      if (!ends_with_(content, "\r"))
        data.push_back('\r');
    } else if (newline == "LF") {
      if (!ends_with_(content, "\n"))
        data.push_back('\n');
    }
  }

  if (data.empty()) {
    this->sys_log_("发送内容为空");
    return;
  }

  this->do_send_(std::move(data), service_uuid, char_uuid);
}

void BleDebugTool::do_send_(std::vector<uint8_t> &&data, const std::string &service_uuid,
                            const std::string &char_uuid) {
  if (this->state() != espbt::ClientState::ESTABLISHED) {
    this->sys_log_("发送失败: 设备未连接");
    return;
  }
  if (data.empty()) {
    this->sys_log_("发送内容为空");
    return;
  }

  auto *chr = this->find_characteristic_(service_uuid, char_uuid,
                                         ESP_GATT_CHAR_PROP_BIT_WRITE | ESP_GATT_CHAR_PROP_BIT_WRITE_NR);
  if (chr == nullptr) {
    this->sys_log_("未找到可写特征（可在[特征UUID]填写目标后重试）");
    return;
  }

  esp_gatt_write_type_t type = (chr->properties & ESP_GATT_CHAR_PROP_BIT_WRITE)
                                   ? ESP_GATT_WRITE_TYPE_RSP
                                   : ESP_GATT_WRITE_TYPE_NO_RSP;

  this->append_log_h_("TX>>", chr->handle, data.data(), data.size());
  this->start_write_chunks_(std::move(data), type, chr->handle);
}

void BleDebugTool::start_write_chunks_(std::vector<uint8_t> data, esp_gatt_write_type_t type,
                                       uint16_t handle) {
  this->tx_pending_ = std::move(data);
  this->tx_offset_ = 0;
  this->tx_write_type_ = type;
  this->tx_handle_ = handle;
  this->write_next_chunk_();
}

void BleDebugTool::write_next_chunk_() {
  size_t chunk_size = this->mtu_ > 3 ? (size_t) (this->mtu_ - 3) : 20;
  size_t remaining = this->tx_pending_.size() - this->tx_offset_;
  size_t n = std::min(chunk_size, remaining);

  esp_err_t err = esp_ble_gattc_write_char(this->gattc_if_, this->conn_id_, this->tx_handle_, n,
                                           this->tx_pending_.data() + this->tx_offset_,
                                           this->tx_write_type_, ESP_GATT_AUTH_REQ_NONE);
  if (err != ESP_OK) {
    this->sys_log_(str_sprintf("写入调用失败 (err=0x%X)", err));
    this->tx_pending_.clear();
    return;
  }
  this->tx_offset_ += n;
  // 无应答写入不会有事件返回，立即继续发送剩余分片
  if (this->tx_write_type_ == ESP_GATT_WRITE_TYPE_NO_RSP && this->tx_offset_ < this->tx_pending_.size())
    this->write_next_chunk_();
}

void BleDebugTool::read_characteristic_cmd(const std::string &service_uuid,
                                           const std::string &char_uuid) {
  if (this->state() != espbt::ClientState::ESTABLISHED) {
    this->sys_log_("读取失败: 设备未连接");
    return;
  }
  auto *chr = this->find_characteristic_(service_uuid, char_uuid, ESP_GATT_CHAR_PROP_BIT_READ);
  if (chr == nullptr) {
    this->sys_log_("未找到可读特征（可在[特征UUID]填写目标后重试）");
    return;
  }
  esp_err_t err = esp_ble_gattc_read_char(this->gattc_if_, this->conn_id_, chr->handle,
                                          ESP_GATT_AUTH_REQ_NONE);
  if (err != ESP_OK)
    this->sys_log_(str_sprintf("读取调用失败 (err=0x%X)", err));
}

void BleDebugTool::set_notify_cmd(bool enable, const std::string &service_uuid,
                                  const std::string &char_uuid) {
  if (this->state() != espbt::ClientState::ESTABLISHED) {
    this->sys_log_("设备未连接，无法设置通知");
    if (enable && this->notify_switch_ != nullptr)
      this->notify_switch_->publish_state(false);
    return;
  }

  if (!enable) {
    if (service_uuid.empty() && char_uuid.empty()) {
      // 关闭全部订阅
      for (uint16_t h : this->notify_handles_)
        esp_ble_gattc_unregister_for_notify(this->gattc_if_, this->remote_bda_, h);
      this->notify_handles_.clear();
      if (this->notify_switch_ != nullptr)
        this->notify_switch_->publish_state(false);
      this->sys_log_("已取消全部通知订阅");
      this->publish_services_();
      return;
    }
    auto *chr = this->find_characteristic_(service_uuid, char_uuid,
                                           ESP_GATT_CHAR_PROP_BIT_NOTIFY | ESP_GATT_CHAR_PROP_BIT_INDICATE);
    if (chr == nullptr) {
      this->sys_log_("未找到该特征（或已断开）");
      return;
    }
    auto it = std::find(this->notify_handles_.begin(), this->notify_handles_.end(), chr->handle);
    if (it == this->notify_handles_.end()) {
      this->sys_log_("该特征当前未订阅");
      return;
    }
    esp_err_t err = esp_ble_gattc_unregister_for_notify(this->gattc_if_, this->remote_bda_, chr->handle);
    if (err != ESP_OK) {
      this->sys_log_(str_sprintf("取消订阅失败 (err=0x%X)", err));
      return;
    }
    // 移除（实际清理由 UNREG_FOR_NOTIFY_EVT 完成）
    return;
  }

  auto *chr = this->find_characteristic_(service_uuid, char_uuid,
                                         ESP_GATT_CHAR_PROP_BIT_NOTIFY | ESP_GATT_CHAR_PROP_BIT_INDICATE);
  if (chr == nullptr) {
    this->sys_log_("未找到支持 Notify/Indicate 的特征");
    if (this->notify_switch_ != nullptr)
      this->notify_switch_->publish_state(false);
    return;
  }
  if (std::find(this->notify_handles_.begin(), this->notify_handles_.end(), chr->handle) !=
      this->notify_handles_.end()) {
    this->sys_log_("该特征已在监听中");
    return;
  }
  esp_err_t err = this->register_for_notify(chr->handle);
  if (err != ESP_OK) {
    this->sys_log_(str_sprintf("订阅通知失败 (err=0x%X)", err));
    return;
  }
  this->notify_handles_.push_back(chr->handle);
  this->sys_log_("订阅通知: " + uuid_short_str_(chr->uuid) +
                 str_sprintf(" (句柄 0x%04X)，等待设备确认...", chr->handle));
  this->publish_services_();  // 刷新监听高亮
}

// ---------------------------------------------------------------------------
// 日志
// ---------------------------------------------------------------------------

std::string BleDebugTool::timestamp_str_() const {
  if (this->time_source_ != nullptr) {
    ESPTime now = this->time_source_->now();
    if (now.is_valid())
      return str_sprintf("%02d:%02d:%02d.%03d", now.hour, now.minute, now.second,
                         (int) (millis() % 1000));
  }
  uint32_t ms = millis();
  return str_sprintf("T+%lu.%03lu", (unsigned long) (ms / 1000), (unsigned long) (ms % 1000));
}

void BleDebugTool::append_log_(const char *direction, const uint8_t *data, size_t len) {
  uint8_t dir = (direction[0] == 'R') ? 0 : 1;  // RX<< -> 0, TX>> -> 1
  this->add_event_(dir, 0, data, len);
}

void BleDebugTool::append_log_h_(const char *direction, uint16_t handle, const uint8_t *data,
                                 size_t len) {
  uint8_t dir = (direction[0] == 'R') ? 0 : 1;
  this->add_event_(dir, handle, data, len);
}

void BleDebugTool::append_read_(uint16_t handle, const uint8_t *data, size_t len) {
  this->add_event_(3, handle, data, len);  // dir=3: 读取结果（前端立即整行显示）
}

void BleDebugTool::sys_log_(const std::string &msg) {
  this->add_event_(2, 0, (const uint8_t *) msg.data(), msg.size());
}

std::string BleDebugTool::format_event_line_(const LogEvent &e) const {
  std::string line = this->timestamp_str_() + " ";
  if (e.dir == 2) {
    line += "SYS-- ";
    line += std::string(e.data.begin(), e.data.end());
    return line;
  }
  line += (e.dir == 0 || e.dir == 3 ? "RX<< " : "TX>> ");
  bool printable = !e.data.empty() && e.data.size() <= 128;
  for (size_t i = 0; i < e.data.size(); i++) {
    line.push_back(HEX_CHARS[(e.data[i] >> 4) & 0x0F]);
    line.push_back(HEX_CHARS[e.data[i] & 0x0F]);
    if (i + 1 < e.data.size())
      line.push_back(' ');
    if (e.data[i] < 0x20 || e.data[i] > 0x7E)
      printable = false;
  }
  if (printable) {
    line += "  ('";
    line += std::string(e.data.begin(), e.data.end());
    line += "')";
  }
  return line;
}

void BleDebugTool::add_event_(uint8_t dir, uint16_t handle, const uint8_t *data, size_t len) {
  LogEvent ev;
  ev.dir = dir;
  ev.handle = handle;
  ev.ts = millis();
  ev.data.assign(data, data + len);
  std::string line = this->format_event_line_(ev);
  {
    MutexGuard lock(this->state_mutex_);
    this->log_events_.push_back(std::move(ev));
    this->log_events_size_ += len + 9;
    this->log_event_count_++;
    if (dir == 0 || dir == 3)
      this->rx_total_ += len;
    else if (dir == 1)
      this->tx_total_ += len;
    while (this->log_events_size_ > BLE_DEBUG_LOG_EVENTS_MAX && !this->log_events_.empty()) {
      this->log_events_size_ -= this->log_events_.front().data.size() + 9;
      this->log_events_.erase(this->log_events_.begin());
    }
    // 同步维护原生实体用的预格式化缓冲
    this->log_buffer_ += line;
    this->log_buffer_ += '\n';
    if (this->log_buffer_.size() > BLE_DEBUG_LOG_MAX) {
      size_t cut = this->log_buffer_.size() - BLE_DEBUG_LOG_MAX;
      size_t nl = this->log_buffer_.find('\n', cut);
      this->log_buffer_.erase(0, nl == std::string::npos ? cut : nl + 1);
    }
  }
  this->log_dirty_ = true;
}

void BleDebugTool::append_log_line_(const std::string &line) {
  // 仅用于直接写入系统提示行（保留兼容）
  {
    MutexGuard lock(this->state_mutex_);
    this->log_buffer_ += line;
    this->log_buffer_ += '\n';
    if (this->log_buffer_.size() > BLE_DEBUG_LOG_MAX) {
      size_t cut = this->log_buffer_.size() - BLE_DEBUG_LOG_MAX;
      size_t nl = this->log_buffer_.find('\n', cut);
      this->log_buffer_.erase(0, nl == std::string::npos ? cut : nl + 1);
    }
  }
  this->log_dirty_ = true;
}

void BleDebugTool::flush_log_() {
  this->log_dirty_ = false;
  this->log_last_flush_ms_ = millis();
  if (this->terminal_sensor_ != nullptr) {
    std::string snapshot;
    {
      MutexGuard lock(this->state_mutex_);
      snapshot = this->log_buffer_;
    }
    this->terminal_sensor_->publish_state(snapshot);
  }
}

void BleDebugTool::clear_log() {
  {
    MutexGuard lock(this->state_mutex_);
    this->log_buffer_.clear();
    this->log_events_.clear();
    this->log_events_size_ = 0;
    // 计数由 /ble/reset 单独重置，清空不清计数（与 ble.doiot.cn 一致）
  }
  this->log_dirty_ = false;
  if (this->terminal_sensor_ != nullptr)
    this->terminal_sensor_->publish_state("");
}

// ---------------------------------------------------------------------------
// 服务列表
// ---------------------------------------------------------------------------

void BleDebugTool::publish_services_() {
  std::string out;
  std::string json = "{\"nt\":[";
  for (size_t i = 0; i < this->notify_handles_.size(); i++) {
    if (i)
      json += ',';
    json += std::to_string(this->notify_handles_[i]);
  }
  json += "],\"s\":[";
  if (this->services_.empty()) {
    out = "未发现任何服务";
  } else {
    out = str_sprintf("发现 %d 个服务:\n", (int) this->services_.size());
    bool svc_first = true;
    for (auto *svc : this->services_) {
      if (!svc->parsed)
        svc->parse_characteristics();  // 懒解析：枚举该服务下的特征
      std::string short_name = uuid_short_str_(svc->uuid);
      std::string full = uuid_full_str_(svc->uuid);
      out += "● 服务 " + short_name;
      if (full != short_name)
        out += " (" + full + ")";
      out += "\n";
      if (!svc_first)
        json += ",";
      svc_first = false;
      json += "{\"u\":\"" + json_escape_(short_name) + "\",\"f\":\"" + json_escape_(full) + "\",\"c\":[";
      bool chr_first = true;
      for (auto *chr : svc->characteristics) {
        out += "  └ 特征 " + uuid_short_str_(chr->uuid) + " [" + props_to_str_(chr->properties) +
               str_sprintf("] 句柄 0x%04X\n", chr->handle);
        if (!chr_first)
          json += ",";
        chr_first = false;
        json += "{\"u\":\"" + json_escape_(uuid_short_str_(chr->uuid)) +
                str_sprintf("\",\"h\":%u,\"p\":%u,\"d\":[", (unsigned) chr->handle,
                            (unsigned) chr->properties);
        // 描述符（延迟解析，列出 UUID）
        chr->parse_descriptors();
        bool d_first = true;
        for (auto *dsc : chr->descriptors) {
          if (!d_first)
            json += ",";
          d_first = false;
          json += "{\"u\":\"" + json_escape_(uuid_short_str_(dsc->uuid)) +
                  str_sprintf("\",\"h\":%u}", (unsigned) dsc->handle);
          out += "      · 描述符 " + uuid_short_str_(dsc->uuid) +
                 str_sprintf(" 句柄 0x%04X\n", dsc->handle);
        }
        json += "]}";
        if (out.size() > BLE_DEBUG_SVC_TEXT_MAX) {
          out += "...\n";
          break;
        }
      }
      json += "]}";
    }
  }
  json += "]}";
  {
    MutexGuard lock(this->state_mutex_);
    this->services_text_ = out;
    this->services_json_ = json;
  }
  if (this->services_sensor_ != nullptr)
    this->services_sensor_->publish_state(out);
}

// ---------------------------------------------------------------------------
// 状态
// ---------------------------------------------------------------------------

void BleDebugTool::publish_status_(const std::string &status) {
  {
    MutexGuard lock(this->state_mutex_);
    this->status_text_ = status;
  }
  if (this->status_sensor_ != nullptr)
    this->status_sensor_->publish_state(status);
}

// ---------------------------------------------------------------------------
// 工具函数
// ---------------------------------------------------------------------------

const ScanEntry *BleDebugTool::find_scan_entry_(uint64_t address) const {
  for (const auto &e : this->scan_entries_)
    if (e.address == address)
      return &e;
  return nullptr;
}

bool BleDebugTool::parse_mac_(const std::string &text, uint64_t *out) {
  uint64_t value = 0;
  size_t digits = 0;
  for (char c : text) {
    if (c == ':' || c == '-' || c == '.' || c == ' ')
      continue;
    int nibble = -1;
    if (c >= '0' && c <= '9')
      nibble = c - '0';
    else if (c >= 'a' && c <= 'f')
      nibble = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      nibble = c - 'A' + 10;
    if (nibble < 0)
      return false;
    value = (value << 4) | (uint64_t) nibble;
    digits++;
  }
  if (digits != 12)
    return false;
  *out = value;
  return true;
}

bool BleDebugTool::parse_uuid_(const std::string &text, espbt::ESPBTUUID *out) {
  std::string s;
  for (char c : text)
    if (!std::isspace((unsigned char) c))
      s.push_back(c);
  if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0)
    s.erase(0, 2);

  if (s.size() == 4 || s.size() == 8) {
    for (char c : s)
      if (!std::isxdigit((unsigned char) c))
        return false;
    *out = espbt::ESPBTUUID::from_raw(s.c_str(), s.size());
  } else if (s.size() == 32) {
    std::string t = s.substr(0, 8) + "-" + s.substr(8, 4) + "-" + s.substr(12, 4) + "-" +
                    s.substr(16, 4) + "-" + s.substr(20, 12);
    *out = espbt::ESPBTUUID::from_raw(t.c_str(), 36);
  } else if (s.size() == 36) {
    *out = espbt::ESPBTUUID::from_raw(s.c_str(), 36);
  } else {
    return false;
  }
  return out->get_uuid().len != 0;
}

bool BleDebugTool::parse_hex_bytes_(const std::string &text, std::vector<uint8_t> *out) {
  std::vector<uint8_t> bytes;
  bool pending = false;
  uint8_t current = 0;
  for (size_t i = 0; i < text.size(); i++) {
    char c = text[i];
    if (std::isspace((unsigned char) c) || c == ',' || c == ':' || c == '-')
      continue;
    if (c == '0' && i + 1 < text.size() && (text[i + 1] == 'x' || text[i + 1] == 'X')) {
      i++;
      continue;
    }
    int nibble = -1;
    if (c >= '0' && c <= '9')
      nibble = c - '0';
    else if (c >= 'a' && c <= 'f')
      nibble = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      nibble = c - 'A' + 10;
    if (nibble < 0)
      return false;
    if (!pending) {
      current = (uint8_t) (nibble << 4);
      pending = true;
    } else {
      current |= (uint8_t) nibble;
      bytes.push_back(current);
      pending = false;
    }
  }
  if (pending)
    return false;  // 奇数长度
  *out = std::move(bytes);
  return true;
}

bool BleDebugTool::is_known_uart_uuid_(const espbt::ESPBTUUID &uuid) {
  static const espbt::ESPBTUUID NUS = espbt::ESPBTUUID::from_raw(NUS_SERVICE, 36);
  if (uuid == NUS)
    return true;
  static const uint16_t KNOWN_16[] = {0xFFE0, 0xFFF0, 0xFF00, 0xFFD0, 0xAE00, 0x181A};
  for (uint16_t u : KNOWN_16)
    if (uuid == espbt::ESPBTUUID::from_uint16(u))
      return true;
  return false;
}

std::string BleDebugTool::uuid_full_str_(const espbt::ESPBTUUID &uuid) {
  char buf[espbt::UUID_STR_LEN];
  uuid.to_str(buf);
  return std::string(buf);
}

std::string BleDebugTool::uuid_short_str_(const espbt::ESPBTUUID &uuid) {
  esp_bt_uuid_t raw = uuid.get_uuid();
  if (raw.len == ESP_UUID_LEN_16)
    return str_sprintf("%04X", raw.uuid.uuid16);
  if (raw.len == ESP_UUID_LEN_32)
    return str_sprintf("%08lX", (unsigned long) raw.uuid.uuid32);
  // 128 位且符合蓝牙基础 UUID 且高 16 位为 0000 时，显示 4 位短格式
  char buf[espbt::UUID_STR_LEN];
  uuid.to_str(buf);
  std::string s(buf);
  if (s.size() == 36 && s.compare(0, 4, "0000") == 0 &&
      s.compare(9, 19, "0000-1000-8000-00805f9b34fb") == 0) {
    uint16_t short_id = 0;
    for (int i = 4; i < 8; i++) {
      char c = s[i];
      short_id = (short_id << 4);
      if (c >= '0' && c <= '9')
        short_id |= (c - '0');
      else if (c >= 'a' && c <= 'f')
        short_id |= (c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        short_id |= (c - 'A' + 10);
    }
    return str_sprintf("%04X", short_id);
  }
  return s;
}

std::string BleDebugTool::props_to_str_(uint8_t props) {
  std::string out;
  auto add = [&](const char *s) {
    if (!out.empty())
      out += " ";
    out += s;
  };
  if (props & ESP_GATT_CHAR_PROP_BIT_READ)
    add("READ");
  if (props & ESP_GATT_CHAR_PROP_BIT_WRITE_NR)
    add("WRITE_NR");
  if (props & ESP_GATT_CHAR_PROP_BIT_WRITE)
    add("WRITE");
  if (props & ESP_GATT_CHAR_PROP_BIT_NOTIFY)
    add("NOTIFY");
  if (props & ESP_GATT_CHAR_PROP_BIT_INDICATE)
    add("INDICATE");
  if (props & ESP_GATT_CHAR_PROP_BIT_BROADCAST)
    add("BCAST");
  if (out.empty())
    out = "-";
  return out;
}

std::string BleDebugTool::mac_str_(uint64_t address) {
  return str_sprintf("%02X:%02X:%02X:%02X:%02X:%02X", (unsigned) ((address >> 40) & 0xFF),
                     (unsigned) ((address >> 32) & 0xFF), (unsigned) ((address >> 24) & 0xFF),
                     (unsigned) ((address >> 16) & 0xFF), (unsigned) ((address >> 8) & 0xFF),
                     (unsigned) (address & 0xFF));
}

bool BleDebugTool::ends_with_(const std::string &s, const char *suffix) {
  size_t len = strlen(suffix);
  return s.size() >= len && s.compare(s.size() - len, len, suffix) == 0;
}

}  // namespace esphome::ble_debug