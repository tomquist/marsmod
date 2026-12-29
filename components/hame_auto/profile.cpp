#include "profile.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace esphome::hame_auto {

// Keep in step with table.py.
enum Op : uint8_t {
  OP_END = 0,
  OP_PART,     // index: "a|b|c" -> one part
  OP_BIT,      // offset, width
  OP_MUL,      // const
  OP_RANGE,    // const min, const max: outside = no value
  OP_NEG,
  OP_NEG_POS,  // negative whatever the sign (an RSSI without its minus)
  OP_S8,       // uint8 that is an int8
  OP_ROUND,
  OP_EQ,       // str16 on, str16 off
  OP_NE,       // str16 off, str16 on
  OP_MAP,      // off16 map, str16 default (0: none)
  OP_TIME,     // "8:5" -> "08:05"
  OP_TIME_PARTS,  // index: parts index, index + 1 -> "08:05"
  OP_DAYS,     // bit mask -> "0123456" digits
  OP_AGG,      // kind, flags: combine the keys (ops before it run per key)
  OP_KWH,      // "12.34kwh" -> Wh
  OP_HEX12,    // case bit: a MAC, 12 hex digits when set, in lower case (32) or not (0)
  OP_IPV4,     // validated when set
  OP_TIME2,    // as OP_TIME, but set as "08:05"
};
enum Agg : uint8_t { AGG_SUM, AGG_MIN, AGG_MAX, AGG_AVERAGE, AGG_SPREAD, AGG_WRAP, AGG_JOIN };
static constexpr uint8_t AGG_IGNORE_ZERO = 1;
static constexpr uint8_t AGG_PARTIAL = 2;  // SUM without all keys
static constexpr uint8_t AGG_ITEMS = 4;    // over all "a|b|c" items

static uint8_t op_args(uint8_t op) {
  switch (op) {
    case OP_PART:
    case OP_MUL:
    case OP_TIME_PARTS:
    case OP_HEX12:
      return 1;
    case OP_BIT:
    case OP_RANGE:
    case OP_AGG:
      return 2;
    case OP_EQ:
    case OP_NE:
    case OP_MAP:
      return 4;
    default:
      return 0;
  }
}

static uint16_t u16(const uint8_t *p) { return p[0] | (p[1] << 8); }

static std::string_view trim(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
    s.remove_prefix(1);
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n' || s.back() == '\0'))
    s.remove_suffix(1);
  return s;
}

bool Message::parse(std::string_view payload) {
  this->items_.clear();
  this->payload_ = payload;
  if (payload.size() > 0xFFFF)
    return false;
  // The network settings come as "[cd=26,][dev_net_info:|net_info=]ip:1.2.3.4,
  // gate:...": with colons.
  static constexpr std::string_view PREFIXES[] = {"dev_net_info:", "net_info="};
  std::string_view network;
  for (std::string_view prefix : PREFIXES) {
    const std::string_view rest = payload.substr(payload.substr(0, 6) == "cd=26," ? 6 : 0);
    if (rest.substr(0, prefix.size()) == prefix)
      network = prefix;
  }
  size_t count = 1;
  for (char c : payload)
    count += c == ',';
  this->items_.reserve(count);
  size_t pos = 0;
  while (pos <= payload.size()) {
    size_t comma = payload.find(',', pos);
    if (comma == std::string_view::npos)
      comma = payload.size();
    std::string_view item = payload.substr(pos, comma - pos);
    if (!network.empty() && item.substr(0, network.size()) == network)
      item.remove_prefix(network.size());
    size_t eq = item.find('=');
    if (eq == std::string_view::npos && !network.empty())
      eq = item.find(':');
    if (eq != std::string_view::npos) {
      const std::string_view k = trim(item.substr(0, eq)), v = trim(item.substr(eq + 1));
      if (!k.empty()) {
        const char *base = payload.data();
        this->items_.push_back({static_cast<uint16_t>(k.data() - base), static_cast<uint16_t>(k.size()),
                                static_cast<uint16_t>(v.data() - base), static_cast<uint16_t>(v.size())});
      }
    }
    pos = comma + 1;
  }
  return !this->items_.empty();
}

bool Message::find(std::string_view key, std::string_view &value) const {
  // The last one wins, as in the vendor's app.
  for (size_t i = this->items_.size(); i-- > 0;) {
    const Item &it = this->items_[i];
    if (it.key_len == key.size() && memcmp(this->payload_.data() + it.key, key.data(), key.size()) == 0) {
      value = this->payload_.substr(it.value, it.value_len);
      return true;
    }
  }
  return false;
}

// Own conversions: strtod() alone is 12 KB, for formats no device uses.
bool parse_number(std::string_view s, double &out) {
  const bool negative = !s.empty() && s[0] == '-';
  if (negative || (!s.empty() && s[0] == '+'))
    s.remove_prefix(1);
  int64_t digits = 0, scale = 1;
  bool any = false, dot = false;
  for (char c : s) {
    if (c == '.' && !dot) {
      dot = true;
      continue;
    }
    if (c < '0' || c > '9')
      return false;
    any = true;
    if (digits > INT64_MAX / 100 || scale > INT64_MAX / 100) {
      if (!dot)
        return false;  // longer than any reading
      continue;        // decimals past what a double holds
    }
    digits = digits * 10 + (c - '0');
    if (dot)
      scale *= 10;
  }
  if (!any)
    return false;
  out = static_cast<double>(negative ? -digits : digits) / static_cast<double>(scale);
  return true;
}

/// Rounded half away from zero, like std::round().
static int64_t to_int(double v) { return static_cast<int64_t>(v < 0 ? v - 0.5 : v + 0.5); }

double to_step(double v, const float *range) {
  if (range[2] > 0)
    v = range[0] + static_cast<double>(to_int((v - range[0]) / range[2])) * range[2];
  return static_cast<double>(to_int(v * 10000)) / 10000;  // steps are floats: 0.1f is a bit more than 0.1
}

std::string format_number(double v) {
  // Up to six decimals, without trailing zeros.
  if (!(v > -9e12 && v < 9e12))
    return "0";
  int64_t micro = to_int(v * 1000000);
  std::string out;
  if (micro < 0) {
    out += '-';
    micro = -micro;
  }
  out += std::to_string(static_cast<unsigned long>(micro / 1000000));
  uint32_t rest = micro % 1000000;
  if (rest != 0) {
    char buf[8];
    snprintf(buf, sizeof(buf), ".%06u", static_cast<unsigned>(rest));
    size_t len = 7;
    while (buf[len - 1] == '0')
      len--;
    out.append(buf, len);
  }
  return out;
}

static bool part(std::string_view s, size_t index, std::string_view &out) {
  size_t pos = 0;
  while (true) {
    size_t bar = s.find('|', pos);
    if (bar == std::string_view::npos)
      bar = s.size();
    if (index == 0) {
      out = s.substr(pos, bar - pos);
      return true;
    }
    if (bar == s.size())
      return false;
    index--;
    pos = bar + 1;
  }
}

static void append_2d(std::string &out, int v) {
  out += static_cast<char>('0' + v / 10 % 10);
  out += static_cast<char>('0' + v % 10);
}

/// Two numbers as "HH:MM"; false if that is no time of day (24:00 is one:
/// the devices use it as an end).
static bool time_text(std::string_view h, std::string_view m, std::string &out) {
  double hv, mv;
  if (!parse_number(trim(h), hv) || !parse_number(trim(m), mv) || hv < 0 || hv > 24 || mv < 0 || mv > 59 ||
      hv != static_cast<int>(hv) || mv != static_cast<int>(mv))
    return false;
  out.clear();
  append_2d(out, static_cast<int>(hv));
  out += ':';
  append_2d(out, static_cast<int>(mv));
  return true;
}

static bool split_time(std::string_view s, int &h, int &m) {
  const size_t colon = s.find(':');
  std::string text;
  if (colon == std::string_view::npos || !time_text(s.substr(0, colon), s.substr(colon + 1), text))
    return false;
  h = (text[0] - '0') * 10 + text[1] - '0';
  m = (text[3] - '0') * 10 + text[4] - '0';
  return h < 24;
}

/// Meters report energy as "12.34kwh".
static bool parse_kwh(std::string_view s, double &out) {
  s = trim(s);
  if (s.size() > 3 && (s[s.size() - 3] | 32) == 'k' && (s[s.size() - 2] | 32) == 'w' && (s[s.size() - 1] | 32) == 'h')
    s = trim(s.substr(0, s.size() - 3));
  // Two or three decimals: the meters print the fraction as a plain number
  // of 10 Wh, so ".100" is 1000 Wh, not 100.
  const size_t dot = s.find('.');
  if (dot != std::string_view::npos && dot > 0 && s.size() - dot - 1 >= 2 && s.size() - dot - 1 <= 3) {
    double whole, fraction;
    if (parse_number(s.substr(0, dot), whole) && parse_number(s.substr(dot + 1), fraction) && whole >= 0) {
      out = whole * 1000 + fraction * 10;
      return true;
    }
    return false;
  }
  if (!parse_number(s, out))
    return false;
  out = static_cast<double>(to_int(out * 1000));
  return true;
}

/// The same moment in UTC.
static void to_utc(Clock &c) {
  static const uint8_t DAYS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const auto days_in = [](int year, int month) {
    return month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0) ? 29 : DAYS[month - 1];
  };
  int minutes = c.hour * 60 + c.minute - c.offset;
  if (minutes < 0) {
    minutes += 1440;
    if (--c.day == 0) {
      if (--c.month == 0) {
        c.month = 12;
        c.year--;
      }
      c.day = days_in(c.year, c.month);
    }
  } else if (minutes >= 1440) {
    minutes -= 1440;
    if (++c.day > days_in(c.year, c.month)) {
      c.day = 1;
      if (++c.month == 13) {
        c.month = 1;
        c.year++;
      }
    }
  }
  c.hour = minutes / 60;
  c.minute = minutes % 60;
}

namespace {
/// Runs ops over one raw value.
struct Machine {
  const Tables &t;
  std::string_view text;  ///< while !is_number and !owned
  std::string own;
  double number{0};
  bool is_number{false};
  bool owned{false};

  std::string_view str() const { return this->owned ? std::string_view(this->own) : this->text; }
  bool to_number() {
    if (this->is_number)
      return true;
    if (!parse_number(this->str(), this->number))
      return false;
    this->is_number = true;
    return true;
  }
  void set_text(std::string s) {
    this->own = std::move(s);
    this->owned = true;
    this->is_number = false;
  }
  /// One op; false = no value.
  bool step(uint8_t op, const uint8_t *a) {
    switch (op) {
      case OP_PART:
        return !this->owned && part(this->text, a[0], this->text);
      case OP_BIT: {
        if (!this->to_number())
          return false;
        const long long raw = static_cast<long long>(this->number);
        this->number = static_cast<double>((raw >> a[0]) & ((1LL << a[1]) - 1));
        return true;
      }
      case OP_MUL:
        if (!this->to_number())
          return false;
        this->number *= this->t.consts[a[0]];
        return true;
      case OP_RANGE:
        return this->to_number() && this->number >= this->t.consts[a[0]] && this->number <= this->t.consts[a[1]];
      case OP_NEG:
        if (!this->to_number())
          return false;
        this->number = this->number == 0 ? 0 : -this->number;
        return true;
      case OP_NEG_POS:
        if (!this->to_number())
          return false;
        if (this->number > 0)
          this->number = -this->number;
        return true;
      case OP_S8:
        if (!this->to_number())
          return false;
        if (this->number > 127 && this->number <= 255)
          this->number -= 256;
        return true;
      case OP_ROUND:
        if (!this->to_number())
          return false;
        this->number = static_cast<double>(to_int(this->number));
        return true;
      case OP_EQ:
      case OP_NE:
        this->number = (this->str() == this->t.pool + u16(a)) == (op == OP_EQ) ? 1 : 0;
        this->is_number = true;
        return true;
      case OP_MAP: {
        const uint8_t *m = this->t.code + u16(a);
        std::string from_number;
        std::string_view key = this->str();
        if (this->is_number) {
          from_number = format_number(this->number);
          key = from_number;
        }
        for (uint8_t i = 0; i < m[0]; i++) {
          if (key == this->t.pool + u16(m + 1 + i * 6)) {
            this->set_text(this->t.pool + u16(m + 1 + i * 6 + 2));
            return true;
          }
        }
        if (u16(a + 2) == 0)
          return false;
        this->set_text(this->t.pool + u16(a + 2));
        return true;
      }
      case OP_TIME:
      case OP_TIME2: {
        const std::string_view s = this->str();
        const size_t colon = s.find(':');
        std::string out;
        if (colon == std::string_view::npos || !time_text(s.substr(0, colon), s.substr(colon + 1), out))
          return false;
        this->set_text(std::move(out));
        return true;
      }
      case OP_TIME_PARTS: {
        std::string_view h, m;
        std::string out;
        if (!part(this->str(), a[0], h) || !part(this->str(), a[0] + 1, m) || !time_text(h, m, out))
          return false;
        this->set_text(std::move(out));
        return true;
      }
      case OP_DAYS: {
        if (!this->to_number())
          return false;
        std::string out;
        for (int i = 0; i < 7; i++) {
          if ((static_cast<int>(this->number) >> i) & 1)
            out += static_cast<char>('0' + i);
        }
        this->set_text(std::move(out));
        return true;
      }
      case OP_KWH:
        if (!parse_kwh(this->str(), this->number))
          return false;
        this->is_number = true;
        return true;
      default:  // OP_HEX12, OP_IPV4: only when set
        return true;
    }
  }
};

struct Combine {
  uint8_t kind, flags;
  double sum{0}, lo{0}, hi{0}, first{0}, last{0};
  size_t n{0};
  void add(double v) {
    if ((this->flags & AGG_IGNORE_ZERO) && v == 0)
      return;
    this->lo = this->n == 0 || v < this->lo ? v : this->lo;
    this->hi = this->n == 0 || v > this->hi ? v : this->hi;
    this->sum += v;
    if (this->n == 0)
      this->first = v;
    this->last = v;
    this->n++;
  }
  double result() const {
    switch (this->kind) {
      case AGG_MIN:
        return this->lo;
      case AGG_MAX:
        return this->hi;
      case AGG_AVERAGE:
        return this->sum / static_cast<double>(this->n);
      case AGG_SPREAD:
        return this->hi - this->lo;
      case AGG_WRAP: {
        // The HMI's lifetime and monthly energy: see inverter.py.
        double base = this->first - this->last;
        base = base < -100 ? base + 262144 : base < 0 ? 0 : base;
        return this->last + 2 * base;
      }
      default:
        return this->sum;
    }
  }
};
}  // namespace

// An expression: key count, keys (str16), ops, OP_END.
static const uint8_t *expr_ops(const Tables &t, uint16_t expr) {
  const uint8_t *p = t.code + expr;
  return p + 1 + p[0] * 2;
}

const char *expr_key(const Tables &t, uint16_t expr) {
  if (expr == 0 || t.code[expr] == 0)
    return "";
  return t.pool + u16(t.code + expr + 1);
}

bool touches(const Tables &t, uint16_t expr, const Message &msg) {
  if (expr == 0)
    return false;
  const uint8_t *p = t.code + expr;
  for (uint8_t k = 0; k < p[0]; k++) {
    if (msg.has(t.pool + u16(p + 1 + k * 2)))
      return true;
  }
  return false;
}

bool evaluate(const Tables &t, uint16_t expr, const Message &msg, Value &out, bool numeric) {
  if (expr == 0)
    return false;
  const uint8_t *p = t.code + expr;
  const uint8_t keys = p[0];
  const uint8_t *ops = expr_ops(t, expr);
  const uint8_t *agg = ops;
  while (*agg != OP_END && *agg != OP_AGG)
    agg += 1 + op_args(*agg);

  Machine m{t, {}, {}};
  if (*agg == OP_AGG && agg[1] == AGG_JOIN) {
    std::string joined;
    for (uint8_t k = 0; k < keys; k++) {
      std::string_view raw;
      if (!msg.find(t.pool + u16(p + 1 + k * 2), raw)) {
        if (k == 0)
          return false;
        continue;
      }
      if (k != 0)
        joined += '.';
      joined.append(raw.data(), raw.size());
    }
    m.set_text(std::move(joined));
    ops = agg + 1 + op_args(OP_AGG);
  } else if (*agg == OP_AGG) {
    Combine c{agg[1], agg[2]};
    for (uint8_t k = 0; k < keys; k++) {
      std::string_view raw;
      const bool present = msg.find(t.pool + u16(p + 1 + k * 2), raw);
      const bool need = (c.kind == AGG_SUM || c.kind == AGG_WRAP) && !(c.flags & AGG_PARTIAL);
      if (!present) {
        if (need)
          return false;
        continue;
      }
      std::string_view item = raw;
      for (size_t i = 0; !(c.flags & AGG_ITEMS) ? i == 0 : part(raw, i, item); i++) {
        if ((c.flags & AGG_ITEMS) && (item.empty() || item == "-"))
          continue;  // group separators
        Machine each{t, item, {}};
        bool ok = true;
        for (const uint8_t *o = ops; ok && o != agg; o += 1 + op_args(*o))
          ok = each.step(*o, o + 1);
        if (ok && each.to_number()) {
          c.add(each.number);
        } else if (need) {
          return false;
        }
      }
    }
    if (c.n == 0)
      return false;
    m.number = c.result();
    m.is_number = true;
    ops = agg + 1 + op_args(OP_AGG);
  } else if (keys == 0 || !msg.find(t.pool + u16(p + 1), m.text)) {
    return false;
  }
  for (; *ops != OP_END; ops += 1 + op_args(*ops)) {
    if (!m.step(*ops, ops + 1))
      return false;
  }
  if (numeric && !m.to_number())
    return false;
  out.is_text = !m.is_number;
  out.number = m.number;
  if (out.is_text)
    out.text.assign(m.str());
  return true;
}

static const uint8_t *find_map(const Tables &t, uint16_t expr) {
  if (expr == 0)
    return nullptr;
  for (const uint8_t *o = expr_ops(t, expr); *o != OP_END; o += 1 + op_args(*o)) {
    if (*o == OP_MAP)
      return t.code + u16(o + 1);
  }
  return nullptr;
}

size_t map_size(const Tables &t, uint16_t expr) {
  const uint8_t *m = find_map(t, expr);
  return m == nullptr ? 0 : m[0];
}

MapEntry map_entry(const Tables &t, uint16_t expr, size_t index) {
  const uint8_t *e = find_map(t, expr) + 1 + index * 6;
  return {t.pool + u16(e), t.pool + u16(e + 2), t.pool + u16(e + 4)};
}

static void replace_part(std::string &raw, size_t index, std::string_view with) {
  size_t pos = 0;
  while (index > 0) {
    const size_t bar = raw.find('|', pos);
    if (bar == std::string::npos) {
      raw += '|';
      pos = raw.size();
    } else {
      pos = bar + 1;
    }
    index--;
  }
  size_t end = raw.find('|', pos);
  if (end == std::string::npos)
    end = raw.size();
  raw.replace(pos, end - pos, with.data(), with.size());
}

bool encode(const Tables &t, uint16_t expr, const Value &value, std::string_view current, std::string &raw) {
  // The ops in reverse, each undone.
  const uint8_t *ops[8];
  size_t n = 0;
  if (expr != 0) {
    for (const uint8_t *o = expr_ops(t, expr); *o != OP_END; o += 1 + op_args(*o)) {
      if (n == sizeof(ops) / sizeof(ops[0]))
        return false;
      ops[n++] = o;
    }
  }
  bool is_text = value.is_text;
  double number = value.number;
  std::string text = value.text;
  std::string whole(current);  // with parts replaced as we go
  bool wrote_parts = false;
  // What the ops before op i see now: needed for the other bits of a BIT.
  for (size_t i = n; i-- > 0;) {
    const uint8_t *a = ops[i] + 1;
    switch (ops[i][0]) {
      case OP_MUL:
        if (is_text || t.consts[a[0]] == 0)
          return false;
        number /= t.consts[a[0]];
        if (std::fabs(number - static_cast<double>(to_int(number))) < 1e-6 * (1 + std::fabs(number)))
          number = static_cast<double>(to_int(number));  // the factor is a float
        break;
      case OP_RANGE:
        if (is_text || number < t.consts[a[0]] - 1e-6 || number > t.consts[a[1]] + 1e-6)
          return false;
        break;
      case OP_NEG:
        number = -number;
        break;
      case OP_ROUND:
      case OP_NEG_POS:
      case OP_S8:
        break;
      case OP_EQ:
      case OP_NE:
        if (is_text)
          return false;
        text = t.pool + u16(a + ((number != 0) == (ops[i][0] == OP_EQ) ? 0 : 2));
        is_text = true;
        break;
      case OP_MAP: {
        const uint8_t *m = t.code + u16(a);
        if (is_text || number < 0 || number >= m[0])
          return false;
        text = t.pool + u16(m + 1 + static_cast<size_t>(number) * 6);
        is_text = true;
        break;
      }
      case OP_BIT: {
        if (i + 1 < n && ops[i + 1][0] == OP_BIT)
          break;  // a mask: only these bits are sent
        Machine before{t, current, {}};
        for (size_t j = 0; j < i; j++) {
          if (!before.step(ops[j][0], ops[j] + 1))
            return false;
        }
        if (is_text || !before.to_number())
          return false;
        const long long mask = ((1LL << a[1]) - 1) << a[0];
        const long long old = static_cast<long long>(before.number);
        number = static_cast<double>((old & ~mask) | ((static_cast<long long>(number) << a[0]) & mask));
        break;
      }
      case OP_TIME2: {
        int h, m;
        std::string padded;
        if (!split_time(text, h, m) || !time_text(std::to_string(h), std::to_string(m), padded))
          return false;
        text = padded;
        break;
      }
      case OP_TIME: {
        int h, m;
        if (!split_time(text, h, m))
          return false;
        text = std::to_string(h) + ":" + std::to_string(m);
        break;
      }
      case OP_TIME_PARTS: {
        int h, m;
        if (!split_time(text, h, m))
          return false;
        replace_part(whole, a[0], std::to_string(h));
        replace_part(whole, a[0] + 1, std::to_string(m));
        wrote_parts = true;
        break;
      }
      case OP_DAYS: {
        int mask = 0;
        for (char c : text) {
          if (c < '0' || c > '6')
            return false;
          mask |= 1 << (c - '0');
        }
        number = mask;
        is_text = false;
        break;
      }
      case OP_HEX12: {
        std::string hex;
        for (char c : text) {
          if (c == ':' || c == '-' || c == ' ')
            continue;
          if (c >= 'a' && c <= 'f')
            c -= 32;
          if ((c < '0' || c > '9') && (c < 'A' || c > 'F'))
            return false;
          hex += c;
        }
        if (hex.size() != 12)
          return false;
        for (char &c : hex)
          c |= a[0];  // no change to digits
        text = hex;
        break;
      }
      case OP_IPV4: {
        int fields = 0;
        size_t pos = 0;
        while (pos <= text.size()) {
          size_t dot = text.find('.', pos);
          if (dot == std::string::npos)
            dot = text.size();
          if (dot == pos || dot - pos > 3)
            return false;
          int v = 0;
          for (size_t c = pos; c < dot; c++) {
            if (text[c] < '0' || text[c] > '9')
              return false;
            v = v * 10 + text[c] - '0';
          }
          if (v > 255)
            return false;
          fields++;
          pos = dot + 1;
        }
        if (fields != 4)
          return false;
        break;
      }
      case OP_PART:
        replace_part(whole, a[0], is_text ? std::string_view(text) : std::string_view(format_number(number)));
        wrote_parts = true;
        break;
      default:
        return false;  // not something that can be set
    }
  }
  if (wrote_parts) {
    raw = whole;
  } else {
    raw = is_text ? text : format_number(number);
  }
  return true;
}

// --- templates ----------------------------------------------------------

namespace {
struct Renderer {
  std::string_view value, extra;
  const Lookup &lookup;
  const Clock &clock;
  std::string *missing;

  bool field(std::string_view name, std::string &out, int depth) {
    std::string_view fallback;
    bool has_fallback = false;
    const size_t bar = name.find('|');
    if (bar != std::string_view::npos) {
      fallback = name.substr(bar + 1);
      name = name.substr(0, bar);
      has_fallback = true;
    }
    if (this->get(name, out, depth))
      return true;
    if (has_fallback) {
      out += fallback;
      return true;
    }
    if (this->missing != nullptr && this->missing->empty())
      this->missing->assign(name);
    return false;
  }

  bool get(std::string_view name, std::string &out, int depth) {
    if (name == "value") {
      out += this->value;
      return true;
    }
    if (name == "x")
      return depth < 2 && this->run(this->extra, out, true, depth + 1);
    if (name.size() == 2 && name[0] == '@') {
      if (this->clock.year == 0)
        return false;
      Clock c = this->clock;
      if (name[1] == 'z') {
        out += std::to_string(c.offset);
        return true;
      }
      if (name[1] >= 'n' && name[1] <= 'y')
        to_utc(c);
      const int v = name[1] == 'y'   ? c.year - 1900
                    : name[1] == 'n' ? c.month - 1
                    : name[1] == 'r' ? c.day
                    : name[1] == 's' ? c.hour
                    : name[1] == 't' ? c.minute
                    : name[1] == 'Y'   ? c.year
                    : name[1] == 'm' ? c.month
                    : name[1] == 'd' ? c.day
                    : name[1] == 'H' ? c.hour
                    : name[1] == 'M' ? c.minute
                                     : c.second;
      out += std::to_string(v);
      return true;
    }
    std::string_view translate, item;
    const size_t q = name.find('?');
    if (q != std::string_view::npos) {
      translate = name.substr(q + 1);
      name = name.substr(0, q);
    }
    const size_t hash = name.find('#');
    if (hash != std::string_view::npos) {
      item = name.substr(hash + 1);
      name = name.substr(0, hash);
    }
    std::string_view v;
    if (!this->lookup || !this->lookup(name, v))
      return false;
    std::string time;
    if (!item.empty()) {
      if (item[0] == 't') {
        const size_t i = item[1] - '0';
        std::string_view h, m;
        if (!part(v, i, h) || !part(v, i + 1, m) || !time_text(h, m, time))
          return false;
        v = time;
      } else if (!part(v, item[0] - '0', v)) {
        return false;
      }
    }
    if (q == std::string_view::npos) {
      out += v;
      return true;
    }
    while (!translate.empty()) {
      const size_t semi = translate.find(';');
      const std::string_view pair = translate.substr(0, semi);
      const size_t eq = pair.find('=');
      if (eq != std::string_view::npos && (pair.substr(0, eq) == v || pair.substr(0, eq) == "*")) {
        out += pair.substr(eq + 1);
        return true;
      }
      const size_t to = pair.find('~');
      double n, lo, hi;
      if (eq == std::string_view::npos && to != std::string_view::npos && parse_number(v, n) &&
          parse_number(pair.substr(0, to), lo) && parse_number(pair.substr(to + 1), hi) && n >= lo && n <= hi) {
        out += v;
        return true;
      }
      if (semi == std::string_view::npos)
        break;
      translate.remove_prefix(semi + 1);
    }
    return false;
  }

  bool run(std::string_view tpl, std::string &out, bool sections, int depth) {
    for (size_t i = 0; i < tpl.size(); i++) {
      const char c = tpl[i];
      const char close = c == '{' ? '}' : c == '[' && sections ? ']' : '\0';
      const size_t end = close == '\0' ? std::string_view::npos : tpl.find(close, i + 1);
      if (end == std::string_view::npos) {
        out += c;
        continue;
      }
      const std::string_view inner = tpl.substr(i + 1, end - i - 1);
      if (c == '{') {
        if (!this->field(inner, out, depth))
          return false;
      } else {
        std::string piece;
        Renderer optional{this->value, this->extra, this->lookup, this->clock, nullptr};
        if (optional.run(inner, piece, false, depth))
          out += piece;
      }
      i = end;
    }
    return true;
  }
};
}  // namespace

bool render(std::string_view tpl, std::string_view value, std::string_view extra, const Lookup &lookup,
            const Clock &clock, std::string &out, std::string *missing) {
  out.clear();
  Renderer r{value, extra, lookup, clock, missing};
  return r.run(tpl, out, true, 0);
}

// --- families -----------------------------------------------------------
//
// code[0]: the number of types (u8), then per type: str16 type, off16 family,
// u8 bit. A family: str16 name, str16 version key, u8 flags (1: point
// releases), u8 message count, per message: str16 name, str16 poll, u16
// interval, off16 rule, off16 when; u16 record count; records.

static bool same_type(std::string_view a, const char *b) {
  if (a.size() != strlen(b))
    return false;
  for (size_t i = 0; i < a.size(); i++) {
    const char x = a[i] >= 'a' && a[i] <= 'z' ? a[i] - 32 : a[i];
    if (x != b[i])
      return false;
  }
  return true;
}

bool Family::select(const Tables &t, std::string_view type) {
  this->t_ = nullptr;
  const size_t dash = type.rfind('-');
  for (int pass = 0; pass < 2; pass++) {
    const std::string_view name = pass == 0 ? type : type.substr(0, dash);
    if (name.empty() || (pass == 1 && dash == std::string_view::npos))
      break;
    for (uint8_t i = 0; i < t.code[0]; i++) {
      const uint8_t *e = t.code + 1 + i * 5;
      if (same_type(name, t.pool + u16_(e))) {
        this->t_ = &t;
        this->p_ = t.code + u16_(e + 2);
        this->type_bit_ = e[4];
        return true;
      }
    }
  }
  return false;
}

MessageDef Family::message(uint8_t index) const {
  const uint8_t *m = this->p_ + 6 + index * 10;
  return {this->t_->pool + u16_(m), this->t_->pool + u16_(m + 2), u16_(m + 4), u16_(m + 6), u16_(m + 8)};
}

bool Family::matches(uint8_t index, const Message &msg) const {
  // A rule: u8 exact key count (0: any), u8 required, u8 excluded, str16 keys.
  const uint8_t *r = this->t_->code + this->message(index).rule;
  if (r[0] != 0 && msg.size() != r[0])
    return false;
  for (uint8_t i = 0; i < r[1] + r[2]; i++) {
    std::string_view key = this->t_->pool + u16_(r + 3 + i * 2);
    std::string_view want, got;
    const size_t eq = key.find('=');  // "cd=31": that value
    if (eq != std::string_view::npos) {
      want = key.substr(eq + 1);
      key = key.substr(0, eq);
    }
    const bool hit = msg.find(key, got) && (eq == std::string_view::npos || got == want);
    if (hit != (i < r[1]))
      return false;
  }
  return true;
}

int Family::classify(const Message &msg) const {
  for (uint8_t i = 0; i < this->message_count(); i++) {
    if (this->matches(i, msg))
      return i;
  }
  return -1;
}

const uint8_t *Family::records_() const { return this->p_ + 6 + this->message_count() * 10; }

Record Family::skip_(const uint8_t *p) const {
  while (*p != 0) {  // a zero length ends the records
    const Record r(this->t_, p);
    if (r.types() & this->type_bit_)
      return r;
    p += *p;
  }
  return {};
}

Record Family::first() const { return this->skip_(this->records_()); }
Record Family::next(const Record &r) const { return this->skip_(r.data() + r.length()); }

uint32_t Family::version(const Message &msg) const {
  const char *key = this->t_->pool + u16_(this->p_ + 2);
  std::string_view raw;
  double v;
  if (*key == '\0' || !msg.find(key, raw) || !parse_number(raw, v) || v <= 0)
    return 0;
  if ((this->p_[4] & 1) && v >= 1000)
    return static_cast<uint32_t>(v);  // 1581 = 158.1
  return static_cast<uint32_t>(v * 10 + 0.5);
}

bool Family::applies(uint16_t when, const Lookup &lookup, uint32_t version) const {
  // Clauses: u8 kind, u8 type mask, then u16 version or str16 key + str16
  // value. All must hold; one for other types does not count.
  if (when == 0)
    return true;
  enum : uint8_t { END, VERSION_MIN, VERSION_BELOW, EQUALS, DIFFERS, PRESENT, ABSENT };
  for (const uint8_t *c = this->t_->code + when; *c != END; c += *c <= VERSION_BELOW ? 4 : 6) {
    if (!(c[1] & this->type_bit_))
      continue;
    bool ok;
    if (*c <= VERSION_BELOW) {
      ok = version != 0 && (version >= u16_(c + 2)) == (*c == VERSION_MIN);
    } else {
      std::string_view got;
      const bool have = lookup && lookup(this->t_->pool + u16_(c + 2), got);
      const char *want = this->t_->pool + u16_(c + 4);
      ok = *c == EQUALS    ? have && got == want
           : *c == DIFFERS ? !have || got != want
                           : have == (*c == PRESENT);
    }
    if (!ok)
      return false;
  }
  return true;
}

}  // namespace esphome::hame_auto
