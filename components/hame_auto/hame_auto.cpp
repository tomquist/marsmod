#include "hame_auto.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/time.h"

namespace esphome::hame_auto {

static const char *const TAG = "hame_auto";

HameAuto *HameAuto::global = nullptr;  // NOLINT

// At least one, so that the arrays exist; the counts come from the tables.
AutoSensor SENSORS[HAME_AUTO_SENSOR_COUNT + 1];                       // NOLINT
AutoBinarySensor BINARY_SENSORS[HAME_AUTO_BINARY_SENSOR_COUNT + 1];   // NOLINT
AutoTextSensor TEXT_SENSORS[HAME_AUTO_TEXT_SENSOR_COUNT + 1];         // NOLINT
AutoNumber NUMBERS[HAME_AUTO_NUMBER_COUNT + 1];                       // NOLINT
AutoSelect SELECTS[HAME_AUTO_SELECT_COUNT + 1];                       // NOLINT
AutoSwitch SWITCHES[HAME_AUTO_SWITCH_COUNT + 1];                      // NOLINT
AutoText TEXTS[HAME_AUTO_TEXT_COUNT + 1];                             // NOLINT
AutoButton BUTTONS[HAME_AUTO_BUTTON_COUNT + 1];                       // NOLINT

/// Gives the next free slot to `r`, or hides the rest (`r` == nullptr).
template<typename T> static void assign(T *slots, size_t count, const Record *r) {
  for (size_t i = 0; i < count; i++) {
    if (slots[i].used())
      continue;
    if (r != nullptr) {
      slots[i].assign(*r);
      return;
    }
    slots[i].hide();
  }
}

static void assign(const Record *r, Kind kind) {
  switch (kind) {
    case Kind::SENSOR:
      return assign(SENSORS, HAME_AUTO_SENSOR_COUNT, r);
    case Kind::BINARY_SENSOR:
      return assign(BINARY_SENSORS, HAME_AUTO_BINARY_SENSOR_COUNT, r);
    case Kind::TEXT_SENSOR:
      return assign(TEXT_SENSORS, HAME_AUTO_TEXT_SENSOR_COUNT, r);
    case Kind::NUMBER:
      return assign(NUMBERS, HAME_AUTO_NUMBER_COUNT, r);
    case Kind::SELECT:
      return assign(SELECTS, HAME_AUTO_SELECT_COUNT, r);
    case Kind::SWITCH:
      return assign(SWITCHES, HAME_AUTO_SWITCH_COUNT, r);
    case Kind::TEXT:
      return assign(TEXTS, HAME_AUTO_TEXT_COUNT, r);
    case Kind::BUTTON:
      return assign(BUTTONS, HAME_AUTO_BUTTON_COUNT, r);
  }
}

template<typename T> static void update(T *slots, size_t count, uint8_t index, const Message &msg) {
  Value v;
  for (size_t i = 0; i < count && slots[i].used(); i++) {
    const Record r = slots[i].record();
    if (r.message() == index && evaluate(TABLES, r.expr(), msg, v, r.numeric()))
      slots[i].update(v);
  }
}

// --- entities -------------------------------------------------------------
// They publish changes only: a status updates over a hundred at once.

void AutoSensor::configure(const Record &r) {
  this->set_accuracy_decimals(static_cast<int8_t>(r.decimals()));
  if (r.state_class() != 0)
    this->set_state_class(static_cast<sensor::StateClass>(r.state_class()));
}

void AutoSensor::update(const Value &v) {
  const auto value = static_cast<float>(v.number);
  if (v.is_text)
    return;
  if (this->has_state() && this->record().monotonic() && value < this->state) {
    // Jitter adds at most the last whole step (1 kWh after each kWh), so less
    // than half is a counter that restarted.
    if (this->state - value <= this->record().hold() && value * 2 >= this->state)
      return;
    if (!this->lower_once_) {  // one lower reading is a glitch, two are the daily reset
      this->lower_once_ = true;
      return;
    }
  }
  this->lower_once_ = false;
  if (!this->has_state() || value != this->state)
    this->publish_state(value);
}

void AutoBinarySensor::update(const Value &v) {
  const bool on = v.number != 0;
  if (!v.is_text && (!this->has_state() || on != this->state))
    this->publish_state(on);
}

void AutoTextSensor::update(const Value &v) {
  const std::string text = v.is_text ? v.text : format_number(v.number);
  if (!this->has_state() || text != this->state)
    this->publish_state(text);
}

void AutoNumber::configure(const Record &r) {
  static_assert(sizeof(number::NumberRange) == sizeof(TABLES.ranges[0]));
  this->traits.set_range(reinterpret_cast<const number::NumberRange *>(r.range()));
}

void AutoNumber::update(const Value &v) {
  const auto value = static_cast<float>(v.number);
  if (!v.is_text && (!this->has_state() || value != this->state))
    this->publish_state(value);
}

void AutoNumber::control(float value) {
  // Neither ESPHome nor Home Assistant's service call keeps to the step.
  Value v;
  v.number = to_step(value, this->record().range());
  if (HameAuto::global->control(this->record(), v))
    this->publish_state(static_cast<float>(v.number));
}

void AutoSelect::configure(const Record &r) {
  // One option per label; a label can stand for several codes.
  const size_t n = map_size(TABLES, r.expr());
  FixedVector<const char *> options;
  options.init(n);
  for (size_t i = 0; i < n; i++) {
    const char *label = map_entry(TABLES, r.expr(), i).label;
    if (std::find(options.begin(), options.end(), label) == options.end())  // the pool has each string once
      options.push_back(label);
  }
  this->traits.set_options(options);
}

void AutoSelect::update(const Value &v) {
  if (!v.is_text)
    return;
  const auto index = this->index_of(v.text);
  if (index.has_value() && this->active_index() != index)
    this->publish_state(*index);
}

void AutoSelect::control(size_t index) {
  const Record r = this->record();
  const char *label = this->option_at(index);
  for (size_t i = 0; i < map_size(TABLES, r.expr()); i++) {
    const MapEntry e = map_entry(TABLES, r.expr(), i);
    if (e.label != label)
      continue;
    if (e.extra[0] == '!') {
      ESP_LOGW(TAG, "'%s' cannot be set to '%s', the device only reports it", r.name(), label);
      return;
    }
    Value v;
    v.number = static_cast<double>(i);
    if (HameAuto::global->control(r, v, e.extra))
      this->publish_state(index);
    return;
  }
}

void AutoSwitch::update(const Value &v) {
  const bool on = v.number != 0;
  if (!v.is_text && (!this->has_state() || on != this->state))
    this->publish_state(on);
}

void AutoSwitch::write_state(bool state) {
  Value v;
  v.number = state ? 1 : 0;
  const Record r = this->record();
  if (HameAuto::global->command(r, state ? r.command() : r.command_off(), v))
    this->publish_state(state);
}

void AutoText::configure(const Record &r) {
  this->traits.set_min_length(0);
  this->traits.set_max_length(r.max_length());
  this->traits.set_pattern(r.pattern());
}

void AutoText::update(const Value &v) {
  const std::string text = v.is_text ? v.text : format_number(v.number);
  if (!this->has_state() || text != this->state)
    this->publish_state(text);
}

void AutoText::control(const std::string &value) {
  Value v;
  v.is_text = true;
  v.text = value;
  if (HameAuto::global->control(this->record(), v))
    this->publish_state(value);
}

void AutoButton::press_action() { HameAuto::global->control(this->record(), {}); }

// --- the device -----------------------------------------------------------

/// Names an entity across table versions: its kind, its name, and which of
/// its alternatives. table.py checks that a family has no two alike.
static uint32_t entity_id(const Record &r, uint8_t alternative) {
  uint32_t h = 2166136261UL;
  const auto add = [&h](uint8_t b) { h = (h ^ b) * 16777619UL; };
  add(static_cast<uint8_t>(r.kind()));
  add(alternative);
  for (const char *p = r.name(); *p != '\0'; p++)
    add(static_cast<uint8_t>(*p));
  return h;
}

template<typename F> void HameAuto::each_(F &&fn) const {
  if (!this->family_.valid())
    return;
  const char *name = nullptr;
  Kind kind{};
  uint8_t alternative = 0;
  for (Record r = this->family_.first(); r.valid(); r = this->family_.next(r)) {
    alternative = r.name() == name && r.kind() == kind ? alternative + 1 : 0;
    name = r.name();
    kind = r.kind();
    fn(r, entity_id(r, alternative), alternative);
  }
}

static bool contains(const std::vector<uint32_t> &v, uint32_t id) {
  return std::find(v.begin(), v.end(), id) != v.end();
}

static uint32_t sum(const std::vector<uint32_t> &v) {
  uint32_t s = 0;
  for (uint32_t id : v)
    s += id;
  return s;
}

void HameAuto::setup() {
  this->pref_ = global_preferences->make_preference<Learned>(fnv1_hash("hame_auto.learned"), true);
  auto saved = std::make_unique<Learned>();
  if (this->pref_.load(saved.get()) && saved->count <= MAX_ENTITIES &&
      memchr(saved->type, '\0', sizeof(saved->type)) != nullptr &&
      (this->fixed_type_ == nullptr || strcmp(saved->type, this->fixed_type_) == 0)) {
    this->type_ = saved->type;
    this->version_ = saved->version;
    this->learned_.assign(saved->ids, saved->ids + saved->count);
    this->shown_count_ = saved->count;
    this->shown_sum_ = sum(this->learned_);
    this->shown_for_type_ = saved->count != 0;
  } else if (this->fixed_type_ != nullptr) {
    this->type_ = this->fixed_type_;
  }
  saved.reset();
  if (!this->type_.empty() && !this->family_.select(TABLES, this->type_))
    ESP_LOGE(TAG, "Device type '%s' is not known", this->type_.c_str());

  this->each_([this](const Record &r, uint32_t id, uint8_t) {
    if (contains(this->learned_, id))
      assign(&r, r.kind());
  });
  for (size_t k = 0; k < KIND_COUNT; k++)
    assign(nullptr, static_cast<Kind>(k));

  this->at_->add_on_mcu_publish_callback(
      [this](const std::string &topic, const std::string &payload) { this->on_publish_(topic, payload); });
  this->at_->add_on_ble_write_callback([this](uint16_t, const std::vector<uint8_t> &data) { this->on_ble_write_(data); });
  this->publish_model_();
  this->poll();
  this->next_send_ms_ = millis() + 5000;
}

void HameAuto::publish_model_() {
  if (this->model_sensor_ == nullptr)
    return;
  if (this->type_.empty()) {
    this->model_sensor_->publish_state("Waiting for the device");
  } else if (!this->family_.valid()) {
    this->model_sensor_->publish_state(this->type_ + " (not supported)");
  } else {
    this->model_sensor_->publish_state(std::string(this->family_.name()) + " (" + this->type_ + ")");
  }
}

void HameAuto::detect_() {
  // The type stands before "App" (where the device listens) in its topic.
  if (this->fixed_type_ != nullptr)
    return;
  for (const auto &topic : this->at_->mcu_topics()) {
    const size_t app = topic.find("/App/");
    if (app == std::string::npos || app == 0)
      continue;
    const size_t slash = topic.rfind('/', app - 1);
    const size_t start = slash == std::string::npos ? 0 : slash + 1;
    const std::string_view type = std::string_view(topic).substr(start, app - start);
    if (type.empty() || type.size() >= sizeof(Learned::type))
      continue;
    if (type != this->type_)
      this->use_type_(type);
    return;
  }
}

void HameAuto::use_type_(std::string_view type) {
  ESP_LOGI(TAG, "The device is a %.*s", static_cast<int>(type.size()), type.data());
  if (this->shown_for_type_)
    ESP_LOGW(TAG, "It was a %s before", this->type_.c_str());
  this->type_.assign(type);
  this->shown_for_type_ = false;
  this->learned_.clear();
  this->version_ = 0;
  // The entities shown are another device's until the restart: their commands
  // can mean something else to this one.
  this->foreign_ = this->shown_count_ != 0;
  if (!this->family_.select(TABLES, this->type_)) {
    ESP_LOGW(TAG, "Not a known type: no entities");
    this->forget_ = this->foreign_;
  }
  this->status_.clear();
  this->overrides_.clear();
  this->first_status_ms_ = 0;
  this->awaiting_ = -1;
  for (auto &s : this->states_)
    s = {};
  this->publish_model_();
  this->poll();
}

static constexpr uint32_t SAVE_RETRY_MS = 600000;

void HameAuto::loop() {
  const uint32_t now = millis();
  if (now - this->last_detect_ms_ >= 1000) {
    this->last_detect_ms_ = now;
    this->detect_();
    if (this->save_failed_ && now - this->save_failed_ms_ < SAVE_RETRY_MS) {
      // the flash may take it later
    } else if (this->family_.valid()) {
      this->learn_loop_(now);
    } else if (this->forget_ && this->save_()) {
      App.safe_reboot();
    }
  }
  if (!this->family_.valid())
    return;
  if (this->ble_refresh_ && static_cast<int32_t>(now - this->ble_refresh_at_) >= 0) {
    this->ble_refresh_ = false;
    this->poll();
  }
  this->poll_loop_(now);
}

bool HameAuto::message_applies_(const MessageDef &def) const {
  return this->family_.applies(
      def.when, [this](std::string_view k, std::string_view &v) { return this->lookup_(k, v); }, this->version_);
}

// Unanswered requests are repeated MAX_REPEATS times, then left to their
// interval. A B2500 drops a command that arrives before it answered the
// previous one, so the next waits for the answer, at most ANSWER_WAIT_MS.
static constexpr uint32_t ANSWER_WAIT_MS = 2500;
static constexpr uint32_t POLL_SPACING_MS = 300;
static constexpr uint32_t RETRY_MS = 3000;
static constexpr uint32_t POLL_AFTER_COMMAND_MS = 1500;
// A phone puts off the restart after learning only so long.
static constexpr uint32_t BLE_WAIT_MS = 180000;
// Commands that keep coming (a controller that sets the power every second)
// put off the next request only so long.
static constexpr uint32_t MAX_POSTPONE_MS = 10000;
static constexpr uint8_t MAX_REPEATS = 5;

void HameAuto::poll_loop_(uint32_t now) {
  if (static_cast<int32_t>(now - this->next_send_ms_) < 0)
    return;
  if (this->awaiting_ >= 0) {
    MessageState &s = this->states_[this->awaiting_];
    if (s.unanswered < MAX_REPEATS) {
      s.unanswered++;
      s.due = true;
    }
    this->awaiting_ = -1;
  }
  const uint8_t count = this->family_.message_count();
  for (uint8_t i = 0; i < count && i < MAX_MESSAGES; i++) {
    MessageState &s = this->states_[i];
    const MessageDef def = this->family_.message(i);
    if (def.poll[0] == '\0' || (!s.due && now - s.last_ms < def.interval_s * 1000UL))
      continue;
    if (def.when != 0 && !this->message_applies_(def)) {
      s.due = false;
      s.last_ms = now;
      continue;
    }
    if (this->at_->mcu_ready() && this->at_->send_to_mcu(def.poll)) {
      this->postponed_ = false;
      // Too soon after a command to show what it did: once more.
      s.due = now - this->last_command_ms_ < POLL_AFTER_COMMAND_MS;
      s.last_ms = now;
      this->awaiting_ = i;
      this->next_send_ms_ = now + ANSWER_WAIT_MS;
    } else {
      s.due = true;
      this->next_send_ms_ = now + RETRY_MS;
    }
    return;
  }
}

void HameAuto::poll() {
  for (auto &s : this->states_)
    s.due = true;
}

void HameAuto::on_ble_write_(const std::vector<uint8_t> &data) {
  // The app's changes over Bluetooth are answered there only: ask again once
  // its writes have settled. Not after its queries (73 <len> 23 <command>).
  static const uint8_t QUERIES[] = {0x03, 0x04, 0x08, 0x09, 0x0F, 0x13, 0x14, 0x23};
  if (data.size() >= 4 && data[0] == 0x73 && data[2] == 0x23 && memchr(QUERIES, data[3], sizeof(QUERIES)) != nullptr)
    return;
  this->ble_refresh_at_ = millis() + 2000;
  this->ble_refresh_ = true;
}

void HameAuto::on_publish_(const std::string &topic, const std::string &payload) {
  if (!this->family_.valid() || topic.find("/device/") == std::string::npos)
    return;
  Message msg;
  if (!msg.parse(payload))
    return;
  const int index = this->family_.classify(msg);
  if (index < 0 || index >= static_cast<int>(MAX_MESSAGES))
    return;
  MessageState &s = this->states_[index];
  s.answered = true;
  s.unanswered = 0;
  if (index == this->awaiting_) {
    this->awaiting_ = -1;
    const uint32_t soon = millis() + POLL_SPACING_MS;
    if (static_cast<int32_t>(this->next_send_ms_ - soon) > 0)
      this->next_send_ms_ = soon;
  }
  if (index == 0) {
    const bool first = this->status_.empty();
    this->status_ = payload;
    const uint32_t version = this->family_.version(msg);
    if (version != 0 && version != this->version_) {
      if (this->version_ != 0) {
        // Another device firmware: what does not exist in it any more goes.
        ESP_LOGI(TAG, "Device firmware %u.%u", static_cast<unsigned>(version / 10), static_cast<unsigned>(version % 10));
        // Until that is known, no commands: the new one may take them differently.
        this->outdated_ = this->shown_count_ != 0;
        this->learned_.clear();
        this->shown_for_type_ = false;
        this->first_status_ms_ = 0;
        for (auto &state : this->states_)
          state = {};
        s.answered = true;
        for (uint8_t i = 1; i < MAX_MESSAGES; i++)
          this->states_[i].due = true;
      }
      this->version_ = version;
      this->changed_ = true;
    }
    if (first) {
      // Now the conditions of the other requests can be told.
      for (uint8_t i = 1; i < MAX_MESSAGES; i++)
        this->states_[i].due = true;
    }
  }
  // What was reported replaces what the user set.
  this->overrides_.erase(std::remove_if(this->overrides_.begin(), this->overrides_.end(),
                                        [&msg](const Override &o) { return o.key[0] != '$' && msg.has(o.key); }),
                         this->overrides_.end());
  this->learn_(index, msg);
  this->update_(index, msg);
}

void HameAuto::update_(uint8_t index, const Message &msg) {
  if (this->foreign_)
    return;
  update(SENSORS, HAME_AUTO_SENSOR_COUNT, index, msg);
  update(BINARY_SENSORS, HAME_AUTO_BINARY_SENSOR_COUNT, index, msg);
  update(TEXT_SENSORS, HAME_AUTO_TEXT_SENSOR_COUNT, index, msg);
  update(NUMBERS, HAME_AUTO_NUMBER_COUNT, index, msg);
  update(SELECTS, HAME_AUTO_SELECT_COUNT, index, msg);
  update(SWITCHES, HAME_AUTO_SWITCH_COUNT, index, msg);
  update(TEXTS, HAME_AUTO_TEXT_COUNT, index, msg);
}

void HameAuto::learn_(uint8_t index, const Message &msg) {
  const auto lookup = [this, &msg](std::string_view k, std::string_view &v) {
    return msg.find(k, v) || this->lookup_(k, v);
  };
  if (this->status_.empty())
    return;  // the conditions need the main status
  if (this->first_status_ms_ == 0)
    this->first_status_ms_ = millis() | 1;
  const auto change = [this]() {
    this->changed_ = true;
    this->changed_ms_ = millis();
  };
  const auto forget = [this, &change](uint32_t id) {
    this->learned_.erase(std::find(this->learned_.begin(), this->learned_.end(), id));
    change();
  };
  // Of the alternatives of an entity, the first that applies. An entity whose
  // condition no longer holds stays, unless another alternative replaces it:
  // a state that comes and goes must not cost a restart each time.
  bool chosen = false;
  optional<uint32_t> former;
  this->each_([&](const Record &r, uint32_t id, uint8_t alternative) {
    if (alternative == 0) {
      chosen = false;
      former.reset();
    }
    if (r.message() != index)
      return;
    const bool have = contains(this->learned_, id);
    if (chosen || !this->family_.applies(r.when(), lookup, this->version_)) {
      if (have && chosen) {
        forget(id);
      } else if (have) {
        former = id;
      }
      return;
    }
    if (!have && !r.always() && !touches(TABLES, r.expr(), msg))
      return;
    chosen = true;
    if (former.has_value())
      forget(*former);
    if (!have && this->learned_.size() < MAX_ENTITIES) {
      this->learned_.push_back(id);
      change();
    }
  });
}

void HameAuto::learn_loop_(uint32_t now) {
  if (!this->changed_ || this->first_status_ms_ == 0)
    return;
  // Wait until every type of status was answered, or was asked for in vain.
  if (now - this->first_status_ms_ < 60000) {
    for (uint8_t i = 0; i < this->family_.message_count() && i < MAX_MESSAGES; i++) {
      const MessageState &s = this->states_[i];
      const MessageDef def = this->family_.message(i);
      if (!s.answered && s.unanswered < MAX_REPEATS && def.poll[0] != '\0' && this->message_applies_(def))
        return;
    }
  }
  const bool other = this->learned_.size() != this->shown_count_ || sum(this->learned_) != this->shown_sum_;
  // A device that is already shown and reports something more (a meter was
  // added): not worth an interruption for every key, so wait for the rest.
  if (other && this->shown_for_type_ && now - this->changed_ms_ < 600000)
    return;
  // Not in the middle of something the device does with the module.
  if (other && !this->at_->mcu_ready())
    return;
  // Nor while the app sets up the Wi-Fi, but not for ever: a home automation
  // may keep its Bluetooth connection.
  if (other && this->at_->ble_session()) {
    if (!this->restart_due_) {
      this->restart_due_ = true;
      this->restart_due_ms_ = now;
    }
    if (now - this->restart_due_ms_ < BLE_WAIT_MS)
      return;
  }
  this->restart_due_ = false;
  if (!this->save_())
    return;
  this->changed_ = false;
  if (!other) {
    this->outdated_ = false;
    return;
  }
  ESP_LOGI(TAG, "%u entities for the %s: restarting to show them", static_cast<unsigned>(this->learned_.size()),
           this->type_.c_str());
  App.safe_reboot();
}

bool HameAuto::save_() {
  auto save = std::make_unique<Learned>();
  *save = {};
  strncpy(save->type, this->type_.c_str(), sizeof(save->type) - 1);
  save->version = this->version_;
  save->count = this->learned_.size();
  std::copy(this->learned_.begin(), this->learned_.end(), save->ids);
  this->pref_.save(save.get());
  global_preferences->sync();
  // Read back: what does not survive the restart would be learned again, and
  // cause the next restart, for ever.
  *save = {};
  const bool saved = this->pref_.load(save.get()) && this->type_ == save->type && save->version == this->version_ &&
                     save->count == this->learned_.size() &&
                     std::equal(this->learned_.begin(), this->learned_.end(), save->ids);
  if (!saved)
    ESP_LOGE(TAG, "Could not save the entities");
  this->save_failed_ = !saved;
  this->save_failed_ms_ = millis();
  return saved;
}

void HameAuto::relearn() {
  auto save = std::make_unique<Learned>();
  *save = {};
  this->pref_.save(save.get());
  global_preferences->sync();
  App.safe_reboot();
}

bool HameAuto::lookup_(std::string_view key, std::string_view &value) const {
  for (const auto &o : this->overrides_) {
    if (key == o.key) {
      value = o.value;
      return true;
    }
  }
  const Message msg(this->status_);
  return msg.find(key, value);
}

bool HameAuto::send(const std::string &payload) {
  if (!this->at_->mcu_ready() || !this->at_->send_to_mcu(payload)) {
    ESP_LOGW(TAG, "'%s' not sent: the device is not connected", payload.c_str());
    return false;
  }
  ESP_LOGD(TAG, "Sent: %s", payload.c_str());
  return true;
}

bool HameAuto::control(const Record &r, const Value &value, const char *extra) {
  return this->command(r, r.command(), value, extra);
}

bool HameAuto::command(const Record &r, const char *tpl, const Value &value, const char *extra) {
  this->detect_();
  if (this->foreign_) {
    ESP_LOGW(TAG, "'%s' not sent: it is for another device", r.name());
    return false;
  }
  if (this->outdated_) {
    ESP_LOGW(TAG, "'%s' not sent: the device has another firmware, still checking what it takes", r.name());
    return false;
  }
  const char *key = expr_key(TABLES, r.expr());
  std::string raw, before;
  bool had = false;
  if (*key != '\0') {
    std::string_view current;
    this->lookup_(key, current);
    if (!encode(TABLES, r.expr(), value, current, raw)) {
      ESP_LOGW(TAG, "'%s': not a valid value", r.name());
      return false;
    }
    // From here the key has the new value, for the template and for the next
    // command, until the device reports it.
    auto it = std::find_if(this->overrides_.begin(), this->overrides_.end(),
                           [key](const Override &o) { return strcmp(o.key, key) == 0; });
    had = it != this->overrides_.end();
    if (had) {
      before = std::move(it->value);
      it->value = raw;
    } else {
      this->overrides_.push_back({key, raw});
    }
    if (*tpl == '\0')
      return true;
  }
  Clock clock;
  const ESPTime now = ESPTime::from_epoch_local(::time(nullptr));
  if (now.is_valid() && now.year >= 2024)
    clock = {now.year, now.month, now.day_of_month, now.hour, now.minute, now.second,
             static_cast<int>(ESPTime::timezone_offset() / 60)};
  std::string payload, missing;
  bool ok = render(
      tpl, raw, extra, [this](std::string_view k, std::string_view &v) { return this->lookup_(k, v); }, clock, payload,
      &missing);
  if (!ok) {
    ESP_LOGW(TAG, "'%s' not sent: '%s' is not known yet", r.name(), missing.c_str());
  } else if (payload.empty()) {
    return true;  // all of it optional: kept here for a later command
  } else {
    ok = this->send(payload);
  }
  if (!ok) {
    if (*key != '\0') {
      auto it = std::find_if(this->overrides_.begin(), this->overrides_.end(),
                             [key](const Override &o) { return strcmp(o.key, key) == 0; });
      if (had) {
        it->value = std::move(before);
      } else {
        this->overrides_.erase(it);
      }
    }
    return false;
  }
  this->states_[r.message()].due = true;
  const uint32_t sent = millis();
  if (!this->postponed_) {
    this->postponed_ = true;
    this->postponed_since_ms_ = sent;
  }
  if (sent - this->postponed_since_ms_ < MAX_POSTPONE_MS)
    this->next_send_ms_ = sent + POLL_AFTER_COMMAND_MS;
  this->last_command_ms_ = sent;
  this->awaiting_ = -1;
  return true;
}

void HameAuto::dump_config() {
  ESP_LOGCONFIG(TAG, "Device tables:");
  if (this->type_.empty()) {
    ESP_LOGCONFIG(TAG, "  Device type: not known yet");
  } else {
    ESP_LOGCONFIG(TAG, "  Device type: %s, %s", this->type_.c_str(),
                  this->family_.valid() ? this->family_.name() : "not supported");
  }
  ESP_LOGCONFIG(TAG, "  Entities: %u", static_cast<unsigned>(this->shown_count_));
}

}  // namespace esphome::hame_auto
