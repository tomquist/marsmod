#pragma once

// hame_at: ESPHome firmware for the Quectel FC41D inside Hame/Marstek batteries.
// Emulates the module's AT firmware towards the battery MCU on the UART
// (Fc41dEmulator) and backs it with ESPHome:
//   - Wi-Fi status from the ESPHome station,
//   - BLE through bk72xx_ble_server (the phone app keeps working),
//   - MQTT terminated locally, optionally forwarded to the Hame cloud with
//     the MCU's own broker, credentials and certificates (on by default),
//   - HTTP: local answers for the Hame endpoints when the cloud is off, real
//     requests otherwise and always for LAN devices (CT/P1 meters),
//   - automation triggers/actions for the MCU's messages.

#include "esphome/core/defines.h"

#include <map>
#include <string>
#include <vector>

#include "esphome/components/uart/uart.h"
#include "esphome/core/automation.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"

#ifdef USE_TIME
#include "esphome/components/time/real_time_clock.h"
#endif
#ifdef USE_BK72XX_BLE_SERVER
#include "esphome/components/bk72xx_ble_server/bk72xx_ble_server.h"
#endif
#ifdef USE_SWITCH
#include "esphome/components/switch/switch.h"
#endif
#ifdef USE_TEXT_SENSOR
#include "esphome/components/text_sensor/text_sensor.h"
#endif

#include "ble_window.h"
#include "cloud_link.h"
#include "fc41d_emulator.h"
#include "hame_cloud.h"
#include "net_worker.h"
#include "rx_ring.h"

namespace esphome::hame_at {

class HameAtComponent : public Component, public uart::UARTDevice, public Fc41dBackend {
 public:
  // --- configuration ---
  void set_module_version(const std::string &v) { this->emulator_.set_module_version(v); }
  void set_ble_mac(const std::string &mac) { this->ble_mac_ = mac; }
  void set_cloud_enabled(bool enabled);
  void set_allow_mcu_ota(bool allow) { this->allow_mcu_ota_ = allow; }
  /// What reaches the real cloud while cloud access is on (the master switch);
  /// with it off everything is answered locally.
  void set_mqtt_mode(CloudMode mode) { this->mqtt_mode_ = mode; }
  void set_http_mode(HameEndpoint endpoint, CloudMode mode);
#ifdef USE_TIME
  void set_time(time::RealTimeClock *t) { this->time_ = t; }
#endif
#ifdef USE_BK72XX_BLE_SERVER
  void set_ble_server(bk72xx_ble_server::BK72xxBLEServer *server) { this->ble_ = server; }
#endif
#ifdef USE_TEXT_SENSOR
  void set_cloud_status_sensor(text_sensor::TextSensor *s) { this->cloud_status_ = s; }
#endif

  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override;
  /// Before everything that needs the network stack or Bluetooth: see setup().
  float get_setup_priority() const override { return setup_priority::WIFI - 1.0f; }

  bool is_cloud_enabled() const { return this->cloud_enabled_; }
  Fc41dEmulator &emulator() { return this->emulator_; }

  /// Deliver a message to the MCU as if it came from its broker. Empty topic:
  /// the MCU's first subscription (its App control topic).
  /// False if the MCU does not get it: no session, or too many are waiting.
  bool send_to_mcu(const std::string &payload, const std::string &topic = "");
  /// Write to the MCU as a BLE central would.
  void ble_write_to_mcu(const std::vector<uint8_t> &data, uint16_t uuid = 0xFF01);

  Trigger<std::string, std::string> *get_mcu_publish_trigger() { return &this->on_mcu_publish_; }
  /// What a phone writes to the MCU over BLE (the app's commands).
  void add_on_ble_write_callback(std::function<void(uint16_t, const std::vector<uint8_t> &)> &&cb) {
    this->phone_write_callbacks_.add(std::move(cb));
  }
  /// C++ consumers (e.g. hame_device) of the MCU's MQTT publishes.
  void add_on_mcu_publish_callback(std::function<void(const std::string &, const std::string &)> &&cb) {
    this->publish_callbacks_.add(std::move(cb));
  }
  /// The topics the MCU subscribed to; they contain the device's type and id.
  const std::vector<std::string> &mcu_topics() const { return this->emulator_.mqtt_topics(); }
  /// The MCU has an MQTT session with a subscription, so send_to_mcu() works.
  /// The MCU listens for commands: it has subscribed, a few seconds ago, and
  /// is not waiting for an HTTP answer. A B2500 (HMA V232) ignores commands
  /// for ~3 s after subscribing and while its HTTP request is in flight.
  bool mcu_ready() {
    return !this->emulator_.mqtt_topics().empty() && millis() - this->mcu_subscribed_ms_ >= MCU_SETTLE_MS &&
           !this->emulator_.http_busy() && this->emulator_.engine().get_mode() == AtEngine::Mode::LINE;
  }
  Trigger<std::vector<uint8_t>> *get_ble_notify_trigger() { return &this->on_ble_notify_; }
  /// C++ consumers (e.g. a B2500 decoder) of MCU notifications.
  void add_on_ble_notify_callback(std::function<void(uint16_t, const std::vector<uint8_t> &)> &&cb) {
    this->notify_callbacks_.add(std::move(cb));
  }
  /// Bluetooth always, or only for some time after a start.
  void set_ble_always(bool always) { this->ble_window_.set_always(always); }
  void set_ble_window(uint32_t ms) { this->ble_window_.set_length(ms); }
  /// A phone (or another client) is connected over Bluetooth.
  bool ble_session() const { return this->emulator_.ble_session(); }

  // --- Fc41dBackend ---
  WifiStatus wifi_status() override;
  std::vector<WifiStatus> wifi_networks() override;
  bool wifi_credentials(const std::string &ssid, const std::string &password) override;
  void ble_advertise(const std::string &name, uint16_t service, const std::vector<uint16_t> &chars) override;
  void ble_stop_advertising() override;
  void ble_notify(uint16_t uuid, const std::vector<uint8_t> &data) override;
  void mqtt_connected(const MqttSession &session) override;
  void mqtt_closed() override;
  void mqtt_subscribed(const std::string &topic) override;
  void mqtt_publish(const std::string &topic, const std::string &payload, bool retain) override;
  bool mqtt_broker_echoes() override;
  void http_request(const HttpRequest &request, std::function<void(HttpResult)> done) override;
  void socket_open(const SocketSpec &spec, std::function<void(int)> done) override;
  void socket_send(int id, const std::string &data, const std::string &ip, int port) override;
  void socket_close(int id) override;
  void ssl_cert(const std::string &kind, const std::vector<uint8_t> &data) override;
  void ssl_cert_deleted(const std::string &kind) override;
  void module_restart() override;

 protected:
  static constexpr uint32_t MCU_SETTLE_MS = 5000;
  /// cloud_access "auto": wait this long for the cloud before answering locally.
  static constexpr uint32_t AUTO_HTTP_WAIT_MS = 3000;
  uint32_t mcu_subscribed_ms_{0};
  struct LiveSocket {
    SocketSpec spec;
    int fd{-1};
    bool connecting{false};
    uint32_t started{0};
    std::function<void(int)> open_done;
  };

  bool local_time_(LocalTime &out);
  CloudMode http_mode_(HameEndpoint endpoint) const;
  bool mqtt_forwarding_() const { return this->cloud_enabled_ && this->mqtt_mode_ != CloudMode::LOCAL; }
  void answer_locally_(const HttpRequest &request, std::function<void(HttpResult)> done);
  void forward_http_(const HttpRequest &request, std::function<void(HttpResult)> done);
  void service_sockets_();
  void scan_wifi_();
  std::string sta_ssid_();
  void publish_cloud_status_();
#ifdef USE_BK72XX
 public:
  /// The MCU's bursts are at most a few hundred bytes, and loop() drains
  /// every few ms; 2 KB leaves room for a stalled loop.
  using McuRxRing = RxRing<2048>;

 protected:
  McuRxRing rx_ring_;
  uint32_t rx_dropped_{0};
#endif

  Fc41dEmulator emulator_{this};
  NetWorker worker_;
  std::string ble_mac_;
  bool cloud_enabled_{true};
  bool allow_mcu_ota_{false};
  CloudMode mqtt_mode_{CloudMode::FORWARD};
  CloudMode time_mode_{CloudMode::AUTO};
  CloudMode config_mode_{CloudMode::AUTO};
  CloudMode reports_mode_{CloudMode::FORWARD};
  bool worker_started_{false};
  bool network_up_{false};
  uint32_t next_http_id_{1};
  // The MCU's certificates in flash: a record that tells their sizes and
  // checksums (a write may have been cut off), and the texts.
  static constexpr size_t CERTS = 3;
  void load_certs_();
  struct CertRecord {
    uint16_t size;
    uint16_t checksum;
  };
  void save_cert_record_(size_t index, const CertRecord &record);
  CertRecord cert_records_[CERTS]{};
  struct BleSetup {
    char name[32];
    uint16_t service;
    uint16_t advertising;  // not if the MCU stopped it
  };
  void save_ble_(bool advertising);
  struct MqttRecord {
    uint16_t port;
    uint16_t keepalive;
    uint8_t ssl_ctx;
    uint8_t ssl;
    uint16_t version;
    char text[504];  // host, client id, user, password, topics
  };
  void save_mqtt_();
  void load_mqtt_();
  void update_ble_window_(uint32_t now);
  ESPPreferenceObject mqtt_pref_;
  uint8_t mqtt_saves_{0};
  bool mqtt_unsaved_{false};
  BleWindow ble_window_;
  bool ble_closed_{false};
  bool ble_active_{false};  // the MCU wants it advertised, also while closed
  bool ble_stopped_{false};
  uint32_t join_ms_{0};
  uint32_t credentials_hash_{0};  // the last accepted ones
  std::string last_sta_;          // the configured network...
  std::string last_network_;      // ...and the one it was on before
  ESPPreferenceObject ble_pref_;
  ESPPreferenceObject cert_records_pref_;
  ESPPreferenceObject cert_prefs_[CERTS];
  std::map<uint32_t, std::function<void(HttpResult)>> http_pending_;
  std::map<int, LiveSocket> sockets_;
  std::string last_cloud_status_;
  uint32_t last_status_ms_{0};
  uint8_t rx_buf_[256];

#ifdef USE_TIME
  time::RealTimeClock *time_{nullptr};
#endif
#ifdef USE_BK72XX_BLE_SERVER
  bk72xx_ble_server::BK72xxBLEServer *ble_{nullptr};
#endif
  uint32_t scan_ms_{0};
#ifdef USE_TEXT_SENSOR
  text_sensor::TextSensor *cloud_status_{nullptr};
#endif

  Trigger<std::string, std::string> on_mcu_publish_;
  Trigger<std::vector<uint8_t>> on_ble_notify_;
  CallbackManager<void(uint16_t, const std::vector<uint8_t> &)> notify_callbacks_;
  CallbackManager<void(uint16_t, const std::vector<uint8_t> &)> phone_write_callbacks_;
  CallbackManager<void(const std::string &, const std::string &)> publish_callbacks_;
};

#ifdef USE_SWITCH
class CloudSwitch : public switch_::Switch, public Component, public Parented<HameAtComponent> {
 public:
  void setup() override {
    // As it was left. The first time as configured with `cloud:`, unless the
    // restore mode says off.
    optional<bool> state;
    if (this->restore_mode & switch_::RESTORE_MODE_PERSISTENT_MASK) {
      state = this->get_initial_state();
      if (state.has_value()) {
        state = *state != ((this->restore_mode & switch_::RESTORE_MODE_INVERTED_MASK) != 0);
      } else if (!(this->restore_mode & switch_::RESTORE_MODE_ON_MASK)) {
        state = false;
      }
    } else {
      state = this->get_initial_state_with_restore_mode();
    }
    this->write_state(state.has_value() ? *state != this->is_inverted() : this->parent_->is_cloud_enabled());
  }
  /// Before the parent's, which opens the first connection.
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void write_state(bool state) override {
    this->parent_->set_cloud_enabled(state);
    this->publish_state(state);
  }
};

/// Off: Bluetooth only for some time after the device or the module started.
class BluetoothSwitch : public switch_::Switch, public Component, public Parented<HameAtComponent> {
 public:
  void setup() override { this->write_state(this->get_initial_state_with_restore_mode().value_or(true)); }
  float get_setup_priority() const override { return setup_priority::DATA; }

 protected:
  void write_state(bool state) override {
    this->parent_->set_ble_always(state);
    this->publish_state(state);
    // Now, not within the next minute: off has to stay off after a power cut.
    global_preferences->sync();
  }
};
#endif

template<typename... Ts> class SendToMcuAction : public Action<Ts...>, public Parented<HameAtComponent> {
 public:
  TEMPLATABLE_VALUE(std::string, payload)
  TEMPLATABLE_VALUE(std::string, topic)

  void play(const Ts &...x) override {
    this->parent_->send_to_mcu(this->payload_.value(x...), this->topic_.has_value() ? this->topic_.value(x...) : "");
  }
};

template<typename... Ts> class BleWriteAction : public Action<Ts...>, public Parented<HameAtComponent> {
 public:
  TEMPLATABLE_VALUE(std::vector<uint8_t>, data)

  void play(const Ts &...x) override { this->parent_->ble_write_to_mcu(this->data_.value(x...)); }
};

}  // namespace esphome::hame_at
