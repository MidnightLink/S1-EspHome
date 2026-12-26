// Control logic for a local-only InfinityFlow S1 Plus, rebuilt from the stock
// firmware. Plain C++ (no ESPHome types) so it can be tested on a PC.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace s1 {

// ---- TMC22xx UART datagrams --------------------------------------------------
inline uint8_t tmc_crc(const uint8_t *d, size_t n) {
  uint8_t crc = 0;
  for (size_t i = 0; i < n; i++) {
    uint8_t b = d[i];
    for (int j = 0; j < 8; j++) {
      crc = ((crc >> 7) ^ (b & 1)) ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                                   : static_cast<uint8_t>(crc << 1);
      b >>= 1;
    }
  }
  return crc;
}
inline void tmc_write_frame(uint8_t *f, uint8_t reg, uint32_t v) {
  f[0] = 0x05; f[1] = 0x00; f[2] = reg | 0x80;
  f[3] = v >> 24; f[4] = v >> 16; f[5] = v >> 8; f[6] = v;
  f[7] = tmc_crc(f, 7);
}

// Register values copied from the stock firmware
constexpr uint32_t GCONF_VAL = 0x00000181;     // current from VREF, StealthChop
constexpr uint32_t GSTAT_CLEAR = 0x00000007;
constexpr uint32_t IHOLD_IRUN_VAL = 0x00011F01;  // IHOLD=1, IRUN=31
constexpr uint32_t CHOPCONF_ON = 0x15000253;   // TOFF=3, 8 microsteps
constexpr uint32_t CHOPCONF_OFF = 0x15001250;  // TOFF=0

// ---- Driver status read-back -------------------------------------------------
constexpr uint8_t REG_GSTAT = 0x01, REG_CHOPCONF = 0x6C, REG_DRV_STATUS = 0x6F;
constexpr uint32_t GSTAT_DRV_ERR = 0x02;  // driver shut itself down
constexpr uint32_t DRV_OT = 0x02;         // over temperature
constexpr uint32_t DRV_SHORT = 0x3C;      // s2ga, s2gb, s2vsa, s2vsb

inline void tmc_read_frame(uint8_t *f, uint8_t reg) {
  f[0] = 0x05; f[1] = 0x00; f[2] = reg; f[3] = tmc_crc(f, 3);
}
// Find the driver's reply to a read, skipping our own echo on the one-wire bus
inline bool tmc_parse_reply(const uint8_t *buf, int n, uint8_t reg, uint32_t &v) {
  for (int i = 0; i + 8 <= n; i++) {
    const uint8_t *f = buf + i;
    if (f[0] == 0x05 && f[1] == 0xFF && f[2] == reg && tmc_crc(f, 7) == f[7]) {
      v = uint32_t(f[3]) << 24 | uint32_t(f[4]) << 16 | uint32_t(f[5]) << 8 | f[6];
      return true;
    }
  }
  return false;
}

// ---- Short-circuit recovery --------------------------------------------------
constexpr uint32_t DRIVER_POLL_MS = 100;    // same interval as stock
constexpr uint32_t RECOVER_MS = 100;        // how long the driver stays off
constexpr int SHORT_RETRIES = 3;            // then give up until cleared by hand
constexpr uint32_t SHORT_WINDOW_MS = 60000;

// ---- Startup extruder check (values from the stock firmware) -----------------
constexpr float PROBE_STEP_HZ = 5000.0f;
constexpr uint32_t PROBE_US = 100000;       // 500 steps
constexpr float PROBE_RISE = 400.0f;        // lever movement that means "blocked"

// ---- Constants from the stock firmware ---------------------------------------
constexpr float LOAD_STEP_HZ = 2000.0f;
constexpr uint32_t LOAD_MS = 2000;
constexpr uint32_t JAM_MS = 125000;
constexpr uint32_t RUNOUT_STOP_MS = 2000;
constexpr int MIN_HALL_SPAN = 600;

enum State { ENTRY, RUNNING, RUNOUT, WAIT_CLEAR, FAULT };
enum Color { OFF, RED, GREEN, BLUE, YELLOW, WHITE };

struct Channel {
  // inputs
  float raw = 0;
  bool inlet = false, outlet = false;
  // calibration (folded ADC counts)
  int hall_min = 0, hall_max = 0;
  // state
  bool loaded = false, loading = false, active = false;
  bool sleeping = false, idle = false;
  State state = ENTRY;
  float filt = 0, deadband = 5;
  uint32_t load_t0 = 0, idle_t0 = 0, jam_t0 = 0, runout_t0 = 0, hold_t0 = 0;
  bool jam_timing = false, runout_timing = false, wake_pending = false;
  bool pushed_back = false, hold_pending = false;
  // driver protection
  bool recovering = false, driver_fault = false;
  int short_count = 0;
  uint32_t short_t0 = 0, recover_t0 = 0;
  // outputs
  float step_hz = 0;
  bool forward = true, driver_on = false;

  bool calibrated() const { return hall_max - hall_min >= MIN_HALL_SPAN; }
};

// The lever reading is mirrored around mid-scale, so magnet polarity is irrelevant
inline float fold(float raw) { return 2048.0f - std::fabs(raw - 2048.0f); }

// Preload force = position between hall_min and hall_max that the lever is held
// at. Stock levels 1-4 were 0.25, 0.50, 0.75 and 0.95.
inline float clamp_force(float f) { return f < 0.25f ? 0.25f : (f > 0.95f ? 0.95f : f); }

// +100 = lever fully slack (feed), -100 = fully pushed back (retract)
inline float lever_percent(float x, int mn, int mx, float force) {
  float target = mn + clamp_force(force) * (mx - mn);
  float p = x < target ? (target - x) / (target - mn) * 100.0f
                       : -(x - target) / (mx - target) * 100.0f;
  return p > 100 ? 100 : (p < -100 ? -100 : p);
}

// Stock speed curve: STEP pin toggle period in us, converted to step frequency
inline float step_hz_for(float pct) {
  float us;
  if (pct > 80 || pct < -50) {
    us = 59;
  } else {
    float frac = pct > 5 ? (pct - 5) / 75.0f : std::fabs(pct + 5) / 45.0f;
    us = std::floor(1.0f / (0.0008f + 0.015866667f * frac));
  }
  return 500000.0f / us;
}

inline void stop_motor(Channel &c) { c.step_hz = 0; }

inline void reset_follow(Channel &c) {
  c.sleeping = c.idle = c.jam_timing = c.runout_timing = false;
  c.wake_pending = c.pushed_back = c.hold_pending = false;
  c.deadband = 5;
}

inline void follow(Channel &c, float pct, uint32_t now) {
  float mag = std::fabs(pct);
  if (mag <= c.deadband) {
    stop_motor(c);
    c.wake_pending = false;
    if (!c.idle) { c.idle = true; c.idle_t0 = now; }
    uint32_t t = now - c.idle_t0;
    if (!c.sleeping && t >= 1000) {
      if (t < 10000) c.deadband = 5.0f + 45.0f * (t - 1000) / 9000.0f;
      else { c.sleeping = true; c.deadband = 50; }
    }
    return;
  }
  if (c.sleeping && !c.wake_pending) { c.wake_pending = true; return; }
  c.sleeping = c.idle = c.wake_pending = false;
  c.deadband = 5;
  c.forward = pct > 0;
  c.step_hz = step_hz_for(pct);
}

// Lever slack for too long: nothing is taking filament
inline bool jammed(Channel &c, float pct, uint32_t now) {
  if (pct <= 90) { c.jam_timing = false; return false; }
  if (!c.jam_timing) { c.jam_timing = true; c.jam_t0 = now; return false; }
  return now - c.jam_t0 > JAM_MS;
}

inline void run_load(Channel &c, uint32_t now) {
  if (c.driver_fault) { c.loading = false; stop_motor(c); return; }
  if (c.active) return;
  if (!c.loaded && !c.loading && c.inlet) {
    c.loading = true; c.load_t0 = now;
    c.forward = true; c.step_hz = LOAD_STEP_HZ;
  }
  if (c.loading && (now - c.load_t0 >= LOAD_MS || !c.inlet)) {
    c.loading = false; c.loaded = c.inlet; stop_motor(c);
  }
  if (c.loaded && !c.inlet) c.loaded = false;
}

inline void run_active(Channel &c, bool common, bool has_common, float force,
                       uint32_t now) {
  bool common_on = has_common && common;
  bool at_outlet = c.outlet && (!has_common || common);
  float x = fold(c.raw);
  float alpha = 0.9f - 0.5f * clamp_force(force);
  c.filt = c.filt == 0 ? x : alpha * x + (1 - alpha) * c.filt;
  float pct = lever_percent(c.filt, c.hall_min, c.hall_max, force);

  if (c.state == ENTRY || c.state == RUNNING) {
    if (jammed(c, pct, now)) { stop_motor(c); c.state = FAULT; return; }
  }

  switch (c.state) {
    case ENTRY: {
      // A hard push-back (e.g. pulling filament out by hand) pauses feeding 2 s
      if (pct < -70) c.pushed_back = c.hold_pending = true;
      bool hold = false;
      if (c.pushed_back && !(pct < -50)) {
        if (c.hold_pending) { c.hold_pending = false; c.hold_t0 = now; hold = true; }
        else if (now - c.hold_t0 <= 2000) hold = true;
      }
      if (hold) stop_motor(c); else follow(c, pct, now);
      if (!c.inlet) c.state = RUNOUT;
      else if (at_outlet) c.state = RUNNING;
      break;
    }
    case RUNNING:
      follow(c, pct, now);
      if (!c.inlet) c.state = RUNOUT;
      else if (!c.outlet && !common_on) c.state = ENTRY;
      break;
    case RUNOUT:
      if (pct > 80) {
        if (!c.runout_timing) { c.runout_timing = true; c.runout_t0 = now; }
        else if (now - c.runout_t0 >= RUNOUT_STOP_MS) {
          stop_motor(c); c.state = WAIT_CLEAR; break;
        }
      } else {
        c.runout_timing = false;
      }
      follow(c, pct, now);
      if (c.inlet) c.state = RUNNING;
      break;
    case WAIT_CLEAR:
      stop_motor(c);
      if (c.inlet) { c.state = RUNNING; }
      else if (!c.outlet && !common_on) {
        c.active = c.loaded = false; c.state = ENTRY; c.filt = 0;
      }
      break;
    case FAULT:
      stop_motor(c);
      break;
  }
}

inline void activate(Channel &c) {
  c.active = true; c.loading = false; c.loaded = c.inlet;
  c.state = ENTRY; c.filt = 0;
  reset_follow(c);
}

// Call once after power-up. Like stock, filament already sitting at an inlet
// counts as loaded, so it is not pushed forward again.
inline void boot_inlets(Channel &a, Channel &b) {
  if (a.inlet) a.loaded = true;
  if (b.inlet) b.loaded = true;
}

// Which filament is already in the extruder? Same decisions as stock.
//   PICK_NORMAL  nothing special: channel A goes first if both are ready
//   PICK_B       the switches show B is through
//   PICK_PROBE_B can't tell: push B and see whether its lever backs up
enum StartPick { PICK_NORMAL, PICK_B, PICK_PROBE_B };
inline StartPick start_pick(const Channel &a, const Channel &b, bool common,
                            bool has_common) {
  if (!a.inlet) return PICK_NORMAL;
  bool b_through = b.outlet && (!has_common || common);
  if (!((b.inlet && !a.outlet) || b.outlet)) return PICK_NORMAL;
  if (b.inlet) return b_through ? PICK_B : PICK_PROBE_B;
  return b_through ? PICK_PROBE_B : PICK_NORMAL;
}

// What to do with a DRV_STATUS value read after the driver flagged an error
enum DriverAction { DRV_WAIT, DRV_CLEAR_FLAGS, DRV_RECOVER, DRV_FAULT };
inline DriverAction driver_report(Channel &c, uint32_t drv_status, uint32_t now) {
  if (drv_status & DRV_SHORT) {
    if (c.short_count == 0 || now - c.short_t0 > SHORT_WINDOW_MS) {
      c.short_count = 0; c.short_t0 = now;
    }
    if (++c.short_count > SHORT_RETRIES) { c.driver_fault = true; return DRV_FAULT; }
    c.recovering = true; c.recover_t0 = now;
    return DRV_RECOVER;   // driver_on drops, which writes TOFF=0 and unlatches it
  }
  if (drv_status & DRV_OT) return DRV_WAIT;   // restarts by itself once cool
  return DRV_CLEAR_FLAGS;
}
// True once, when the driver has been off long enough to clear its flags
inline bool recovery_due(Channel &c, uint32_t now) {
  if (!c.recovering || now - c.recover_t0 < RECOVER_MS) return false;
  c.recovering = false;
  return true;
}

// Call every ~10 ms. enabled=false stops both motors.
inline void tick(Channel &a, Channel &b, bool common, bool has_common,
                 bool enabled, float force, uint32_t now) {
  Channel *ch[2] = {&a, &b};
  if (!enabled) {
    for (auto *c : ch) {
      stop_motor(*c);
      c->driver_on = c->loading = c->active = false;
      c->state = ENTRY; c->filt = 0;
      reset_follow(*c);
      if (!c->inlet) c->loaded = false;
    }
    return;
  }
  for (auto *c : ch) {
    if (c->calibrated()) run_load(*c, now);
    else { stop_motor(*c); c->loading = c->active = false; }
  }
  // Only one channel may drive the shared output at a time
  for (auto *c : ch) {
    if (a.active || b.active) break;
    if (c->loaded && ((c->inlet && !a.outlet && !b.outlet) || c->outlet)) {
      activate(*c);
    }
  }
  for (auto *c : ch) {
    if (c->active) run_active(*c, common, has_common, force, now);
    c->driver_on = c->loading || (c->active && c->state != WAIT_CLEAR && c->state != FAULT);
    if (c->recovering || c->driver_fault) { c->driver_on = false; stop_motor(*c); }
  }
}

inline void clear_fault(Channel &c) {
  if (c.driver_fault) {
    c.driver_fault = false; c.short_count = 0;
    c.recovering = true; c.recover_t0 = 0;
  }
  if (c.state != FAULT) return;
  c.state = ENTRY; c.active = false; c.filt = 0;
  reset_follow(c);
}

inline const char *status_for(const Channel &c, bool enabled) {
  if (!c.calibrated()) return "Needs calibration";
  if (c.driver_fault) return "Driver fault";
  if (c.state == FAULT) return "Jam error";
  if (!enabled) return "Feeding off";
  if (c.sleeping) return "Sleep";
  if (c.active) {
    if (c.state == RUNOUT) return "Running out";
    if (c.state == WAIT_CLEAR) return "Waiting for tube to clear";
    return "Active";
  }
  if (c.loading) return "Loading";
  return c.loaded ? "Loaded" : "Empty";
}

// The two channels live here rather than in ESPHome `globals:`, because ESPHome
// declares globals before it includes this header.
inline Channel ch_a, ch_b;

// Stock LED meanings
inline Color color_for(const Channel &c, bool calibrating, uint32_t now) {
  if (calibrating) return c.calibrated() ? GREEN : WHITE;
  if (!c.calibrated()) return WHITE;
  if (c.driver_fault || c.state == FAULT) return (now / 500) % 2 ? OFF : RED;
  if (c.sleeping) return BLUE;
  if (c.active) return GREEN;
  if (c.loading || c.loaded) return YELLOW;
  return RED;
}

}  // namespace s1
