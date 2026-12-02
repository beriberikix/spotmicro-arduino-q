// motion_spike: does Leika's motion code fit and keep 100 Hz on the UNO Q's microcontroller, and what does the Bridge
// carry? Phase 0 of the port; see ../README.md.
//
// Every 10 ms it:
//  1. reads the IMU (MPU-6050 on the Qwiic connector) through Leika's Imu class and Madgwick filter,
//  2. runs Leika's MotionService: the walk at full stick forward and turning, on the standard Spot Micro geometry,
//  3. turns the angles into PCA9685 counts with Leika's servo_output and writes all twelve in one I2C burst,
//  4. optionally sends the tick to Linux over the Bridge ("tick" notifications), to measure what the Bridge carries.
//
// SAFETY: the PCA9685 is put to sleep after start-up, so the burst is written to its registers but no pulses go out
// and no servo moves. Keep the servo supply off anyway: the joint model isn't calibrated for this robot yet.
//
// The Linux side (../python/main.py) runs the measurements and logs the results. The Monitor shows the stats every 5 s.
//
// MIT License, see ../../../LICENSE.

#include <Arduino_RouterBridge.h>
#include <Wire.h>
#include <cstdio>

#include <leika_variant.h>
#include <motion.h>
#include <peripherals/drivers/mpu6050.h>
#include <peripherals/drivers/pca9685.h>
#include <peripherals/i2c_bus.h>
#include <peripherals/imu/imu.h>
#include <peripherals/servo_output.h>

const uint8_t PCA9685_ADDR = 0x40;
const uint8_t MPU6050_ADDR = 0x68;
const uint32_t PCA9685_OSC_HZ = 25000000;  // the Adafruit shield's internal oscillator, nominal
const int64_t TICK_US = 10000;

MotionService motion;
PCA9685Driver pca(PCA9685_ADDR);
MPU6050Driver mpu(MPU6050_ADDR);
Imu imu(&mpu, nullptr);
const JointModel *model = nullptr;
bool pcaFound = false, imuFound = false;

struct Stats {
  uint32_t ticks = 0, overruns = 0, imuReads = 0;
  int64_t sumImu = 0, maxImu = 0;
  int64_t sumUpdate = 0, maxUpdate = 0;
  int64_t sumI2c = 0, maxI2c = 0;
  int64_t sumNotify = 0, maxNotify = 0;
  int64_t sumTick = 0, maxTick = 0;
  int64_t maxLate = 0;
};
Stats st;
volatile bool sendTicks = false;
volatile bool resetPending = false;

static void logSink(char level, const char *tag, const char *fmt, va_list args) {
  char line[160];
  int n = snprintf(line, sizeof line, "%c %s: ", level, tag);
  vsnprintf(line + n, sizeof line - n, fmt, args);
  Monitor.println(line);
}

static void addTime(int64_t us, int64_t &sum, int64_t &max) {
  sum += us;
  if (us > max) max = us;
}

// One line, key=value, read by ../python/main.py.
String stats() {
  const Stats s = st;
  const int64_t n = s.ticks ? s.ticks : 1;
  const int64_t ni = s.imuReads ? s.imuReads : 1;
  char line[320];
  snprintf(line, sizeof line,
           "ticks=%lu overruns=%lu late_max=%ld tick_avg=%ld tick_max=%ld imu_avg=%ld imu_max=%ld "
           "update_avg=%ld update_max=%ld i2c_avg=%ld i2c_max=%ld notify_avg=%ld notify_max=%ld pca=%d imu=%d",
           (unsigned long)s.ticks, (unsigned long)s.overruns, (long)s.maxLate, (long)(s.sumTick / n), (long)s.maxTick,
           (long)(s.sumImu / ni), (long)s.maxImu, (long)(s.sumUpdate / n), (long)s.maxUpdate, (long)(s.sumI2c / n),
           (long)s.maxI2c, (long)(s.sumNotify / n), (long)s.maxNotify, pcaFound, imuFound);
  return String(line);
}

void resetStats() { resetPending = true; }
int echo(int x) { return x; }
void setTicks(bool on) { sendTicks = on; }

void setup() {
  Monitor.begin();
  Bridge.begin();
  Bridge.provide("stats", stats);
  Bridge.provide("reset", resetStats);
  Bridge.provide("echo", echo);
  Bridge.provide("ticks", setTicks);
  delay(3000);  // let the Bridge settle before the first I2C traffic (see servo_tool)
  leika_log::sink = logSink;

  I2CBus::instance().begin(Wire, Wire1);
  I2CBus::instance().route(PCA9685_ADDR);
  I2CBus::instance().route(MPU6050_ADDR);
  pcaFound = pca.begin(PCA9685_OSC_HZ, 50);
  if (pcaFound) pca.sleep();  // registers still written every tick; no pulses
  imuFound = imu.begin(esp_timer_get_time(), false);

  const auto variant = socket_message_KinematicsVariant_SPOTMICRO_ESP32;
  model = jointModelFor(variant);
  motion.useConfig(kinConfigFor(variant));
  motion.begin();
  motion.inbox.postMode(socket_message_ModesEnum_WALK);

  char line[96];
  snprintf(line, sizeof line, "motion_spike ready: PCA9685 %s, IMU %s", pcaFound ? "found (asleep)" : "missing",
           imuFound ? imu.driverName() : "missing");
  Monitor.println(line);
}

void loop() {
  static int64_t next = esp_timer_get_time();
  static uint32_t lastReport = 0;

  if (resetPending) {
    st = Stats{};
    resetPending = false;
  }

  const int64_t start = esp_timer_get_time();
  if (start - next > st.maxLate) st.maxLate = start - next;

  ImuSample sample{};
  if (imuFound) {
    if (imu.update(start, sample)) st.imuReads++;
  }
  const int64_t sensed = esp_timer_get_time();
  if (imuFound) addTime(sensed - start, st.sumImu, st.maxImu);

  // Full stick forward and turning: the walk's heaviest case.
  socket_message_ControllerData input = socket_message_ControllerData_init_zero;
  input.has_left = input.has_right = true;
  input.left.y = 1;
  input.right.x = 0.5f;
  input.height = 0.5f;
  input.speed = 1;
  const uint32_t nowMs = millis();
  motion.inbox.postInput(input, nowMs, sensed);
  motion.update(sample, eGestureNone);
  const int64_t updated = esp_timer_get_time();

  uint16_t pwm[12];
  const float *angles = motion.getAngles();
  for (int i = 0; i < 12; i++) pwm[i] = servoPwm(*model, i, 306, angles[i]);
  if (pcaFound) pca.setMultiplePWM(pwm, 12);
  const int64_t written = esp_timer_get_time();

  if (sendTicks)
    Bridge.notify("tick", st.ticks, angles[0], angles[1], angles[2], angles[3], angles[4], angles[5], angles[6],
                  angles[7], angles[8], angles[9], angles[10], angles[11]);
  const int64_t notified = esp_timer_get_time();

  st.ticks++;
  addTime(updated - sensed, st.sumUpdate, st.maxUpdate);
  addTime(written - updated, st.sumI2c, st.maxI2c);
  addTime(notified - written, st.sumNotify, st.maxNotify);
  addTime(notified - start, st.sumTick, st.maxTick);

  if (nowMs - lastReport >= 5000) {
    lastReport = nowMs;
    Monitor.println(stats());
  }

  // A tick that overran restarts the schedule instead of catching up, as Leika's control task does.
  next += TICK_US;
  const int64_t now = esp_timer_get_time();
  if (now >= next) {
    st.overruns++;
    next = now;
  } else {
    k_usleep((int32_t)(next - now));
  }
}
