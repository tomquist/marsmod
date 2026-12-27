#pragma once

// The interpreter for the device tables: one packed description of every
// device family, in flash, read in place. Plain C++, host-tested in
// tests/hame_auto. The tables are written by table.py from families/*.py,
// which documents the format from the author's side; the two must agree.
//
// A family's entity costs a ~20 byte record plus its strings (shared by all
// families), instead of ~550 bytes of generated setup code, which is what
// lets one image carry them all.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace esphome::hame_auto {

/// What table.py emits. Offsets are 16 bits into `pool` (NUL-terminated
/// strings; 0 = the empty string) or `code`.
struct Tables {
  const char *pool;
  const uint8_t *code;
  const float *consts;
  const float (*ranges)[3];  ///< number entities: min, max, step
};

/// A status message, "key=value,key=value,...", indexed in place: the
/// payload is not copied and one allocation holds the index (a Venus reports
/// ~140 keys; a map of strings for them would take 10 KB of a heap that has
/// 15 KB left during a TLS handshake).
class Message {
 public:
  Message() = default;
  explicit Message(std::string_view payload) { this->parse(payload); }
  /// The payload must outlive the message.
  bool parse(std::string_view payload);
  bool find(std::string_view key, std::string_view &value) const;
  bool has(std::string_view key) const {
    std::string_view v;
    return this->find(key, v);
  }
  size_t size() const { return this->items_.size(); }

 protected:
  struct Item {
    uint16_t key, key_len, value, value_len;
  };
  std::string_view payload_;
  std::vector<Item> items_;
};

/// Strict number ("12", "-3.5"); false for anything else.
bool parse_number(std::string_view s, double &out);
/// As the devices write it: no decimals when integral.
/// The nearest value a number entity may have; `range`: min, max, step.
double to_step(double v, const float *range);
std::string format_number(double v);

/// An entity's value: a number, or text.
struct Value {
  bool is_text{false};
  double number{0};
  std::string text;
};

enum class Kind : uint8_t { SENSOR, BINARY_SENSOR, TEXT_SENSOR, NUMBER, SELECT, SWITCH, TEXT, BUTTON };
static constexpr size_t KIND_COUNT = 8;

/// A map entry: device code, label, and the select's extra template text
/// ("!" = shown, but cannot be chosen).
struct MapEntry {
  const char *code;
  const char *label;
  const char *extra;
};

/// A read-only view of one entity record.
class Record {
 public:
  Record() = default;
  Record(const Tables *t, const uint8_t *p) : t_(t), p_(p) {}
  bool valid() const { return this->p_ != nullptr; }
  uint8_t length() const { return this->p_[0]; }
  Kind kind() const { return static_cast<Kind>(this->p_[1]); }
  /// Its state is a number (or on/off), not text.
  bool numeric() const {
    const Kind k = this->kind();
    return k == Kind::SENSOR || k == Kind::BINARY_SENSOR || k == Kind::NUMBER || k == Kind::SWITCH;
  }
  uint8_t message() const { return this->p_[2]; }
  uint8_t types() const { return this->p_[3]; }
  const char *name() const { return this->str_(4); }
  /// Bits 0-26 of ESPHome's entity_fields: device class, unit, icon.
  uint32_t entity_fields() const {
    return this->p_[6] | (this->p_[7] << 8) | (static_cast<uint32_t>(this->p_[8]) << 16) |
           (this->disabled() ? 1UL << 25 : 0) | (static_cast<uint32_t>(this->category()) << 26);
  }
  bool disabled() const { return this->p_[9] & 1; }
  uint8_t category() const { return (this->p_[9] >> 1) & 3; }
  bool monotonic() const { return this->p_[9] & 8; }
  /// An alternative to the record before it: the first that applies is used.
  bool alternative() const { return this->p_[9] & 16; }
  /// Exists without its keys being reported.
  bool always() const { return this->p_[9] & 32; }
  uint16_t expr() const { return this->u16_(10); }
  uint16_t when() const { return this->u16_(12); }

  // By kind.
  uint8_t decimals() const { return this->p_[14]; }
  uint8_t state_class() const { return this->p_[15]; }
  /// Drops of a counter up to this much are jitter, not a reset (0: none).
  double hold() const { return this->p_[16] == 0 ? 0 : this->t_->consts[this->p_[16]]; }
  /// Number, select, text, button: the command ("" = kept locally only).
  /// Switch: the command for on.
  const char *command() const { return this->str_(14); }
  const char *command_off() const {
    const char *off = this->str_(16);
    return *off != '\0' ? off : this->command();
  }
  const float *range() const { return this->t_->ranges[this->p_[16]]; }
  const char *pattern() const { return this->str_(16); }
  uint8_t max_length() const { return this->p_[18]; }

  const Tables *tables() const { return this->t_; }
  const uint8_t *data() const { return this->p_; }

 protected:
  uint16_t u16_(size_t i) const { return this->p_[i] | (this->p_[i + 1] << 8); }
  const char *str_(size_t i) const { return this->t_->pool + this->u16_(i); }
  const Tables *t_{nullptr};
  const uint8_t *p_{nullptr};
};

/// Reads the value `expr` describes out of a message; false if it has none
/// (key missing, not a number, a "no reading" sentinel, unlisted code).
/// `numeric`: the entity needs a number, text is none.
bool evaluate(const Tables &t, uint16_t expr, const Message &msg, Value &out, bool numeric);
/// True if any key of `expr` is in the message.
bool touches(const Tables &t, uint16_t expr, const Message &msg);
/// The key a control writes: the expression's first. "" if none.
const char *expr_key(const Tables &t, uint16_t expr);
/// The reverse: the raw value of the key that makes `expr` read `value`,
/// given the current raw value (kept: the other parts of "a|b|c", the other
/// bits). false if `value` is not acceptable. For a map, value.number is the
/// index of the entry.
bool encode(const Tables &t, uint16_t expr, const Value &value, std::string_view current, std::string &raw);
/// The entries of the expression's map, in order.
size_t map_size(const Tables &t, uint16_t expr);
MapEntry map_entry(const Tables &t, uint16_t expr, size_t index);

/// Current raw value of a device key; false when unknown.
using Lookup = std::function<bool(std::string_view key, std::string_view &value)>;
/// Local time for {@Y} {@m} {@d} {@H} {@M} {@S}; year 0 = not known yet. In UTC,
/// as struct tm has it: {@y} year - 1900, {@n} month from 0, {@r} day, {@s} hour,
/// {@t} minute; {@z} the offset.
struct Clock {
  int year{0}, month{0}, day{0}, hour{0}, minute{0}, second{0};
  int offset{0};  ///< local time - UTC, minutes
};

/// Fill a command template:
///   {value}           the raw value being set
///   {x}               the chosen option's extra text (itself a template)
///   {key}             the device's current value of a key
///   {key#2}           part 2 of a value "a|b|c" (from 0)
///   {key#t0}          parts 0 and 1 as a time, "HH:MM"
///   {key?1=2;2=5;*=1} translated; no entry for it: unknown
///   {key?0~99;*=0}    a number from 0 to 99 as it is
///   {key|default}     `default` while unknown (after # or ?)
///   {@H}              local time
///   [ ... ]           left out when something inside is unknown
/// false (and `missing`) if something without default is unknown.
bool render(std::string_view tpl, std::string_view value, std::string_view extra, const Lookup &lookup,
            const Clock &clock, std::string &out, std::string *missing = nullptr);

/// A message type of a family.
struct MessageDef {
  const char *name;
  const char *poll;
  uint16_t interval_s;
  uint16_t rule;
  uint16_t when;
};

/// One device family, for one of its types.
class Family {
 public:
  /// The family of a type as in the MQTT topic, e.g. "HMG-50": by the full
  /// type, else without its suffix; upper or lower case. false: unknown.
  bool select(const Tables &t, std::string_view type);
  bool valid() const { return this->t_ != nullptr; }
  const char *name() const { return this->t_->pool + this->u16_(this->p_); }
  uint8_t message_count() const { return this->p_[5]; }
  MessageDef message(uint8_t index) const;
  /// Is this payload a message of type `index`?
  bool matches(uint8_t index, const Message &msg) const;
  /// The type of a message, or -1.
  int classify(const Message &msg) const;
  /// Records in table order; Record() at the end. Only of this type.
  Record first() const;
  Record next(const Record &r) const;
  /// Ordinal of a record in the family (all types).
  /// Do the record's conditions hold? `version` from version().
  bool applies(uint16_t when, const Lookup &lookup, uint32_t version) const;
  /// Firmware version times 10 (Venus point releases: 1581 = 158.1); 0 if
  /// the message does not tell.
  uint32_t version(const Message &msg) const;
  uint8_t type_bit() const { return this->type_bit_; }

 protected:
  static uint16_t u16_(const uint8_t *p) { return p[0] | (p[1] << 8); }
  const uint8_t *records_() const;
  Record skip_(const uint8_t *p) const;
  const Tables *t_{nullptr};
  const uint8_t *p_{nullptr};
  uint8_t type_bit_{0};
};

}  // namespace esphome::hame_auto
