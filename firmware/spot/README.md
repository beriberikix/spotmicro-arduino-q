# spot

The robot's Arduino App Lab app: Leika's motion code on the UNO Q (see [../README.md](../README.md) for the port's
phases).

- `sketch/` runs on the microcontroller: Leika's `MotionService` (rest, stand, walk; trot and crawl) at 100 Hz, the
  IMU, and the twelve servos through the shield's PCA9685.
- `python/` runs on Linux: the control page's service on App Lab's Web UI brick. It passes the page's commands to the
  sketch over the Bridge and streams the sketch's telemetry back over Socket.IO.
- `assets/` is the control page, served at `http://<board>:7000`.
- `libs/leika/` is the pinned copy of Leika (don't edit it), `libs/leika_unoq/` our stand-ins for the ESP-IDF
  pieces it includes.

Why the loop runs on the microcontroller: [SPIKE.md](SPIKE.md).

## The sketch

| Thread | Priority | Does |
| - | - | - |
| control | 2 | Every 10 ms: IMU, `MotionService::update`, servo speed limit, one I2C burst to the PCA9685. Never waits on the Bridge. |
| Bridge | 5 | Calls from Linux. They only post to Leika's `MotionInbox` or to request slots the control thread takes. |
| `loop()` | 14 | The Serial Monitor, the log, telemetry notifications. |

The calls from Linux are listed at the top of `sketch/sketch.ino`. The same commands work from App Lab's Serial
Monitor; type `h`.

Safety:

- **Servos off at start.** The PCA9685 starts asleep with every channel off. It wakes only for rest, stand, walk or
  the jog, and sleeps again on deactivate.
- **Staggered wake.** The channels start 60 ms apart. The joints then move slowly (60°/s) for 1.5 s, and after that
  at most 380°/s (the DS3218's rating, less a margin).
- **Joint limits.** Every target is held inside the joint's travel (`robot.h`) and the DS3218's 500-2500 µs.
- **Walk timeout.** The walk stops if Linux stops sending stick input for 0.5 s (Leika's link timeout).
- **IMU off by default.** The IMU is read but not given to the motion code (`m 1` or `imu_motion`) until its
  mounting is levelled. A wrongly mounted IMU would make the stand level the body into a tilt.

## The control page

Open `http://<board>:7000` on a phone or computer on the same network (the board's address is in App Lab, or the
robot's hostname). It has:

- **Off / Rest / Stand / Walk.** Off turns the servos off: a standing robot drops, so use Rest to stop.
- **Gait:** trot, crawl, or auto (Leika picks by speed).
- **Move and Turn sticks**, or the keyboard: W A S D to move, Q E to turn. While a stick is held the page sends it ten
  times a second; let go and it centres. Closing the page or switching tabs centres the sticks too.
- **Height, speed and step height,** 0 to 1. Leika's app defaults: 0.7, 0.5, 0.5. Step height 0 keeps the feet on the
  ground.
- **IMU to the motion code.** Leave it off until the IMU is levelled (Calibration, below).
- Mode, servos, roll and pitch, and the loop's timing, live.

The page's messages are listed at the top of `python/main.py`.

## Calibration

In the page's **Calibration** section, with the robot Off on the helper stand:

1. **Trims.** **Legs straight** hangs every leg straight down. Nudge any joint that isn't (½° or 2° a tap) until the
   upper leg is vertical, the lower leg in line with it, and the leg square to the body. **Servos off** when done.
2. **IMU.** The sketch starts from the mounting the build guide fits (`IMU_MOUNTING` in `robot.h`: Y arrow forward,
   chip side up). Check it: lift the rear and pitch goes positive; lift the left side and roll goes positive. Then,
   with the robot sitting level and untouched, **Level IMU** folds the remaining tilt into the mounting (Leika's
   `levellingRotation`, as its own settings do). It refuses if the robot moves or reads more than 15° off level.
3. Only then switch on **IMU to the motion code**, so the stand levels the body.

Trims and the levelled mounting are saved in `data/spot.json` on the board and pushed back to the sketch whenever
it restarts. Delete that file to start over. The Monitor has the same: `t <joint> <deg>` and `l`, but those aren't
saved.

Leika's leg geometry (`KIN_CONFIG_SPOTMICRO_ESP32`) was checked against `cad/SpotUnoQ.FCStd`: femur 110.96 mm
(Leika 111.2), tibia to the foot axle 119.1 (118.5), shoulder axis 10.0 above the hip (10.0), shoulder axes 78.3
apart (78.0), shoulder axis to foot plane 60.6 (60.5), front to rear hips 206.0 (207.5). All within 1.5 mm, so it is
used as is.

## The joint model

`sketch/robot.h` maps Leika's joint angles to this robot's servos. Leika's zero is every leg hanging straight down.
That is servo_tool's `d` pose: shoulders 90, hips L60/R120, knees L0/R180. The directions follow from the build
guide's assembly checks. The shoulder directions are copied from Leika and haven't been checked on this robot yet.

### Check it on the stand (once per build)

Robot on the helper stand, legs free, servo supply on. In the Serial Monitor:

1. `z`: the servos come on one by one and every leg goes straight down. Each leg should hang straight, as in
   servo_tool's `d`. If one is a little off, trim it: `t <joint> <deg>` (servo degrees).
2. For each leg, jog each joint 20° and watch which way it goes:

   | Command (front left; +3, +6, +9 for FR, RL, RR) | Should move |
   | - | - |
   | `j 0 20` | the foot **outwards**, away from the body |
   | `j 1 20` | the upper leg **forwards** (knee towards the head) |
   | `j 2 40` | the lower leg folds **forwards** (foot towards the head) |

   Each `j` moves only the joint it names; the others stay where they are. `j <joint> 0` puts one joint back, `z`
   all of them. Note any joint that goes the wrong way: its direction in `robot.h` flips.
3. `x`: servos off.

Then `r` (rest), `s` (stand) and `w` with `i 0 0.3 0 0` (a slow trot forward for 3 s) on the stand, and `d` to
finish. `i` takes height, speed and step height after the sticks, defaulting to 0.7, 0.5 and 0.5 as Leika's app does.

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

- **In App Lab:** open `firmware/spot` and press Run, then open the control page or use the Serial Monitor.
- **Over SSH:** copy the folder to `~/ArduinoApps/spot` on the board and run `arduino-app-cli app start user:spot`.
  It builds the sketch on the board, which takes about 3 minutes. `arduino-app-cli app logs user:spot` shows the
  Python log.

To build only the sketch: `arduino-cli compile --profile default firmware/spot/sketch`.
