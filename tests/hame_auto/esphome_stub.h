#pragma once
// As much of ESPHome as hame_auto.cpp uses, for lifecycle_test.cpp.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace stub {
inline uint32_t now_ms = 0;
inline bool rebooted = false;
inline bool flash_works = true;
inline std::map<uint32_t, std::vector<uint8_t>> flash;
}  // namespace stub

namespace esphome {
inline uint32_t millis() { return stub::now_ms; }
template<class T> using optional = std::optional<T>;

inline uint32_t fnv1_hash(const char *s) {
  uint32_t h = 2166136261UL;
  for (; *s != '\0'; s++)
    h = (h * 16777619UL) ^ static_cast<uint8_t>(*s);
  return h;
}

struct ESPPreferenceObject {
  uint32_t key{0};
  template<class T> bool save(const T *t) {
    const auto *p = reinterpret_cast<const uint8_t *>(t);
    if (stub::flash_works)
      stub::flash[key].assign(p, p + sizeof(T));
    return true;  // as on the module: a failure shows only when reading back
  }
  template<class T> bool load(T *t) {
    const auto it = stub::flash.find(key);
    if (it == stub::flash.end() || it->second.size() != sizeof(T))
      return false;
    memcpy(t, it->second.data(), sizeof(T));
    return true;
  }
};
struct ESPPreferences {
  template<class T> ESPPreferenceObject make_preference(uint32_t key, bool) { return {key}; }
  bool sync() { return true; }
};
inline ESPPreferences preferences_;
inline ESPPreferences *global_preferences = &preferences_;

struct Application {
  void safe_reboot() { stub::rebooted = true; }
};
inline Application App;

namespace setup_priority {
constexpr float DATA = 600;
}
struct Component {
  virtual ~Component() = default;
  virtual void setup() {}
  virtual void loop() {}
  virtual void dump_config() {}
  virtual float get_setup_priority() const { return 0; }
};

struct EntityBase {
  std::string name;
  struct {
    bool internal{false};
    bool has_state{false};
  } flags_;
  bool has_state() const { return flags_.has_state; }
  void configure_entity_(const char *n, uint32_t, uint32_t) { name = n; }
};

struct ESPTime {
  int year, month, day_of_month, hour, minute, second;
  bool is_valid() const { return true; }
  static ESPTime from_epoch_local(time_t) { return {2026, 1, 1, 0, 0, 0}; }
  static int timezone_offset() { return 0; }
};
template<class T> struct FixedVector : std::vector<T> {
  void init(size_t) {}
};

#define STUB_STATE(type) \
  type state{}; \
  void publish_state(const type &s) { \
    this->state = s; \
    this->flags_.has_state = true; \
  }
namespace sensor {
enum StateClass : uint8_t {};
struct Sensor : EntityBase {
  STUB_STATE(float)
  void set_accuracy_decimals(int8_t) {}
  void set_state_class(StateClass) {}
};
}  // namespace sensor
namespace binary_sensor {
struct BinarySensor : EntityBase {
  STUB_STATE(bool)
};
}  // namespace binary_sensor
namespace text_sensor {
struct TextSensor : EntityBase {
  STUB_STATE(std::string)
};
}  // namespace text_sensor
namespace number {
struct NumberRange {
  float min, max, step;
};
struct Number : EntityBase {
  STUB_STATE(float)
  struct {
    void set_range(const NumberRange *) {}
  } traits;
  virtual void control(float value) = 0;
};
}  // namespace number
namespace select {
struct Select : EntityBase {
  struct {
    std::vector<const char *> options;
    void set_options(const FixedVector<const char *> &v) { options = v; }
  } traits;
  optional<size_t> active;
  optional<size_t> active_index() { return this->active; }
  optional<size_t> index_of(const std::string &s) {
    for (size_t i = 0; i < this->traits.options.size(); i++) {
      if (s == this->traits.options[i])
        return i;
    }
    return {};
  }
  const char *option_at(size_t i) { return this->traits.options[i]; }
  void publish_state(size_t i) {
    this->active = i;
    this->flags_.has_state = true;
  }
  virtual void control(size_t index) = 0;
};
}  // namespace select
namespace switch_ {
struct Switch : EntityBase {
  STUB_STATE(bool)
  virtual void write_state(bool state) = 0;
};
}  // namespace switch_
namespace text {
struct Text : EntityBase {
  STUB_STATE(std::string)
  struct {
    void set_min_length(int) {}
    void set_max_length(int) {}
    void set_pattern(const char *) {}
  } traits;
  virtual void control(const std::string &value) = 0;
};
}  // namespace text
namespace button {
struct Button : EntityBase {
  virtual void press_action() = 0;
};
}  // namespace button

namespace hame_at {
/// The device side: what it subscribed to, and what it was sent.
struct HameAtComponent {
  std::vector<std::string> topics;
  std::vector<std::string> sent;
  std::function<void(const std::string &, const std::string &)> on_publish;
  std::function<void(uint16_t, const std::vector<uint8_t> &)> on_ble_write;
  void add_on_mcu_publish_callback(decltype(on_publish) &&cb) { on_publish = cb; }
  void add_on_ble_write_callback(decltype(on_ble_write) &&cb) { on_ble_write = cb; }
  const std::vector<std::string> &mcu_topics() const { return topics; }
  bool phone{false};
  bool ble_session() const { return phone; }
  bool mcu_ready() const { return !topics.empty(); }
  bool send_to_mcu(const std::string &payload) {
    sent.push_back(payload);
    return true;
  }
};
}  // namespace hame_at
}  // namespace esphome

#define ESP_LOGD(tag, ...) (void) tag
#define ESP_LOGI(tag, ...) (printf(__VA_ARGS__), printf("\n"), (void) tag)
#define ESP_LOGW ESP_LOGI
#define ESP_LOGE ESP_LOGI
#define ESP_LOGCONFIG ESP_LOGD
