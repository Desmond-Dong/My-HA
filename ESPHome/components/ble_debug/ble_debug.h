#pragma once

#ifdef USE_ESP32

#include "esphome/components/esp32_ble_client/ble_client_base.h"
#include "esphome/components/esp32_ble_tracker/esp32_ble_tracker.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/core/component.h"
#include "esphome/core/helpers.h"

#include <esp_bt_defs.h>
#include <esp_gap_ble_api.h>
#include <esp_gatt_common_api.h>
#include <esp_gattc_api.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <string>
#include <vector>

namespace esphome::ble_debug {

namespace espbt = esphome::esp32_ble_tracker;
using namespace esphome::esp32_ble_client;  // NOLINT

class BleWebHandler;

static const uint16_t BLE_DEBUG_NO_HANDLE = 0xFFFF;
static const size_t BLE_DEBUG_LOG_MAX = 4000;         // 原生实体日志最大字符数
static const size_t BLE_DEBUG_LOG_EVENTS_MAX = 8192;  // Web 事件流最大字节数
static const size_t BLE_DEBUG_SCAN_MAX = 40;          // 扫描列表最大条目数
static const uint32_t BLE_DEBUG_SCAN_TIMEOUT = 45000;  // 扫描自动超时 ms
static const size_t BLE_DEBUG_SVC_TEXT_MAX = 4000;

struct ScanEntry {
  uint64_t address{0};
  esp_ble_addr_type_t addr_type{BLE_ADDR_TYPE_PUBLIC};
  std::string name;
  int rssi{-128};
  uint32_t count{0};
  uint32_t last_seen{0};
  std::string service_uuids;
  std::string manuf;   // 厂商自定义数据 (hex)
  std::string extra;   // iBeacon 等解析信息
};

// 终端日志事件（原始字节，由前端按显示格式渲染）
struct LogEvent {
  uint8_t dir;     // 0=RX(notify) 1=TX 2=SYS 3=RX(read 读取结果，前端立即整行显示)
  uint16_t handle; // 来源特征句柄（0=无）
  uint32_t ts;     // millis()
  std::vector<uint8_t> data;
};

class BleDebugTool : public BLEClientBase {
 public:
  friend class BleWebHandler;

  void setup() override;
  void loop() override;
  void dump_config() override;
  bool parse_device(const espbt::ESPBTDevice &device) override;
  void on_scan_end() override;
  bool gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                           esp_ble_gattc_cb_param_t *param) override;
  void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) override;

  void set_status_sensor(text_sensor::TextSensor *sensor) { this->status_sensor_ = sensor; }
  void set_scan_sensor(text_sensor::TextSensor *sensor) { this->scan_sensor_ = sensor; }
  void set_services_sensor(text_sensor::TextSensor *sensor) { this->services_sensor_ = sensor; }
  void set_terminal_sensor(text_sensor::TextSensor *sensor) { this->terminal_sensor_ = sensor; }
  void set_notify_switch(switch_::Switch *sw) { this->notify_switch_ = sw; }
  void set_time_source(time::RealTimeClock *rtc) { this->time_source_ = rtc; }

  // ---- 对外命令（供 YAML automation 调用）----
  void start_scan_cmd();
  void stop_scan_cmd();
  void request_connect(const std::string &address);
  void request_disconnect();
  void send_data(const std::string &content, bool hex_mode, const std::string &newline,
                 const std::string &service_uuid, const std::string &char_uuid);
  void read_characteristic_cmd(const std::string &service_uuid, const std::string &char_uuid);
  void set_notify_cmd(bool enable, const std::string &service_uuid, const std::string &char_uuid);
  void clear_log();

 protected:
  void publish_status_(const std::string &status);
  void sys_log_(const std::string &msg);
  void append_log_(const char *direction, const uint8_t *data, size_t len);
  void append_log_h_(const char *direction, uint16_t handle, const uint8_t *data, size_t len);
  void append_read_(uint16_t handle, const uint8_t *data, size_t len);
  void append_log_line_(const std::string &line);
  void add_event_(uint8_t dir, uint16_t handle, const uint8_t *data, size_t len);
  std::string format_event_line_(const LogEvent &e) const;
  void flush_log_();
  void publish_scan_results_();
  void publish_services_();
  void on_established_();

  // ---- Web 控制台 (/ble/) ----
  void attach_web_handler_();
  void process_pending_commands_();
  void do_send_(std::vector<uint8_t> &&data, const std::string &service_uuid,
                const std::string &char_uuid);
  static std::string json_escape_(const std::string &s);

  BLECharacteristic *find_characteristic_(const std::string &service_uuid, const std::string &char_uuid,
                                          uint8_t required_props);
  void record_scan_entry_(const espbt::ESPBTDevice &device);
  const ScanEntry *find_scan_entry_(uint64_t address) const;
  void start_write_chunks_(std::vector<uint8_t> data, esp_gatt_write_type_t type, uint16_t handle);
  void write_next_chunk_();

  static bool parse_uuid_(const std::string &text, espbt::ESPBTUUID *out);
  static bool parse_mac_(const std::string &text, uint64_t *out);
  static bool parse_hex_bytes_(const std::string &text, std::vector<uint8_t> *out);
  static bool is_known_uart_uuid_(const espbt::ESPBTUUID &uuid);
  static std::string uuid_short_str_(const espbt::ESPBTUUID &uuid);
  static std::string uuid_full_str_(const espbt::ESPBTUUID &uuid);
  static std::string props_to_str_(uint8_t props);
  static std::string mac_str_(uint64_t address);
  static bool ends_with_(const std::string &s, const char *suffix);
  std::string timestamp_str_() const;

  text_sensor::TextSensor *status_sensor_{nullptr};
  text_sensor::TextSensor *scan_sensor_{nullptr};
  text_sensor::TextSensor *services_sensor_{nullptr};
  text_sensor::TextSensor *terminal_sensor_{nullptr};
  switch_::Switch *notify_switch_{nullptr};
  time::RealTimeClock *time_source_{nullptr};

  // 扫描
  std::vector<ScanEntry> scan_entries_;
  bool scan_flag_{false};
  bool scan_dirty_{false};
  uint32_t scan_started_ms_{0};
  uint32_t scan_last_publish_ms_{0};

  // 终端日志
  std::string log_buffer_;
  bool log_dirty_{false};
  uint32_t log_last_flush_ms_{0};

  // 发送分片队列
  std::vector<uint8_t> tx_pending_;
  size_t tx_offset_{0};
  esp_gatt_write_type_t tx_write_type_{ESP_GATT_WRITE_TYPE_RSP};
  uint16_t tx_handle_{BLE_DEBUG_NO_HANDLE};

  // 状态
  std::vector<uint16_t> notify_handles_;  // 已订阅通知的特征句柄（支持多路）
  std::string connected_name_;
  bool intentional_disconnect_{false};

  // ---- Web 控制台状态（state_mutex_ 保护）----
  SemaphoreHandle_t state_mutex_{nullptr};
  BleWebHandler *web_handler_{nullptr};
  std::string status_text_{"就绪（未连接）"};
  std::string services_text_{"（未连接）"};
  std::string services_json_{"{\"s\":[]}"};
  std::string scan_json_{"{\"sc\":false,\"l\":[]}"};
  std::vector<LogEvent> log_events_;
  size_t log_events_size_{0};    // 事件流近似字节数
  uint32_t log_event_count_{0};  // 累计事件数（=客户端游标基准）
  uint32_t rx_total_{0};         // 累计接收字节数
  uint32_t tx_total_{0};         // 累计发送字节数

  // Web 页面发来的待处理命令（主循环中执行，避免跨线程调用 BLE 栈）
  bool cmd_scan_start_{false};
  bool cmd_scan_stop_{false};
  bool cmd_disconnect_{false};
  bool cmd_read_{false};
  bool cmd_send_{false};
  bool cmd_clear_{false};
  bool cmd_reset_stats_{false};
  int8_t cmd_notify_{0};  // 0=无 1=开 -1=关
  std::string cmd_addr_;
  std::string cmd_read_svc_, cmd_read_chr_;
  std::string cmd_notify_svc_, cmd_notify_chr_;
  std::vector<uint8_t> cmd_send_data_;
  std::string cmd_send_svc_, cmd_send_chr_;

  // ---- 扩展调试 ----
  int8_t conn_rssi_{127};  // 连接信号强度 (127=未知)
  uint32_t last_rssi_ms_{0};
  bool sec_params_set_{false};
  std::string local_mac_;
  bool cmd_pair_{false};
  bool cmd_restart_{false};
  bool cmd_mtu_req_{false};
  uint16_t cmd_mtu_val_{0};
};

}  // namespace esphome::ble_debug

#endif  // USE_ESP32
