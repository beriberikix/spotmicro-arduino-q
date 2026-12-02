# spot

The robot's Arduino App Lab app: Leika's motion code on the UNO Q, ported phase by phase (see
[../README.md](../README.md)).

**Right now it is still the Phase 0 timing spike.** It runs Leika's motion code at 100 Hz on the microcontroller
and measures the loop and the Bridge; the results are below. Phase 2 replaces the sketch with the real control loop.

- `sketch/` reads the IMU, runs Leika's `MotionService` (the walk at full stick), converts the angles to PCA9685
  counts and writes them in one I2C burst every 10 ms. The PCA9685 is kept asleep, so no servo moves.
- `python/` measures Bridge round trips and how many per-tick notifications reach Linux, and logs the sketch's
  timing.
- `libs/leika/` is the pinned copy of Leika. Don't edit it (CI checks).
- `libs/leika_unoq/` holds our stand-ins for the ESP-IDF pieces the copy includes.

## The Leika copy

`libs/leika/` holds the upstream files the build uses, at the commit in [`../LEIKA_COMMIT`](../LEIKA_COMMIT).
`scripts/sync_leika.py` writes it; its `UPSTREAM.md` lists the script's only changes.

- **To use more of Leika:** add the files to `INCLUDE_FILES` in the script and run `python3 scripts/sync_leika.py`.
- **To move to a newer upstream:** run `python3 scripts/sync_leika.py --commit <sha>`. Then build, and run the robot.
- **To change Leika's code:** don't edit the copy. Change `libs/leika_unoq/` (a header there with the same path
  wins only where the copy leaves the file out), or send the fix upstream and sync.

CI (`.github/workflows/firmware.yml`) fails if the copy differs from a fresh sync, and builds this sketch and
`servo_tool` from their `sketch.yaml` profiles, as App Lab does. Both need uv (`sync_leika.py` runs nanopb's
generator through it).

## Run it

1. Servo supply off (the SZBK07 switch or the XT60). The shield and the IMU stay connected, powered from the UNO Q.
2. In App Lab, open `firmware/spot` and press Run. Or, over SSH, copy the folder to `~/ArduinoApps/spot` on the
   board and run `arduino-app-cli app start user:spot` (it builds the sketch on the board, about 3 minutes).
3. Wait about 30 s. The Python console logs the round-trip and loop results, and writes them to
   `data/spike_results.txt`. The Serial Monitor shows the loop stats every 5 s.

To build only the sketch: `arduino-cli compile --profile default firmware/spot/sketch`.

## Results

### Build (arduino:zephyr 1.1.0, 2026-12-01)

| | Used | Limit |
| - | - | - |
| Flash | 159,624 B (20%) | 786,432 B |
| RAM | 78,568 B (29%) | 262,144 B |

What the copy needed to build:

- **`variant.h` renamed** `leika_variant.h`, because the board's own `variant.h` comes first on the include path.
  The sync script does it.
- **`std::mutex`:** the toolchain's libstdc++ has none (no gthreads). `leika_unoq/src/mutex` adds one on `k_mutex`.
- **C++17:** the core compiles as `-std=gnu++17`, and `sketch.yaml` can't change that. App Lab builds from
  `sketch.yaml`, so the build stays on C++17. The code needed only `std::lerp` from C++20, and
  `leika_unoq/src/cmath` adds a float overload.
- **ESP-IDF stand-ins:** `esp_log` (to the Monitor), `esp_timer` (Zephyr uptime) and `esp-dsp` (an unused macro).
- **I2C:** `I2CBus` keeps Leika's interface on Arduino's `Wire`. It routes each address to `Wire` (the header bus,
  PCA9685) or `Wire1` (Qwiic, IMU), whichever answers.
- **Local libraries:** `sketch.yaml` lists them with `dir:`, and arduino-cli accepts that. Whether App Lab does is
  checked by the run.

### On the board (2026-12-02)

Started with `arduino-app-cli app start` on the board. App Lab builds the sketch with the `dir:` libraries, so the
pinned copy can live inside the app. Both chips were found: the PCA9685 on `Wire` and the MPU-6050 on `Wire1`.

The loop ran for 7,145 ticks (about 71 s), walking at full stick, with no overruns:

| Per tick | Average | Worst |
| - | - | - |
| Whole tick (of the 10 ms budget) | 3.3 ms | 4.5 ms |
| MotionService update (walk + inverse kinematics) | 1.9 ms | 3.1 ms |
| PCA9685 burst, 12 channels at 400 kHz | 1.0 ms | 1.2 ms |
| IMU read + Madgwick | 0.4 ms | 0.8 ms |
| Telemetry notification to Linux | 0.1 ms | 0.2 ms |
| Tick start late | | 1.7 ms |

Zephyr's clock here counts in 100 µs steps, so the times are multiples of 0.1 ms.

The Bridge:

- **Round trip** (Linux calls the sketch and waits for the answer): median 4.8 ms, p95 4.9-6.1 ms, max 15.4 ms.
- **Telemetry at 100 Hz:** all 1,000 ticks arrived in 10 s, with no gaps.

### Decision

The control loop runs on the microcontroller. It uses a third of its budget, leaving room for the servo
controller's speed limit and the sensor work. Linux sends commands (mode, sticks, settings) as Bridge calls, which
take about 5 ms and are fine at controller rates. The microcontroller sends telemetry to Linux as notifications, and
a full 100 Hz stream fits.

Things to remember for Phase 2:

- **Lateness:** a tick starts up to 1.7 ms late, from `k_usleep` rounding to the 100 µs clock plus the Bridge thread
  at the same priority. A dedicated control thread at a higher priority than the Bridge should tighten that.
- **IMU speed:** at 400 kHz the IMU read is cheap. Upstream reads it at 200 Hz in its own task; one read per
  control tick (100 Hz) may be enough here.

### Bridge bandwidth

The Bridge runs at 115200 baud (`DEFAULT_SERIAL_BAUD` in Arduino_RouterBridge), about 11 KB/s. A tick of 13
MessagePack values is about 70 bytes, so 100 per second is about 7 KB/s, most of the link. That is why the loop
should run on the microcontroller, sending telemetry to Linux at a lower rate, rather than on Linux sending
angles down every tick.
