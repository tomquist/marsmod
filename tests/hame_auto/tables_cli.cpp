// The device tables on the command line, for the tests: reads commands from
// stdin (tab separated), prints one JSON line each.
//   type <TYPE>                     select the family
//   feed <payload>                  a status message; prints every entity's value
//   set <kind> <name> <value>       a control; prints the command it sends
//   poll                            the requests, with their conditions checked
#include <algorithm>
#include <cstdio>
#include <iostream>
#include <map>
#include <sstream>

#include "profile.h"

namespace esphome::hame_auto {
extern const Tables TABLES;
}
using namespace esphome::hame_auto;

static const char *const KINDS[] = {"sensor", "binary_sensor", "text_sensor", "number",
                                    "select", "switch",        "text",        "button"};

static std::string quote(std::string_view s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

int main() {
  Family family;
  std::string status, line;
  std::map<std::string, std::string> overrides;
  uint32_t version = 0;
  const auto from_status = [&](std::string_view k, std::string_view &v) {
    auto it = overrides.find(std::string(k));
    if (it != overrides.end()) {
      v = it->second;
      return true;
    }
    return Message(status).find(k, v);
  };
  // The entities as HameAuto::learn_() picks them, for message `index`.
  const auto each = [&](int index, const Message &msg, auto &&fn) {
    const char *name = nullptr;
    Kind kind{};
    bool chosen = false;
    const auto lookup = [&](std::string_view k, std::string_view &v) { return msg.find(k, v) || from_status(k, v); };
    for (Record r = family.first(); r.valid(); r = family.next(r)) {
      if (r.name() != name || r.kind() != kind)
        chosen = false;
      name = r.name();
      kind = r.kind();
      if (r.message() != index || chosen || !(r.always() || touches(TABLES, r.expr(), msg)) ||
          !family.applies(r.when(), lookup, version))
        continue;
      chosen = true;
      fn(r);
    }
  };
  std::map<std::string, Record> controls;
  while (std::getline(std::cin, line)) {
    std::vector<std::string> f;
    std::stringstream ss(line);
    for (std::string x; std::getline(ss, x, '\t');)
      f.push_back(x);
    if (f.empty())
      continue;
    f.resize(std::max<size_t>(f.size(), 2));  // an empty last field is not split off
    if (f[0] == "type") {
      const bool ok = family.select(TABLES, f[1]);
      status.clear();
      overrides.clear();
      controls.clear();
      version = 0;
      printf("{\"family\":%s}\n", ok ? quote(family.name()).c_str() : "null");
    } else if (f[0] == "poll") {
      std::string out;
      for (int i = 0; i < family.message_count(); i++) {
        const MessageDef d = family.message(i);
        if (d.poll[0] == '\0' || !family.applies(d.when, from_status, version))
          continue;
        out += (out.empty() ? "" : ",") + quote(d.name) + ":" + quote(d.poll);
      }
      printf("{%s}\n", out.c_str());
    } else if (f[0] == "feed") {
      const Message msg(f.size() > 1 ? f[1] : std::string());
      Message parsed;
      parsed.parse(f[1]);
      const int index = family.classify(parsed);
      if (index < 0) {
        printf("{\"message\":null}\n");
        continue;
      }
      if (index == 0) {
        status = f[1];
        if (family.version(parsed) != 0)
          version = family.version(parsed);
      }
      for (auto it = overrides.begin(); it != overrides.end();)
        it = it->first[0] != '$' && parsed.has(it->first) ? overrides.erase(it) : std::next(it);
      std::string out;
      each(index, parsed, [&](const Record &r) {
        const std::string id = std::string(KINDS[static_cast<int>(r.kind())]) + "/" + r.name();
        controls[id] = r;
        Value v;
        std::string text = "null";
        if (evaluate(TABLES, r.expr(), parsed, v, r.numeric()))
          text = v.is_text ? quote(v.text) : format_number(v.number);
        out += (out.empty() ? "" : ",") + quote(id) + ":" + text;
      });
      printf("{\"message\":%s,\"version\":%u,\"entities\":{%s}}\n", quote(family.message(index).name).c_str(),
             static_cast<unsigned>(version), out.c_str());
    } else if (f[0] == "set") {
      // As HameAuto::command().
      const auto it = controls.find(f[1] + "/" + f[2]);
      if (it == controls.end()) {
        printf("{\"error\":\"no such entity\"}\n");
        continue;
      }
      const Record r = it->second;
      const std::string text = f.size() > 3 ? f[3] : "";
      Value v;
      const char *extra = "";
      const char *tpl = r.command();
      bool ok = true;
      if (r.kind() == Kind::NUMBER) {
        ok = parse_number(text, v.number);
        v.number = to_step(v.number, r.range());
        ok = ok && v.number >= r.range()[0] && v.number <= r.range()[1];
      } else if (r.kind() == Kind::SWITCH) {
        v.number = text == "ON";
        tpl = v.number != 0 ? r.command() : r.command_off();
      } else if (r.kind() == Kind::SELECT) {
        ok = false;
        for (size_t i = 0; i < map_size(TABLES, r.expr()) && !ok; i++) {
          const MapEntry e = map_entry(TABLES, r.expr(), i);
          if (text == e.label) {
            ok = true;
            v.number = static_cast<double>(i);
            extra = e.extra;
          }
        }
        ok = ok && extra[0] != '!';
      } else if (r.kind() == Kind::TEXT) {
        v.is_text = true;
        v.text = text;
      }
      const std::string key = expr_key(TABLES, r.expr());
      std::string raw, out, missing;
      const auto before = overrides;
      if (ok && !key.empty()) {
        std::string_view current;
        from_status(key, current);
        ok = encode(TABLES, r.expr(), v, current, raw);
        if (ok)
          overrides[key] = raw;
      }
      if (ok && tpl[0] != '\0')
        ok = render(tpl, raw, extra, from_status, Clock{2026, 1, 1, 0, 5, 30, 60}, out, &missing);
      if (ok) {
        printf("{\"sent\":%s}\n", quote(out).c_str());
      } else {
        printf("{\"refused\":%s}\n", quote(missing).c_str());
        overrides = before;
      }
    }
    fflush(stdout);
  }
}
