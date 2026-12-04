// spot: the robot's microcontroller side. Runs Leika's motion code (rest, stand, walk; trot and crawl) at 100 Hz on the
// UNO Q's STM32U585 and drives the twelve servos through the Adafruit shield's PCA9685.
//
// Threads:
//  - control (priority 2, above the Bridge's 5): every 10 ms reads the IMU, runs MotionService, and writes the servos.
//    It never waits on the Bridge.
//  - the Bridge's own thread runs the calls from Linux (below); they only post to Leika's MotionInbox or to small
//    request slots the control thread picks up.
//  - loop() (Arduino's main thread, priority 14): prints the log, answers the Serial Monitor, sends telemetry.
//
// Linux calls (Bridge.call from python/):
//   set_mode(m)              0 deactivated, 3 rest, 4 stand, 5 walk (Leika's ModesEnum). Leaves the jog.
//   set_gait(g)              0 trot, 1 crawl, 2 auto
//   set_input(lx, ly, rx, ry, height, speed, s1)   sticks -1..1, the rest 0..1, as floats. Resend at least every
//                            0.5 s while a stick is off centre: Leika stops the walk when it goes quiet.
//   jog(joint, deg)          servos on; one joint to deg (IK degrees), the others stay where the jog left them.
//                            The jog starts with every leg straight down (Leika's zero); joint -1 puts them all back
//                            there. Only while deactivated. Moves slowly.
//   jog_off()                servos off (from the jog)
//   set_trim(joint, deg)     servo degrees added to one joint (-30..30)
//   imu_motion(on)           give the IMU to the motion code (stand levelling, fall detection). Off until levelled.
//   level_imu()              start levelling: with the robot still and level, average the accelerometer for 1 s and
//                            fold its tilt into the IMU mounting (Leika's levellingRotation). Refused while walking;
//                            status() reports level (0 idle, 1 running, 2 done, 3 moved, 4 tilted over 15 degrees)
//   set_imu_mounting(m0..m8) the IMU mounting, row-major (chip to body), as level_imu left it; Linux saves it
//   status()                 JSON: mode, servos, timing, IMU
//   set_telemetry(hz)        send "telemetry" notifications at this rate (0 off, up to 50)
//
// Serial Monitor (App Lab's console; type h): the same, for the bench. The web page (python/, assets/) uses the calls.
//
// MIT License, see ../../../LICENSE.

#include <Arduino_RouterBridge.h>
#include <Wire.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>

#include <leika_variant.h>
#include <motion.h>
#include <peripherals/drivers/mpu6050.h>
#include <peripherals/i2c_bus.h>
#include <peripherals/imu/imu.h>

#include "log_queue.h"
#include "robot.h"
#include "servos.h"

const int64_t TICK_US = 10000;
const int CONTROL_PRIORITY = 2;
const size_t CONTROL_STACK = 8192;  // as Leika's control task
// After the servos wake, they move slowly until every channel has started and this long has passed.
const int64_t SLOW_AFTER_WAKE_US = 1500000;
const auto VARIANT = socket_message_KinematicsVariant_SPOTMICRO_ESP32;

MotionService motion;
Servos servos;
MPU6050Driver mpu(robot::MPU6050_ADDR);
Imu imu(&mpu, nullptr);
LogQueue logq;
bool imuFound = false, gyroBiasSet = false;

// ---- requests from the Bridge and the Monitor, taken by the control thread

struct JogRequest {
  bool pending = false;
  bool on = false;
  int joint = -1;
  float deg = 0;
};
struct k_spinlock requestLock;
JogRequest jogRequest;
float trimRequest[12];
bool trimPending[12];
std::atomic<bool> imuForMotion{false};
float mountingRequest[9];
bool mountingPending = false, levelPending = false;

// Levelling, on the control thread: LEVEL_SAMPLES fresh IMU samples, refused if the gyro shows the robot moving.
enum LevelState { LEVEL_IDLE, LEVEL_RUNNING, LEVEL_DONE, LEVEL_MOVED, LEVEL_TILTED };
const int LEVEL_SAMPLES = 100;
const float LEVEL_STILL_RAD_S = 0.05f;
const float LEVEL_MAX_TILT_DEG = 15;
std::atomic<int> telemetryHz{0};

// ---- what the control thread did, for status() and telemetry

struct Snapshot {
  uint32_t ticks = 0, overruns = 0;
  int64_t tickUs = 0, tickMaxUs = 0, lateMaxUs = 0, busUs = 0;
  int mode = 0, gait = 0;
  bool awake = false, jogging = false, linkLost = false;
  int jogJoint = -1;
  float jogDeg = 0;
  float angles[12] = {};   // servo space, as written
  float pulses[12] = {};   // microseconds
  bool imuValid = false;
  float quat[4] = {1, 0, 0, 0};
  uint32_t clamped = 0, failedWrites = 0;
  int level = LEVEL_IDLE;
  float levelTiltDeg = 0;
  Mat3 mounting = robot::IMU_MOUNTING;
};
struct k_spinlock snapshotLock;
Snapshot snapshot;

Snapshot readSnapshot() {
  k_spinlock_key_t key = k_spin_lock(&snapshotLock);
  Snapshot copy = snapshot;
  k_spin_unlock(&snapshotLock, key);
  return copy;
}

// ---- the control thread

struct k_thread controlThreadData;
k_thread_stack_t *controlStack = nullptr;

void control(void *, void *, void *) {
  int64_t next = esp_timer_get_time(), last = next, slowUntil = 0;
  bool jogging = false;
  int jogJoint = -1;
  float jogDeg = 0;
  float jogTargets[12] = {};  // IK degrees, held between jog requests
  ImuSample latest{};
  ImuConfig imuConfig;
  imuConfig.mounting = robot::IMU_MOUNTING;
  int levelCount = 0;
  Vec3 levelSum{};
  Snapshot s;

  while (true) {
    const int64_t start = esp_timer_get_time();
    const float dt = (start - last) * 1e-6f;
    last = start;
    if (start - next > s.lateMaxUs) s.lateMaxUs = start - next;

    bool freshImu = false;
    if (imuFound) {
      ImuSample fresh;
      if (imu.update(start, fresh)) {
        latest = fresh;
        freshImu = true;
      }
    }

    // Requests: a jog, trims.
    {
      k_spinlock_key_t key = k_spin_lock(&requestLock);
      if (jogRequest.pending) {
        jogRequest.pending = false;
        if (jogRequest.on && !motion.isActive()) {
          if (!jogging || jogRequest.joint < 0)
            for (float &t : jogTargets) t = 0;  // a new jog, or z: every leg straight down
          if (jogRequest.joint >= 0) jogTargets[jogRequest.joint] = jogRequest.deg;
          jogging = true;
          jogJoint = jogRequest.joint;
          jogDeg = jogRequest.deg;
        } else if (!jogRequest.on) {
          jogging = false;
        }
      }
      for (int i = 0; i < 12; i++)
        if (trimPending[i]) {
          servos.setTrim(i, trimRequest[i]);
          trimPending[i] = false;
        }
      if (mountingPending) {
        mountingPending = false;
        for (int k = 0; k < 9; k++) imuConfig.mounting[k] = mountingRequest[k];
        imu.configure(imuConfig);
      }
      if (levelPending) {
        levelPending = false;
        if (imuFound && s.level != LEVEL_RUNNING) {
          s.level = LEVEL_RUNNING;
          levelCount = 0;
          levelSum = {};
        }
      }
      k_spin_unlock(&requestLock, key);
    }

    // Levelling: the accelerometer's mean is the body's measured up, in the current mounting's body frame.
    if (s.level == LEVEL_RUNNING && freshImu && (latest.valid & ImuValid::ACCEL)) {
      const Vec3 &g = latest.gyro;
      if (std::sqrt(g[0] * g[0] + g[1] * g[1] + g[2] * g[2]) > LEVEL_STILL_RAD_S) {
        s.level = LEVEL_MOVED;
      } else {
        for (int k = 0; k < 3; k++) levelSum[k] += latest.accel[k];
        if (++levelCount == LEVEL_SAMPLES) {
          s.levelTiltDeg = tiltOf(levelSum) * 57.29578f;
          if (s.levelTiltDeg > LEVEL_MAX_TILT_DEG) {
            s.level = LEVEL_TILTED;
          } else {
            imuConfig.mounting = mul(levellingRotation(levelSum), imuConfig.mounting);
            imu.configure(imuConfig);
            s.level = LEVEL_DONE;
          }
        }
      }
    }
    s.mounting = imuConfig.mounting;

    motion.useServoSpeedLimit(robot::SERVO_SPEED_DEG_S);
    motion.update(imuForMotion.load() ? latest : ImuSample{}, eGestureNone);
    if (motion.takeModeApplied() && motion.isActive()) jogging = false;  // a mode ends the jog

    const bool wantAwake = motion.isActive() || jogging;
    if (wantAwake && !servos.awake()) {
      servos.wake(start);
      slowUntil = start + Servos::COUNT * Servos::STAGGER_US + SLOW_AFTER_WAKE_US;
    } else if (!wantAwake && servos.awake()) {
      servos.sleep();
    }

    if (jogging) {
      float targets[12];
      for (int i = 0; i < 12; i++) targets[i] = jogTargets[i] * JOINT_DIRECTION[i];
      servos.setTargets(targets);
    } else {
      servos.setTargets(motion.getAngles());
    }
    const bool slow = jogging || start < slowUntil;
    servos.update(start, dt, slow ? robot::SERVO_SLOW_DEG_S : robot::SERVO_SPEED_DEG_S);

    const int64_t end = esp_timer_get_time();
    s.ticks++;
    s.tickUs = end - start;
    if (s.tickUs > s.tickMaxUs) s.tickMaxUs = s.tickUs;
    s.busUs = servos.busUs();
    s.mode = motion.mode();
    s.gait = motion.gait();
    s.awake = servos.awake();
    s.jogging = jogging;
    s.jogJoint = jogJoint;
    s.jogDeg = jogDeg;
    s.linkLost = motion.linkLost();
    memcpy(s.angles, servos.angles(), sizeof s.angles);
    memcpy(s.pulses, servos.pulsesUs(), sizeof s.pulses);
    s.imuValid = latest.valid & ImuValid::ORIENTATION;
    for (int k = 0; k < 4; k++) s.quat[k] = latest.quat[k];  // w, x, y, z
    s.clamped = servos.clamped();
    s.failedWrites = servos.failedWrites();
    {
      k_spinlock_key_t key = k_spin_lock(&snapshotLock);
      snapshot = s;
      k_spin_unlock(&snapshotLock, key);
    }

    // A tick that overran restarts the schedule instead of catching up, as Leika's control task does.
    next += TICK_US;
    const int64_t now = esp_timer_get_time();
    if (now >= next) {
      s.overruns++;
      next = now;
    } else {
      k_usleep((int32_t)(next - now));
    }
  }
}

// ---- commands, shared by the Bridge and the Monitor

bool setMode(int mode) {
  switch (mode) {
    case socket_message_ModesEnum_DEACTIVATED:
    case socket_message_ModesEnum_REST:
    case socket_message_ModesEnum_STAND:
    case socket_message_ModesEnum_WALK:
      motion.inbox.postMode(static_cast<socket_message_ModesEnum>(mode));
      return true;
    default:
      return false;
  }
}

bool setGait(int gait) {
  if (gait < socket_message_WalkGaits_TROT || gait > socket_message_WalkGaits_AUTO) return false;
  motion.inbox.postGait(static_cast<socket_message_WalkGaits>(gait));
  return true;
}

void setInput(float lx, float ly, float rx, float ry, float height, float speed, float s1) {
  socket_message_ControllerData input = socket_message_ControllerData_init_zero;
  input.has_left = input.has_right = true;
  input.left.x = lx;
  input.left.y = ly;
  input.right.x = rx;
  input.right.y = ry;
  input.height = height;
  input.speed = speed;
  input.s1 = s1;
  motion.inbox.postInput(input, millis(), esp_timer_get_time());
}

bool jog(int joint, float deg) {
  if (joint < -1 || joint > 11 || !isFinite(deg)) return false;
  if (motion.isActive()) return false;  // only from deactivated
  k_spinlock_key_t key = k_spin_lock(&requestLock);
  jogRequest = {true, true, joint, deg};
  k_spin_unlock(&requestLock, key);
  return true;
}

void jogOff() {
  k_spinlock_key_t key = k_spin_lock(&requestLock);
  jogRequest = {true, false, -1, 0};
  k_spin_unlock(&requestLock, key);
}

bool levelImu() {
  if (!imuFound || motion.mode() == socket_message_ModesEnum_WALK) return false;
  k_spinlock_key_t key = k_spin_lock(&requestLock);
  levelPending = true;
  k_spin_unlock(&requestLock, key);
  return true;
}

bool setImuMounting(const float m[9]) {
  Mat3 mounting;
  for (int k = 0; k < 9; k++) {
    if (!isFinite(m[k])) return false;
    mounting[k] = m[k];
  }
  if (!isRotation(mounting, 1e-3f)) return false;
  k_spinlock_key_t key = k_spin_lock(&requestLock);
  for (int k = 0; k < 9; k++) mountingRequest[k] = m[k];
  mountingPending = true;
  k_spin_unlock(&requestLock, key);
  return true;
}

bool setTrim(int joint, float deg) {
  if (joint < 0 || joint > 11 || !isFinite(deg)) return false;
  k_spinlock_key_t key = k_spin_lock(&requestLock);
  trimRequest[joint] = deg;
  trimPending[joint] = true;
  k_spin_unlock(&requestLock, key);
  return true;
}

String status() {
  const Snapshot s = readSnapshot();
  static char json[1300];
  int n = snprintf(json, sizeof json,
                   "{\"mode\":%d,\"gait\":%d,\"awake\":%s,\"jog\":%s,\"jog_joint\":%d,\"jog_deg\":%.1f,"
                   "\"link_lost\":%s,\"pca\":%s,\"imu\":%s,\"gyro_bias\":%s,\"imu_motion\":%s,\"imu_valid\":%s,"
                   "\"quat\":[%.4f,%.4f,%.4f,%.4f],\"ticks\":%lu,\"overruns\":%lu,\"tick_us\":%ld,"
                   "\"tick_max_us\":%ld,\"late_max_us\":%ld,\"bus_us\":%ld,\"clamped\":%lu,\"failed_writes\":%lu,"
                   "\"angles\":[",
                   s.mode, s.gait, s.awake ? "true" : "false", s.jogging ? "true" : "false", s.jogJoint, s.jogDeg,
                   s.linkLost ? "true" : "false", servos.found() ? "true" : "false", imuFound ? "true" : "false",
                   gyroBiasSet ? "true" : "false", imuForMotion.load() ? "true" : "false",
                   s.imuValid ? "true" : "false", s.quat[0], s.quat[1], s.quat[2], s.quat[3],
                   (unsigned long)s.ticks, (unsigned long)s.overruns, (long)s.tickUs, (long)s.tickMaxUs,
                   (long)s.lateMaxUs, (long)s.busUs, (unsigned long)s.clamped, (unsigned long)s.failedWrites);
  for (int i = 0; i < 12 && n < (int)sizeof json; i++)
    n += snprintf(json + n, sizeof json - n, "%s%.1f", i ? "," : "", s.angles[i]);
  n += snprintf(json + n, sizeof json - n, "],\"pulses_us\":[");
  for (int i = 0; i < 12 && n < (int)sizeof json; i++)
    n += snprintf(json + n, sizeof json - n, "%s%.0f", i ? "," : "", s.pulses[i]);
  n += snprintf(json + n, sizeof json - n, "],\"trims\":[");
  for (int i = 0; i < 12 && n < (int)sizeof json; i++)
    n += snprintf(json + n, sizeof json - n, "%s%.1f", i ? "," : "", servos.trim(i));
  n += snprintf(json + n, sizeof json - n, "],\"level\":%d,\"level_tilt\":%.2f,\"imu_mounting\":[", s.level,
                s.levelTiltDeg);
  for (int k = 0; k < 9 && n < (int)sizeof json; k++)
    n += snprintf(json + n, sizeof json - n, "%s%.6f", k ? "," : "", s.mounting[k]);
  snprintf(json + n, sizeof json - n, "]}");
  return String(json);
}

// ---- Bridge handlers (the Bridge's thread)

bool rpcSetMode(int mode) {
  jogOff();
  return setMode(mode);
}
bool rpcSetGait(int gait) { return setGait(gait); }
bool rpcSetInput(float lx, float ly, float rx, float ry, float height, float speed, float s1) {
  setInput(lx, ly, rx, ry, height, speed, s1);
  return true;
}
bool rpcJog(int joint, float deg) { return jog(joint, deg); }
bool rpcJogOff() {
  jogOff();
  return true;
}
bool rpcSetTrim(int joint, float deg) { return setTrim(joint, deg); }
bool rpcImuMotion(bool on) {
  imuForMotion = on;
  return true;
}
bool rpcLevelImu() { return levelImu(); }
bool rpcSetImuMounting(float m0, float m1, float m2, float m3, float m4, float m5, float m6, float m7, float m8) {
  const float m[9] = {m0, m1, m2, m3, m4, m5, m6, m7, m8};
  return setImuMounting(m);
}
bool rpcTelemetry(int hz) {
  telemetryHz = hz < 0 ? 0 : (hz > 50 ? 50 : hz);
  return true;
}

// ---- the Serial Monitor (loop's thread)

// Sticks typed in the Monitor are resent for this long, then centred: the Monitor doesn't repeat them, and Leika stops
// a walk whose input goes quiet.
const uint32_t MONITOR_INPUT_MS = 3000;
// Leika's app defaults: height 0.7, speed 0.5, step height 0.5 (s1; at 0 the feet don't lift).
const float INPUT_DEFAULTS[7] = {0, 0, 0, 0, 0.7f, 0.5f, 0.5f};
float monitorInput[7] = {0, 0, 0, 0, 0.7f, 0.5f, 0.5f};
uint32_t monitorInputUntil = 0;

void help() {
  Monitor.println("spot: Leika's motion code on the UNO Q. Commands:");
  Monitor.println("  s / r / w / d       stand / rest / walk / deactivate (servos off)");
  Monitor.println("  g <t|c|a>           gait: trot, crawl, auto");
  Monitor.println("  i <lx> <ly> <rx> <ry> [height] [speed] [step]   sticks -1..1 for 3 s; the rest 0..1");
  Monitor.println("                      (defaults 0.7 0.5 0.5: step is the step height, 0 keeps the feet down)");
  Monitor.println("  z                   jog: servos on, every leg straight down, slowly (only when deactivated)");
  Monitor.println("  j <joint> <deg>     jog one joint to <deg> (IK degrees), the others stay put");
  Monitor.println("  x                   jog off (servos off)");
  Monitor.println("  t <joint> <deg>     trim a joint (servo degrees, -30..30)");
  Monitor.println("  m <0|1>             IMU to the motion code off/on");
  Monitor.println("  l                   level the IMU (robot still on a level surface; see level in p)");
  Monitor.println("  p                   status");
  Monitor.println("Joints: 0-2 FL shoulder/hip/knee, 3-5 FR, 6-8 RL, 9-11 RR.");
}

void handle(String line) {
  line.trim();
  if (line.length() == 0) return;
  const char c = line.charAt(0);
  const char *rest = line.c_str() + 1;
  char *end;
  bool ok = true;
  switch (c) {
    case 'h': help(); return;
    case 's': ok = rpcSetMode(socket_message_ModesEnum_STAND); break;
    case 'r': ok = rpcSetMode(socket_message_ModesEnum_REST); break;
    case 'w': ok = rpcSetMode(socket_message_ModesEnum_WALK); break;
    case 'd': ok = rpcSetMode(socket_message_ModesEnum_DEACTIVATED); break;
    case 'g': {
      String g = String(rest);
      g.trim();
      ok = g == "t" ? setGait(0) : g == "c" ? setGait(1) : g == "a" ? setGait(2) : false;
      break;
    }
    case 'i': {
      float v[7];
      for (int k = 0; k < 7; k++) v[k] = INPUT_DEFAULTS[k];
      const char *p = rest;
      for (int k = 0; k < 7; k++) {
        float x = strtof(p, &end);
        if (end == p) break;
        v[k] = x;
        p = end;
      }
      for (int k = 0; k < 7; k++) monitorInput[k] = v[k];
      monitorInputUntil = millis() + MONITOR_INPUT_MS;
      break;
    }
    case 'z': ok = jog(-1, 0); break;
    case 'j': {
      const long joint = strtol(rest, &end, 10);
      const float deg = strtof(end, nullptr);
      ok = jog(joint, deg);
      break;
    }
    case 'x': jogOff(); break;
    case 't': {
      const long joint = strtol(rest, &end, 10);
      ok = setTrim(joint, strtof(end, nullptr));
      break;
    }
    case 'm': imuForMotion = atoi(rest) != 0; break;
    case 'p': Monitor.println(status()); return;
    case 'l': ok = levelImu(); break;
    default: ok = false;
  }
  Monitor.println(ok ? "ok" : "refused (h for help; jog only while deactivated)");
}

// ---- setup and loop

static void logSink(char level, const char *tag, const char *fmt, va_list args) {
  char prefix[40];
  snprintf(prefix, sizeof prefix, "%c %s: ", level, tag);
  logq.vprint(prefix, fmt, args);
}

void setup() {
  Monitor.begin();
  Bridge.begin();
  Bridge.provide("set_mode", rpcSetMode);
  Bridge.provide("set_gait", rpcSetGait);
  Bridge.provide("set_input", rpcSetInput);
  Bridge.provide("jog", rpcJog);
  Bridge.provide("jog_off", rpcJogOff);
  Bridge.provide("set_trim", rpcSetTrim);
  Bridge.provide("imu_motion", rpcImuMotion);
  Bridge.provide("status", status);
  Bridge.provide("set_telemetry", rpcTelemetry);
  Bridge.provide("level_imu", rpcLevelImu);
  Bridge.provide("set_imu_mounting", rpcSetImuMounting);
  delay(3000);  // let the Bridge settle before the first I2C traffic (see servo_tool)
  leika_log::sink = logSink;

  I2CBus::instance().begin(Wire, Wire1);
  I2CBus::instance().route(robot::PCA9685_ADDR);
  I2CBus::instance().route(robot::MPU6050_ADDR);
  servos.begin();  // asleep, every channel off
  ImuConfig imuConfig;
  imuConfig.mounting = robot::IMU_MOUNTING;
  imu.configure(imuConfig);
  imuFound = imu.begin(esp_timer_get_time(), false);
  if (imuFound)
    gyroBiasSet = imu.estimateGyroBias([] {
      k_msleep(5);
      return esp_timer_get_time();
    });

  motion.useConfig(kinConfigFor(VARIANT));
  motion.begin();

  controlStack = k_thread_stack_alloc(CONTROL_STACK, 0);
  if (controlStack) {
    k_thread_create(&controlThreadData, controlStack, CONTROL_STACK, control, nullptr, nullptr, nullptr,
                    CONTROL_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&controlThreadData, "control");
  }

  char line[128];
  snprintf(line, sizeof line, "spot ready: servo board %s, IMU %s%s, control loop %s. Type h for help.",
           servos.found() ? "found (asleep)" : "MISSING", imuFound ? imu.driverName() : "missing",
           imuFound ? (gyroBiasSet ? " (gyro bias set)" : " (moved during gyro bias)") : "",
           controlStack ? "running" : "NOT STARTED (no stack)");
  Monitor.println(line);
}

void loop() {
  static uint32_t lastInput = 0, lastTelemetry = 0;
  const uint32_t now = millis();

  if (Monitor.available()) handle(Monitor.readStringUntil('\n'));

  // Sticks typed in the Monitor: resent every 100 ms, then centred once.
  if (monitorInputUntil && now - lastInput >= 100) {
    lastInput = now;
    if ((int32_t)(now - monitorInputUntil) < 0) {
      setInput(monitorInput[0], monitorInput[1], monitorInput[2], monitorInput[3], monitorInput[4], monitorInput[5],
               monitorInput[6]);
    } else {
      setInput(0, 0, 0, 0, monitorInput[4], monitorInput[5], monitorInput[6]);
      monitorInputUntil = 0;
    }
  }

  const int hz = telemetryHz.load();
  if (hz > 0 && now - lastTelemetry >= 1000u / hz) {
    lastTelemetry = now;
    const Snapshot s = readSnapshot();
    Bridge.notify("telemetry", s.ticks, s.mode, s.awake, s.jogging, s.quat[0], s.quat[1], s.quat[2], s.quat[3],
                  s.angles[0], s.angles[1], s.angles[2], s.angles[3], s.angles[4], s.angles[5], s.angles[6],
                  s.angles[7], s.angles[8], s.angles[9], s.angles[10], s.angles[11]);
  }

  char line[LogQueue::WIDTH];
  uint32_t dropped = 0;
  while (logq.pop(line, dropped)) Monitor.println(line);
  if (dropped) Monitor.println(String("(") + dropped + " log lines dropped)");

  delay(10);
}
