#include "lyrics_fetcher.h"

#ifdef USE_ESP32

#include "esphome/core/log.h"

#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>

#include <cstdlib>
#include <cstring>

namespace esphome {
namespace lyrics_fetcher {

static const char *const TAG = "lyrics_fetcher";
static constexpr size_t URL_BUF_SIZE = 512;
static constexpr size_t BODY_MAX_BYTES = 64 * 1024;  // lrclib search response, PSRAM
static constexpr size_t LRC_MAX_BYTES = 32 * 1024;   // unescaped winning LRC, PSRAM
static constexpr int FETCH_TIMEOUT_MS = 10000;

// ---------------------------------------------------------------------------
// Minimal in-place JSON scanning helpers. They never allocate and never copy:
// string values are reported as [begin, end) pointers into the source buffer.
// ---------------------------------------------------------------------------

static void json_skip_ws_(const char *s, size_t len, size_t &i) {
  while (i < len && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
    i++;
}

static bool json_skip_string_(const char *s, size_t len, size_t &i, const char **begin, const char **end) {
  if (i >= len || s[i] != '"')
    return false;
  i++;
  const char *content = s + i;
  while (i < len) {
    char c = s[i];
    if (c == '\\') {
      i += 2;  // an escaped char is never the closing quote
      continue;
    }
    if (c == '"') {
      if (begin != nullptr)
        *begin = content;
      if (end != nullptr)
        *end = s + i;
      i++;
      return true;
    }
    i++;
  }
  return false;
}

static bool json_skip_number_(const char *s, size_t len, size_t &i) {
  size_t start = i;
  while (i < len) {
    char c = s[i];
    bool num_char = (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E';
    if (!num_char)
      break;
    i++;
  }
  return i > start;
}

// Skips one JSON value. For strings, optionally reports the content range.
static bool json_skip_value_(const char *s, size_t len, size_t &i, const char **str_begin = nullptr,
                             const char **str_end = nullptr) {
  json_skip_ws_(s, len, i);
  if (i >= len)
    return false;
  char c = s[i];
  if (c == '"')
    return json_skip_string_(s, len, i, str_begin, str_end);
  if (c == '{' || c == '[') {
    int depth = 0;
    while (i < len) {
      char d = s[i];
      if (d == '"') {
        if (!json_skip_string_(s, len, i, nullptr, nullptr))
          return false;
        continue;
      }
      if (d == '{' || d == '[') {
        depth++;
        i++;
        continue;
      }
      if (d == '}' || d == ']') {
        depth--;
        i++;
        if (depth == 0)
          return true;
        continue;
      }
      i++;
    }
    return false;
  }
  if (c == 't' && len - i >= 4 && memcmp(s + i, "true", 4) == 0) {
    i += 4;
    return true;
  }
  if (c == 'f' && len - i >= 5 && memcmp(s + i, "false", 5) == 0) {
    i += 5;
    return true;
  }
  if (c == 'n' && len - i >= 4 && memcmp(s + i, "null", 4) == 0) {
    i += 4;
    return true;
  }
  return json_skip_number_(s, len, i);
}

static bool json_hex4_(const char *p, unsigned &code) {
  code = 0;
  for (int k = 0; k < 4; k++) {
    char h = p[k];
    code <<= 4;
    if (h >= '0' && h <= '9') {
      code |= (unsigned) (h - '0');
    } else if (h >= 'a' && h <= 'f') {
      code |= (unsigned) (h - 'a' + 10);
    } else if (h >= 'A' && h <= 'F') {
      code |= (unsigned) (h - 'A' + 10);
    } else {
      return false;
    }
  }
  return true;
}

void LyricsFetcher::setup() {
  this->req_queue_ = xQueueCreate(2, URL_BUF_SIZE);
  this->result_mutex_ = xSemaphoreCreateMutex();
  if (this->req_queue_ == nullptr || this->result_mutex_ == nullptr) {
    ESP_LOGE(TAG, "queue/mutex alloc failed");
    this->mark_failed();
    return;
  }

  // The body and result buffers live in PSRAM: with CONFIG_SPIRAM_USE_MALLOC
  // off, std::string can never touch PSRAM and the internal heap cannot absorb
  // the old 64 KB body copies (that was the std::bad_alloc abort).
  this->body_buf_ = static_cast<char *>(heap_caps_malloc(BODY_MAX_BYTES, MALLOC_CAP_SPIRAM));
  this->result_buf_ = static_cast<char *>(heap_caps_malloc(LRC_MAX_BYTES, MALLOC_CAP_SPIRAM));
  if (this->body_buf_ == nullptr || this->result_buf_ == nullptr) {
    ESP_LOGE(TAG, "psram buffers alloc failed, lyrics fetcher disabled");
    this->mark_failed();
    return;
  }

  // Low priority: lyrics are never worth preempting audio/display tasks.
  if (xTaskCreate(LyricsFetcher::task_trampoline_, "lyrics_fetch", 8192, this, 1, &this->task_) != pdPASS) {
    ESP_LOGE(TAG, "task create failed");
    this->mark_failed();
    return;
  }
  ESP_LOGI(TAG, "Lyrics fetcher ready (PSRAM buffers: %u KB body, %u KB result)", BODY_MAX_BYTES / 1024,
           LRC_MAX_BYTES / 1024);
}

void LyricsFetcher::request(const std::string &url) {
  if (this->req_queue_ == nullptr)
    return;
  if (url.size() >= URL_BUF_SIZE) {
    ESP_LOGW(TAG, "url too long (%u), dropped", static_cast<unsigned>(url.size()));
    return;
  }
  char buf[URL_BUF_SIZE];
  std::strncpy(buf, url.c_str(), URL_BUF_SIZE - 1);
  buf[URL_BUF_SIZE - 1] = '\0';
  // Drop any queued request; only the latest matters.
  xQueueReset(this->req_queue_);
  if (xQueueSend(this->req_queue_, buf, 0) != pdTRUE) {
    ESP_LOGW(TAG, "request queue full, dropped");
  }
}

void LyricsFetcher::task_trampoline_(void *arg) {
  static_cast<LyricsFetcher *>(arg)->task_loop_();
}

void LyricsFetcher::task_loop_() {
  char url[URL_BUF_SIZE];
  for (;;) {
    if (xQueueReceive(this->req_queue_, url, portMAX_DELAY) != pdTRUE)
      continue;

    ESP_LOGD(TAG, "fetch: %s", url);

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = FETCH_TIMEOUT_MS;
    cfg.buffer_size = 4096;
    cfg.keep_alive_enable = false;
    // Verify the server cert against the ESP-IDF certificate bundle. Without
    // this, esp_http_client cannot complete the TLS handshake against
    // https://lrclib.net and every request fails with "connect failed".
    cfg.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
      if (xSemaphoreTake(this->result_mutex_, portMAX_DELAY) == pdTRUE) {
        this->fetch_ok_ = false;
        this->fetch_truncated_ = false;
        this->body_len_ = 0;
        this->fetch_done_ = true;
        this->pending_error_ = "init failed";
        xSemaphoreGive(this->result_mutex_);
      }
      continue;
    }

    bool ok = false;
    bool truncated = false;
    char err[64] = "empty body";
    uint32_t len = 0;

    if (esp_http_client_open(client, 0) == ESP_OK) {
      esp_http_client_fetch_headers(client);
      int status = esp_http_client_get_status_code(client);
      if (status == 200) {
        int n;
        while ((n = esp_http_client_read(client, this->body_buf_ + len, BODY_MAX_BYTES - 1 - len)) > 0) {
          len += static_cast<uint32_t>(n);
          if (len >= BODY_MAX_BYTES - 1) {
            // Response larger than the buffer: keep what arrived and scan it
            // anyway. The trailing (partial) object simply fails to parse.
            truncated = true;
            break;
          }
        }
        this->body_buf_[len] = '\0';
        if (len > 0)
          ok = true;
      } else {
        snprintf(err, sizeof(err), "http status %d", status);
      }
      esp_http_client_close(client);
    } else {
      std::strncpy(err, "connect failed", sizeof(err) - 1);
      err[sizeof(err) - 1] = '\0';
      esp_http_client_cleanup(client);
    }

    if (xSemaphoreTake(this->result_mutex_, portMAX_DELAY) == pdTRUE) {
      this->body_len_ = ok ? len : 0;
      this->fetch_ok_ = ok;
      this->fetch_truncated_ = truncated;
      this->fetch_done_ = true;
      if (!ok)
        this->pending_error_ = err;
      xSemaphoreGive(this->result_mutex_);
    }
  }
}

void LyricsFetcher::loop() {
  if (this->result_mutex_ == nullptr || this->body_buf_ == nullptr || this->result_buf_ == nullptr)
    return;

  bool done = false;
  bool ok = false;
  bool truncated = false;
  std::string err;
  if (xSemaphoreTake(this->result_mutex_, 0) == pdTRUE) {
    done = this->fetch_done_;
    if (done) {
      ok = this->fetch_ok_;
      truncated = this->fetch_truncated_;
      this->fetch_done_ = false;
      if (!ok) {
        err = this->pending_error_;
        this->pending_error_.clear();
      }
    }
    xSemaphoreGive(this->result_mutex_);
  }
  if (!done)
    return;

  if (!ok) {
    if (this->error_trigger_ != nullptr)
      this->error_trigger_->trigger(err);
    return;
  }
  if (truncated)
    ESP_LOGW(TAG, "response truncated at %u KB, scanning what arrived", (unsigned) (BODY_MAX_BYTES / 1024));

  // Select + unescape on the main loop, but with zero heap allocations: the
  // scan walks the PSRAM body in place and writes the winner into the PSRAM
  // result buffer. The only allocation left happens in the user's on_result
  // lambda (one LRC-sized copy into the lyrics_raw_lrc global).
  uint32_t size = this->select_best_lrc_();
  if (size == 0) {
    ESP_LOGW(TAG, "no synced lyrics in lrclib response");
    return;
  }
  this->result_size_ = size;
  ESP_LOGI(TAG, "lyrics selected (%u bytes)", (unsigned) size);
  if (this->result_trigger_ != nullptr)
    this->result_trigger_->trigger();
}

uint32_t LyricsFetcher::select_best_lrc_() {
  const char *s = this->body_buf_;
  size_t len = this->body_len_;
  size_t i = 0;

  const char *best_begin = nullptr;
  const char *best_end = nullptr;
  float best_delta = 0.0f;
  bool best_valid = false;

  json_skip_ws_(s, len, i);
  if (i >= len || s[i] != '[')
    return 0;
  i++;

  for (;;) {
    json_skip_ws_(s, len, i);
    if (i >= len)
      break;  // truncated stream: use what we collected so far
    if (s[i] != '{')
      break;
    i++;

    float duration = -1.0f;
    const char *synced_begin = nullptr;
    const char *synced_end = nullptr;
    bool has_synced = false;
    bool obj_ok = true;

    // Object members
    while (true) {
      json_skip_ws_(s, len, i);
      if (i >= len) {
        obj_ok = false;
        break;
      }
      if (s[i] == '}') {
        i++;
        break;
      }
      if (s[i] != '"') {
        obj_ok = false;
        break;
      }
      const char *name_begin = nullptr;
      const char *name_end = nullptr;
      if (!json_skip_string_(s, len, i, &name_begin, &name_end)) {
        obj_ok = false;
        break;
      }
      json_skip_ws_(s, len, i);
      if (i >= len || s[i] != ':') {
        obj_ok = false;
        break;
      }
      i++;
      size_t name_len = (size_t) (name_end - name_begin);
      if (name_len == 8 && memcmp(name_begin, "duration", 8) == 0) {
        json_skip_ws_(s, len, i);
        if (i < len && (s[i] == '-' || s[i] == '+' || (s[i] >= '0' && s[i] <= '9'))) {
          size_t ns = i;
          if (!json_skip_number_(s, len, i)) {
            obj_ok = false;
            break;
          }
          duration = strtof(s + ns, nullptr);
        } else if (!json_skip_value_(s, len, i)) {
          obj_ok = false;
          break;
        }
      } else if (name_len == 12 && memcmp(name_begin, "syncedLyrics", 12) == 0) {
        json_skip_ws_(s, len, i);
        if (i < len && s[i] == '"') {
          if (!json_skip_string_(s, len, i, &synced_begin, &synced_end)) {
            obj_ok = false;
            break;
          }
          has_synced = synced_end > synced_begin;  // empty string counts as none
        } else if (!json_skip_value_(s, len, i)) {
          obj_ok = false;
          break;
        }
      } else if (!json_skip_value_(s, len, i)) {
        obj_ok = false;
        break;
      }

      json_skip_ws_(s, len, i);
      if (i >= len) {
        obj_ok = false;
        break;
      }
      if (s[i] == ',') {
        i++;
        continue;
      }
      if (s[i] == '}') {
        i++;
        break;
      }
      obj_ok = false;
      break;
    }

    if (has_synced) {
      float delta = 1e8f;  // unknown duration: loses against any duration match
      if (duration > 0) {
        delta = this->track_duration_ms_ > 0
                    ? fabsf(duration * 1000.0f - (float) this->track_duration_ms_)
                    : 0.0f;
      }
      if (!best_valid || delta < best_delta) {
        best_valid = true;
        best_delta = delta;
        best_begin = synced_begin;
        best_end = synced_end;
      }
    }

    if (!obj_ok)
      break;  // truncated / malformed: stop scanning, keep the best so far

    json_skip_ws_(s, len, i);
    if (i < len && s[i] == ',') {
      i++;
      continue;
    }
    break;
  }

  if (!best_valid)
    return 0;

  // Unescape the winner into the PSRAM result buffer (bounds-checked).
  size_t out = 0;
  for (const char *p = best_begin; p < best_end && out < LRC_MAX_BYTES - 5; p++) {
    char c = *p;
    if (c != '\\') {
      this->result_buf_[out++] = c;
      continue;
    }
    p++;
    if (p >= best_end)
      break;
    char e = *p;
    switch (e) {
      case '"':
        this->result_buf_[out++] = '"';
        break;
      case '\\':
        this->result_buf_[out++] = '\\';
        break;
      case '/':
        this->result_buf_[out++] = '/';
        break;
      case 'b':
        this->result_buf_[out++] = '\b';
        break;
      case 'f':
        this->result_buf_[out++] = '\f';
        break;
      case 'n':
        this->result_buf_[out++] = '\n';
        break;
      case 'r':
        this->result_buf_[out++] = '\r';
        break;
      case 't':
        this->result_buf_[out++] = '\t';
        break;
      case 'u': {
        if (best_end - p < 5)
          break;
        unsigned code = 0;
        if (!json_hex4_(p + 1, code))
          break;
        p += 4;
        uint32_t cp = code;
        // Surrogate pair
        if (code >= 0xD800 && code <= 0xDBFF && best_end - p >= 7 && p[1] == '\\' && p[2] == 'u') {
          unsigned low = 0;
          if (json_hex4_(p + 3, low) && low >= 0xDC00 && low <= 0xDFFF) {
            cp = 0x10000u + (((uint32_t) code - 0xD800u) << 10) + ((uint32_t) low - 0xDC00u);
            p += 6;
          }
        }
        char utf8[4];
        uint8_t n = 0;
        if (cp < 0x80) {
          utf8[n++] = (char) cp;
        } else if (cp < 0x800) {
          utf8[n++] = (char) (0xC0 | (cp >> 6));
          utf8[n++] = (char) (0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
          utf8[n++] = (char) (0xE0 | (cp >> 12));
          utf8[n++] = (char) (0x80 | ((cp >> 6) & 0x3F));
          utf8[n++] = (char) (0x80 | (cp & 0x3F));
        } else {
          utf8[n++] = (char) (0xF0 | (cp >> 18));
          utf8[n++] = (char) (0x80 | ((cp >> 12) & 0x3F));
          utf8[n++] = (char) (0x80 | ((cp >> 6) & 0x3F));
          utf8[n++] = (char) (0x80 | (cp & 0x3F));
        }
        for (uint8_t k = 0; k < n; k++) {
          if (out >= LRC_MAX_BYTES - 1)
            break;
          this->result_buf_[out++] = utf8[k];
        }
        break;
      }
      default:
        this->result_buf_[out++] = e;  // lenient: keep unknown escapes verbatim
        break;
    }
  }
  this->result_buf_[out] = '\0';
  return (uint32_t) out;
}

void LyricsFetcher::dump_config() {
  ESP_LOGCONFIG(TAG, "Lyrics Fetcher: task-based fetch, PSRAM buffers, in-place selection");
}

}  // namespace lyrics_fetcher
}  // namespace esphome

#endif  // USE_ESP32
