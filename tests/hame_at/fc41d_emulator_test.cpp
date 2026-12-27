// Fc41dEmulator driven through a B2500-style session. Command lines are the
// format strings from the HMA-1 V255 / HMB-1 V144 / HMJ-2 V118 MCU images with
// values filled in. Formats and timing follow marsemu, which runs those images
// against a module model, and captures from a stock module (docs/design.md
// §3.2).

#include "fc41d_emulator.h"
#include "test_util.h"

#include <functional>
#include <map>

using namespace esphome::hame_at;

struct FakeBackend : Fc41dBackend {
  WifiStatus wifi;
  std::vector<std::pair<uint16_t, std::vector<uint8_t>>> notifications;
  std::vector<std::pair<std::string, std::string>> published;
  std::vector<bool> retained;
  bool broker_echoes{false};
  std::vector<std::pair<std::string, std::string>> last_headers;
  std::vector<std::string> subscribed;
  std::vector<std::string> requests;
  std::vector<std::pair<std::string, size_t>> certs;
  std::function<void(HttpResult)> pending_http;
  bool answer_http_now{false};
  HttpResult http_answer;
  std::string adv_name;
  uint16_t adv_service{0};
  std::vector<uint16_t> adv_chars;
  int restarts{0};
  std::string creds;
  MqttSession session;
  int sessions{0};
  int closed{0};
  std::vector<SocketSpec> opened;
  std::vector<std::string> sent;
  std::vector<int> socket_closes;

  WifiStatus wifi_status() override { return wifi; }
  bool wifi_credentials(const std::string &ssid, const std::string &pw) override {
    creds = ssid + "/" + pw;
    return joins && ssid != joining && (joining = ssid, true);
  }
  std::vector<WifiStatus> wifi_networks() override { return networks; }
  std::vector<WifiStatus> networks;
  bool joins{false};  // takes networks from the app
  std::string joining;
  void ble_advertise(const std::string &name, uint16_t svc, const std::vector<uint16_t> &chars) override {
    adv_name = name;
    adv_service = svc;
    adv_chars = chars;
  }
  void ble_stop_advertising() override { adv_name.clear(); }
  void ble_notify(uint16_t uuid, const std::vector<uint8_t> &data) override { notifications.push_back({uuid, data}); }
  void mqtt_connected(const MqttSession &s) override {
    session = s;
    sessions++;
  }
  void mqtt_closed() override { closed++; }
  void mqtt_subscribed(const std::string &topic) override { subscribed.push_back(topic); }
  void mqtt_publish(const std::string &topic, const std::string &payload, bool retain) override {
    published.push_back({topic, payload});
    retained.push_back(retain);
  }
  bool mqtt_broker_echoes() override { return broker_echoes; }
  void http_request(const HttpRequest &req, std::function<void(HttpResult)> done) override {
    last_headers = req.headers;
    requests.push_back(req.method + " " + req.url +
                       (req.body.empty() ? "" : " " + std::string(req.body.begin(), req.body.end())));
    if (answer_http_now)
      done(http_answer);
    else
      pending_http = done;
  }
  void socket_open(const SocketSpec &spec, std::function<void(int)> done) override {
    opened.push_back(spec);
    done(0);
  }
  void socket_send(int id, const std::string &data, const std::string &ip, int port) override {
    sent.push_back(std::to_string(id) + ":" + data + "@" + ip + ":" + std::to_string(port));
  }
  void socket_close(int id) override { socket_closes.push_back(id); }
  std::map<std::string, std::string> pems;
  bool ssl_cert_read(const std::string &kind, std::string &out) override {
    auto it = pems.find(kind);
    if (it == pems.end())
      return false;
    out = it->second;
    return true;
  }
  void ssl_cert(const std::string &kind, const std::vector<uint8_t> &data) override {
    pems[kind] = std::string(data.begin(), data.end());
    certs.push_back({kind, data.size()});
  }
  void ssl_cert_deleted(const std::string &kind) override { pems.erase(kind); }
  void module_restart() override { restarts++; }
};

struct Harness {
  FakeBackend backend;
  Fc41dEmulator emu{&backend};
  std::string out;
  uint32_t now{1000};

  explicit Harness(bool boot = true) {
    emu.engine().set_output([this](const uint8_t *d, size_t n) { out.append(reinterpret_cast<const char *>(d), n); });
    emu.set_ble_mac("AA:BB:CC:DD:EE:FF");
    backend.wifi.connected = true;
    backend.wifi.ssid = "home";
    backend.wifi.bssid = "11:22:33:44:55:66";
    backend.wifi.rssi = -61;
    backend.wifi.channel = 6;
    backend.wifi.ip = "192.168.1.50";
    backend.wifi.gateway = "192.168.1.1";
    backend.wifi.netmask = "255.255.255.0";
    backend.wifi.dns = "192.168.1.1";
    backend.wifi.mac = "c8:47:8c:00:00:01";
    if (boot) {
      emu.power_on(now);
      tick(Fc41dEmulator::BOOT_MS);
      tick(Fc41dEmulator::WIFI_IDLE_MS);
      tick(Fc41dEmulator::DHCP_MS);
      out.clear();
    }
  }
  void send(const std::string &s) { emu.feed(reinterpret_cast<const uint8_t *>(s.data()), s.size(), now); }
  // Send a command, then let 100 ms pass so delayed URCs arrive.
  std::string cmd(const std::string &line, uint32_t wait = 100) {
    out.clear();
    send(line + "\r\n");
    tick(wait);
    std::string o = out;
    out.clear();
    return o;
  }
  void tick(uint32_t ms) {
    // advance in 10 ms steps, like a main loop
    for (uint32_t t = 0; t < ms; t += 10) {
      now += 10;
      emu.loop(now);
    }
  }
};

static void test_boot_and_wifi() {
  Harness h(false);
  h.emu.power_on(h.now);
  h.tick(Fc41dEmulator::BOOT_MS - 100);
  EXPECT_STR(h.out, "");
  h.tick(200);
  EXPECT_STR(h.out, "\r\nready\r\n");
  h.out.clear();
  // The MCU keeps talking: no Wi-Fi URC while it is busy.
  for (int i = 0; i < 5; i++) {
    h.cmd("AT", 1000);
  }
  EXPECT(h.out.find("QSTASTAT") == std::string::npos);
  EXPECT(!h.emu.wifi_announced());
  // Quiet for 2.5 s: WLAN_CONNECTED, then GOT_IP 100 ms later.
  h.out.clear();
  uint32_t quiet_since = h.now - 1000;  // the last AT was 1000 ms ago
  while (h.out.empty() && h.now - quiet_since < 5000)
    h.tick(10);
  EXPECT(h.now - quiet_since >= Fc41dEmulator::WIFI_IDLE_MS);
  EXPECT_STR(h.out, "+QSTASTAT:WLAN_CONNECTED\r\n");  // no leading CRLF (stock)
  h.out.clear();
  h.tick(Fc41dEmulator::DHCP_MS - 10);
  EXPECT_STR(h.out, "");
  h.tick(20);
  EXPECT_STR(h.out, "+QSTASTAT:GOT_IP\r\n");
  EXPECT(h.emu.wifi_announced());

  EXPECT_STR(h.cmd("AT+QSTAST"), "+QSTAST:STATION_UP\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QGETWIFISTATE"),
             "+QGETWIFISTATE:ssid=home,bssid=11:22:33:44:55:66,rssi=-61,channel=6,cipher_type=CCMP\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QGETIP=station"),
             "+QGETIP:ip:192.168.1.50,gate:192.168.1.1,mask:255.255.255.0,dns:192.168.1.1\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QWLMAC"), "+QWLMAC:c8:47:8c:00:00:01\r\nOK\r\n");

  // Station lost and back.
  h.out.clear();
  h.backend.wifi.connected = false;
  h.tick(10);
  EXPECT_STR(h.out, "+QSTASTAT:WLAN DISCONNECTED\r\n+QSTASTAT:WLAN_DISCONNECTED\r\n");
  EXPECT_STR(h.cmd("AT+QSTAST"), "+QSTAST:STATION_DOWN\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QGETWIFISTATE"), "ERROR\r\n");
  EXPECT_STR(h.cmd("AT+QGETIP=station"),
             "+QGETIP:ip:0.0.0.0,gate:0.0.0.0,mask:0.0.0.0,dns:0.0.0.0\r\nOK\r\n");
  h.backend.wifi.connected = true;
  h.out.clear();
  h.tick(3000);
  EXPECT(h.out.find("+QSTASTAT:WLAN_CONNECTED") != std::string::npos);
  EXPECT(h.out.find("+QSTASTAT:GOT_IP") != std::string::npos);
}

static void test_deaf_until_ready() {
  Harness h(false);
  h.emu.power_on(h.now);
  EXPECT_STR(h.cmd("AT", 200), "");
  h.tick(Fc41dEmulator::BOOT_MS);
  EXPECT_STR(h.out, "\r\nready\r\n");
  EXPECT_STR(h.cmd("AT"), "OK\r\n");
  // The CT003 goes on right after AT+QRST, also in the same burst.
  EXPECT_STR(h.cmd("AT+QRST\r\nAT", 10), "OK\r\n");
  EXPECT_STR(h.cmd("AT", 300), "");
  h.tick(Fc41dEmulator::BOOT_MS);
  EXPECT_STR(h.out, "\r\nready\r\n");
  EXPECT_STR(h.cmd("AT"), "OK\r\n");
}

static void test_mqtt_before_got_ip() {
  Harness h(false);
  h.backend.wifi.connected = false;
  h.emu.power_on(h.now);
  h.tick(Fc41dEmulator::BOOT_MS);
  EXPECT(h.cmd("AT+QSTAST", 20).find("+QSTAST:STATION_DOWN") != std::string::npos);
  h.backend.wifi.connected = true;
  h.cmd("AT+QSTAST", 10);
  EXPECT(h.cmd("AT+QSTAST", 1).find("+QSTAST:STATION_UP") != std::string::npos);
  std::string all = h.cmd("AT+QMTOPEN=0,\"broker\",8883", 1000);
  EXPECT(all.find("+QMTOPEN: 0,0") != std::string::npos);
  EXPECT(all.find("+QSTASTAT:GOT_IP") != std::string::npos);
}

static void test_session_goes_on_after_a_module_restart() {
  MqttSession session;
  session.client_id = "mst_aabbccddeeff";
  const std::string topic = "hame_energy/HMB-1/App/aabbccddeeff/ctrl";
  auto busy = [](Harness &h, int seconds) {
    for (int i = 0; i < seconds; i++)
      h.cmd("AT+QISTATE?", 1000);
  };
  // The hint comes first; an MCU that ignores it keeps its old session.
  Harness h;
  h.emu.restore_mqtt(session, {topic});
  busy(h, 50);
  EXPECT(!h.emu.mqtt_connected());
  busy(h, 12);
  EXPECT(h.emu.mqtt_connected());
  EXPECT_STR(h.backend.session.client_id, "mst_aabbccddeeff");
  EXPECT_EQ(h.backend.subscribed.size(), 1u);
  EXPECT(h.emu.mqtt_receive(topic, "cd=1"));
  h.out.clear();
  busy(h, 200);
  EXPECT(h.out.find("+QMTSTAT") == std::string::npos);

  // Not if the MCU sets itself up, even without MQTT in the end.
  for (const char *command : {"AT+QMTCFG=\"version\",0,4", "AT+QSSLCERT=\"CA\",0", "AT+QRST"}) {
    Harness g;
    g.emu.restore_mqtt(session, {topic});
    g.cmd(command);
    busy(g, 200);
    EXPECT(!g.emu.mqtt_connected());
  }
}

static void test_session_lost_with_a_module_restart() {
  auto hints = [](const std::string &s) {
    int n = 0;
    for (size_t p = 0; (p = s.find("+QMTSTAT: 0,1", p)) != std::string::npos; p++)
      n++;
    return n;
  };
  // The MCU goes on after the module's restart, but opens no MQTT session.
  Harness h;
  auto polls = [&h](int seconds) {
    std::string all;
    for (int i = 0; i < seconds; i++)
      all += h.cmd("AT+QISTATE?", 1000);
    return all;
  };
  EXPECT_EQ(hints(polls(40)), 0);
  EXPECT_EQ(hints(polls(10)), 1);
  h.cmd("AT+QMTOPEN=0,\"broker\",8883");
  EXPECT_EQ(hints(polls(200)), 0);
  // An MCU without MQTT is not told for ever.
  Harness g;
  g.out.clear();
  g.tick(400000);
  EXPECT_EQ(hints(g.out), 3);
}

static void test_ble_goes_on_after_a_module_restart() {
  // The MCU did not restart, so it does not set Bluetooth up again, and it
  // still believes in the phone that was connected.
  Harness h(false);
  h.emu.restore_ble("MST_X_0001", 0xFF00, true);
  h.emu.power_on(h.now);
  h.tick(Fc41dEmulator::BLE_RESUME_MS - 1000);
  EXPECT_STR(h.backend.adv_name, "");
  h.cmd("AT+QISTATE?");
  h.out.clear();
  h.tick(2000);
  EXPECT_STR(h.backend.adv_name, "MST_X_0001");
  EXPECT_EQ(h.backend.adv_service, 0xFF00);
  EXPECT(h.out.find("+QBLESTAT:DISCONNECTED") != std::string::npos);
  EXPECT(h.cmd("AT+QBLESTAT").find("+QBLESTAT:ADVERTISING") != std::string::npos);

  // It did restart, or it had stopped advertising: left to the MCU.
  Harness g(false), s(false);
  g.emu.restore_ble("MST_X_0001", 0xFF00, true);
  s.emu.restore_ble("MST_X_0001", 0xFF00, false);
  for (Harness *x : {&g, &s}) {
    x->emu.power_on(x->now);
    x->tick(Fc41dEmulator::BOOT_MS);
  }
  // The stock module's name until the MCU sets one, also when one was saved.
  EXPECT_STR(g.cmd("AT+QBLENAME?"), "+QBLENAME:Quec_BT\r\nOK\r\n");
  g.cmd("AT+QBLENAME=MST_X_0002");
  EXPECT_STR(g.cmd("AT+QBLENAME?"), "+QBLENAME:MST_X_0002\r\nOK\r\n");
  g.cmd("AT+QBLEINIT=2");
  for (Harness *x : {&g, &s}) {
    x->out.clear();
    x->tick(2 * Fc41dEmulator::BLE_RESUME_MS);
    EXPECT_STR(x->backend.adv_name, "");
    EXPECT(x->out.find("QBLESTAT") == std::string::npos);
  }
  s.cmd("AT+QBLEADVSTART");  // without the name again
  EXPECT_STR(s.backend.adv_name, "MST_X_0001");
}

static void test_wifi_asked_and_reannounce() {
  // Asking for the station state announces it without waiting for quiet.
  Harness h(false);
  h.emu.power_on(h.now);
  h.tick(Fc41dEmulator::BOOT_MS);
  h.out.clear();
  EXPECT_STR(h.cmd("AT+QSTAST", 0), "+QSTAST:STATION_DOWN\r\nOK\r\n");
  h.tick(10);
  EXPECT(h.out.find("+QSTASTAT:WLAN_CONNECTED") != std::string::npos);
  h.tick(300);
  EXPECT(h.emu.wifi_announced());

  // The MCU never uses the network: announced again after 8 s, at most 3 times.
  h.out.clear();
  h.tick(Fc41dEmulator::REANNOUNCE_MS + 400);
  EXPECT(h.out.find("+QSTASTAT:WLAN_CONNECTED") != std::string::npos);
  int count = 1;
  for (int i = 0; i < 6; i++) {
    h.out.clear();
    h.tick(Fc41dEmulator::REANNOUNCE_MS + 400);
    count += h.out.find("+QSTASTAT:WLAN_CONNECTED") != std::string::npos;
  }
  EXPECT_EQ(count, 3);

  // A firmware that uses the network is left alone.
  Harness g;
  g.cmd("AT+QMTOPEN=0,\"eu.hamedata.com\",8883");
  g.out.clear();
  g.tick(Fc41dEmulator::REANNOUNCE_MS * 2);
  EXPECT(g.out.find("QSTASTAT") == std::string::npos);

  // Credentials from the app: OK, the station stays up (a B2500 asks
  // QGETWIFISTATE right away, and repeats the command every 1.5 s), and the
  // join URCs follow.
  EXPECT_STR(g.cmd("AT+QSTAAPINFODEF=myssid,secret"), "OK\r\n");
  EXPECT_STR(g.backend.creds, "myssid/secret");
  EXPECT(g.cmd("AT+QGETWIFISTATE").find("+QGETWIFISTATE:ssid=") != std::string::npos);
  g.out.clear();
  g.tick(Fc41dEmulator::REJOIN_URC_MS + Fc41dEmulator::DHCP_MS + 10);
  EXPECT(g.out.find("+QSTASTAT:WLAN_CONNECTED") != std::string::npos);
  EXPECT(g.out.find("+QSTASTAT:GOT_IP") != std::string::npos);
  g.cmd("AT+QSTAAPINFODEF=myssid,secret");  // repeated: still up
  EXPECT(g.cmd("AT+QGETWIFISTATE").find("+QGETWIFISTATE:ssid=") != std::string::npos);

  g.cmd("AT+QSTAAPINFODEF=myssid,a,b\"c");  // not quoted, so all of the rest
  EXPECT_STR(g.backend.creds, "myssid/a,b\"c");
  g.cmd("AT+QSTAAPINFODEF=\"myssid\",\"secret\"");
  EXPECT_STR(g.backend.creds, "myssid/secret");

  // A Jupiter waits for a network in the list before it starts Bluetooth.
  Harness n;
  EXPECT(n.cmd("AT+QWSCAN").find("+QWSCAN:\"" + n.backend.wifi.ssid + "\",WPA2_AES_PSK,") == 0);
  n.backend.wifi.connected = false;
  WifiStatus near;
  near.ssid = "near";
  near.bssid = "02:00:00:00:00:0A";
  near.rssi = -40;
  near.channel = 11;
  n.backend.networks = {near, near};
  n.backend.networks[1].ssid = "guest";
  n.backend.networks[1].open = true;
  n.cmd("AT");  // and the URCs for the lost network
  EXPECT_STR(n.cmd("AT+QWSCAN"), "+QWSCAN:\"near\",WPA2_AES_PSK,60,02:00:00:00:00:0a,11\r\n"
                                 "+QWSCAN:\"guest\",OPEN,60,02:00:00:00:00:0a,11\r\nOK\r\n");

  // Another network: down at once, even while the status is still that of the
  // old one, and up when the new one is joined, however often a B2500 repeats
  // the command meanwhile.
  g.backend.joins = true;
  const std::string left = g.cmd("AT+QSTAAPINFODEF=other,secret");
  EXPECT(left.find("OK\r\n") == 0);
  EXPECT(left.find("+QMTSTAT: 0,1") != std::string::npos);  // the MQTT session went with it
  EXPECT_STR(g.cmd("AT+QGETWIFISTATE"), "ERROR\r\n");
  g.backend.wifi.connected = false;
  for (int i = 0; i < 20; i++) {
    g.cmd("AT+QSTAAPINFODEF=other,secret");
    EXPECT_STR(g.cmd("AT+QGETWIFISTATE"), "ERROR\r\n");
    g.tick(500);
  }
  EXPECT(!g.emu.wifi_announced());
  g.backend.wifi.connected = true;
  g.out.clear();
  g.cmd("AT+QSTAAPINFODEF=other,secret");
  g.tick(Fc41dEmulator::DHCP_MS + 10);
  EXPECT(g.out.find("+QSTASTAT:GOT_IP") != std::string::npos);
  EXPECT(g.cmd("AT+QGETWIFISTATE").find("+QGETWIFISTATE:ssid=") != std::string::npos);
}

static void test_system() {
  Harness h;
  EXPECT_STR(h.cmd("AT"), "OK\r\n");
  // The MCU reports the part after "_" to the cloud (fcv=202409090159).
  EXPECT_STR(h.cmd("AT+QVERSION"), "+QVERSION:FC41DAAR18A04M02_HM.bin_202409090159\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QWLANOTA=http://x/fc41d.rbl"), "ERROR\r\n");
  // AT+QRST: OK, pending output dropped, "ready" later, Wi-Fi again.
  h.send("AT+QMTOPEN=0,\"eu.hamedata.com\",8883\r\nAT+QRST\r\n");
  EXPECT_EQ(h.backend.restarts, 1);
  h.out.clear();
  h.tick(200);
  EXPECT(h.out.find("+QMTOPEN") == std::string::npos);
  EXPECT(h.emu.booting());
  h.tick(Fc41dEmulator::BOOT_MS);
  EXPECT_STR(h.out, "\r\nready\r\n");
  EXPECT(!h.emu.wifi_announced());
}

static void test_ble() {
  Harness h;
  EXPECT_STR(h.cmd("AT+QBLEINIT=2"), "OK\r\n");
  // Lower case, like the stock module (the configured MAC is upper case).
  EXPECT_STR(h.cmd("AT+QBLEADDR?"), "+QBLEADDR:aa:bb:cc:dd:ee:ff\r\nOK\r\n");
  h.cmd("AT+QBLENAME=HMA-1_EEFF");
  h.cmd("AT+QBLEGATTSSRV=FF00");
  h.cmd("AT+QBLEGATTSCHAR=ff01");
  h.cmd("AT+QBLEGATTSCHAR=ff02");
  h.cmd("AT+QBLEGATTSCHAR=ff06");
  h.cmd("AT+QBLEADVPARAM=150,150");
  EXPECT_STR(h.cmd("AT+QBLEADVSTART"), "OK\r\n");
  EXPECT_STR(h.backend.adv_name, "HMA-1_EEFF");
  EXPECT_EQ(h.backend.adv_service, 0xFF00);
  EXPECT_EQ(h.backend.adv_chars.size(), 3u);
  EXPECT_STR(h.cmd("AT+QBLESTAT"), "+QBLESTAT:ADVERTISING\r\nOK\r\n");

  // A write without a session opens one first.
  h.out.clear();
  h.emu.ble_write(0xFF01, {0x73, 0x06, 0x23, 0x03, 0x01, 0x54});
  EXPECT_STR(h.out, std::string("+QBLESTAT:CONNECTED\r\n\x73\x06\x23\x03\x01\x54", 27));
  h.out.clear();
  h.emu.ble_mtu(527);  // ESPHome's stack with a Mac; the stock module reports 512
  EXPECT_STR(h.out, "+QBLEMTU:<512>\r\n");
  EXPECT(h.emu.ble_session());

  // ff06 is the module's own, as in Hame's builds.
  h.out.clear();
  h.emu.ble_write(0xFF06, {0x73, 0x06, 0x23, 0x03, 0x01, 0x54});
  EXPECT_STR(h.out, "");
  EXPECT_EQ(h.backend.notifications.back().first, 0xFF06);
  EXPECT(h.backend.notifications.back().second == std::vector<uint8_t>({0xAA, 0x01, 0x02, 0x03}));

  // Hex payload.
  EXPECT_STR(h.cmd("AT+QBLEGATTSNTFY=ff02,6,730623030154"), "OK\r\n");
  EXPECT_EQ(h.backend.notifications.back().second.size(), 6u);
  EXPECT_EQ(h.backend.notifications.back().second[0], 0x73);
  // Raw binary payload with CR and LF inside: taken by length.
  std::string raw("\x73\x08\x0d\x0a\x41\x54\x0d\x0a", 8);
  h.out.clear();
  h.send("AT+QBLEGATTSNTFY=ff02,8," + raw + "\r\n");
  h.tick(10);
  EXPECT_STR(h.out, "OK\r\n");
  EXPECT_EQ(h.backend.notifications.back().second.size(), 8u);
  EXPECT_EQ(h.backend.notifications.back().second[3], 0x0a);
  // Hex arriving in pieces is not mistaken for raw bytes.
  h.out.clear();
  h.send("AT+QBLEGATTSNTFY=ff02,4,7306");
  h.tick(10);
  EXPECT_STR(h.out, "");
  h.send("2303\r\n");
  h.tick(10);
  EXPECT_STR(h.out, "OK\r\n");
  EXPECT_EQ(h.backend.notifications.back().second.size(), 4u);
  EXPECT_EQ(h.backend.notifications.back().second[2], 0x23);
  // Cell info as text.
  EXPECT_STR(h.cmd("AT+QBLEGATTSNTFY=ff02,10_24_25_3162_3160_3161"), "OK\r\n");
  auto &cells = h.backend.notifications.back().second;
  EXPECT_STR(std::string(cells.begin(), cells.end()), "10_24_25_3162_3160_3161");

  // QBLETRANMODE: transparent at once. MCU bytes become notifications on
  // ff02 (an AT line too), phone writes stay raw, "+++" goes back to AT.
  EXPECT_STR(h.cmd("AT+QBLETRANMODE=ff02"), "OK\r\n");
  size_t before = h.backend.notifications.size();
  h.out.clear();
  h.send("hello\r\nAT\r\n");
  h.tick(50);
  EXPECT_STR(h.out, "");
  EXPECT_EQ(h.backend.notifications.size(), before + 1);
  EXPECT_EQ(h.backend.notifications.back().first, 0xFF02);
  auto &tran = h.backend.notifications.back().second;
  EXPECT_STR(std::string(tran.begin(), tran.end()), "hello\r\nAT\r\n");
  h.emu.ble_write(0xFF01, {0x01, 0x02});
  EXPECT_STR(h.out, std::string("\x01\x02", 2));
  h.out.clear();
  h.tick(1000);
  h.send("+++");
  h.tick(1000);
  EXPECT_STR(h.out, "OK\r\n");
  EXPECT_EQ(h.backend.notifications.size(), before + 1);
  EXPECT_STR(h.cmd("AT+QBLESTAT"), "+QBLESTAT:CONNECTED\r\nOK\r\n");

  h.out.clear();
  h.emu.ble_connected(false);
  EXPECT_STR(h.out, "+QBLESTAT:DISCONNECTED\r\n");
  // Stock module: no central, no notification.
  EXPECT_STR(h.cmd("AT+QBLEGATTSNTFY=ff02,6,730623030154"), "ERROR\r\n");
  // It advertises again by itself.
  EXPECT_STR(h.cmd("AT+QBLESTAT"), "+QBLESTAT:ADVERTISING\r\nOK\r\n");

  // Bluetooth turned off in the app: not INIT, or the MCU sets it up again.
  h.emu.ble_connected(true);
  EXPECT_STR(h.cmd("AT+QBLEADVSTOP"), "ERROR\r\n");
  h.emu.ble_connected(false);
  EXPECT_STR(h.cmd("AT+QBLEADVSTOP"), "OK\r\n");
  EXPECT_STR(h.backend.adv_name, "");
  EXPECT_STR(h.cmd("AT+QBLESTAT"), "+QBLESTAT:NOADVERTISING\r\nOK\r\n");
  h.cmd("AT+QBLEADVSTART");
  EXPECT_STR(h.backend.adv_name, "HMA-1_EEFF");
  EXPECT_STR(h.cmd("AT+QBLESTAT"), "+QBLESTAT:ADVERTISING\r\nOK\r\n");
  h.cmd("AT+QBLEDEINIT");
  EXPECT_STR(h.backend.adv_name, "");
  EXPECT_STR(h.cmd("AT+QBLESTAT"), "+QBLESTAT:NOINIT\r\nOK\r\n");
}

static void test_mqtt() {
  Harness h;
  // Without a session the stock module answers ERROR.
  EXPECT_STR(h.cmd("AT+QMTPUB=0,0,0,0,\"t\",1,\"x\""), "ERROR\r\n");
  EXPECT_STR(h.cmd("AT+QMTCONN=0,\"x\""), "ERROR\r\n");
  EXPECT_STR(h.cmd("AT+QMTSUB=0,1,\"t\",0"), "ERROR\r\n");
  EXPECT_STR(h.cmd("AT+QMTDISC=0"), "ERROR\r\n");
  EXPECT_STR(h.cmd("AT+QMTCLOSE=0"), "ERROR\r\n");
  h.cmd("AT+QMTCFG=\"version\",0,4");
  h.cmd("AT+QMTCFG=\"keepalive\",0,60");
  h.cmd("AT+QMTCFG=\"ssl\",0,1,2");
  EXPECT_STR(h.cmd("AT+QMTOPEN=0,\"eu.hamedata.com\",8883"), "OK\r\n\r\n+QMTOPEN: 0,0\r\n");
  EXPECT_STR(h.cmd("AT+QMTCONN=0,\"mst_aabbccddeeff\",\"user\",\"pw,1\""), "OK\r\n\r\n+QMTCONN: 0,0,0\r\n");
  EXPECT(h.emu.mqtt_connected());
  EXPECT_EQ(h.backend.sessions, 1);
  EXPECT_STR(h.backend.session.host, "eu.hamedata.com");
  EXPECT_EQ(h.backend.session.port, 8883);
  EXPECT_STR(h.backend.session.client_id, "mst_aabbccddeeff");
  EXPECT_STR(h.backend.session.username, "user");
  EXPECT_STR(h.backend.session.password, "pw,1");
  EXPECT(h.backend.session.ssl);
  EXPECT_EQ(h.backend.session.keepalive, 60);
  EXPECT_STR(h.cmd("AT+QMTSUB=0,1,\"hame_energy/HMA-1/App/aabbccddeeff/ctrl\",0"),
             "OK\r\n\r\n+QMTSUB: 0,1,0,0\r\n");

  // Payload with commas, '=' and a quote: taken by length.
  std::string payload = "p1=1,p2=1,w1=24,fc=\"x\"";
  EXPECT_STR(h.cmd("AT+QMTPUB=0,0,0,0,\"hame_energy/HMA-1/device/aabbccddeeff/ctrl\"," +
                   std::to_string(payload.size()) + ",\"" + payload + "\""),
             "OK\r\n\r\n+QMTPUB: 0,0,0\r\n");
  EXPECT_STR(h.backend.published.back().second, payload);
  // Prompt form: "> ", payload, Ctrl-Z.
  EXPECT_STR(h.cmd("AT+QMTPUB=0,0,0,0,\"other/topic\""), "\r\n>");
  h.out.clear();
  h.send(std::string("cd=1,x\x1a"));
  h.tick(50);
  EXPECT_STR(h.out, "OK\r\n\r\n+QMTPUB: 0,0,0\r\n");
  EXPECT_STR(h.backend.published.back().first, "other/topic");
  EXPECT_STR(h.backend.published.back().second, "cd=1,x");

  // Broker messages: message ids count up; filters with wildcards match.
  h.tick(100);
  h.out.clear();
  EXPECT(h.emu.mqtt_receive("hame_energy/HMA-1/App/aabbccddeeff/ctrl", "cd=01"));
  EXPECT(h.emu.mqtt_receive("hame_energy/HMA-1/App/aabbccddeeff/ctrl", "cd=01"));
  h.tick(1000);
  EXPECT_STR(h.out, "\r\n+QMTRECV: 0,0,\"hame_energy/HMA-1/App/aabbccddeeff/ctrl\",5,\"cd=01\"\r\n"
                    "\r\n+QMTRECV: 0,0,\"hame_energy/HMA-1/App/aabbccddeeff/ctrl\",5,\"cd=01\"\r\n");
  EXPECT(!h.emu.mqtt_receive("other/topic", "cd=01"));
  h.cmd("AT+QMTSUB=0,2,\"marstek_energy/+/App/#\",0");
  EXPECT(h.emu.mqtt_receive("marstek_energy/HMA-1/App/x/ctrl", "cd=1"));

  // Retain flag (Jupiter publishes with retain=1).
  h.cmd("AT+QMTPUB=0,0,0,1,\"hame_energy/HMN-1/device/x/ctrl\",3,\"a=1\"");
  EXPECT(h.backend.retained.back());

  // Self-echo: Venus publishes to its own server topic and expects it back.
  h.cmd("AT+QMTSUB=0,3,\"marstek/VNSE3-0/server/x/ctrl\",0");
  std::string echo = h.cmd("AT+QMTPUB=0,0,0,0,\"marstek/VNSE3-0/server/x/ctrl\",4,\"ping\"", 1000);
  EXPECT(echo.find("+QMTRECV: 0,") != std::string::npos);
  EXPECT(echo.find("\"marstek/VNSE3-0/server/x/ctrl\",4,\"ping\"") != std::string::npos);
  // ...but not when a real broker (cloud forwarding) already echoes it.
  h.backend.broker_echoes = true;
  echo = h.cmd("AT+QMTPUB=0,0,0,0,\"marstek/VNSE3-0/server/x/ctrl\",4,\"ping\"");
  EXPECT(echo.find("+QMTRECV") == std::string::npos);
  h.backend.broker_echoes = false;
  // A B2500 publishes to its device topic and subscribes to App: no echo.
  echo = h.cmd("AT+QMTPUB=0,0,0,0,\"hame_energy/HMA-1/device/aabbccddeeff/ctrl\",3,\"x=1\"");
  EXPECT(echo.find("+QMTRECV") == std::string::npos);

  // A new connect (here without QMTDISC/QMTCLOSE before it, as when the MCU
  // restarts) starts without subscriptions: commands go to the new topic.
  h.cmd("AT+QMTOPEN=0,\"eu.hamedata.com\",8883");
  h.cmd("AT+QMTCONN=0,\"mst_aabbccddeeff\"");
  EXPECT(h.emu.mqtt_topics().empty());
  EXPECT(!h.emu.mqtt_receive("hame_energy/HMA-1/App/aabbccddeeff/ctrl", "cd=1"));
  h.cmd("AT+QMTSUB=0,1,\"marstek_energy/HMA-1/App/newid/ctrl\",0");
  EXPECT_EQ(h.emu.mqtt_topics().size(), 1u);
  EXPECT_STR(h.emu.mqtt_topics().front(), "marstek_energy/HMA-1/App/newid/ctrl");

  // Losing Wi-Fi drops the session with a URC.
  h.out.clear();
  h.backend.wifi.connected = false;
  h.tick(10);
  EXPECT(h.out.find("+QMTSTAT: 0,1") != std::string::npos);
  EXPECT(!h.emu.mqtt_connected());
  EXPECT_EQ(h.backend.closed, 1);
  // Without an IP an open fails.
  EXPECT_STR(h.cmd("AT+QMTOPEN=0,\"eu.hamedata.com\",8883", 200), "OK\r\n\r\n+QMTOPEN: 0,-1\r\n");
}

// The MCU reboots, the module does not: the MCU sets up its certificates
// again while the module still has its old MQTT session. Nothing may be
// delivered to it until it subscribes again.
static void test_mcu_restart() {
  Harness h;
  h.cmd("AT+QMTOPEN=0,\"eu.hamedata.com\",8883");
  h.cmd("AT+QMTCONN=0,\"mst_aabbccddeeff\"");
  h.cmd("AT+QMTSUB=0,1,\"hame_energy/HMA-1/App/aabbccddeeff/ctrl\",0");
  EXPECT(h.emu.mqtt_receive("hame_energy/HMA-1/App/aabbccddeeff/ctrl", "cd=1"));
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"CA\",0"), "OK\r\n");
  EXPECT(!h.emu.mqtt_connected());
  EXPECT(h.emu.mqtt_topics().empty());
  EXPECT(!h.emu.mqtt_receive("hame_energy/HMA-1/App/aabbccddeeff/ctrl", "cd=1"));
  // It connects and subscribes again as at a cold start.
  EXPECT_STR(h.cmd("AT+QMTOPEN=0,\"eu.hamedata.com\",8883"), "OK\r\n\r\n+QMTOPEN: 0,0\r\n");
  h.cmd("AT+QMTCONN=0,\"mst_aabbccddeeff\"");
  h.cmd("AT+QMTSUB=0,1,\"hame_energy/HMA-1/App/aabbccddeeff/ctrl\",0");
  EXPECT(h.emu.mqtt_receive("hame_energy/HMA-1/App/aabbccddeeff/ctrl", "cd=1"));
}

static void test_ssl() {
  Harness h;
  // Nothing stored: every kind reported missing, so the MCU uploads. One
  // block, no checksums (module build 202409090159).
  EXPECT_STR(h.cmd("AT+QSSLCERT?"), "+QSSLCERT: \"CA\",0\r\n+QSSLCERT: \"User Cert\",0\r\n"
                                    "+QSSLCERT: \"User Key\",0\r\nOK\r\n");
  std::string pem = "-----BEGIN CERTIFICATE-----\r\nMIIB\r\n-----END CERTIFICATE-----\r\n";
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"User Key\",2," + std::to_string(pem.size())), "\r\nCONNECT\r\n");
  h.out.clear();
  h.send(pem);
  EXPECT_STR(h.out, "OK\r\n");
  EXPECT_EQ(h.backend.certs.size(), 1u);
  EXPECT_STR(h.backend.certs[0].first, "User Key");
  // Stored: '"User Key",1', which is what the MCU looks for.
  EXPECT_STR(h.cmd("AT+QSSLCERT?"), "+QSSLCERT: \"CA\",0\r\n+QSSLCERT: \"User Cert\",0\r\n"
                                    "+QSSLCERT: \"User Key\",1\r\nOK\r\n");
  // Later module builds append a checksum.
  h.emu.set_module_version("FC41DAAR18A04M02_HM.bin_202503010000");
  char ck[8];
  snprintf(ck, sizeof(ck), "%x", Fc41dEmulator::cert_checksum(pem));
  EXPECT_STR(h.cmd("AT+QSSLCERT?"), std::string("+QSSLCERT: \"CA\",0,0\r\n+QSSLCERT: \"User Cert\",0,0\r\n") +
                                        "+QSSLCERT: \"User Key\",1," + ck + "\r\nOK\r\n");
  // Read back, delete.
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"User Key\",1"), "\r\nCONNECT\r\n" + pem + "OK\r\n");
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"User Key\",0"), "OK\r\n");
  EXPECT(h.backend.pems.empty());
  // An upload that breaks off is none.
  h.cmd("AT+QSSLCERT=\"CA\",2,500", 1);
  h.out.clear();
  h.send(pem);
  h.tick(6000);
  EXPECT_STR(h.out, "ERROR\r\n");
  EXPECT(h.backend.pems.empty());
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"CA\",2,0"), "ERROR\r\n");
  // After a restart of the module alone, the backend brings back what it stored.
  {
    Harness again;
    again.emu.restore_cert("User Key", pem);
    EXPECT(again.cmd("AT+QSSLCERT?").find("+QSSLCERT: \"User Key\",1\r\n") != std::string::npos);
  }
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"User Key\",1"), "ERROR\r\n");
  // The MCU re-sends the command when CONNECT is late (seen with the HMA
  // V232 firmware): the repeat is not certificate data.
  std::string cmd = "AT+QSSLCERT=\"CA\",2," + std::to_string(pem.size());
  EXPECT_STR(h.cmd(cmd), "\r\nCONNECT\r\n");
  h.out.clear();
  h.send(cmd + "\r\n" + cmd + "\r\n");
  h.send(pem);
  EXPECT_STR(h.out, "OK\r\n");
  EXPECT_STR(h.backend.certs.back().first, "CA");
  EXPECT_EQ(h.backend.certs.back().second, pem.size());
  EXPECT_STR(h.cmd("AT+QSSLCERT=\"CA\",1"), "\r\nCONNECT\r\n" + pem + "OK\r\n");
  EXPECT_STR(h.cmd("AT"), "OK\r\n");  // back in command mode, nothing left over

  // CRC-16/CCITT-FALSE check value.
  EXPECT_EQ(Fc41dEmulator::cert_checksum("123456789"), 0x29B1);
}

static void test_http() {
  Harness h;
  std::string url = "http://eu.hamedata.com/app/neng/getDateInfoeu.php?uid=aabbccddeeff&fcv=202409090159&aid=HMA-1";
  EXPECT_STR(h.cmd("AT+QHTTPCFG=\"url\",\"" + url + "\""), "OK\r\n");
  // A backend that answers at once: the result still comes >= 300 ms after OK.
  h.backend.answer_http_now = true;
  h.backend.http_answer.status = 200;
  h.backend.http_answer.body = "_2026_11_01_21_30_00_04_0_0_0";
  EXPECT_STR(h.cmd("AT+QHTTPGET=60", 250), "OK\r\n");
  EXPECT_STR(h.backend.requests[0], "GET " + url);
  EXPECT(h.backend.last_headers.empty());
  EXPECT_STR(h.cmd("AT+QHTTPGET=60", 10), "ERROR\r\n");  // busy until the result
  h.out.clear();
  h.tick(60);
  EXPECT_STR(h.out, "\r\n+QHTTPGET: 0,200,29\r\n");
  EXPECT_STR(h.cmd("AT+QHTTPREAD=60"), "\r\nCONNECT\r\n_2026_11_01_21_30_00_04_0_0_0OK\r\n\r\n+QHTTPREAD: 0\r\n");
  EXPECT_STR(h.cmd("AT+QHTTPREAD=60"), "ERROR\r\n");  // once only, as on the stock module

  // A message must not reach the MCU between its request and QHTTPREAD.
  h.cmd("AT+QMTOPEN=0,\"broker\",8883", 100);
  h.cmd("AT+QMTCONN=0,\"mst_1\"", 100);
  h.cmd("AT+QMTSUB=0,1,\"a/ctrl\",0", 100);
  h.tick(400);
  h.cmd("AT+QHTTPGET=60", 10);
  h.out.clear();
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=1"));
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=2"));
  h.tick(1000);
  EXPECT_STR(h.out, "\r\n+QHTTPGET: 0,200,29\r\n");
  h.cmd("AT+QHTTPREAD=60");
  h.out.clear();
  h.tick(1000);
  EXPECT_STR(h.out, "");  // nor before it goes on with its next command
  h.cmd("AT+QGETWIFISTATE", 1);
  h.out.clear();
  h.tick(80);
  EXPECT_STR(h.out, "");  // the MCU still deals with that command
  h.tick(60);
  EXPECT_STR(h.out, "\r\n+QMTRECV: 0,0,\"a/ctrl\",4,\"cd=1\"\r\n");  // one at a time
  h.out.clear();
  h.tick(440);
  EXPECT_STR(h.out, "\r\n+QMTRECV: 0,0,\"a/ctrl\",4,\"cd=2\"\r\n");
  h.out.clear();
  h.tick(440);
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=3"));  // at once again
  EXPECT_STR(h.out, "\r\n+QMTRECV: 0,0,\"a/ctrl\",4,\"cd=3\"\r\n");

  // An MCU that sends nothing more gets it too.
  h.cmd("AT+QHTTPGET=60", 500);
  h.cmd("AT+QHTTPREAD=60");
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=4"));
  h.out.clear();
  h.tick(2600);
  EXPECT_STR(h.out, "\r\n+QMTRECV: 0,0,\"a/ctrl\",4,\"cd=4\"\r\n");

  // Nothing from the session before.
  h.tick(3000);
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=4"));
  EXPECT(h.emu.mqtt_receive("a/ctrl", "old"));
  h.cmd("AT+QMTCONN=0,\"x\"", 1);
  h.cmd("AT+QMTSUB=0,1,\"a/ctrl\",0", 1);
  h.out.clear();
  h.tick(5000);
  EXPECT(h.out.find("old") == std::string::npos);

  // An MCU that asks its meter over HTTP without a pause gets messages as well.
  h.tick(3000);
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=5"));
  h.tick(100);
  h.cmd("AT+QHTTPGET=60", 10);
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=6"));
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=6"));  // the same poll again
  h.out.clear();
  std::string all;
  for (int i = 0; i < 20; i++) {
    all += h.cmd("AT+QHTTPREAD=60", 300);
    all += h.cmd("AT+QHTTPCFG=\"url\",\"" + url + "\"", 50);
    all += h.cmd("AT+QHTTPGET=60", 400);
  }
  size_t at = all.find("\"cd=6\"");
  EXPECT(at != std::string::npos);
  EXPECT(all.find("\"cd=6\"", at + 1) == std::string::npos);
  h.tick(3000);
  // Every change of a setting arrives, in order.
  h.cmd("AT", 1);
  for (const char *m : {"cd=1", "md=1", "md=0", "md=1", "md=1", "cd=1"})
    EXPECT(h.emu.mqtt_receive("a/ctrl", m));
  h.out.clear();
  h.tick(5000);
  std::string order;
  for (size_t p = 0; (p = h.out.find("d=", p)) != std::string::npos; p += 2)
    order += h.out.substr(p - 1, 4) + " ";
  EXPECT_STR(order, "cd=1 md=1 md=0 md=1 cd=1 ");
  // Not into a command that the MCU is still sending.
  h.cmd("AT", 1);
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=8"));
  h.out.clear();
  for (int i = 0; i < 10; i++) {
    h.send(i == 0 ? "AT+QVER" : "x");
    h.tick(50);
  }
  EXPECT(h.out.empty());
  h.send("\r\n");
  h.tick(1000);
  // Not into a body that the MCU is sending.
  h.cmd("AT+QHTTPPOST=5,60,60", 1);
  EXPECT(h.emu.mqtt_receive("a/ctrl", "cd=7"));
  h.out.clear();
  h.send("ab");
  h.tick(1000);
  EXPECT_STR(h.out, "");
  h.send("cde");
  h.tick(400);
  h.cmd("AT+QHTTPREAD=60");
  h.out.clear();
  h.tick(3000);
  EXPECT_STR(h.out, "\r\n+QMTRECV: 0,0,\"a/ctrl\",4,\"cd=7\"\r\n");

  // Request headers (Venus E 3.0/D/A): set, replace, remove.
  h.cmd("AT+QHTTPCFG=\"header\",\"Authorization\",\"Bearer a,b\"");
  h.cmd("AT+QHTTPCFG=\"header\",\"X-Dev\",\"1\"");
  h.cmd("AT+QHTTPCFG=\"header\",\"X-Dev\",\"2\"");
  h.cmd("AT+QHTTPGET=60", 400);
  EXPECT_EQ(h.backend.last_headers.size(), 2u);
  EXPECT_STR(h.backend.last_headers[0].second, "Bearer a,b");
  EXPECT_STR(h.backend.last_headers[1].second, "2");
  h.cmd("AT+QHTTPCFG=\"header\",\"Authorization\"");
  h.cmd("AT+QHTTPGET=60", 400);
  EXPECT_EQ(h.backend.last_headers.size(), 1u);

  // A slow backend: the result follows as soon as it arrives.
  h.backend.answer_http_now = false;
  h.cmd("AT+QHTTPCFG=\"url\",\"http://eu.hamedata.com/app/Solar/puterrinfo.php\"");
  EXPECT_STR(h.cmd("AT+QHTTPPOST=7,120,120"), "\r\nCONNECT\r\n");
  h.out.clear();
  h.send("err=1,2");
  h.tick(10);
  EXPECT_STR(h.out, "OK\r\n");
  EXPECT_STR(h.backend.requests.back(), "POST http://eu.hamedata.com/app/Solar/puterrinfo.php err=1,2");
  h.tick(1000);
  h.out.clear();
  HttpResult fail;
  fail.error = 702;
  h.backend.pending_http(fail);
  h.tick(10);
  EXPECT_STR(h.out, "\r\n+QHTTPPOST: 702\r\n");
}

static void test_sockets() {
  Harness h;
  // B2500 v2: UDP service towards the CT meter, buffered (mode 0).
  EXPECT_STR(h.cmd("AT+QIOPEN=1,\"UDP SERVICE\",\"192.168.1.255\",12345,12345,0"), "OK\r\n\r\n+QIOPEN: 1,0\r\n");
  EXPECT_EQ(h.backend.opened.size(), 1u);
  EXPECT_STR(h.backend.opened[0].kind, "UDP SERVICE");
  EXPECT_EQ(h.backend.opened[0].local_port, 12345);
  // Inline send with a target, as the images do.
  EXPECT_STR(h.cmd("AT+QISEND=1,5,\"hello\",\"192.168.1.20\",12345"), "+QISEND: 5\r\nOK\r\n");
  EXPECT_STR(h.backend.sent.back(), "1:hello@192.168.1.20:12345");
  // Prompt form.
  EXPECT_STR(h.cmd("AT+QISEND=1,3"), "\r\n> ");
  h.out.clear();
  h.send("a\r\n");
  h.tick(10);
  EXPECT_STR(h.out, "+QISEND: 3\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QISEND=1,0"), "+QISEND: 8,8,0\r\nOK\r\n");
  // Data in: URC, then AT+QIRD.
  h.out.clear();
  h.emu.socket_received(1, "HME-4|1|2|3", "192.168.1.20", 12345);
  EXPECT_STR(h.out, "\r\n+QIURC: \"recv\",1\r\n");
  EXPECT_STR(h.cmd("AT+QIRD=1,0"), "+QIRD: 11,0,11\r\nOK\r\n");
  // UDP SERVICE: with the sender, as the stock module.
  EXPECT_STR(h.cmd("AT+QIRD=1,1500"), "+QIRD: 11,\"192.168.1.20\",12345\r\nHME-4|1|2|3\r\nOK\r\n");
  // One datagram at a time, each with its sender; announced once.
  h.out.clear();
  h.emu.socket_received(1, "0123456789", "192.168.1.20", 12345);
  h.emu.socket_received(1, "ABC", "192.168.1.21", 12346);
  EXPECT_STR(h.out, "\r\n+QIURC: \"recv\",1\r\n");
  EXPECT_STR(h.cmd("AT+QIRD=1,4"), "+QIRD: 4,\"192.168.1.20\",12345\r\n0123\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QIRD=1,1500"), "+QIRD: 3,\"192.168.1.21\",12346\r\nABC\r\nOK\r\n");
  EXPECT_STR(h.cmd("AT+QIRD=1,1500"), "+QIRD: 0\r\nOK\r\n");
  // An MCU that does not read does not fill up the memory.
  for (int i = 0; i < 100; i++)
    h.emu.socket_received(1, std::string(100, 'x'), "192.168.1.20", 12345);
  EXPECT_STR(h.cmd("AT+QIRD=1,0").substr(0, 7), "+QIRD: ");
  int kept = 0;
  while (h.cmd("AT+QIRD=1,1500") != "+QIRD: 0\r\nOK\r\n")
    kept++;
  EXPECT_EQ(kept, 32);
  // Push mode (mode 1) delivers the data with the URC.
  h.cmd("AT+QIOPEN=2,\"UDP SERVICE\",\"127.0.0.1\",0,22222,1");
  h.out.clear();
  h.emu.socket_received(2, "abc", "192.168.1.30", 22222);
  // Hame's build: no comma after the port (the generic build has one).
  EXPECT_STR(h.out, "\r\n+QIURC: \"recv\",2,3,\"192.168.1.30\",22222\r\nabc\r\n");
  h.out.clear();
  h.emu.socket_closed(2);
  EXPECT_STR(h.out, "\r\n+QIURC: \"closed\",2\r\n");
  EXPECT_STR(h.cmd("AT+QICLOSE=2"), "OK\r\n");
  EXPECT_EQ(h.backend.socket_closes.back(), 2);
  EXPECT_EQ(h.emu.socket_count(), 1u);
}

int main() {
  test_boot_and_wifi();
  test_deaf_until_ready();
  test_mqtt_before_got_ip();
  test_session_lost_with_a_module_restart();
  test_session_goes_on_after_a_module_restart();
  test_ble_goes_on_after_a_module_restart();
  test_wifi_asked_and_reannounce();
  test_system();
  test_ble();
  test_mqtt();
  test_mcu_restart();
  test_ssl();
  test_http();
  test_sockets();
  return finish();
}
