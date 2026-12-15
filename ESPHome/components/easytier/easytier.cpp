#include "easytier.h"

#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include "nvs_flash.h"
#include "nvs.h"

#include "esp_timer.h"
#include "esp_random.h"
#include "lwip/raw.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"

#include <cstdlib>

namespace esphome::easytier {

static const char *TAG = "easytier";
static const char *NVS_NS = "et_cfg";

// ---------------------------------------------------------------------------
// 工具
// ---------------------------------------------------------------------------

static std::string ip_text(uint32_t v) {
  if (v == 0)
    return {};
  char buf[16];
  snprintf(buf, sizeof(buf), "%u.%u.%u.%u", (unsigned) ((v >> 24) & 0xFF), (unsigned) ((v >> 16) & 0xFF),
           (unsigned) ((v >> 8) & 0xFF), (unsigned) (v & 0xFF));
  return buf;
}

static std::string json_escape(const std::string &s) {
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
        if (static_cast<unsigned char>(c) < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(c);
        }
    }
  }
  return out;
}

// ---------------------------------------------------------------------------
// Web handler：路由 /easytier/*（挂在 ESPHome web_server 上，httpd 任务执行）
// 注意：httpd 任务栈只有 ~4 KB，这里只做路由、JSON 拼装与字段提取；
// 实例的 stop/重建移交 loop() 任务（submit_config 只置标志）。
// ---------------------------------------------------------------------------

// 提取 JSON 字符串字段（简化版，不处理转义引号；密钥含引号时请避免）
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

// 提取 JSON 整数字段（缺省返回 dflt）
static int json_int(const char *body, const char *key, int dflt) {
  char pat[32];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  const char *p = strstr(body, pat);
  if (p == nullptr)
    return dflt;
  p = strchr(p + strlen(pat), ':');
  if (p == nullptr)
    return dflt;
  return atoi(p + 1);
}

 class EasyTierWebHandler : public AsyncWebHandler {
 public:
  explicit EasyTierWebHandler(EasyTierComponent *comp) : comp_(comp) {}

 protected:
  // JSON 响应统一带 no-store：状态/路由/配置随固件与运行时变化，不允许浏览器缓存
  static void send_json(AsyncWebServerRequest &request, const std::string &content) {
    auto *rsp = request.beginResponse(200, "application/json", content);
    rsp->addHeader("Cache-Control", "no-store");
    request.send(rsp);
  }

  bool canHandle(AsyncWebServerRequest *request) const override {
    const auto method = request->method();
    if (method != HTTP_GET && method != HTTP_POST)
      return false;
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);
    return url == "/easytier" || strncmp(url.c_str(), "/easytier/", 10) == 0;
  }

  void handleRequest(AsyncWebServerRequest *request) override {
    const auto method = request->method();
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);

    if (method == HTTP_GET && url == "/easytier/status") {
      this->send_json(*request, this->comp_->status_json());
      return;
    }
    if (method == HTTP_GET && url == "/easytier/config") {
      this->send_json(*request, this->comp_->config_json());
      return;
    }
    if (method == HTTP_GET && url == "/easytier/ping") {
      this->send_json(*request, this->comp_->ping_json());
      return;
    }
    if (method == HTTP_POST && url == "/easytier/ping") {
      this->handle_ping(*request);
      this->body_.clear();
      return;
    }
    if (method == HTTP_POST && url == "/easytier/config") {
      this->handle_config(*request);
      this->body_.clear();
      return;
    }
    if (method == HTTP_POST && url == "/easytier/restart") {
      const std::string error = this->comp_->restart_mesh();
      const std::string resp =
          error.empty() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"" + json_escape(error) + "\"}";
      request->send(error.empty() ? 200 : 400, "application/json", resp.c_str());
      return;
    }
    if (method == HTTP_POST && url == "/easytier/reset") {
      const std::string error = this->comp_->reset_config();
      const std::string resp =
          error.empty() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"" + json_escape(error) + "\"}";
      request->send(error.empty() ? 200 : 400, "application/json", resp.c_str());
      return;
    }
    request->send(404, "text/plain", "not found");
  }

  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index,
                  size_t total) override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request->url_to(buf);
    if (url != "/easytier/config" && url != "/easytier/ping")
      return;
    // 配置体很小；累积后在 handleRequest() 里解析
    if (this->body_.size() + len > 1024 || total > 1024) {
      this->body_.clear();  // 丢弃超长请求
      return;
    }
    this->body_.append(reinterpret_cast<const char *>(data), len);
  }

 protected:
  void handle_config(AsyncWebServerRequest &request) {
    const char *body = this->body_.c_str();
    char name[64] = "";
    char secret[128] = "";
    char peers[256] = "";
    char ipv4[32] = "";
    char inst_name[64] = "";
    char inst_id[48] = "";
    char hostname[48] = "";
    char dhcp_subnet[32] = "";
    char mtu_s[8] = "";
    char enc_s[8] = "";
    json_field(body, "network_name", name, sizeof(name));
    json_field(body, "network_secret", secret, sizeof(secret));
    json_field(body, "peers", peers, sizeof(peers));
    json_field(body, "ipv4", ipv4, sizeof(ipv4));
    json_field(body, "instance_name", inst_name, sizeof(inst_name));
    json_field(body, "instance_id", inst_id, sizeof(inst_id));
    json_field(body, "hostname", hostname, sizeof(hostname));
    json_field(body, "dhcp_subnet", dhcp_subnet, sizeof(dhcp_subnet));
    json_field(body, "mtu", mtu_s, sizeof(mtu_s));
    json_field(body, "encryption", enc_s, sizeof(enc_s));
    if (!name[0] && !peers[0]) {
      request.send(400, "application/json", "{\"ok\":false,\"error\":\"empty or unparsed body\"}");
      return;
    }

    EtConfig cfg;
    cfg.network_name = name;
    // 密钥留空 = 保持当前值不变（避免误清空；页面有提示）
    cfg.network_secret = secret[0] ? secret : this->comp_->current_secret();
    // peers: 逗号分隔的 tcp://host:port 列表
    {
      const char *p = peers;
      while (*p) {
        const char *comma = strchr(p, ',');
        size_t n = comma ? (size_t) (comma - p) : strlen(p);
        if (n > 0)
          cfg.peers.emplace_back(p, n);
        if (!comma)
          break;
        p = comma + 1;
      }
    }
    cfg.ipv4 = ipv4;
    cfg.instance_name = inst_name;
    cfg.instance_id = inst_id;
    cfg.hostname = hostname;
    // 地址模式：静态 ipv4 > dhcp 指定子网 > 全自动（与上游优先级一致）
    cfg.dhcp = cfg.ipv4.empty();
    cfg.dhcp_subnet = cfg.ipv4.empty() ? dhcp_subnet : "";
    if (mtu_s[0])
      cfg.mtu = (uint16_t) atoi(mtu_s);
    if (enc_s[0])
      cfg.encryption = strcmp(enc_s, "true") == 0 || strcmp(enc_s, "1") == 0;

    std::string error = this->comp_->submit_config(cfg);
    std::string resp = error.empty() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"" + json_escape(error) + "\"}";
    request.send(error.empty() ? 200 : 400, "application/json", resp.c_str());
  }

  void handle_ping(AsyncWebServerRequest &request) {
    const char *body = this->body_.c_str();
    char target[32] = "";
    json_field(body, "target", target, sizeof(target));
    int count = json_int(body, "count", 4);
    std::string error = this->comp_->ping_start(target, count);
    std::string resp = error.empty() ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"" + json_escape(error) + "\"}";
    request.send(error.empty() ? 200 : 400, "application/json", resp.c_str());
  }

  EasyTierComponent *comp_;
  std::string body_;
};

const char *EasyTierComponent::state_name_(et::State s) {
  switch (s) {
    case et::State::Uninitialized: return "Uninitialized";
    case et::State::Stopped: return "Stopped";
    case et::State::WaitingUnderlay: return "WaitingUnderlay";
    case et::State::Connecting: return "Connecting";
    case et::State::Handshaking: return "Handshaking";
    case et::State::Syncing: return "Syncing";
    case et::State::Ready: return "Ready";
    case et::State::Stopping: return "Stopping";
    case et::State::Error: return "Error";
    default: return "?";
  }
}

// 常见 esp_err 文本化（页面/HA 直读，不用查表）
std::string EasyTierComponent::error_text_(int code) {
  if (code == 0)
    return "";
  const char *text;
  switch (code) {
    case 0x101: text = "内存不足 (ESP_ERR_NO_MEM)"; break;      // NOLINT
    case 0x102: text = "参数非法 (ESP_ERR_INVALID_ARG)"; break;  // NOLINT
    case 0x103: text = "状态错误 (ESP_ERR_INVALID_STATE)"; break;  // NOLINT
    case 0x105: text = "超时 (ESP_ERR_TIMEOUT)"; break;          // NOLINT
    case 0x106: text = "无此条目 (ESP_ERR_NOT_FOUND)"; break;    // NOLINT
    case 0x110: text = "不支持 (ESP_ERR_NOT_SUPPORTED)"; break;  // NOLINT
    case 0xFFFF: text = "通用失败 (ESP_FAIL)"; break;            // NOLINT
    default: text = "错误码"; break;                             // NOLINT
  }
  char buf[48];
  snprintf(buf, sizeof(buf), "%s 0x%x", text, code);
  return buf;
}

// ---------------------------------------------------------------------------
// NVS 持久化：key=value 行格式，peers 用逗号分隔
// ---------------------------------------------------------------------------

static void append_line(std::string &out, const char *key, const std::string &value) {
  out += key;
  out += '=';
  out += value;
  out += '\n';
}

static std::string serialize_config(const EtConfig &cfg) {
  std::string out;
  out.reserve(256);
  append_line(out, "network_name", cfg.network_name);
  append_line(out, "network_secret", cfg.network_secret);
  std::string peers;
  for (size_t i = 0; i < cfg.peers.size(); i++) {
    if (i)
      peers += ',';
    peers += cfg.peers[i];
  }
  append_line(out, "peers", peers);
  append_line(out, "ipv4", cfg.ipv4);
  append_line(out, "hostname", cfg.hostname);
  append_line(out, "instance_name", cfg.instance_name);
  append_line(out, "instance_id", cfg.instance_id);
  append_line(out, "dhcp", cfg.dhcp ? "1" : "0");
  append_line(out, "dhcp_subnet", cfg.dhcp_subnet);
  append_line(out, "mtu", std::to_string(cfg.mtu));
  append_line(out, "encryption", cfg.encryption ? "1" : "0");
  return out;
}

// 行格式解析：key=第一次出现 '=' 前的部分，value 允许含 '='；非法行跳过
static bool parse_config(const std::string &text, EtConfig &cfg) {
  EtConfig out;
  out.dhcp = out.ipv4.empty();  // 旧 NVS 记录无 dhcp 键时的兼容缺省
  bool any = false;
  size_t pos = 0;
  while (pos < text.size()) {
    size_t eol = text.find('\n', pos);
    if (eol == std::string::npos)
      eol = text.size();
    std::string line = text.substr(pos, eol - pos);
    pos = eol + 1;
    // 去掉 \r（Windows 换行保险）
    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
      line.pop_back();
    if (line.empty())
      continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos)
      continue;
    std::string key = line.substr(0, eq);
    std::string value = line.substr(eq + 1);
    if (key == "network_name")
      out.network_name = value;
    else if (key == "network_secret")
      out.network_secret = value;
    else if (key == "peers") {
      size_t p = 0;
      while (p < value.size()) {
        size_t comma = value.find(',', p);
        if (comma == std::string::npos)
          comma = value.size();
        std::string uri = value.substr(p, comma - p);
        p = comma + 1;
        if (!uri.empty())
          out.peers.push_back(uri);
      }
    } else if (key == "ipv4") {
      out.ipv4 = value;
    } else if (key == "hostname") {
      out.hostname = value;
    } else if (key == "instance_name") {
      out.instance_name = value;
    } else if (key == "instance_id") {
      out.instance_id = value;
    } else if (key == "dhcp") {
      out.dhcp = value != "0";
    } else if (key == "dhcp_subnet") {
      out.dhcp_subnet = value;
    } else if (key == "mtu") {
      int v = atoi(value.c_str());
      if (v >= 576 && v <= 1380)
        out.mtu = (uint16_t) v;
    } else if (key == "encryption") {
      out.encryption = value != "0";
    }
    any = true;
  }
  if (!any || out.network_name.empty())
    return false;
  out.valid = true;
  cfg = out;
  return true;
}

bool EasyTierComponent::load_config_(EtConfig &out) {
  nvs_handle_t handle;
  if (nvs_open(NVS_NS, NVS_READONLY, &handle) != ESP_OK)
    return false;
  size_t len = 0;
  esp_err_t err = nvs_get_str(handle, "cfg", nullptr, &len);
  if (err != ESP_OK) {
    nvs_close(handle);
    return false;
  }
  std::string buf(len, '\0');
  err = nvs_get_str(handle, "cfg", &buf[0], &len);
  nvs_close(handle);
  if (err != ESP_OK)
    return false;
  buf.resize(len - 1);  // nvs_get_str 的 len 含结尾 '\0'
  return parse_config(buf, out);
}

bool EasyTierComponent::save_config_(const EtConfig &cfg) {
  std::string data = serialize_config(cfg);
  nvs_handle_t handle;
  if (nvs_open(NVS_NS, NVS_READWRITE, &handle) != ESP_OK)
    return false;
  esp_err_t err = nvs_set_str(handle, "cfg", data.c_str());
  if (err == ESP_OK)
    err = nvs_commit(handle);
  nvs_close(handle);
  return err == ESP_OK;
}

// ---------------------------------------------------------------------------
// TOML 构造与实例生命周期
// ---------------------------------------------------------------------------

bool EasyTierComponent::build_toml_(const EtConfig &cfg, std::string &out) {
  // hostname：web 页配置优先；未配置取 YAML/设备名（与上游"缺省推导"一致）
  std::string host = cfg.hostname;
  if (host.empty())
    host = hostname_;
  if (host.empty())
    host = App.get_friendly_name();
  if (host.empty())
    host = "esphome-easytier";

  auto esc = [](const std::string &s) {
    std::string o;
    for (char c : s) {
      if (c == '\\' || c == '"')
        o.push_back('\\');
      o.push_back(c);
    }
    return o;
  };

  // instance_name：显式配置优先；未配置时省略，由上游按"取 hostname"推导（与上游一致）
  if (!cfg.instance_name.empty())
    out += "instance_name = \"" + esc(cfg.instance_name) + "\"\n";
  out += "hostname = \"" + esc(host) + "\"\n";
  // instance_id：显式 UUID 固定身份；未配置由上游生成 UUID v4
  if (!cfg.instance_id.empty())
    out += "instance_id = \"" + esc(cfg.instance_id) + "\"\n";
  // 地址：上游语义 = ipv4 与 dhcp 必须配一个；静态地址优先，配置了 ipv4 就忽略 dhcp
  if (!cfg.ipv4.empty()) {
    out += "ipv4 = \"" + esc(cfg.ipv4) + "\"\n";
  } else if (!cfg.dhcp_subnet.empty()) {
    out += "dhcp = \"" + esc(cfg.dhcp_subnet) + "\"\n";  // 指定子网的 dhcp
  } else {
    out += "dhcp = true\n";  // 全自动（dhcp=false 且无 ipv4 会构造失败，不会走到这）
  }
  out += "\n[network_identity]\n";
  out += "network_name = \"" + esc(cfg.network_name) + "\"\n";
  out += "network_secret = \"" + esc(cfg.network_secret) + "\"\n";
  for (const auto &uri : cfg.peers)
    out += "\n[[peer]]\nuri = \"" + esc(uri) + "\"\n";
  out += "\n[flags]\nmtu = " + std::to_string(cfg.mtu) + "\n";
  out += std::string("enable_encryption = ") + (cfg.encryption ? "true" : "false") + "\n";
  return true;
}

bool EasyTierComponent::start_instance_() {
  std::string toml;
  build_toml_(cfg_, toml);

  et::RuntimeOptions options{};
  options.on_event = &on_et_event_;
  options.user_data = this;

  // 构造含递归下降 TOML 解析；本函数只允许在 loop 任务（主任务栈 8 KiB）执行
  inst_.emplace(toml, options);
  if (!inst_->valid()) {
    ESP_LOGE(TAG, "配置被拒绝: 0x%x", (int) inst_->last_error());
    inst_.reset();
    started_ = false;
    connected_ = false;
    return false;
  }
  esp_err_t err = inst_->start();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "start 失败: 0x%x", (int) err);
    inst_.reset();
    started_ = false;
    connected_ = false;
    return false;
  }
  started_ = true;
  if (network::is_connected() && enabled_) {
    inst_->connect();
    connected_ = true;
  }
  ESP_LOGI(TAG, "实例已启动（网络名 %s，%d 个入口节点）", cfg_.network_name.c_str(), (int) cfg_.peers.size());
  return true;
}

void EasyTierComponent::stop_instance_() {
  if (!started_)
    return;
  inst_->stop(1000);
  inst_.reset();
  started_ = false;
  connected_ = false;
}

// 事件回调：在组件任务里同步执行，必须快速返回，只做日志
void EasyTierComponent::on_et_event_(const et::Event &event, void * /*user_data*/) noexcept {
  switch (event.type) {
    case et::EventType::Started:
      ESP_LOGD(TAG, "event: Started");
      break;
    case et::EventType::PeerUp:
      ESP_LOGD(TAG, "event: PeerUp (peer_id=%u)", (unsigned) event.peer_id);
      break;
    case et::EventType::NetworkReady:
      ESP_LOGI(TAG, "组网可用，虚拟地址 %s/%u", ip_text(event.status.virtual_ipv4).c_str(),
               event.status.prefix_len);
      break;
    case et::EventType::Error:
      ESP_LOGE(TAG, "event: Error (esp_err=0x%x)", (int) event.status.last_error);
      break;
    case et::EventType::Stopped:
      ESP_LOGI(TAG, "event: Stopped");
      break;
    default:
      break;
  }
}

// ---------------------------------------------------------------------------
// web ping 诊断：lwIP raw ICMP。
// 路径选择：目标 IP 在 EasyTier 虚拟子网内 → 绑定虚拟 IP 走隧道（测组网数据面）；
// 其它 IP → 不绑源，lwIP 按目的走默认路由（WLAN），可 ping 真实局域网/外网。
// 状态机由 loop() 推进；ICMP 回复在 TCPIP 线程回调里匹配（spinlock 保护共享字段）
// ---------------------------------------------------------------------------

static const uint32_t kPingTimeoutUs = 1500000;  // 单发超时 1.5 s

// ICMP 校验和：16 位反码求和取反
static uint16_t icmp_checksum(const uint8_t *d, size_t len) {
  uint32_t sum = 0;
  for (size_t i = 0; i + 1 < len; i += 2)
    sum += ((uint32_t) d[i] << 8) | d[i + 1];
  if (len & 1)
    sum += (uint32_t) d[len - 1] << 8;
  while (sum >> 16)
    sum = (sum & 0xFFFF) + (sum >> 16);
  return (uint16_t) ~sum;
}

std::string EasyTierComponent::ping_start(const std::string &target, int count) {
  // 严格点分十进制（不支持域名；EasyTier 组网内也没有 DNS）
  int dots = 0;
  for (char c : target) {
    if (c == '.')
      dots++;
    else if (c < '0' || c > '9')
      return "仅支持 IP 地址（如 172.30.1.2）";
  }
  ip4_addr_t t{};
  if (dots != 3 || !ip4addr_aton(target.c_str(), &t) || ip4_addr_isany_val(t))
    return "目标 IP 非法";
  if (count < 1 || count > 10)
    count = 4;
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) != pdTRUE)
    return "busy";
  if (ping_active_) {
    // 上一会话尚未收尾：拒绝，避免两个会话的状态机互相踩（超时/收尾错乱）
    xSemaphoreGive(cfg_mutex_);
    return "上一个 ping 会话进行中，请稍候";
  }
  // 记录起始丢弃计数：会话结束后用增量判断数据面是否在丢包
  et::Status st{};
  if (started_ && inst_ && inst_->get_status(st) == ESP_OK)
    ping_dropped0_ = st.dropped_packets;
  ping_target_ = t;
  ping_target_str_ = target;
  ping_total_ = count;
  ping_sent_ = 0;
  ping_ok_ = 0;
  ping_results_.clear();
  ping_active_ = true;
  ping_await_ = false;
  ping_got_ = false;
  xSemaphoreGive(cfg_mutex_);
  ESP_LOGI(TAG, "ping 会话开始: %s x%d", target.c_str(), count);
  return "";
}

std::string EasyTierComponent::ping_json() const {
  bool active = false;
  std::string target;
  int sent = 0, ok = 0, total = 0;
  std::vector<std::string> results;
  uint64_t dropped0 = 0, dropped_now = 0;
  std::string virtual_ip;
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
    active = ping_active_;
    target = ping_target_str_;
    sent = ping_sent_;
    ok = ping_ok_;
    total = ping_total_;
    results = ping_results_;
    dropped0 = ping_dropped0_;
    // 只读接口，可在 httpd 任务调用：取当前丢弃计数与虚拟 IP
    et::Status st{};
    if (started_ && inst_ && inst_->get_status(st) == ESP_OK) {
      dropped_now = st.dropped_packets;
      virtual_ip = ip_text(st.virtual_ipv4);
    }
    xSemaphoreGive(cfg_mutex_);
  } else {
    return "{\"error\":\"busy\"}";
  }
  std::string out = "{";
  out += "\"active\":" + std::string(active ? "true" : "false");
  out += ",\"target\":\"" + json_escape(target) + "\"";
  out += ",\"sent\":" + std::to_string(sent);
  out += ",\"ok\":" + std::to_string(ok);
  out += ",\"total\":" + std::to_string(total);
  out += ",\"results\":[";
  for (size_t i = 0; i < results.size(); i++) {
    if (i)
      out += ',';
    out += "\"" + json_escape(results[i]) + "\"";
  }
  out += "]";
  out += ",\"dropped0\":" + std::to_string(dropped0);
  out += ",\"dropped_now\":" + std::to_string(dropped_now);
  out += ",\"virtual_ip\":\"" + json_escape(virtual_ip) + "\"";
  out += "}";
  return out;
}

// TCPIP 线程回调：匹配本会话的 echo reply，记录 RTT。
// 注意：lwIP raw 回调收到的是完整 IP 报文（含 IP 头，与 lwIP contrib ping 一致），
// 必须先按 IHL 跳过 IP 头再解析 ICMP；直接把 payload 当 ICMP 解析永远匹配不上。
uint8_t EasyTierComponent::ping_recv_cb_(void *arg, raw_pcb * /*pcb*/, struct pbuf *p,
                                         const ip4_addr_t * /*addr*/) {
  auto *self = static_cast<EasyTierComponent *>(arg);
  if (p == nullptr || p->tot_len < 28)
    return 0;
  const auto *d = static_cast<const uint8_t *>(p->payload);
  const uint8_t version = d[0] >> 4;
  const uint8_t ihl = (d[0] & 0x0F) * 4;
  if (version != 4 || ihl < 20 || p->tot_len < ihl + 8u)
    return 0;
  const uint8_t *icmp = d + ihl;
  if (icmp[0] != 0)  // 只收 echo reply（type=0）
    return 0;
  uint16_t ident, seq;
  memcpy(&ident, icmp + 4, 2);
  memcpy(&seq, icmp + 6, 2);
  uint8_t consumed = 0;
  portENTER_CRITICAL(&self->ping_mux_);
  if (self->ping_await_ && ident == self->ping_ident_net_ && seq == self->ping_seq_net_) {
    self->ping_rtt_us_ = esp_timer_get_time() - self->ping_sent_us_;
    self->ping_await_ = false;
    self->ping_got_ = true;  // 独立标记：loop 不得依赖 await 的外层判断发现成功
    consumed = 1;
  }
  portEXIT_CRITICAL(&self->ping_mux_);
  return consumed;
}

void EasyTierComponent::ping_step_() {
  if (!ping_active_)
    return;

  // 会话状态与 ping_results_ 会被 httpd 任务的 ping_json()/ping_start() 并发读写
  // （web 页每 400ms 轮询一次），必须与它们同锁互斥，否则 std::vector 并发
  // push_back/copy 会损坏堆（实测 StoreProhibited 崩溃）。拿不到锁说明端点
  // 正在读，跳过本 tick，下一 tick 重试即可。
  if (xSemaphoreTake(cfg_mutex_, 0) != pdTRUE)
    return;
  ping_step_locked_();
  xSemaphoreGive(cfg_mutex_);
}

void EasyTierComponent::ping_step_locked_() {
  // 回复检测：TCPIP 回调置 ping_got_，与 await 状态无关（await 可能在两次
  // tick 之间已被回调清掉；用外层 if(ping_await_) 判断会漏掉全部成功回复）
  bool got = false;
  int64_t rtt = 0;
  portENTER_CRITICAL(&ping_mux_);
  if (ping_got_) {
    got = true;
    rtt = ping_rtt_us_;
    ping_got_ = false;
    ping_await_ = false;
  }
  portEXIT_CRITICAL(&ping_mux_);

  if (got) {
    ping_ok_++;
    char buf[48];
    snprintf(buf, sizeof(buf), "seq=%u time=%.2f ms", (unsigned) ping_seq_, (double) rtt / 1000.0);
    ping_results_.push_back(buf);
  } else if (ping_await_) {
    // 在等回复：未超时则继续等
    int64_t now = esp_timer_get_time();
    if (now - ping_sent_us_ < (int64_t) kPingTimeoutUs)
      return;
    // 超时前临界区内二次确认（回复可能恰好刚到）
    portENTER_CRITICAL(&ping_mux_);
    if (ping_got_) {
      rtt = ping_rtt_us_;
      ping_got_ = false;
      ping_await_ = false;
      portEXIT_CRITICAL(&ping_mux_);
      ping_ok_++;
      char buf[48];
      snprintf(buf, sizeof(buf), "seq=%u time=%.2f ms", (unsigned) ping_seq_, (double) rtt / 1000.0);
      ping_results_.push_back(buf);
    } else {
      ping_await_ = false;
      portEXIT_CRITICAL(&ping_mux_);
      ping_results_.push_back("seq=" + std::to_string(ping_seq_) + " 超时");
    }
  }
  // 无在途请求（或刚记录完一发）→ 直接进入下一发

  // 收尾
  if (ping_sent_ >= ping_total_) {
    ping_results_.push_back("--- " + std::to_string(ping_ok_) + "/" + std::to_string(ping_total_) +
                            " 收到回复（" + (ping_use_mesh_ ? "经 EasyTier 隧道" : "经 WLAN") +
                            "）---");
    ping_active_ = false;
    ESP_LOGI(TAG, "ping %s 完成: %d/%d", ping_target_str_.c_str(), ping_ok_, ping_total_);
    return;
  }

  // 数据面选择：目标在 EasyTier 子网内 → 绑定虚拟 IP 走隧道；否则不绑源，
  // lwIP 按目的路由走默认网卡（WLAN），可直接 ping 真实局域网/外网。
  // 组网未就绪时也按 WLAN 路径处理（此时 ping 虚拟 IP 会超时，状态卡可见原因）。
  et::Status st;
  bool use_mesh = false;
  ip4_addr_t src{};
  if (started_ && inst_ && inst_->get_status(st) == ESP_OK && st.virtual_ipv4 != 0) {
    uint32_t mask;
    if (st.prefix_len == 0)
      mask = 0;
    else if (st.prefix_len >= 32)
      mask = 0xFFFFFFFFu;
    else
      mask = ~0u << (32 - st.prefix_len);
    const uint32_t dst = lwip_ntohl(ip4_addr_get_u32(&ping_target_));
    use_mesh = ((dst & mask) == (st.virtual_ipv4 & mask));
    if (use_mesh)
      ip4_addr_set_u32(&src, lwip_htonl(st.virtual_ipv4));
  }
  ping_use_mesh_ = use_mesh;

  // 构造 echo request（type=8, code=0, 32 字节 payload）
  ping_sent_++;  // 统计"已尝试"；发送失败也计次，避免无限重试
  uint8_t pkt[8 + 32];
  memset(pkt, 0, sizeof(pkt));
  pkt[0] = 8;
  ping_seq_ = (uint16_t) (ping_seq_ + 1);
  uint16_t ident_h = ping_ident_;
  uint16_t seq_h = ping_seq_;
  uint16_t ident_n = lwip_htons(ident_h);
  uint16_t seq_n = lwip_htons(seq_h);
  memcpy(pkt + 4, &ident_n, 2);
  memcpy(pkt + 6, &seq_n, 2);
  for (size_t i = 8; i < sizeof(pkt); i++)
    pkt[i] = (uint8_t) ('A' + (i - 8) % 26);
  uint16_t csum = lwip_htons(icmp_checksum(pkt, sizeof(pkt)));  // 网络序写入
  memcpy(pkt + 2, &csum, 2);

  // pbuf_alloc 用 PBUF_IP 层：预留 IP 头空间。raw_sendto 出站时 lwIP 会在
  // pbuf 头部前插 20 字节 IP 头（ip4_output_if 的 pbuf_add_header），用 PBUF_RAW
  // 分配没有头空间，每次发送都返回 ERR_BUF——这正是"ping 秒完成秒失败"的根因。
  // lwIP contrib 的 ping.c 同样用 PBUF_IP。
  struct pbuf *p = pbuf_alloc(PBUF_IP, sizeof(pkt), PBUF_RAM);
  if (p == nullptr) {
    ping_results_.push_back("pbuf 分配失败");
    ping_active_ = false;
    return;
  }
  pbuf_take(p, pkt, sizeof(pkt));

  err_t err;
  portENTER_CRITICAL(&ping_mux_);
  ping_await_ = true;
  ping_sent_us_ = esp_timer_get_time();
  ping_ident_net_ = ident_n;
  ping_seq_net_ = seq_n;
  portEXIT_CRITICAL(&ping_mux_);

  // raw API 需在 TCPIP 线程执行：core locking 已启用，直接持锁调用
  LOCK_TCPIP_CORE();
  if (ping_pcb_ == nullptr) {
    ping_pcb_ = raw_new(IP_PROTO_ICMP);
    if (ping_pcb_ != nullptr)
      raw_recv(ping_pcb_, &EasyTierComponent::ping_recv_cb_, this);
  }
  if (ping_pcb_ == nullptr) {
    UNLOCK_TCPIP_CORE();
    pbuf_free(p);
    ping_results_.push_back("raw pcb 创建失败");
    ping_active_ = false;
    return;
  }
  err = ERR_OK;
  ip_addr_t dst_any{};
  ip_addr_copy_from_ip4(dst_any, ping_target_);
  if (use_mesh) {
    // 源绑定 = 路由选择：绑虚拟 IP 即走 EasyTier 隧道
    ip_addr_t src_any{};
    ip_addr_copy_from_ip4(src_any, src);
    if (!ping_bound_ || !ip4_addr_cmp(&ping_bound_ip_, &src)) {
      err = raw_bind(ping_pcb_, &src_any);
      if (err == ERR_OK) {
        ping_bound_ = true;
        ping_bound_ip_ = src;
      }
    }
  } else if (ping_bound_) {
    // 解绑（绑 any）→ 恢复默认路由（WLAN）
    ip_addr_t any{};
    ip_addr_set_any(false, &any);
    err = raw_bind(ping_pcb_, &any);
    if (err == ERR_OK)
      ping_bound_ = false;
  }
  if (err == ERR_OK)
    err = raw_sendto(ping_pcb_, p, &dst_any);
  UNLOCK_TCPIP_CORE();
  pbuf_free(p);

  if (err != ERR_OK) {
    ping_await_ = false;
    ping_results_.push_back("seq=" + std::to_string(seq_h) + " 发送失败(0x" +
                            std::to_string((int) err) + ")");
  } else {
    ESP_LOGD(TAG, "ping %s seq=%u 已发送", ping_target_str_.c_str(), (unsigned) seq_h);
  }
}

// ---------------------------------------------------------------------------
// setup / loop
// ---------------------------------------------------------------------------


void EasyTierComponent::setup() {
  cfg_mutex_ = xSemaphoreCreateMutex();
  ping_mux_ = portMUX_INITIALIZER_UNLOCKED;
  ping_ident_ = (uint16_t) (esp_random() & 0xFFFF);  // 固定会话 ident，避免与其它 ICMP 流量混淆
  if (ping_ident_ == 0)
    ping_ident_ = 1;

  // 配置来源优先级：NVS（web 页面保存过的）> YAML 缺省值
  if (load_config_(cfg_)) {
    cfg_from_nvs_ = true;
    ESP_LOGI(TAG, "使用 NVS 配置（web 页面下发过）");
  } else {
    cfg_ = yaml_cfg_;
    cfg_.valid = !cfg_.network_name.empty();
    if (cfg_.valid)
      ESP_LOGI(TAG, "使用 YAML 缺省配置");
    else
      ESP_LOGW(TAG, "尚未配置组网参数，请在设备 web 页的 EasyTier 面板配置");
  }

  if (cfg_.valid)
    start_instance_();
}

void EasyTierComponent::loop() {
  // ping 诊断状态机（无会话时零开销直通）
  ping_step_();

  // 懒挂载 web 处理器到 ESPHome web_server（与 rs485_bridge 相同的模式）
  if (this->web_handler_ == nullptr) {
    auto *base = web_server_base::global_web_server_base;
    if (base != nullptr) {
      AsyncWebServer *server = base->get_server();
      if (server != nullptr) {
        this->web_handler_ = new EasyTierWebHandler(this);  // NOLINT
        server->addHandler(this->web_handler_);
        ESP_LOGI(TAG, "EasyTier web 端点已挂载（配置面板在设备首页）");
      }
    }
  }

  // web 页面提交的新配置：持锁完成停旧起新（httpd 任务此时会短暂等待）
  // 注意：必须在 !started_ 检查之前 —— 初始无配置、纯 web 下发的场景靠它启动
  if (pending_apply_) {
    if (xSemaphoreTake(cfg_mutex_, 0) != pdTRUE)
      return;
    pending_apply_ = false;
    stop_instance_();
    cfg_ = pending_cfg_;
    start_instance_();
    xSemaphoreGive(cfg_mutex_);
  }

  // 实例未运行：配置存在但此前启动失败时每 30 秒重试；无配置则等待 web 下发
  if (!started_) {
    if (!cfg_.valid)
      return;
    uint32_t now = millis();
    if (now - last_poll_ms_ < 30000)
      return;
    last_poll_ms_ = now;
    start_instance_();
    return;
  }

  // 网络通断驱动 connect()/disconnect()（幂等；WiFi 重连后必须再次 connect）
  bool up = network::is_connected() && enabled_;
  if (up && !connected_) {
    inst_->connect();
    connected_ = true;
    ESP_LOGD(TAG, "underlay 就绪 -> connect()");
  } else if (!up && connected_) {
    inst_->disconnect();
    connected_ = false;
    ESP_LOGD(TAG, "underlay 断开 -> disconnect()");
  }

  // 每 10 秒轮询状态快照并刷新实体
  uint32_t now = millis();
  if (now - last_poll_ms_ < 10000)
    return;
  last_poll_ms_ = now;

  et::Status st;
  if (inst_->get_status(st) != ESP_OK)
    return;
  publish_status_(st);
}

void EasyTierComponent::set_enabled(bool v) {
  enabled_ = v;
  if (!started_)
    return;
  if (v) {
    if (network::is_connected())
      inst_->connect();
  } else {
    inst_->disconnect();
    connected_ = false;
  }
}

void EasyTierComponent::publish_status_(const et::Status &st) {
  ESP_LOGV(TAG, "state=%s ip=%s/%u peer_id=%u direct=%d routes=%d dropped=%llu err=0x%x",
           state_name_(st.state), ip_text(st.virtual_ipv4).c_str(), (unsigned) st.prefix_len,
           (unsigned) st.peer_id, (int) st.direct_peer_count, (int) st.reachable_route_count,
           (unsigned long long) st.dropped_packets, (int) st.last_error);
  if (state_sensor_ != nullptr)
    state_sensor_->publish_state(state_name_(st.state));
  if (virtual_ip_sensor_ != nullptr) {
    std::string ip = ip_text(st.virtual_ipv4);
    if (ip.empty())
      ip = "未分配";
    virtual_ip_sensor_->publish_state(ip);
  }
  if (last_error_sensor_ != nullptr)
    last_error_sensor_->publish_state(error_text_((int) st.last_error));
  if (direct_peers_sensor_ != nullptr)
    direct_peers_sensor_->publish_state((float) st.direct_peer_count);
  if (reachable_routes_sensor_ != nullptr)
    reachable_routes_sensor_->publish_state((float) st.reachable_route_count);
  if (dropped_sensor_ != nullptr)
    dropped_sensor_->publish_state((float) st.dropped_packets);
  if (peer_id_sensor_ != nullptr)
    peer_id_sensor_->publish_state((float) st.peer_id);
  if (ready_sensor_ != nullptr)
    ready_sensor_->publish_state(st.state == et::State::Ready);
  if (routes_sensor_ != nullptr)
    routes_sensor_->publish_state(routes_text());
}

/** @brief 路由明细多行文本："主机名 ip -> via peer_id"；直连显示 "直连"。 */
std::string EasyTierComponent::routes_text() const {
  // 表缓冲用静态区（内部 BSS）：2.8 KiB 不能压在本组件仅 8 KiB 的主任务栈上。
  // easytier 组件为单实例设计；routes_text()（loop 任务）与 status_json()（httpd
  // 任务）各用一份独立缓冲，分别只被各自任务访问，无竞争。
  static et::RouteDetailTable table;  // NOLINT
  table = et::RouteDetailTable{};
  if (!inst_ || inst_->get_route_details(table) != ESP_OK || table.count == 0)
    return have_routes_ever_ ? routes_text_cache_ : "无";
  std::string out;
  for (size_t i = 0; i < table.count; i++) {
    const et::RouteDetail &d = table.entries[i];
    if (i)
      out += "\n";
    out += (d.hostname[0] != '\0') ? std::string(d.hostname) : ("peer " + std::to_string(d.peer_id));
    out += " ";
    out += ip_text(d.ipv4).empty() ? "(未通告)" : ip_text(d.ipv4);
    out += d.next_hop == d.peer_id ? " 直连"
                                   : " 经 " + std::string(d.next_hop_name[0] != '\0'
                                                              ? d.next_hop_name
                                                              : std::to_string(d.next_hop));
  }
  routes_text_cache_ = out;
  have_routes_ever_ = true;
  return out;
}

void EasyTierComponent::dump_config() {
  ESP_LOGCONFIG(TAG, "EasyTier:");
  if (!cfg_.valid) {
    ESP_LOGCONFIG(TAG, "  未配置（web 页面 http://<ip>/easytier/ 下发）");
    return;
  }
  ESP_LOGCONFIG(TAG, "  网络: %s（密钥已隐藏）  来源: %s", cfg_.network_name.c_str(),
                cfg_from_nvs_ ? "NVS/web" : "YAML");
  for (const auto &uri : cfg_.peers)
    ESP_LOGCONFIG(TAG, "  入口: %s", uri.c_str());
  if (!cfg_.ipv4.empty())
    ESP_LOGCONFIG(TAG, "  虚拟地址: %s（静态）", cfg_.ipv4.c_str());
  else if (!cfg_.dhcp_subnet.empty())
    ESP_LOGCONFIG(TAG, "  虚拟地址: dhcp（子网 %s）", cfg_.dhcp_subnet.c_str());
  else
    ESP_LOGCONFIG(TAG, "  虚拟地址: dhcp 自动分配");
  if (!cfg_.instance_name.empty())
    ESP_LOGCONFIG(TAG, "  实例名: %s", cfg_.instance_name.c_str());
  if (!cfg_.hostname.empty())
    ESP_LOGCONFIG(TAG, "  虚拟主机名: %s", cfg_.hostname.c_str());
  if (!cfg_.instance_id.empty())
    ESP_LOGCONFIG(TAG, "  实例 ID: %s（固定）", cfg_.instance_id.c_str());
  ESP_LOGCONFIG(TAG, "  MTU: %u  加密: %s", (unsigned) cfg_.mtu, cfg_.encryption ? "on" : "off");
}

// ---------------------------------------------------------------------------
// web 配置接口（httpd 任务调用）
// ---------------------------------------------------------------------------

std::string EasyTierComponent::config_json() const {
  // 拷贝当前配置（持锁），JSON 拼装放锁外
  EtConfig copy;
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
    copy = cfg_;
    xSemaphoreGive(cfg_mutex_);
  }
  std::string out = "{";
  out += "\"configured\":" + std::string(copy.valid ? "true" : "false");
  out += ",\"network_name\":\"" + json_escape(copy.network_name) + "\"";
  out += ",\"network_secret\":\"" + json_escape(copy.network_secret) + "\"";
  out += ",\"peers\":[";
  for (size_t i = 0; i < copy.peers.size(); i++) {
    if (i)
      out += ',';
    out += "\"" + json_escape(copy.peers[i]) + "\"";
  }
  out += "]";
  out += ",\"ipv4\":\"" + json_escape(copy.ipv4) + "\"";
  out += ",\"instance_name\":\"" + json_escape(copy.instance_name) + "\"";
  out += ",\"instance_id\":\"" + json_escape(copy.instance_id) + "\"";
  out += ",\"dhcp\":" + std::string(copy.dhcp ? "true" : "false");
  out += ",\"dhcp_subnet\":\"" + json_escape(copy.dhcp_subnet) + "\"";
  out += ",\"mtu\":" + std::to_string(copy.mtu);
  out += ",\"encryption\":" + std::string(copy.encryption ? "true" : "false");
  out += "}";
  return out;
}

std::string EasyTierComponent::status_json() const {
  // 快照（持锁），JSON 拼装放锁外
  et::Status st;
  bool have = false;
  bool en = enabled_;
  bool configured = false;
  bool from_nvs = false;
  // 生效设置（上游 get_config_info：反映 TOML 应用缺省值后的最终取值）
  et::Settings settings{};
  bool have_settings = false;
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
    configured = cfg_.valid;
    from_nvs = cfg_from_nvs_;
    if (started_ && inst_) {
      have = inst_->get_status(st) == ESP_OK;
      settings = inst_->get_config_info();
      have_settings = true;
    }
    en = enabled_;
    xSemaphoreGive(cfg_mutex_);
  }
  std::string state = have ? state_name_(st.state) : (configured ? "Stopped" : "Unconfigured");
  std::string ip = have ? ip_text(st.virtual_ipv4) : "";
  uint32_t peer_id = have ? st.peer_id : 0;
  int direct = have ? (int) st.direct_peer_count : 0;
  int routes = have ? (int) st.reachable_route_count : 0;
  uint64_t dropped = have ? st.dropped_packets : 0;
  int last_err = have ? (int) st.last_error : 0;
  // 路由明细（get_route_details 自旋锁保护，任意任务可调）
  // 静态缓冲：2.8 KiB 不放在 httpd 任务栈上；本任务独用，与 routes_text_ 的
  // 缓冲相互独立（见 routes_text() 内说明）。
  static et::RouteDetailTable details;  // NOLINT
  details = et::RouteDetailTable{};
  bool have_routes = started_ && inst_ && inst_->get_route_details(details) == ESP_OK;
  std::string out = "{";
  out += "\"state\":\"" + state + "\"";
  out += ",\"virtual_ip\":\"" + json_escape(ip) + "\"";
  out += ",\"peer_id\":" + std::to_string(peer_id);
  out += ",\"direct_peers\":" + std::to_string(direct);
  out += ",\"reachable_routes\":" + std::to_string(routes);
  out += ",\"dropped\":" + std::to_string(dropped);
  out += ",\"last_error\":" + std::to_string(last_err);
  out += ",\"last_error_text\":\"" + json_escape(error_text_(last_err)) + "\"";
  out += ",\"routes\":[";
  if (have_routes) {
    for (size_t i = 0; i < details.count; i++) {
      const et::RouteDetail &d = details.entries[i];
      if (i)
        out += ",";
      out += "{\"peer_id\":" + std::to_string(d.peer_id);
      out += ",\"ip\":\"" + json_escape(ip_text(d.ipv4)) + "\"";
      out += ",\"prefix\":" + std::to_string((unsigned) d.prefix_len);
      out += ",\"next_hop\":" + std::to_string(d.next_hop);
      out += ",\"next_hop_name\":\"" + json_escape(d.next_hop_name) + "\"";
      out += ",\"hostname\":\"" + json_escape(d.hostname) + "\"}";
    }
  }
  out += "]";
  out += ",\"enabled\":" + std::string(en ? "true" : "false");
  out += ",\"configured\":" + std::string(configured ? "true" : "false");
  out += ",\"config_source\":\"" + std::string(configured ? (from_nvs ? "NVS/web" : "YAML") : "未配置") + "\"";
  if (have_settings) {
    // 生效配置（含上游补齐的缺省值），便于核对实际参数
    std::string peers;
    for (size_t i = 0; i < settings.peers.size(); i++) {
      if (i)
        peers += ", ";
      peers += "tcp://" + settings.peers[i].host + ":" + std::to_string(settings.peers[i].port);
    }
    out += ",\"effective\":{";
    out += "\"instance_name\":\"" + json_escape(settings.instance_name) + "\"";
    out += ",\"hostname\":\"" + json_escape(settings.hostname) + "\"";
    out += ",\"network_name\":\"" + json_escape(settings.network_name) + "\"";
    out += ",\"peers\":\"" + json_escape(peers) + "\"";
    out += ",\"ipv4\":\"" + json_escape(settings.has_static_ipv4 ? ip_text(settings.static_ipv4) +
                                                                      "/" + std::to_string(settings.static_prefix)
                                                                 : std::string()) + "\"";
    out += ",\"dhcp\":" + std::string(settings.dhcp ? "true" : "false");
    out += ",\"mtu\":" + std::to_string(settings.mtu);
    out += ",\"encryption\":" + std::string(settings.enable_encryption ? "true" : "false");
    out += "}";
  }
  out += "}";
  return out;
}

// 校验 "a.b.c.d[/prefix]"（严格点分十进制 + 十进制前缀）。
// require_prefix: dhcp 子网模式必须带前缀且 ≤30；静态地址前缀可选且 ≤32。
// 返回错误信息，空串 = 合法。
static std::string validate_cidr(const std::string &text, bool require_prefix, int max_prefix) {
  int dots = 0, parts[4] = {0}, idx = 0, prefix = 0;
  bool has_prefix = false;
  for (char c : text) {
    if (c == '.') {
      if (++dots > 3 || idx > 3)
        return "格式非法";
      idx++;
    } else if (c >= '0' && c <= '9') {
      if (has_prefix) {
        prefix = prefix * 10 + (c - '0');
      } else {
        parts[idx] = parts[idx] * 10 + (c - '0');
        if (parts[idx] > 255)
          return "八位组越界";
      }
    } else if (c == '/') {
      if (idx != 3)
        return "格式非法";
      has_prefix = true;
      prefix = 0;
    } else {
      return "格式非法";
    }
  }
  if (dots != 3 || idx != 3)
    return "格式非法";
  if (require_prefix && !has_prefix)
    return "需要带 /前缀（如 10.126.126.0/24）";
  if (has_prefix && prefix > max_prefix)
    return "前缀需在 0-" + std::to_string(max_prefix);
  return "";
}

// 校验 UUID 文本：忽略连字符，恰好 32 个十六进制位（与上游 parse_uuid_text 一致）
static std::string validate_uuid(const std::string &text) {
  int hex = 0;
  for (char c : text) {
    if (c == '-')
      continue;
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!ok)
      return "instance_id 需为 UUID（仅十六进制位与连字符）";
    hex++;
  }
  if (hex != 32)
    return "instance_id 需为 UUID（32 个十六进制位）";
  return "";
}

std::string EasyTierComponent::submit_config(const EtConfig &cfg) {
  if (cfg.network_name.empty())
    return "network_name 不能为空";
  if (cfg.peers.empty())
    return "至少需要 1 个入口节点";
  if (cfg.mtu < 576 || cfg.mtu > 1380)
    return "MTU 需在 576-1380";
  for (const auto &uri : cfg.peers) {
    if (uri.rfind("tcp://", 0) != 0)
      return "入口仅支持 tcp:// 前缀: " + uri;
  }
  if (!cfg.ipv4.empty()) {
    std::string err = validate_cidr(cfg.ipv4, /*require_prefix=*/false, 32);
    if (!err.empty())
      return "ipv4 " + err;
  }
  if (!cfg.dhcp_subnet.empty()) {
    // 上游 map_dhcp：dhcp 子网前缀必须在 0..30
    std::string err = validate_cidr(cfg.dhcp_subnet, /*require_prefix=*/true, 30);
    if (!err.empty())
      return "dhcp 子网 " + err;
  }
  if (!cfg.instance_id.empty()) {
    std::string err = validate_uuid(cfg.instance_id);
    if (!err.empty())
      return err;
  }

  if (!save_config_(cfg))
    return "NVS 写入失败";
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) != pdTRUE)
    return "busy";
  pending_cfg_ = cfg;
  pending_apply_ = true;
  xSemaphoreGive(cfg_mutex_);
  return "";
}

std::string EasyTierComponent::current_secret() const {
  std::string secret;
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
    secret = cfg_.network_secret;
    xSemaphoreGive(cfg_mutex_);
  }
  return secret;
}

std::string EasyTierComponent::reset_config() {
  // 删除 NVS 配置，回到 YAML 缺省（YAML 也没有则停机等待 web 下发）
  nvs_handle_t handle;
  esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &handle);
  if (err == ESP_OK) {
    nvs_erase_key(handle, "cfg");  // 不存在也算成功
    err = nvs_commit(handle);
    nvs_close(handle);
  }
  if (err != ESP_OK)
    return "NVS 清除失败";
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) != pdTRUE)
    return "busy";
  pending_cfg_ = yaml_cfg_;
  pending_cfg_.valid = !pending_cfg_.network_name.empty();
  pending_apply_ = true;
  xSemaphoreGive(cfg_mutex_);
  return "";
}

std::string EasyTierComponent::restart_mesh() {
  if (xSemaphoreTake(cfg_mutex_, pdMS_TO_TICKS(100)) != pdTRUE)
    return "busy";
  if (!cfg_.valid) {
    xSemaphoreGive(cfg_mutex_);
    return "尚未配置";
  }
  pending_cfg_ = cfg_;
  pending_apply_ = true;
  xSemaphoreGive(cfg_mutex_);
  return "";
}

// ---- switch / button 实体 ----
void EasyTierSwitch::write_state(bool state) {
  this->parent_->set_enabled(state);
  this->publish_state(state);
}

void EasyTierRestartButton::press_action() {
  this->parent_->restart_mesh();
}

}  // namespace esphome::easytier
