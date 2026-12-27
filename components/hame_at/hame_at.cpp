#include "hame_at.h"

#include "esphome/components/wifi/wifi_component.h"

#include <WiFi.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>

#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include "hame_cloud.h"

namespace esphome::hame_at {

static const char *const TAG = "hame_at";

static std::string ip_str(const IPAddress &ip) {
  char buf[16];
  snprintf(buf, sizeof(buf), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
  return buf;
}

// Quectel socket error codes (unverified for the FC41D build).
static constexpr int SOCK_ERR_CREATE = 554;
static constexpr int SOCK_ERR_BIND = 556;
static constexpr int SOCK_ERR_DNS = 565;
static constexpr int SOCK_ERR_CONNECT = 566;
static constexpr uint32_t SOCK_CONNECT_TIMEOUT_MS = 10000;

static bool resolve(const std::string &host, struct in_addr &out) {
  if (lwip_inet_pton(AF_INET, host.c_str(), &out) == 1)
    return true;
  // LAN meters are addressed by IP; a name means a (short) blocking lookup.
  struct hostent *he = lwip_gethostbyname(host.c_str());
  if (he == nullptr || he->h_addr_list[0] == nullptr)
    return false;
  memcpy(&out, he->h_addr_list[0], sizeof(out));
  return true;
}

#ifdef USE_BK72XX
// The MCU's UART is received into rx_ring_ by our own interrupt callback, not
// through LibreTiny's Serial buffer, whose byte count is not interrupt-safe
// (see rx_ring.h). Same SDK hook LibreTiny uses; registering replaces its
// callback for this port.
extern "C" {
typedef void (*hame_uart_callback)(int uport, void *param);
int uart_rx_callback_set(int uport, hame_uart_callback callback, void *param);
int uart_read_byte(int uport);
}

// wpa_psk_cache.h of the SDK, which does not compile as C++.
extern "C" int wpa_psk_request(uint8_t *ssid, size_t ssid_len, char *passphrase, uint8_t *psk, size_t psk_len);
extern "C" int wpa_psk_cal_pending();

// UART1 (P10/P11, the FC41D's main UART: the MCU's side) is SDK port 0.
static constexpr int MCU_UART_PORT = 0;

static void mcu_uart_rx(int port, void *param) {
  auto *ring = static_cast<HameAtComponent::McuRxRing *>(param);
  int ch;
  while ((ch = uart_read_byte(port)) != -1)
    ring->push(static_cast<uint8_t>(ch));
}
#endif

static constexpr uint32_t BLE_PREF_KEY = 0x48414D41;
static constexpr uint32_t MQTT_PREF_KEY = 0x48414D42;

void HameAtComponent::setup() {
  // Without a network ESPHome leaves the radio off, and with it lwIP: SNTP and the
  // API server would then block forever. The scan turns it on.
  if (!wifi::global_wifi_component->has_sta())
    this->scan_wifi_();

  this->emulator_.engine().set_output([this](const uint8_t *data, size_t len) { this->write_array(data, len); });
  this->emulator_.engine().set_line_logger([](bool from_mcu, const std::string &line) {
    // Payloads can carry credentials (QMTCONN) and keys (QSSLCERT data is
    // never a line); keep the transcript at VERBOSE. Bytes that were not a
    // command (lost on the UART) are worth a warning: the MCU gets no answer.
    if (from_mcu && (line.rfind("<garbage>", 0) == 0 || line.rfind("<incomplete>", 0) == 0 ||
                     line.rfind("<repeated>", 0) == 0)) {
      ESP_LOGW(TAG, "MCU sent %s", line.substr(0, 48).c_str());
      return;
    }
    ESP_LOGV(TAG, "%s %s", from_mcu ? "MCU>" : "<MOD", line.c_str());
  });

  if (this->ble_mac_.empty()) {
    // No ble_mac configured (a generic image). With no mac_address on
    // bk72xx_ble_server either, the BDK advertises at the Wi-Fi MAC with the
    // last byte + 1 (see bk72xx_ble_server/bdaddr_override.cpp), so report
    // that here to keep QBLEADDR? and the advertised address in step. The
    // battery then has a stable identity derived from the chip, and shows up
    // in the Marstek app as a new device; set ble_mac to the stock module's
    // BLE address to keep its original identity instead.
    uint8_t mac[6];
    get_mac_address_raw(mac);
    mac[5] = static_cast<uint8_t>(mac[5] + 1);
    char buf[18];
    snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    this->ble_mac_ = buf;
    ESP_LOGW(TAG, "ble_mac not set; using the chip-derived address %s (the battery registers as a new device)", buf);
  }
  this->emulator_.set_ble_mac(this->ble_mac_);

#ifdef USE_BK72XX_BLE_SERVER
  if (this->ble_ != nullptr) {
    // Phone writes go to the MCU, except those to ff06 (the stock module makes
    // all three writable); connection state is reported as +QBLESTAT.
    for (uint16_t uuid : {0xFF01, 0xFF02, 0xFF06}) {
      auto *chr = this->ble_->get_characteristic(uuid);
      if (chr != nullptr)
        chr->add_on_write_callback([this, uuid](const std::vector<uint8_t> &v) {
          this->emulator_.ble_write(uuid, v);
          if (uuid != 0xFF06)
            this->phone_write_callbacks_.call(uuid, v);
        });
    }
    this->ble_->add_on_connection_callback([this](bool connected) { this->emulator_.ble_connected(connected); });
    // For an MCU that will not set Bluetooth up again: its last setup. After
    // the installation over the air there is none, but without Bluetooth
    // nobody could set up the Wi-Fi.
    this->ble_pref_ = global_preferences->make_preference<BleSetup>(BLE_PREF_KEY);
    BleSetup saved{};
    if (this->ble_pref_.load(&saved) && saved.name[0] != '\0') {
      saved.name[sizeof(saved.name) - 1] = '\0';
      this->emulator_.restore_ble(saved.name, saved.service, saved.advertising != 0);
    } else {
      this->emulator_.restore_ble(App.get_name().str().substr(0, 20), 0xFF00, true);
    }
    this->ble_->add_on_mtu_callback([this](uint16_t mtu) { this->emulator_.ble_mtu(mtu); });
  }
#endif

  this->worker_started_ = this->worker_.start(this->mqtt_forwarding_());
  if (!this->worker_started_)
    ESP_LOGE(TAG, "Could not start the network task; cloud forwarding and HTTP are unavailable");
  this->load_certs_();
  this->load_mqtt_();

#ifdef USE_BK72XX
  // After the uart component's begin(), which registered LibreTiny's callback.
  uart_rx_callback_set(MCU_UART_PORT, mcu_uart_rx, &this->rx_ring_);
#endif

  // Power-up: "ready", then the station once the MCU is quiet.
  // ESPHome needs longer to get here than the stock module needs to start, so
  // "ready" is due at once: until then the MCU's commands are lost.
  this->emulator_.power_on(millis(), 0);
}


void HameAtComponent::loop() {
  const uint32_t now = millis();

  // UART from the MCU.
#ifdef USE_BK72XX
  size_t n;
  while ((n = this->rx_ring_.pop(this->rx_buf_, sizeof(this->rx_buf_))) > 0)
    this->emulator_.feed(this->rx_buf_, n, now);
  if (this->rx_ring_.dropped() != this->rx_dropped_) {
    ESP_LOGW(TAG, "UART receive buffer full: %u bytes from the MCU lost",
             static_cast<unsigned>(this->rx_ring_.dropped() - this->rx_dropped_));
    this->rx_dropped_ = this->rx_ring_.dropped();
  }
#else
  int avail = this->available();
  while (avail > 0) {
    size_t n = std::min<size_t>(avail, sizeof(this->rx_buf_));
    if (!this->read_array(this->rx_buf_, n))
      break;
    this->emulator_.feed(this->rx_buf_, n, now);
    avail = this->available();
  }
#endif
  this->emulator_.loop(now);
#ifdef USE_BK72XX_BLE_SERVER
  this->update_ble_window_(now);
#endif
  this->service_sockets_();
  // Once, with all its topics.
  if (this->mqtt_unsaved_ && now - this->mcu_subscribed_ms_ >= 5000) {
    this->mqtt_unsaved_ = false;
    if (this->emulator_.mqtt_connected())
      this->save_mqtt_();
  }

  if (!this->worker_started_)
    return;

  bool up = wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected();
  if (up != this->network_up_) {
    this->network_up_ = up;
    this->worker_.set_network(up);
  }

  std::string topic, payload;
  while (this->worker_.pop_message(topic, payload)) {
    ESP_LOGD(TAG, "cloud -> MCU %s: %s", topic.c_str(), payload.c_str());
    if (!this->emulator_.mqtt_receive(topic, payload))
      ESP_LOGW(TAG, "Message for the MCU on %s dropped", topic.c_str());
  }
  uint32_t id;
  HttpResult result;
  while (this->worker_.pop_http_result(id, result)) {
    auto it = this->http_pending_.find(id);
    if (it == this->http_pending_.end())
      continue;
    auto done = std::move(it->second);
    this->http_pending_.erase(it);
    done(std::move(result));
  }
  std::string line;
  while (this->worker_.pop_log(line))
    ESP_LOGI(TAG, "%s", line.c_str());

  if (now - this->last_status_ms_ > 1000) {
    this->last_status_ms_ = now;
    this->publish_cloud_status_();
  }
}

void HameAtComponent::publish_cloud_status_() {
  std::string st = this->worker_.cloud_state();
  if (st == this->last_cloud_status_)
    return;
  this->last_cloud_status_ = st;
  ESP_LOGD(TAG, "Cloud: %s", st.c_str());
#ifdef USE_TEXT_SENSOR
  if (this->cloud_status_ != nullptr)
    this->cloud_status_->publish_state(st);
#endif
}

void HameAtComponent::set_cloud_enabled(bool enabled) {
  if (enabled == this->cloud_enabled_)
    return;
  this->cloud_enabled_ = enabled;
  ESP_LOGI(TAG, "Cloud access %s", enabled ? "enabled" : "disabled (everything answered locally)");
  if (this->worker_started_)
    this->worker_.set_cloud_enabled(this->mqtt_forwarding_());
}

void HameAtComponent::set_http_mode(HameEndpoint endpoint, CloudMode mode) {
  switch (endpoint) {
    case HameEndpoint::TIME:
      this->time_mode_ = mode;
      break;
    case HameEndpoint::DEVICE_CONFIG:
      this->config_mode_ = mode;
      break;
    case HameEndpoint::REPORTS:
      this->reports_mode_ = mode;
      break;
    case HameEndpoint::FIRMWARE:
      break;  // allow_mcu_ota
  }
}

CloudMode HameAtComponent::http_mode_(HameEndpoint endpoint) const {
  if (!this->cloud_enabled_)
    return CloudMode::LOCAL;
  switch (endpoint) {
    case HameEndpoint::TIME:
      return this->time_mode_;
    case HameEndpoint::DEVICE_CONFIG:
      return this->config_mode_;
    case HameEndpoint::REPORTS:
      return this->reports_mode_;
    case HameEndpoint::FIRMWARE:
      return CloudMode::FORWARD;
  }
  return CloudMode::LOCAL;
}

static const char *mode_name(CloudMode m) {
  return m == CloudMode::FORWARD ? "forward" : m == CloudMode::LOCAL ? "local" : "auto";
}

bool HameAtComponent::send_to_mcu(const std::string &payload, const std::string &topic) {
  std::string t = topic;
  if (t.empty()) {
    const auto &topics = this->emulator_.mqtt_topics();
    if (topics.empty()) {
      ESP_LOGW(TAG, "MCU has no MQTT subscription yet; message dropped");
      return false;
    }
    t = topics.front();
  }
  return this->emulator_.mqtt_receive(t, payload);
}

void HameAtComponent::ble_write_to_mcu(const std::vector<uint8_t> &data, uint16_t uuid) {
  this->emulator_.ble_write(uuid, data);
}

// ---------------------------------------------------------------------------
// Fc41dBackend
// ---------------------------------------------------------------------------

WifiStatus HameAtComponent::wifi_status() {
  WifiStatus st;
  uint8_t mac[6];
  get_mac_address_raw(mac);
  char buf[18];
  snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  st.mac = buf;
  st.connected = wifi::global_wifi_component != nullptr && wifi::global_wifi_component->is_connected();
  if (!st.connected)
    return st;
  st.ssid = WiFi.SSID().c_str();
  st.bssid = WiFi.BSSIDstr().c_str();
  st.rssi = WiFi.RSSI();
  st.channel = WiFi.channel();
  st.ip = ip_str(WiFi.localIP());
  st.gateway = ip_str(WiFi.gatewayIP());
  st.netmask = ip_str(WiFi.subnetMask());
  st.dns = ip_str(WiFi.dnsIP(0));
  return st;
}

void HameAtComponent::scan_wifi_() {
  this->scan_ms_ = millis();
  wifi::global_wifi_component->set_keep_scan_results(true);  // all, not only configured networks
  wifi::global_wifi_component->start_scanning();
}

std::string HameAtComponent::sta_ssid_() {
  // ESPHome has none selected while it scans again after a failure.
  const std::string ssid = wifi::global_wifi_component->get_sta().get_ssid().str();
  if (!ssid.empty())
    this->last_sta_ = ssid;
  return this->last_sta_;
}

std::vector<WifiStatus> HameAtComponent::wifi_networks() {
  std::vector<WifiStatus> found;
  auto *wifi = wifi::global_wifi_component;
  if (wifi->has_sta()) {
    // Not in range, or the wrong password. ESPHome uses the scanner; the name
    // is enough for the device to go on.
    found.resize(1);
    found[0].ssid = this->sta_ssid_();
    found[0].bssid = "00:00:00:00:00:00";
    found[0].rssi = -90;
    found[0].channel = 1;
    return found;
  }
  static constexpr size_t MAX_NETWORKS = 12;
  static constexpr uint32_t SCAN_AGAIN_MS = 15000;
  for (const auto &ap : wifi->get_scan_result()) {
    if (ap.get_is_hidden())
      continue;
    // Strongest first, each name once.
    const std::string name = ap.get_ssid().str();
    size_t at = 0;
    while (at < found.size() && found[at].ssid != name && found[at].rssi >= ap.get_rssi())
      at++;
    if (at < found.size() && found[at].rssi >= ap.get_rssi())
      continue;
    WifiStatus st;
    st.ssid = name;
    char mac[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
    format_mac_addr_upper(ap.get_bssid().data(), mac);
    st.bssid = mac;
    st.rssi = ap.get_rssi();
    st.channel = ap.get_channel();
    st.open = !ap.get_with_auth();
    found.insert(found.begin() + at, st);
    for (size_t j = at + 1; j < found.size(); j++) {
      if (found[j].ssid == st.ssid) {
        found.erase(found.begin() + j);
        break;
      }
    }
    if (found.size() > MAX_NETWORKS)
      found.pop_back();
  }
  if (millis() - this->scan_ms_ > SCAN_AGAIN_MS)  // for the next time
    this->scan_wifi_();
  return found;
}

bool HameAtComponent::wifi_credentials(const std::string &ssid, const std::string &password) {
  // Wi-Fi setup over Bluetooth, from the app or tools/fc41d-ble-flasher.html.
  // The meters and the micro inverter also send a test network of their
  // maker's by themselves, and a B2500 "hellow" when it is reset.
  // An HMG and a Venus go back to the last network by themselves if the new
  // one does not work, maybe after the phone has gone.
  const std::string current = this->wifi_status().ssid;
  const bool back = current.empty() && ssid == this->last_network_;
  if (ssid.empty() || ssid == "hellow" || !(this->emulator_.ble_session() || back)) {
    ESP_LOGD(TAG, "Wi-Fi '%s' ignored: not set up over Bluetooth", ssid.c_str());
    return false;
  }
  if (current == ssid)
    return false;  // already there, whatever the password
  auto *wifi = wifi::global_wifi_component;
  const uint32_t hash = fnv1_hash(ssid + '\n' + password);
  const wifi::WiFiAP sta = wifi->get_sta();
  if (hash == this->credentials_hash_ || (sta.get_ssid() == ssid && sta.get_password() == password))
    return false;  // repeated while joining
  this->credentials_hash_ = hash;
  this->last_sta_ = ssid;
  if (!current.empty())
    this->last_network_ = current;
  ESP_LOGI(TAG, "Wi-Fi '%s' set up over Bluetooth", ssid.c_str());
  wifi->set_keep_scan_results(false);
  wifi->save_wifi_sta(ssid, password);
  wifi->disable();
#ifdef USE_BK72XX
  // The SDK derives the key in a thread of its own, for a second. A join that
  // needs it before it is there can miss it, and does nothing until ESPHome
  // gives up after 46 s; an HMG has gone back to the last network by then. So
  // derive it first: the SDK keeps it.
  if (!password.empty())
    wpa_psk_request(reinterpret_cast<uint8_t *>(const_cast<char *>(ssid.data())), ssid.size(),
                    const_cast<char *>(password.c_str()), nullptr, 0);
#endif
  this->join_ms_ = millis();
  this->set_interval("join", 50, [this]() {
#ifdef USE_BK72XX
    if (wpa_psk_cal_pending() && millis() - this->join_ms_ < 5000)
      return;
#endif
    this->cancel_interval("join");
#ifdef USE_BK72XX
    // LibreTiny does not notice that a scan ended with the radio, and would not
    // start the next one.
    WiFi.scanDelete();
#endif
    wifi::global_wifi_component->enable();
  });
  return true;
}

void HameAtComponent::ble_advertise(const std::string &name, uint16_t service,
                                    const std::vector<uint16_t> & /*chars*/) {
#ifdef USE_BK72XX_BLE_SERVER
  if (this->ble_ != nullptr) {
    ESP_LOGI(TAG, "MCU set up BLE: '%s', service 0x%04X", name.c_str(), service);
    this->ble_window_.start(millis());
    if (!this->ble_closed_)
      this->ble_->start_advertising(name);
    this->ble_active_ = true;
    this->ble_stopped_ = false;
    this->save_ble_(true);
    return;
  }
#endif
  ESP_LOGD(TAG, "MCU asked for BLE advertising as '%s' (no BLE server configured)", name.c_str());
}

void HameAtComponent::ble_stop_advertising() {
#ifdef USE_BK72XX_BLE_SERVER
  if (this->ble_ != nullptr)
    this->ble_->stop_advertising();
  // Saved only at a restart, to spare the flash.
  this->ble_stopped_ = true;
  this->ble_active_ = false;
#endif
}

#ifdef USE_BK72XX_BLE_SERVER
void HameAtComponent::update_ble_window_(uint32_t now) {
  if (this->ble_ == nullptr)
    return;
  const bool closed =
      !this->ble_window_.open(now, this->ble_->is_connected(), !wifi::global_wifi_component->has_sta());
  if (closed == this->ble_closed_)
    return;
  this->ble_closed_ = closed;
  ESP_LOGI(TAG, "Bluetooth %s", closed ? "off until the next start" : "on");
  // The MCU is not told: to it, nobody connects.
  if (closed) {
    this->ble_->stop_advertising();
    this->ble_->disconnect();
  } else if (this->ble_active_) {
    this->ble_->start_advertising(this->emulator_.ble_name());
  }
}
#endif

void HameAtComponent::save_ble_(bool advertising) {
  BleSetup setup{}, saved{};
  strncpy(setup.name, this->emulator_.ble_name().c_str(), sizeof(setup.name) - 1);
  setup.service = this->emulator_.ble_service();
  setup.advertising = advertising;
  if (this->ble_pref_.load(&saved) && memcmp(&saved, &setup, sizeof(setup)) == 0)
    return;
  this->ble_pref_.save(&setup);
  global_preferences->sync();
}

void HameAtComponent::on_shutdown() {
  if (this->ble_stopped_)
    this->save_ble_(false);
}

void HameAtComponent::ble_notify(uint16_t uuid, const std::vector<uint8_t> &data) {
#ifdef USE_BK72XX_BLE_SERVER
  if (this->ble_ != nullptr) {
    auto *chr = this->ble_->get_characteristic(uuid);
    if (chr != nullptr)
      chr->notify(data);
  }
#endif
  this->notify_callbacks_.call(uuid, data);
  this->on_ble_notify_.trigger(data);
}

void HameAtComponent::mqtt_connected(const MqttSession &session) {
  ESP_LOGI(TAG, "MCU MQTT session: %s:%d client '%s'%s", session.host.c_str(), session.port,
           session.client_id.c_str(), session.ssl ? " (TLS)" : "");
  if (this->worker_started_)
    this->worker_.set_session(session);
}

void HameAtComponent::mqtt_closed() {
  if (this->worker_started_)
    this->worker_.clear_session();
}

void HameAtComponent::mqtt_subscribed(const std::string &topic) {
  ESP_LOGD(TAG, "MCU subscribed to %s", topic.c_str());
  this->mcu_subscribed_ms_ = millis();
  if (this->worker_started_)
    this->worker_.subscribe(topic);
  this->mqtt_unsaved_ = true;
}

void HameAtComponent::save_mqtt_() {
  const MqttSession &s = this->emulator_.mqtt_session();
  auto record = std::make_unique<MqttRecord>();
  *record = {};
  record->port = s.port;
  record->keepalive = s.keepalive;
  record->ssl_ctx = s.ssl_ctx;
  record->ssl = s.ssl;
  record->version = s.version;
  size_t used = 0;
  auto put = [&](const std::string &text) {
    if (used + text.size() + 1 < sizeof(record->text))
      memcpy(record->text + used, text.c_str(), text.size());
    used += text.size() + 1;
  };
  for (const std::string *text : {&s.host, &s.client_id, &s.username, &s.password})
    put(*text);
  for (const auto &topic : this->emulator_.mqtt_topics())
    put(topic);
  if (used >= sizeof(record->text))
    return;  // an empty text ends the list
  auto saved = std::make_unique<MqttRecord>();
  // Written if it changed, but not again and again for an MCU that uses a new
  // id each time.
  if (this->mqtt_pref_.load(saved.get()) && memcmp(saved.get(), record.get(), sizeof(MqttRecord)) == 0)
    return;
  if (this->mqtt_saves_ >= 5)
    return;
  this->mqtt_saves_++;
  this->mqtt_pref_.save(record.get());
  global_preferences->sync();
}

void HameAtComponent::load_mqtt_() {
  this->mqtt_pref_ = global_preferences->make_preference<MqttRecord>(MQTT_PREF_KEY);
  auto record = std::make_unique<MqttRecord>();
  if (!this->mqtt_pref_.load(record.get()))
    return;
  record->text[sizeof(record->text) - 1] = '\0';
  MqttSession s;
  s.port = record->port;
  s.keepalive = record->keepalive;
  s.ssl_ctx = record->ssl_ctx;
  s.ssl = record->ssl != 0;
  s.version = record->version;
  const char *at = record->text, *end = record->text + sizeof(record->text);
  auto take = [&]() {
    std::string text = at < end ? at : "";
    at += text.size() + 1;
    return text;
  };
  for (std::string *text : {&s.host, &s.client_id, &s.username, &s.password})
    *text = take();
  std::vector<std::string> topics;
  for (std::string topic = take(); !topic.empty(); topic = take())
    topics.push_back(topic);
  if (!topics.empty())
    this->emulator_.restore_mqtt(s, topics);
}

void HameAtComponent::mqtt_publish(const std::string &topic, const std::string &payload, bool retain) {
  ESP_LOGD(TAG, "MCU -> %s: %s", topic.c_str(), payload.c_str());
  this->on_mcu_publish_.trigger(topic, payload);
  this->publish_callbacks_.call(topic, payload);
  if (this->worker_started_ && this->mqtt_forwarding_())
    this->worker_.publish(topic, payload, retain);
}

bool HameAtComponent::mqtt_broker_echoes() {
  // A connected cloud session delivers the MCU's publishes back to it;
  // otherwise the emulator echoes them itself.
  return this->worker_started_ && this->mqtt_forwarding_() && this->worker_.cloud_state() == "connected";
}

bool HameAtComponent::local_time_(LocalTime &out) {
#ifdef USE_TIME
  if (this->time_ == nullptr)
    return false;
  ESPTime t = this->time_->now();
  if (!t.is_valid())
    return false;
  out = {t.year, t.month, t.day_of_month, t.hour, t.minute, t.second};
  return true;
#else
  return false;
#endif
}

void HameAtComponent::answer_locally_(const HttpRequest &request, std::function<void(HttpResult)> done) {
  // Answer as Marsrelay does: the battery needs the clock reply and its
  // output limits (getDeviceFire); reports are acknowledged.
  LocalTime t;
  bool have_time = this->local_time_(t);
  HttpResult r;
  std::string body(request.body.begin(), request.body.end());
  if (!local_hame_answer(request.method, request.url, body, have_time ? &t : nullptr, r.status, r.body)) {
    ESP_LOGW(TAG, "No valid time for the battery's clock request yet");
    r.status = 0;
    r.error = 702;
  } else {
    ESP_LOGD(TAG, "HTTP %s %s answered locally (%d)", request.method.c_str(), request.url.c_str(), r.status);
  }
  done(r);
}

void HameAtComponent::forward_http_(const HttpRequest &request, std::function<void(HttpResult)> done) {
  if (!this->worker_started_) {
    HttpResult r;
    r.error = 701;
    done(r);
    return;
  }
  HttpJob job;
  job.id = this->next_http_id_++;
  job.method = request.method;
  job.url = request.url;
  job.content_type = request.content_type;
  job.headers = request.headers;
  job.body = request.body;
  this->http_pending_[job.id] = std::move(done);
  this->worker_.http(std::move(job));
}

void HameAtComponent::http_request(const HttpRequest &request, std::function<void(HttpResult)> done) {
  // LAN requests (CT, P1 and Shelly meters) always go out.
  if (!is_hame_cloud_url(request.url)) {
    this->forward_http_(request, std::move(done));
    return;
  }
  const HameEndpoint kind = classify_hame_url(request.url);
  // MCU firmware images: the update is driven by the cloud/app and fetched by
  // the MCU itself. Only let it through when explicitly allowed.
  if (kind == HameEndpoint::FIRMWARE && !(this->allow_mcu_ota_ && this->cloud_enabled_)) {
    ESP_LOGW(TAG, "Blocked an MCU firmware download (%s); set allow_mcu_ota to permit", request.url.c_str());
    HttpResult r;
    r.status = 404;
    done(r);
    return;
  }
  const CloudMode mode = this->http_mode_(kind);
  ESP_LOGV(TAG, "HTTP %s (%s): %s", request.url.c_str(), hame_endpoint_name(kind), mode_name(mode));
  if (mode == CloudMode::LOCAL) {
    this->answer_locally_(request, std::move(done));
    return;
  }
  if (mode == CloudMode::FORWARD) {
    this->forward_http_(request, std::move(done));
    return;
  }
  // AUTO: the real cloud, and the local answer when that fails or is slow.
  // Slow happens: the net worker may be in a TLS handshake (~12 s with a
  // client key), and the MCU ignores commands while it waits for HTTP.
  HttpRequest copy = request;
  auto answered = std::make_shared<bool>(false);  // main loop only
  this->set_timeout(AUTO_HTTP_WAIT_MS, [this, copy, done, answered]() {
    if (*answered)
      return;
    *answered = true;
    ESP_LOGI(TAG, "Cloud slow for %s; answering locally", hame_endpoint_name(classify_hame_url(copy.url)));
    this->answer_locally_(copy, done);
  });
  this->forward_http_(request, [this, copy, done, answered](HttpResult r) {
    if (*answered)
      return;  // answered locally meanwhile
    *answered = true;
    if (r.error == 0 && r.status >= 200 && r.status < 500) {
      done(std::move(r));
      return;
    }
    ESP_LOGI(TAG, "Cloud unavailable for %s (%s); answering locally", hame_endpoint_name(classify_hame_url(copy.url)),
             r.error ? ("error " + std::to_string(r.error)).c_str() : ("HTTP " + std::to_string(r.status)).c_str());
    this->answer_locally_(copy, done);
  });
}

// ---------------------------------------------------------------------------
// Sockets: non-blocking lwIP, serviced from loop(). The MCU reaches its CT
// meter over a UDP service and Shelly meters over TCP.
// ---------------------------------------------------------------------------

void HameAtComponent::socket_open(const SocketSpec &spec, std::function<void(int)> done) {
  this->socket_close(spec.id);
  const bool udp = spec.kind.rfind("UDP", 0) == 0;
  int fd = lwip_socket(AF_INET, udp ? SOCK_DGRAM : SOCK_STREAM, 0);
  if (fd < 0) {
    done(SOCK_ERR_CREATE);
    return;
  }
  int one = 1;
  lwip_fcntl(fd, F_SETFL, lwip_fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
  LiveSocket ls;
  ls.spec = spec;
  ls.fd = fd;
  if (spec.kind == "UDP SERVICE") {
    lwip_setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    lwip_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in local {};
    local.sin_family = AF_INET;
    local.sin_port = htons(spec.local_port);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (lwip_bind(fd, reinterpret_cast<struct sockaddr *>(&local), sizeof(local)) != 0) {
      lwip_close(fd);
      done(SOCK_ERR_BIND);
      return;
    }
    ESP_LOGD(TAG, "Socket %d: UDP service on port %d", spec.id, spec.local_port);
    this->sockets_[spec.id] = ls;
    done(0);
    return;
  }
  struct sockaddr_in remote {};
  remote.sin_family = AF_INET;
  remote.sin_port = htons(spec.port);
  if (!resolve(spec.host, remote.sin_addr)) {
    lwip_close(fd);
    done(SOCK_ERR_DNS);
    return;
  }
  int r = lwip_connect(fd, reinterpret_cast<struct sockaddr *>(&remote), sizeof(remote));
  if (udp || r == 0) {
    ESP_LOGD(TAG, "Socket %d: %s to %s:%d", spec.id, spec.kind.c_str(), spec.host.c_str(), spec.port);
    this->sockets_[spec.id] = ls;
    done(0);
    return;
  }
  if (errno != EINPROGRESS) {
    lwip_close(fd);
    done(SOCK_ERR_CONNECT);
    return;
  }
  ls.connecting = true;
  ls.started = millis();
  ls.open_done = std::move(done);
  this->sockets_[spec.id] = std::move(ls);
}

void HameAtComponent::socket_send(int id, const std::string &data, const std::string &ip, int port) {
  auto it = this->sockets_.find(id);
  if (it == this->sockets_.end() || it->second.connecting)
    return;
  LiveSocket &ls = it->second;
  std::string host = ip.empty() ? ls.spec.host : ip;
  int to_port = ip.empty() ? ls.spec.port : port;
  if (ls.spec.kind == "UDP SERVICE") {
    struct sockaddr_in to {};
    to.sin_family = AF_INET;
    to.sin_port = htons(to_port);
    if (host.empty() || to_port == 0 || !resolve(host, to.sin_addr)) {
      ESP_LOGW(TAG, "Socket %d: no target for %u bytes", id, (unsigned) data.size());
      return;
    }
    lwip_sendto(ls.fd, data.data(), data.size(), 0, reinterpret_cast<struct sockaddr *>(&to), sizeof(to));
    return;
  }
  lwip_send(ls.fd, data.data(), data.size(), 0);
}

void HameAtComponent::socket_close(int id) {
  auto it = this->sockets_.find(id);
  if (it == this->sockets_.end())
    return;
  lwip_close(it->second.fd);
  this->sockets_.erase(it);
}

void HameAtComponent::service_sockets_() {
  char buf[1460];
  for (auto it = this->sockets_.begin(); it != this->sockets_.end();) {
    int id = it->first;
    LiveSocket &ls = it->second;
    if (ls.connecting) {
      int err = 0;
      socklen_t len = sizeof(err);
      fd_set wfds;
      FD_ZERO(&wfds);
      FD_SET(ls.fd, &wfds);
      struct timeval tv {};
      int ready = lwip_select(ls.fd + 1, nullptr, &wfds, nullptr, &tv);
      if (ready > 0) {
        lwip_getsockopt(ls.fd, SOL_SOCKET, SO_ERROR, &err, &len);
      } else if (millis() - ls.started < SOCK_CONNECT_TIMEOUT_MS) {
        ++it;
        continue;
      } else {
        err = ETIMEDOUT;
      }
      auto done = std::move(ls.open_done);
      if (err != 0) {
        lwip_close(ls.fd);
        it = this->sockets_.erase(it);
        if (done)
          done(SOCK_ERR_CONNECT);
        continue;
      }
      ls.connecting = false;
      if (done)
        done(0);
      ++it;
      continue;
    }
    bool closed = false;
    for (int guard = 0; guard < 8; guard++) {
      struct sockaddr_in from {};
      socklen_t from_len = sizeof(from);
      int n = lwip_recvfrom(ls.fd, buf, sizeof(buf), 0, reinterpret_cast<struct sockaddr *>(&from), &from_len);
      if (n > 0) {
        char ip[16] = "";
        if (from_len >= sizeof(from) && from.sin_family == AF_INET)
          lwip_inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        this->emulator_.socket_received(id, std::string(buf, n), ip, ntohs(from.sin_port));
        continue;
      }
      if (n == 0 && ls.spec.kind.rfind("TCP", 0) == 0)
        closed = true;
      else if (n < 0 && errno != EWOULDBLOCK && errno != EAGAIN)
        closed = ls.spec.kind.rfind("TCP", 0) == 0;
      break;
    }
    if (closed) {
      lwip_close(ls.fd);
      it = this->sockets_.erase(it);
      this->emulator_.socket_closed(id);
      continue;
    }
    ++it;
  }
}

// The MCU uploads its certificates only when it starts itself. The stock module
// has them in flash; without them, the cloud link would stay down after every
// restart of the module alone (update, watchdog, reboot_timeout).
static const char *const CERT_KINDS[] = {"CA", "User Cert", "User Key"};
static constexpr uint32_t CERT_PREF_KEY = 0x48414D45;  // "HAME": the records; +1..+3: the texts
static constexpr size_t CERT_SIZE_MAX = 3072;          // has to fit into a 4 KB sector of the storage

static int cert_index(const std::string &kind) {
  for (size_t i = 0; i < sizeof(CERT_KINDS) / sizeof(CERT_KINDS[0]); i++) {
    if (kind == CERT_KINDS[i])
      return i;
  }
  return -1;
}

void HameAtComponent::load_certs_() {
  this->cert_records_pref_ = global_preferences->make_preference(sizeof(this->cert_records_), CERT_PREF_KEY);
  if (!this->cert_records_pref_.load(&this->cert_records_))
    memset(this->cert_records_, 0, sizeof(this->cert_records_));
  std::string pems[CERTS];
  bool complete = true;
  for (size_t i = 0; i < CERTS; i++) {
    const CertRecord &r = this->cert_records_[i];
    this->cert_prefs_[i] = global_preferences->make_preference(r.size, CERT_PREF_KEY + 1 + i);
    if (r.size != 0 && r.size <= CERT_SIZE_MAX) {
      pems[i].resize(r.size);
      if (!this->cert_prefs_[i].load(reinterpret_cast<uint8_t *>(&pems[i][0]), r.size) ||
          Fc41dEmulator::cert_checksum(pems[i]) != r.checksum)
        pems[i].clear();
    }
    complete = complete && !pems[i].empty();
  }
  // The B2500 looks at the key only: without the full set, let it upload all.
  if (!complete)
    return;
  for (size_t i = 0; i < CERTS; i++) {
    this->emulator_.restore_cert(CERT_KINDS[i], pems[i]);
    if (this->worker_started_)
      this->worker_.set_credential(CERT_KINDS[i], std::move(pems[i]));
  }
}

void HameAtComponent::save_cert_record_(size_t index, const CertRecord &record) {
  this->cert_records_[index] = record;
  this->cert_records_pref_.save(&this->cert_records_);
}

void HameAtComponent::ssl_cert(const std::string &kind, const std::vector<uint8_t> &data) {
  ESP_LOGD(TAG, "MCU uploaded %s (%u bytes)", kind.c_str(), (unsigned) data.size());
  const int index = cert_index(kind);
  if (index < 0) {
    ESP_LOGW(TAG, "Unknown certificate kind '%s'", kind.c_str());
    return;
  }
  // Written at once (if it changed): the MCU waits for the answer, and a copy
  // that waits for the next regular write would take RAM from the handshake.
  const bool fits = !data.empty() && data.size() <= CERT_SIZE_MAX;
  bool saved = fits && this->cert_prefs_[index].save(data.data(), data.size());
  const uint16_t checksum = Fc41dEmulator::cert_checksum(std::string(data.begin(), data.end()));
  this->save_cert_record_(index, saved ? CertRecord{static_cast<uint16_t>(data.size()), checksum} : CertRecord{});
  saved = this->cert_records_pref_.sync() && saved;
  if (!saved)
    ESP_LOGW(TAG, "%s not saved: after a restart of the module it is missing until the MCU restarts", kind.c_str());
  // Only the net worker keeps them (for the cloud link): RAM is short, and
  // the TLS handshake with a client certificate needs every KB.
  if (this->worker_started_)
    this->worker_.set_credential(kind, std::string(data.begin(), data.end()));
}

void HameAtComponent::ssl_cert_deleted(const std::string &kind) {
  // Written with the next upload, or soon: mostly the same one comes back.
  const int index = cert_index(kind);
  if (index >= 0)
    this->save_cert_record_(index, CertRecord{});
}

void HameAtComponent::module_restart() {
  ESP_LOGI(TAG, "MCU restarted the module");
  this->ble_window_.restart();
#ifdef USE_BK72XX_BLE_SERVER
  if (this->ble_ != nullptr) {
    // As with the stock module, a phone notices the restart, and finds the
    // device again once the MCU has set Bluetooth up.
    this->ble_active_ = false;
    this->ble_->stop_advertising();
    this->ble_->disconnect();
  }
#endif
  if (this->worker_started_)
    this->worker_.clear_session();
}

void HameAtComponent::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Hame AT emulator:\n"
                "  BLE MAC: %s\n"
                "  Cloud access: %s\n"
                "    MQTT: %s, time: %s, device config: %s, reports: %s\n"
                "  MCU OTA: %s",
                this->ble_mac_.c_str(), this->cloud_enabled_ ? "on" : "off (all local)", mode_name(this->mqtt_mode_),
                mode_name(this->time_mode_), mode_name(this->config_mode_), mode_name(this->reports_mode_),
                this->allow_mcu_ota_ ? "allowed" : "blocked");
}

}  // namespace esphome::hame_at
