#pragma once

// hame_auto: one firmware for every Hame/Marstek device with an FC41D.
//
// The device tells what it is: its MQTT topics contain its type
// ("hame_energy/HMG-50/App/<id>/ctrl"). The tables (profile.h) then say how
// to ask for its status and which entities it has. ESPHome needs every entity
// to exist when it starts, so there is one array of slots per kind, as long as
// the largest family needs; setup() gives slots to the entities this device
// has and marks the rest internal, which hides them from Home Assistant.
//
// Which entities it has is learned: those whose values the device reports.
// The first time (or in another device, or after an update of the device's
// firmware) that is saved in flash and the module restarts once to show them.

#include "esphome/core/defines.h"

#include <string>
#include <vector>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/button/button.h"
#include "esphome/components/hame_at/hame_at.h"
#include "esphome/components/number/number.h"
#include "esphome/components/select/select.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/switch/switch.h"
#include "esphome/components/text/text.h"
#include "esphome/components/text_sensor/text_sensor.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

#include "profile.h"

namespace esphome::hame_auto {

extern const Tables TABLES;

class HameAuto;

/// What every slot has besides its ESPHome entity: the record in flash.
class Slot {
 public:
  bool used() const { return this->record_ != nullptr; }
  Record record() const { return Record(&TABLES, this->record_); }

 protected:
  const uint8_t *record_{nullptr};
  bool lower_once_{false};  ///< monotonic: the last reading was lower
};

/// EntityBase's setup is for generated code and derived classes only.
#define HAME_AUTO_SLOT_COMMON \
  void assign(const Record &r) { \
    this->record_ = r.data(); \
    this->configure_entity_(r.name(), 0, r.entity_fields()); \
    this->configure(r); \
  } \
  void hide() { this->flags_.internal = true; }

class AutoSensor : public sensor::Sensor, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r);
  void update(const Value &v);
};

class AutoBinarySensor : public binary_sensor::BinarySensor, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r) {}
  void update(const Value &v);
};

class AutoTextSensor : public text_sensor::TextSensor, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r) {}
  void update(const Value &v);
};

class AutoNumber : public number::Number, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r);
  void update(const Value &v);

 protected:
  void control(float value) override;
};

class AutoSelect : public select::Select, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r);
  void update(const Value &v);

 protected:
  void control(size_t index) override;
};

class AutoSwitch : public switch_::Switch, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r) {}
  void update(const Value &v);

 protected:
  void write_state(bool state) override;
};

class AutoText : public text::Text, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r);
  void update(const Value &v);

 protected:
  void control(const std::string &value) override;
};

class AutoButton : public button::Button, public Slot {
 public:
  HAME_AUTO_SLOT_COMMON
  void configure(const Record &r) {}
  void update(const Value &v) {}

 protected:
  void press_action() override;
};

// Defined in hame_auto.cpp; App's entity lists (generated) point into them.
extern AutoSensor SENSORS[];
extern AutoBinarySensor BINARY_SENSORS[];
extern AutoTextSensor TEXT_SENSORS[];
extern AutoNumber NUMBERS[];
extern AutoSelect SELECTS[];
extern AutoSwitch SWITCHES[];
extern AutoText TEXTS[];
extern AutoButton BUTTONS[];

class HameAuto : public Component {
 public:
  HameAuto() { global = this; }
  static HameAuto *global;

  void set_hame_at(hame_at::HameAtComponent *at) { this->at_ = at; }
  /// Do not detect the type, use this one ("HMG-50").
  void set_type(const char *type) { this->fixed_type_ = type; }
  void set_model_sensor(text_sensor::TextSensor *s) { this->model_sensor_ = s; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::DATA; }

  /// A control was used: works out the raw value, sends the command. `extra`
  /// is the chosen option's. False: refused or not sent.
  bool control(const Record &r, const Value &value, const char *extra = "");
  /// A switch, whose off can be another command.
  bool command(const Record &r, const char *tpl, const Value &value, const char *extra = "");
  /// Send a command as it is ("cd=1").
  bool send(const std::string &payload);
  /// Ask for every type of status.
  void poll();
  /// The device's type as in its topics, empty until known.
  const std::string &type() const { return this->type_; }
  /// Forget the learned entities and restart, to learn them again.
  void relearn();

 protected:
  static constexpr size_t MAX_ENTITIES = 224;
  static constexpr size_t MAX_MESSAGES = 16;
  /// Saved: what the device is and which entities it has. The entities are
  /// kept as hashes of their names, so that a new firmware for the module
  /// with other tables shows the same ones from its first start.
  struct Learned {
    char type[16];
    uint32_t version;
    uint16_t count;
    uint32_t ids[MAX_ENTITIES];
  };
  /// A key the user just set, until the device reports it ("$..." keys stay).
  struct Override {
    const char *key;
    std::string value;
  };
  struct MessageState {
    uint32_t last_ms{0};
    uint8_t unanswered{0};
    bool due{false};
    bool answered{false};
  };

  void on_publish_(const std::string &topic, const std::string &payload);
  void on_ble_write_(const std::vector<uint8_t> &data);
  void detect_();
  void use_type_(std::string_view type);
  void poll_loop_(uint32_t now);
  void learn_(uint8_t index, const Message &msg);
  void learn_loop_(uint32_t now);
  /// False if it cannot be read back.
  bool save_();
  void update_(uint8_t index, const Message &msg);
  bool lookup_(std::string_view key, std::string_view &value) const;
  bool message_applies_(const MessageDef &def) const;
  /// Go through the entities of this device: `fn(record, id)`, alternatives
  /// already resolved to nothing (all are passed).
  template<typename F> void each_(F &&fn) const;
  void publish_model_();

  hame_at::HameAtComponent *at_{nullptr};
  const char *fixed_type_{nullptr};
  text_sensor::TextSensor *model_sensor_{nullptr};
  ESPPreferenceObject pref_;

  std::string type_;
  Family family_;
  uint32_t version_{0};
  std::string status_;  ///< the last main status, for commands and conditions
  std::vector<Override> overrides_;
  MessageState states_[MAX_MESSAGES];

  /// Ids of the entities to show from the next start on.
  std::vector<uint32_t> learned_;
  /// Those shown now: how many, and the sum of their ids.
  uint16_t shown_count_{0};
  uint32_t shown_sum_{0};
  bool shown_for_type_{false};  ///< they were learned from this device
  bool foreign_{false};         ///< they were learned from another type of device
  bool outdated_{false};        ///< they were learned from another firmware of the device
  bool forget_{false};          ///< to be removed: this type has none
  bool save_failed_{false};
  uint32_t save_failed_ms_{0};
  bool changed_{false};
  uint32_t first_status_ms_{0};
  uint32_t changed_ms_{0};
  bool restart_due_{false};  // but a phone is connected
  uint32_t restart_due_ms_{0};

  int awaiting_{-1};
  uint32_t next_send_ms_{0};
  bool postponed_{false};  ///< by commands, since the last request
  uint32_t postponed_since_ms_{0};
  uint32_t last_command_ms_{0};
  uint32_t last_detect_ms_{0};
  uint32_t ble_refresh_at_{0};
  bool ble_refresh_{false};
};

}  // namespace esphome::hame_auto
