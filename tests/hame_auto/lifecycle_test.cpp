// The life of hame_auto from start to restart, in simulated time: detecting
// the device, learning its entities, another device, commands and polling.

#define protected public
#include "hame_auto.h"
#undef protected

#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>

using namespace esphome;
using namespace esphome::hame_auto;

#define CHECK(x) \
  do { \
    if (!(x)) { \
      printf("%s:%d: failed: %s\n", __FILE__, __LINE__, #x); \
      fflush(stdout); \
      _exit(1); \
    } \
  } while (0)

static const char *const B2500 =
    "p1=1,p2=0,w1=12,w2=30,pe=55,vv=226,sv=3,cs=0,cd=0,am=0,o1=1,o2=0,do=85,lv=200,cj=0,kn=1232,g1=100,g2=99,b1=0,"
    "b2=0,md=0,d1=1,e1=0:0,f1=23:59,h1=200,tc_dis=1,tl=20,th=21,ws=-55,c0=255,c1=0,m0=65535,m1=12";
static std::string more(const char *status) { return std::string(status) + ",a1=54,a2=53"; }
static const char *const VENUS =
    "tot_i=100,tot_o=90,ele_d=1,ele_m=2,grd_d=1,grd_m=2,cel_p=512,cel_c=55,dev_n=155,bms_v=1,wor_m=1,set_v=0,"
    "mdp_w=2500,mcp_w=2500,cts_m=0,bac_u=0,wif_s=60,grd_o=0,cel_s=1,grd_t=1,dod=88,tim_0=0|0|0|0|0|0|0";

/// One start of the module with a device behind it.
struct Run {
  hame_at::HameAtComponent at;
  HameAuto hub;
  text_sensor::TextSensor model;
  std::string type;
  std::string status;
  size_t seen{0};

  Run(const char *type, const char *status) : type(type), status(status) {
    stub::now_ms = 0;
    stub::rebooted = false;
    this->hub.set_hame_at(&this->at);
    this->hub.set_model_sensor(&this->model);
    this->hub.setup();
  }
  /// Until `seconds` after the start, or the restart. The device connects
  /// after 3 s and answers cd=1 or cd=01 only.
  void until(uint32_t seconds) {
    for (; stub::now_ms < seconds * 1000 && !stub::rebooted; stub::now_ms += 20) {
      if (stub::now_ms == 3000)
        this->at.topics = {"hame_energy/" + this->type + "/App/0011/ctrl"};
      this->hub.loop();
      for (; this->seen < this->at.sent.size(); this->seen++) {
        const std::string &sent = this->at.sent[this->seen];
        if ((sent == "cd=1" || sent == "cd=01") && !this->status.empty())
          this->at.on_publish("hame_energy/" + this->type + "/device/0011/ctrl", this->status);
      }
    }
  }
  int count(const std::string &payload) {
    return std::count(this->at.sent.begin(), this->at.sent.end(), payload);
  }
};

template<typename T> static T *find(T *slots, int count, const char *name) {
  for (int i = 0; i < count; i++) {
    if (slots[i].used() && !slots[i].flags_.internal && slots[i].name == name)
      return &slots[i];
  }
  return nullptr;
}
static AutoButton *the_button(const char *name) { return find(BUTTONS, HAME_AUTO_BUTTON_COUNT, name); }
static AutoNumber *the_number(const char *name) { return find(NUMBERS, HAME_AUTO_NUMBER_COUNT, name); }
static AutoSensor *the_sensor(const char *name) { return find(SENSORS, HAME_AUTO_SENSOR_COUNT, name); }

/// The entity slots are static and assigned once per start, as on the module:
/// each start is a process of its own. What it saved is handed on.
static void start(const char *type, const char *status, const std::function<void(Run &)> &body) {
  int fds[2];
  CHECK(pipe(fds) == 0);
  fflush(stdout);
  const pid_t pid = fork();
  if (pid == 0) {
    Run run(type, status);
    body(run);
    for (const auto &[key, data] : stub::flash) {
      const uint32_t head[2] = {key, static_cast<uint32_t>(data.size())};
      CHECK(write(fds[1], head, sizeof(head)) == sizeof(head));
      CHECK(write(fds[1], data.data(), data.size()) == static_cast<ssize_t>(data.size()));
    }
    fflush(stdout);
    _exit(0);
  }
  close(fds[1]);
  FILE *in = fdopen(fds[0], "rb");
  uint32_t head[2];
  while (fread(head, sizeof(head), 1, in) == 1) {
    auto &data = stub::flash[head[0]];
    data.resize(head[1]);
    CHECK(fread(data.data(), 1, data.size(), in) == data.size());
  }
  fclose(in);
  int result = 0;
  waitpid(pid, &result, 0);
  if (result != 0)
    exit(1);
}

static void learn(const char *type, const char *status) {
  start(type, status, [](Run &r) {
    r.until(200);
    CHECK(stub::rebooted);
  });
}

int main() {
  // First start: nothing to show, one restart; then the entities, no other.
  start("HMA-1", B2500, [](Run &r) {
    r.until(200);
    CHECK(stub::rebooted && stub::now_ms < 100000);
    CHECK(the_sensor("Battery Percentage") == nullptr);
  });
  start("HMA-1", B2500, [](Run &r) {
    r.until(1500);
    CHECK(!stub::rebooted);
    CHECK(the_sensor("Battery Percentage") != nullptr && the_sensor("Battery Percentage")->state == 55);
    CHECK(r.model.state == "B2500 v2/v3 (HMA-1)");
    CHECK(r.count("cd=01") >= 24);
  });

  // A controller that sets a value every second does not stop the polling.
  start("HMA-1", B2500, [](Run &r) {
    r.until(20);
    const int before = r.count("cd=01");
    for (uint32_t s = 20; s < 320; s++) {
      the_number("Discharge Depth")->control(10 + s % 80);
      r.until(s + 1);
    }
    const int polls = r.count("cd=01") - before;
    CHECK(polls >= 20 && polls <= 100);
    // The last value is read back, not only a minute later.
    the_number("Discharge Depth")->control(50);
    const int last = r.count("cd=01");
    r.until(330);
    CHECK(r.count("cd=01") > last);
  });

  // In a Venus, the B2500's buttons send nothing (cd=11 is another command
  // there), its entities get no values, and are replaced.
  start("HMG-50", VENUS, [](Run &r) {
    r.until(3);
    AutoButton *reset = the_button("Factory Reset");
    CHECK(reset != nullptr);
    stub::now_ms = 3000;
    r.at.topics = {"hame_energy/HMG-50/App/0011/ctrl"};  // not even in the first second
    reset->press_action();
    r.until(10);
    reset->press_action();
    CHECK(r.count("cd=11") == 0);
    r.until(200);
    CHECK(stub::rebooted);
    CHECK(!the_sensor("Battery Percentage")->has_state());
  });
  start("HMG-50", VENUS, [](Run &r) {
    r.until(100);
    CHECK(!stub::rebooted && the_sensor("Battery Percentage") == nullptr && the_number("Maximum Discharge Power") != nullptr);
  });

  // In a device that is not known: one restart, then no entities.
  start("ZZZ-9", "", [](Run &r) {
    r.until(100);
    CHECK(stub::rebooted);
  });
  start("ZZZ-9", "", [](Run &r) {
    r.until(100);
    CHECK(!stub::rebooted && r.model.state == "ZZZ-9 (not supported)" && the_button("Factory Reset") == nullptr);
  });

  // Not while a phone is connected, but not for ever.
  start("HMG-50", VENUS, [](Run &r) {
    r.at.phone = true;
    r.until(150);
    CHECK(!stub::rebooted);
    r.until(400);
    CHECK(stub::rebooted);
  });

  // The same when a shown device reports something more.
  learn("HMF-1", B2500);
  start("HMF-1", more(B2500).c_str(), [](Run &r) {
    r.until(500);
    CHECK(!stub::rebooted);
    r.at.phone = true;
    r.until(750);
    CHECK(!stub::rebooted);
    r.until(900);
    CHECK(stub::rebooted);
  });

  // With a flash that does not take anything: no endless restarts, and still
  // nothing sent to the wrong device.
  learn("HMA-1", B2500);
  for (const char *type : {"ZZZ-9", "HMG-50"}) {
    start(type, type[0] == 'Z' ? "" : VENUS, [](Run &r) {
      stub::flash_works = false;
      r.until(1500);
      CHECK(!stub::rebooted);
      the_button("Factory Reset")->press_action();
      CHECK(r.count("cd=11") == 0);
    });
  }
  // It is tried again: the flash may recover.
  for (const char *type : {"ZZZ-9", "HMG-50"}) {
    start(type, type[0] == 'Z' ? "" : VENUS, [](Run &r) {
      stub::flash_works = false;
      r.until(300);
      stub::flash_works = true;
      r.until(1500);
      CHECK(stub::rebooted);
    });
    learn("HMA-1", B2500);
  }

  // Another firmware: no commands until it is known what it takes.
  start("HMA-1", B2500, [](Run &r) {
    r.until(100);
    the_button("Factory Reset")->press_action();
    CHECK(r.count("cd=11") == 1);
    r.status = std::string(B2500).replace(r.status.find("vv=226"), 6, "vv=227");
    r.at.on_publish("hame_energy/HMA-1/device/0011/ctrl", r.status);
    the_button("Factory Reset")->press_action();
    CHECK(r.count("cd=11") == 1);
    r.until(400);
    CHECK(!stub::rebooted);  // the same entities
    the_button("Factory Reset")->press_action();
    CHECK(r.count("cd=11") == 2);
  });

  // The energy counters of an HME-4 read 1 kWh too high now and then, and
  // start again from 0 with the meter.
  const char *const METER = "pwr_a=1,pwr_b=1,pwr_c=1,pwr_t=3,cur_d=0,slv_n=0,ver_v=124,wif_s=2";
  const auto energy = [](Run &r, const char *a) {
    r.at.on_publish("hame_energy/HME-4/device/0011/ctrl", std::string("cd=32,kwh_a=") + a +
                                                              ",kwh_b=0.00,kwh_c=0.00,n_kwh_a=0.00,n_kwh_b=0.00,n_kwh_c=0.00");
  };
  start("HME-4", METER, [&](Run &r) {
    r.until(20);
    energy(r, "0.50");
    r.until(400);
    CHECK(stub::rebooted);
  });
  start("HME-4", METER, [&](Run &r) {
    r.until(20);
    AutoSensor *sensor = the_sensor("Phase 1 Positive Energy");
    CHECK(sensor != nullptr);
    const auto reads = [&](const char *a, float expected) {
      energy(r, a);
      return std::abs(sensor->state - expected) < 1;
    };
    CHECK(reads("1.00", 1000));
    CHECK(reads("2.01", 2010));  // too high
    for (int i = 0; i < 5; i++)
      CHECK(reads("1.02", 2010));  // not taken back: Home Assistant would count it twice
    CHECK(reads("2.02", 2020));
    CHECK(reads("0.00", 2020));  // once may be a glitch
    CHECK(reads("0.00", 0));
    CHECK(reads("0.50", 500));
    CHECK(reads("0.00", 500));
    CHECK(reads("0.10", 100));
  });
  puts("ok");
}
