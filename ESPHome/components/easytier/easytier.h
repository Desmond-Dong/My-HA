#pragma once

#include "esphome/core/component.h"
#include "esphome/components/network/util.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/button/button.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/components/web_server_base/web_server_base.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "lwip/ip4_addr.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "easytier-esp.hpp"

struct raw_pcb;

namespace esphome::easytier {

class EasyTierWebHandler;

// 一份组网配置（NVS 持久化 + web 页面可编辑；YAML 仅作为首次缺省值）
// 字段与上游 TOML 支持集一一对应（config/toml.cpp）：
//   instance_name / hostname / instance_id / ipv4 / dhcp /
//   network_identity.network_name|network_secret / peer[].uri / flags.mtu|enable_encryption
struct EtConfig {
  std::string network_name{};
  std::string network_secret{};
  std::vector<std::string> peers{};   // tcp://host:port
  std::string hostname{};             // 虚拟主机名；空 = 取设备 friendly_name（上游默认推导）
  std::string instance_name{};        // 空 = 取 hostname（上游默认推导）
  std::string instance_id{};          // 空 = 上游自动生成 UUID v4；显式值固定身份
  std::string ipv4{};                 // 静态虚拟地址 "a.b.c.d[/prefix]"；空 = dhcp
  bool dhcp{true};                    // ipv4 为空时生效；上游规定二者必须配一个
  std::string dhcp_subnet{};          // dhcp 子网 CIDR（前缀 ≤30）；空 = 纯自动
  uint16_t mtu{1380};
  bool encryption{true};
  bool valid{false};
};

class EasyTierComponent : public Component {
 public:
  // ---- YAML 缺省配置（首次启动无 NVS 配置时使用） ----
  void set_network_name(const std::string &v) { yaml_cfg_.network_name = v; }
  void set_network_secret(const std::string &v) { yaml_cfg_.network_secret = v; }
  void set_peers(const std::vector<std::string> &v) { yaml_cfg_.peers = v; }
  void set_hostname(const std::string &v) { hostname_ = v; }
  void set_instance_name(const std::string &v) { yaml_cfg_.instance_name = v; }
  void set_instance_id(const std::string &v) { yaml_cfg_.instance_id = v; }
  void set_static_ipv4(const std::string &v) { yaml_cfg_.ipv4 = v; }
  void set_dhcp(bool v) { yaml_cfg_.dhcp = v; }
  void set_dhcp_subnet(const std::string &v) { yaml_cfg_.dhcp_subnet = v; }
  void set_mtu(uint16_t v) { yaml_cfg_.mtu = v; }
  void set_enable_encryption(bool v) { yaml_cfg_.encryption = v; }

  // ---- 实体 ----
  void set_state_text_sensor(text_sensor::TextSensor *s) { state_sensor_ = s; }
  void set_virtual_ip_text_sensor(text_sensor::TextSensor *s) { virtual_ip_sensor_ = s; }
  void set_last_error_text_sensor(text_sensor::TextSensor *s) { last_error_sensor_ = s; }
  void set_direct_peers_sensor(sensor::Sensor *s) { direct_peers_sensor_ = s; }
  void set_reachable_routes_sensor(sensor::Sensor *s) { reachable_routes_sensor_ = s; }
  void set_dropped_packets_sensor(sensor::Sensor *s) { dropped_sensor_ = s; }
  void set_peer_id_sensor(sensor::Sensor *s) { peer_id_sensor_ = s; }
  void set_routes_text_sensor(text_sensor::TextSensor *s) { routes_sensor_ = s; }
  void set_ready_binary_sensor(binary_sensor::BinarySensor *s) { ready_sensor_ = s; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  // switch 实体用的启停开关（默认开启；关闭后 loop 不再自动 connect）
  bool enabled() const { return enabled_; }
  void set_enabled(bool v);

  // ---- web 配置页（由 EasyTierWebHandler 在 httpd 任务调用） ----
  // 当前配置 JSON（httpd 任务可安全调用）
  std::string config_json() const;
  // 当前状态 JSON
  std::string status_json() const;
  // 路由明细多行文本（HA text_sensor 用；无实例时回退上次缓存）
  std::string routes_text() const;
  // 校验并提交新配置：写 NVS、置 pending 标志。成功返回空串，失败返回错误信息。
  // httpd 任务只做解析与 NVS 写入，实例重建移交 loop 任务。
  std::string submit_config(const EtConfig &cfg);
  // 当前配置里的密钥（页面"留空 = 保持不变"逻辑用）
  std::string current_secret() const;
  // 删除 NVS 配置并回到 YAML 缺省（loop 里重建实例）。返回错误信息，空 = 成功。
  std::string reset_config();
  // 重建实例（用当前配置重启组网）。返回错误信息，空 = 成功。
  std::string restart_mesh();

  // ---- web ping 诊断（从设备经 EasyTier 虚拟网卡 ping 指定 IP） ----
  // 发起一次 ping 会话；成功返回空串，失败返回错误信息（httpd 任务调用）
  std::string ping_start(const std::string &target, int count);
  // 当前 ping 会话状态 JSON（httpd 任务调用）
  std::string ping_json() const;

 protected:
  bool load_config_(EtConfig &out);                    // NVS -> out；无则用 yaml_cfg_
  bool save_config_(const EtConfig &cfg);              // 写 NVS
  bool start_instance_();                              // 用 cfg_ 构造并启动实例
  void stop_instance_();                               // 停止并复位实例
  bool build_toml_(const EtConfig &cfg, std::string &out);
  static void on_et_event_(const et::Event &event, void *user_data) noexcept;
  void publish_status_(const et::Status &st);
  static const char *state_name_(et::State s);
  static std::string error_text_(int code);

  // ---- ping 状态机（loop 任务推进；ICMP 回复在 TCPIP 线程回调收） ----
  void ping_step_();
  // ping_step_ 的加锁体：cfg_mutex_ 内执行（ping_json/ping_start 同锁互斥）
  void ping_step_locked_();
  static uint8_t ping_recv_cb_(void *arg, raw_pcb *pcb, struct pbuf *p, const ip4_addr_t *addr);

  raw_pcb *ping_pcb_{nullptr};
  portMUX_TYPE ping_mux_{};
  bool ping_active_{false};   // 会话进行中（loop 任务驱动）
  bool ping_await_{false};    // 当前一发在等回复（与 TCPIP 回调共享，mux 保护）
  bool ping_got_{false};      // 回调已匹配到回复（mux 保护；loop 消费后清零）
  int64_t ping_rtt_us_{0};    // 收到回复时的 RTT（回调写入，mux 保护）
  uint16_t ping_ident_net_{0};// 线序 ident（回调比对用）
  uint16_t ping_seq_net_{0};  // 线序 seq（回调比对用）
  int64_t ping_sent_us_{0};   // 当前一发的发送时刻
  uint16_t ping_ident_{0};    // 主机序 ident
  uint16_t ping_seq_{0};      // 主机序 seq
  bool ping_use_mesh_{false}; // 本会话是否走 EasyTier 隧道（收尾汇总显示用）
  std::string ping_target_str_{};
  ip4_addr_t ping_target_{};
  bool ping_bound_{false};    // 已绑定源（虚拟 IP 变化时重绑）
  ip4_addr_t ping_bound_ip_{};
  int ping_total_{0};
  int ping_sent_{0};
  int ping_ok_{0};
  uint64_t ping_dropped0_{0};  // 会话开始时的丢弃计数（算会话内增量用）
  std::vector<std::string> ping_results_{};  // 仅 loop 任务写、httpd 任务读（cfg_mutex_ 保护）

  EtConfig yaml_cfg_{};      // YAML 提供的缺省值
  EtConfig cfg_{};           // 当前生效配置
  std::string hostname_{};

  std::optional<et::Inst> inst_{};
  bool started_{false};
  bool connected_{false};    // 上游 connect() 已生效
  bool enabled_{true};       // switch 实体状态
  bool pending_apply_{false};// httpd 任务提交配置后置位，loop 里重建实例
  bool cfg_from_nvs_{false}; // 当前配置来源（dump_config 显示用）
  EtConfig pending_cfg_{};   // httpd 任务提交的新配置副本
  uint32_t last_poll_ms_{0};

  mutable SemaphoreHandle_t cfg_mutex_{nullptr};
  EasyTierWebHandler *web_handler_{nullptr};

  text_sensor::TextSensor *state_sensor_{nullptr};
  text_sensor::TextSensor *virtual_ip_sensor_{nullptr};
  text_sensor::TextSensor *last_error_sensor_{nullptr};
  sensor::Sensor *direct_peers_sensor_{nullptr};
  sensor::Sensor *reachable_routes_sensor_{nullptr};
  sensor::Sensor *dropped_sensor_{nullptr};
  sensor::Sensor *peer_id_sensor_{nullptr};
  text_sensor::TextSensor *routes_sensor_{nullptr};
  mutable std::string routes_text_cache_{};  // 组网断开时展示最近一次明细
  mutable bool have_routes_ever_{false};
  binary_sensor::BinarySensor *ready_sensor_{nullptr};

  friend class EasyTierWebHandler;
};

class EasyTierSwitch : public switch_::Switch, public Parented<EasyTierComponent> {
 public:
  void write_state(bool state) override;
};

class EasyTierRestartButton : public button::Button, public Parented<EasyTierComponent> {
 public:
  void press_action() override;
};

}  // namespace esphome::easytier
