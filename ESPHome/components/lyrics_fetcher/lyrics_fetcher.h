#pragma once

#include "esphome/core/component.h"
#include "esphome/core/automation.h"
#include "esphome/core/helpers.h"

#ifdef USE_ESP32

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <cmath>
#include <cstdint>
#include <string>

namespace esphome {
namespace lyrics_fetcher {

/// Fetches a URL with esp_http_client on its own FreeRTOS task, then selects
/// the best matching synced-lyrics entry and fires on_result on the main loop.
///
/// Memory model (why this is not a plain std::string pipeline): this build has
/// CONFIG_SPIRAM_USE_MALLOC off, so operator new can only draw from the few
/// hundred KB of internal RAM that WiFi, LVGL and the audio pipelines leave
/// behind - and exceptions are disabled, so a failed operator new abort()s the
/// device (seen as "abort() ... __cxa_allocate_exception" after std::bad_alloc).
/// The 64 KB lrclib search body therefore never leaves the component: it is
/// read straight into a PSRAM buffer (heap_caps_malloc), the winning
/// syncedLyrics string is unescaped in place into a second PSRAM buffer, and
/// the only heap allocation left for the user lambda is one LRC-sized copy.
class LyricsFetcher : public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

  /// Queue a fetch (non-blocking; replaces any queued request).
  void request(const std::string &url);

  /// Expected track duration in ms, used to pick the version that matches the
  /// playing track. Called from the main loop only, same thread as loop().
  void set_track_duration_ms(float ms) {
    if (!std::isnan(ms) && ms > 0.0f)
      this->track_duration_ms_ = (uint32_t) ms;
  }

  void set_result_trigger(Trigger<> *trig) { this->result_trigger_ = trig; }
  void set_error_trigger(Trigger<std::string> *trig) { this->error_trigger_ = trig; }

  /// Selected lyrics, valid until the next selection replaces it. PSRAM-backed;
  /// consume it in the on_result automation (which runs synchronously from
  /// loop()) before any later fetch completes.
  const char *result_data() const { return this->result_buf_; }
  uint32_t result_size() const { return this->result_size_; }

 protected:
  static void task_trampoline_(void *arg);
  void task_loop_();
  uint32_t select_best_lrc_();

  QueueHandle_t req_queue_{nullptr};
  SemaphoreHandle_t result_mutex_{nullptr};
  TaskHandle_t task_{nullptr};

  // PSRAM, allocated once in setup()
  char *body_buf_{nullptr};
  char *result_buf_{nullptr};

  // written by task under mutex, consumed on main loop
  uint32_t body_len_{0};
  bool fetch_ok_{false};
  bool fetch_truncated_{false};
  bool fetch_done_{false};
  std::string pending_error_;

  // selection result (main loop only)
  uint32_t result_size_{0};
  uint32_t track_duration_ms_{0};

  Trigger<> *result_trigger_{nullptr};
  Trigger<std::string> *error_trigger_{nullptr};
};

template<typename... Ts> class RequestAction : public Action<Ts...> {
 public:
  explicit RequestAction(LyricsFetcher *parent) : parent_(parent) {}
  TEMPLATABLE_VALUE(std::string, url)
  void play(const Ts &...x) override { this->parent_->request(this->url_.value(x...)); }

 protected:
  LyricsFetcher *parent_;
};

class ResultTrigger : public Trigger<> {};
class ErrorTrigger : public Trigger<std::string> {};

}  // namespace lyrics_fetcher
}  // namespace esphome

#endif  // USE_ESP32
