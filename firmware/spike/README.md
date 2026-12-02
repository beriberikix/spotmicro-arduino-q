# motion_spike

Phase 0 of the Leika port: an Arduino App Lab app that runs Leika's motion code on the UNO Q's microcontroller
(STM32U585) at 100 Hz and measures the loop and the Bridge, to decide where the control loop runs.

- `sketch/` reads the IMU, runs Leika's `MotionService` (the walk at full stick), converts the angles to PCA9685
  counts and writes them in one I2C burst every 10 ms. The PCA9685 is kept asleep, so no servo moves.
- `python/` measures Bridge round trips and how many per-tick notifications reach Linux, and logs the sketch's
  timing.
- `libs/leika/` is the pinned copy of Leika, written by `scripts/sync_leika.py` (see its `UPSTREAM.md`). Don't
  edit it.
- `libs/leika_unoq/` holds our stand-ins for the ESP-IDF pieces the copy includes.

## Run it

1. Servo supply off (the SZBK07 switch or the XT60). The shield and the IMU stay connected, powered from the UNO Q.
2. In App Lab, open `firmware/spike` and press Run.
3. Wait about 30 s. The Python console logs the round-trip and loop results, and writes them to
   `data/spike_results.txt`. The Serial Monitor shows the loop stats every 5 s.

To build only the sketch: `arduino-cli compile -b arduino:zephyr:unoq firmware/spike/sketch`.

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

### On the board

To fill in from `data/spike_results.txt`:

- [ ] App Lab builds the sketch with the `dir:` libraries
- [ ] Bridge round trip (median, p95)
- [ ] Loop: tick time (average, max), overruns, worst lateness
- [ ] MotionService update, IMU read, PCA9685 burst
- [ ] Ticks per second that reach Linux, and what sending them costs the loop

### Bridge bandwidth

The Bridge runs at 115200 baud (`DEFAULT_SERIAL_BAUD` in Arduino_RouterBridge), about 11 KB/s. A tick of 13
MessagePack values is about 70 bytes, so 100 per second is about 7 KB/s, most of the link. That is why the loop
should run on the microcontroller, sending telemetry to Linux at a lower rate, rather than on Linux sending
angles down every tick.
