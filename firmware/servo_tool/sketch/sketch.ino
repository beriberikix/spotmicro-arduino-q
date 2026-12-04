// servo_tool: test, centre and pre-position the twelve leg servos before assembly.
//
// Hardware: Arduino UNO Q + Adafruit 16-channel PWM/Servo Shield (PCA9685 at 0x40) on its headers,
// SZBK07 set to 6.0 V on the shield's V+ terminal. DS3218 180-degree servos (500-2500 us).
// Build guide: https://beriberikix.github.io/spotmicro-arduino-q/prepare/servos/
//
// Runs as an Arduino App Lab app (firmware/servo_tool). Two ways to drive it:
//  - the web page served by the app's Python side (python/main.py, assets/), which walks through the build guide's
//    steps and calls the functions below over the Bridge (set_angle, set_off, test_sweep);
//  - App Lab's Console > Serial Monitor, through the Bridge's Monitor (plain Serial is the D0/D1 UART on the UNO Q).
// Serial Monitor commands, typed and sent with Enter:
//   h              help and channel map
//   c              centre every channel (90 deg, 1500 us)
//   a              assembly angles (shoulders 90, hips L120/R60, knees L180/R0)
//   a <ch>         assembly angle for one channel
//   s <ch> <deg>   set one channel to an angle (0-180)
//   u <ch> <us>    set one channel to a pulse width in microseconds (500-2500)
//   t <ch>         test: sweep one channel 45-135 deg twice, then back to 90
//   o              all outputs off (servos go limp)
//   o <ch>         one output off
//   d              legs straight down, moving slowly (shoulders 90, hips L60/R120, knees L180/R0)
//   x              stop a slow move where it is
// Nothing moves until you type a command: at power-up every output is off.
//
// "Off" stops the pulses on a channel. DS3218s keep holding their last position without pulses, so the legs stay
// stiff until the servo supply (the SZBK07's switch or the XT60) is off.
//
// Slow moves: the page or the 'd' command sets a target for each joint, and loop() eases every joint from where it
// is to its target together, so they all arrive at once. The sketch remembers each joint's last commanded angle
// (a DS3218 holds there even after "off"); a joint it hasn't moved since start-up has no known position, so it goes
// straight to its target first, one joint at a time.
//
// MIT License, see ../../LICENSE.

#include <Arduino_RouterBridge.h>
#include <Wire.h>
#include <Adafruit_PWMServoDriver.h>

Adafruit_PWMServoDriver pwm(0x40, Wire);

const uint16_t US_MIN = 500;     // pulse at 0 deg
const uint16_t US_MAX = 2500;    // pulse at 180 deg
const uint8_t CHANNELS = 12;

// Channel map (shield channel -> joint). The firmware will use the same order.
struct Joint {
  const char *name;
  uint8_t assembly_deg;  // angle the servo must be at when its horn is fitted
};
const Joint JOINTS[CHANNELS] = {
  {"FL shoulder", 90}, {"FL hip", 120}, {"FL knee", 180},
  {"FR shoulder", 90}, {"FR hip", 60},  {"FR knee", 0},
  {"RL shoulder", 90}, {"RL hip", 120}, {"RL knee", 180},
  {"RR shoulder", 90}, {"RR hip", 60},  {"RR knee", 0},
};

uint16_t degToUs(float deg) {
  if (deg < 0) deg = 0;
  if (deg > 180) deg = 180;
  return US_MIN + (uint16_t)(deg * (US_MAX - US_MIN) / 180.0f + 0.5f);
}

float pos[CHANNELS];  // last commanded angle per channel, -1 = unknown (not moved since start-up)

void setUs(uint8_t ch, uint16_t us) {
  pwm.writeMicroseconds(ch, us);
  if (ch < CHANNELS) pos[ch] = (us - US_MIN) * 180.0f / (US_MAX - US_MIN);
}

void setDeg(uint8_t ch, float deg) {
  deg = constrain(deg, 0.0f, 180.0f);
  pwm.writeMicroseconds(ch, US_MIN + (uint16_t)(deg * (US_MAX - US_MIN) / 180.0f + 0.5f));
  if (ch < CHANNELS) pos[ch] = deg;
}

void off(uint8_t ch) {
  pwm.setPWM(ch, 0, 4096);  // full off: no pulses. A DS3218 still holds its position until its power is cut.
}

// ---- slow moves, run from loop()
// Two phases: first every joint in the move whose position is unknown goes straight to its target, one every 0.4 s;
// then all of them ease from where they are to their targets together.
bool moving = false;
bool snapping = false;
float moveFrom[CHANNELS], moveTo[CHANNELS];  // moveTo -1 = channel not part of the move
float moveSpeed;
uint32_t moveStart, moveMs, lastStep;

void stopMove(const char *why) {
  if (!moving) return;
  moving = snapping = false;
  Monitor.print("  move stopped (");
  Monitor.print(why);
  Monitor.println(")");
}

// targets[ch] in degrees, -1 to leave a channel alone; speed in degrees per second for the joint that moves furthest.
void startMove(const float *targets, float speed) {
  moveSpeed = constrain(speed, 5.0f, 120.0f);
  for (uint8_t i = 0; i < CHANNELS; i++) moveTo[i] = targets[i] < 0 ? -1 : constrain(targets[i], 0.0f, 180.0f);
  moving = snapping = true;
  lastStep = millis() - 1000;
}

void beginEase() {
  snapping = false;
  float far = 0;
  for (uint8_t i = 0; i < CHANNELS; i++) {
    if (moveTo[i] < 0) continue;
    moveFrom[i] = pos[i];
    far = max(far, fabsf(moveTo[i] - moveFrom[i]));
  }
  moveMs = (uint32_t)(far / moveSpeed * 1000.0f);
  moveStart = lastStep = millis();
  Monitor.print("  slow move: ");
  Monitor.print(moveMs);
  Monitor.println(" ms");
  if (moveMs == 0) {
    moving = false;
    Monitor.println("  slow move done");
  }
}

void stepMove() {
  if (!moving) return;
  uint32_t now = millis();
  if (snapping) {
    if (now - lastStep < 400) return;
    lastStep = now;
    for (uint8_t i = 0; i < CHANNELS; i++) {
      if (moveTo[i] >= 0 && pos[i] < 0) {
        Monitor.print("  ch ");
        Monitor.print(i);
        Monitor.println(" position unknown, moving it directly");
        setDeg(i, moveTo[i]);
        return;  // one per 0.4 s
      }
    }
    beginEase();
    return;
  }
  if (now - lastStep < 20) return;  // one update per 50 Hz frame is plenty
  lastStep = now;
  float t = min(1.0f, (now - moveStart) / (float)moveMs);
  float e = t * t * (3 - 2 * t);  // ease in and out
  for (uint8_t i = 0; i < CHANNELS; i++)
    if (moveTo[i] >= 0) setDeg(i, moveFrom[i] + (moveTo[i] - moveFrom[i]) * e);
  if (t >= 1.0f) {
    moving = false;
    Monitor.println("  slow move done");
  }
}

// Legs straight down: shoulders 90, upper legs hanging straight down (hips L60/R120, the angles the hips were fitted
// at), lower legs straight on from them (knees at their assembly angles: L180/R0).
const float STRAIGHT_DOWN[CHANNELS] = {90, 60, 180, 90, 120, 0, 90, 60, 180, 90, 120, 0};

void report(uint8_t ch, int deg) {
  Monitor.print("  ch ");
  Monitor.print(ch);
  Monitor.print(" (");
  Monitor.print(JOINTS[ch].name);
  Monitor.print(") -> ");
  Monitor.print(deg);
  Monitor.print(" deg, ");
  Monitor.print(degToUs(deg));
  Monitor.println(" us");
}

void help() {
  Monitor.println();
  Monitor.println("servo_tool commands:");
  Monitor.println("  c            centre all (90 deg)");
  Monitor.println("  a [ch]       assembly angles (all, or one channel)");
  Monitor.println("  s ch deg     set angle 0-180");
  Monitor.println("  u ch us      set pulse 500-2500 us");
  Monitor.println("  t ch         test sweep");
  Monitor.println("  o [ch]       outputs off (all, or one channel); DS3218s keep holding until servo power is cut");
  Monitor.println("  d            legs straight down, slowly");
  Monitor.println("  x            stop a slow move");
  Monitor.println("Channel map (assembly angle):");
  for (uint8_t i = 0; i < CHANNELS; i++) {
    Monitor.print("  ");
    if (i < 10) Monitor.print(' ');
    Monitor.print(i);
    Monitor.print("  ");
    Monitor.print(JOINTS[i].name);
    Monitor.print("  ");
    Monitor.println(JOINTS[i].assembly_deg);
  }
}

bool validChannel(long ch) {
  if (ch < 0 || ch >= CHANNELS) {
    Monitor.println("  channel must be 0-11");
    return false;
  }
  return true;
}

int8_t pendingSweep = -1;  // channel waiting for a test sweep from the web page, run from loop()

void sweep(uint8_t ch) {
  Monitor.print("  sweeping ch ");
  Monitor.println(ch);
  for (int rep = 0; rep < 2; rep++) {
    for (int d = 90; d <= 135; d++) { setUs(ch, degToUs(d)); delay(15); }
    for (int d = 135; d >= 45; d--) { setUs(ch, degToUs(d)); delay(15); }
    for (int d = 45; d <= 90; d++) { setUs(ch, degToUs(d)); delay(15); }
  }
  report(ch, 90);
}

void handle(String line) {
  line.trim();
  if (line.length() == 0) return;
  char cmd = tolower(line.charAt(0));
  if (cmd != 'h' && cmd != '?') stopMove("new command");
  String rest = line.substring(1);
  rest.trim();
  int space = rest.indexOf(' ');
  bool hasA = rest.length() > 0;
  long a = hasA ? rest.toInt() : -1;
  bool hasB = space > 0;
  long b = hasB ? rest.substring(space + 1).toInt() : -1;

  switch (cmd) {
    case 'h':
    case '?':
      help();
      break;
    case 'c':
      Monitor.println("Centre all:");
      for (uint8_t i = 0; i < CHANNELS; i++) { setUs(i, degToUs(90)); report(i, 90); delay(60); }
      break;
    case 'a':
      if (hasA) {
        if (!validChannel(a)) break;
        setUs(a, degToUs(JOINTS[a].assembly_deg));
        report(a, JOINTS[a].assembly_deg);
      } else {
        Monitor.println("Assembly angles:");
        for (uint8_t i = 0; i < CHANNELS; i++) {
          setUs(i, degToUs(JOINTS[i].assembly_deg));
          report(i, JOINTS[i].assembly_deg);
          delay(60);  // stagger the starts so the rail doesn't see twelve inrush spikes at once
        }
      }
      break;
    case 's':
      if (!hasB) { Monitor.println("  usage: s <ch> <deg>"); break; }
      if (!validChannel(a)) break;
      setUs(a, degToUs(b));
      report(a, (int)constrain(b, 0, 180));
      break;
    case 'u':
      if (!hasB) { Monitor.println("  usage: u <ch> <us>"); break; }
      if (!validChannel(a)) break;
      b = constrain(b, US_MIN, US_MAX);
      setUs(a, b);
      Monitor.print("  ch ");
      Monitor.print(a);
      Monitor.print(" -> ");
      Monitor.print(b);
      Monitor.println(" us");
      break;
    case 't':
      if (!hasA) { Monitor.println("  usage: t <ch>"); break; }
      if (!validChannel(a)) break;
      sweep(a);
      break;
    case 'd':
      Monitor.println("Legs straight down, slowly:");
      startMove(STRAIGHT_DOWN, 30);
      break;
    case 'x':
      break;  // stopMove() above already did it
    case 'o':
      if (hasA) {
        if (!validChannel(a)) break;
        off(a);
        Monitor.print("  ch ");
        Monitor.print(a);
        Monitor.println(" off");
      } else {
        for (uint8_t i = 0; i < 16; i++) off(i);
        Monitor.println("  all outputs off");
      }
      break;
    default:
      Monitor.println("  unknown command; type h for help");
  }
}

// ---- Bridge functions for the web page. provide_safe runs them between loop() iterations, so they never
// share the I2C bus with a command from the Serial Monitor.
void rpcSetAngle(int ch, int deg) {
  if (ch < 0 || ch >= CHANNELS) return;
  stopMove("web");
  deg = constrain(deg, 0, 180);
  setUs(ch, degToUs(deg));
  report(ch, deg);
}

void rpcOff(int ch) {
  stopMove("off");
  if (ch < 0) {
    for (uint8_t i = 0; i < 16; i++) off(i);
    Monitor.println("  all outputs off (web)");
  } else if (ch < CHANNELS) {
    off(ch);
    Monitor.print("  ch ");
    Monitor.print(ch);
    Monitor.println(" off (web)");
  }
}

// targets: twelve comma-separated angles, -1 to leave a joint alone. speed: degrees per second.
void rpcMove(String targets, int speed) {
  float t[CHANNELS];
  int from = 0;
  for (uint8_t i = 0; i < CHANNELS; i++) {
    int comma = targets.indexOf(',', from);
    String part = comma < 0 ? targets.substring(from) : targets.substring(from, comma);
    t[i] = part.length() ? part.toFloat() : -1;
    from = comma < 0 ? targets.length() : comma + 1;
  }
  stopMove("new move");
  startMove(t, speed);
}

void rpcStop() { stopMove("web"); }

// 1 while a slow move is running, so the page knows when to start the next step.
int rpcMoving() { return moving ? 1 : 0; }

void rpcTestSweep(int ch) {
  stopMove("web");
  if (ch >= 0 && ch < CHANNELS) pendingSweep = ch;  // the sweep takes ~3 s: run it from loop(), not inside the call
}

void setup() {
  Monitor.begin();
  Bridge.begin();
  Bridge.provide_safe("set_angle", rpcSetAngle);
  Bridge.provide_safe("set_off", rpcOff);
  Bridge.provide_safe("test_sweep", rpcTestSweep);
  Bridge.provide_safe("move", rpcMove);
  Bridge.provide_safe("move_stop", rpcStop);
  Bridge.provide_safe("moving", rpcMoving);
  for (uint8_t i = 0; i < CHANNELS; i++) pos[i] = -1;
  // Let the Bridge finish starting before the first I2C traffic. Without this wait, the arduino:zephyr 1.1.0 core
  // crashes here (LED 3 flashes SOS, the Serial Monitor stays blank and no servo moves).
  delay(3000);
  Wire.begin();
  // The shield ties A4/A5 to SDA/SCL. Leave A4/A5 unused (and don't call Wire2.begin()).
  if (!pwm.begin()) {
    Monitor.println("PCA9685 not found at 0x40. Check the shield is seated on the headers and VCC select is soldered to 3V.");
  }
  pwm.setOscillatorFrequency(25000000);
  pwm.setPWMFreq(50);
  for (uint8_t i = 0; i < 16; i++) off(i);
  delay(500);
  Monitor.println("servo_tool ready. All outputs off.");
  help();
}

void loop() {
  if (Monitor.available()) {
    handle(Monitor.readStringUntil('\n'));
  }
  if (pendingSweep >= 0) {
    uint8_t ch = pendingSweep;
    pendingSweep = -1;
    sweep(ch);
  }
  stepMove();
}
