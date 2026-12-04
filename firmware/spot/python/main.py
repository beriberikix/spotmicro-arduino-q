# spot, Linux side: serves the control page (Web UI brick, http://<board>:7000) and passes it to the sketch.
#
# Page -> sketch (Socket.IO message -> Bridge call):
#   mode {mode: "off"|"rest"|"stand"|"walk"}      -> set_mode
#   gait {gait: "trot"|"crawl"|"auto"}             -> set_gait
#   input {lx, ly, rx, ry, h, s, s1}               -> set_input. The page resends it every 100 ms while a stick is
#                                                     off centre; Leika stops a walk whose input goes quiet for 0.5 s.
#   imu_motion {on}                                -> imu_motion
# Calibration (Phase 5), only while the robot is off (the sketch refuses the jog otherwise):
#   jog {joint, deg}                               -> jog; joint -1 puts every leg straight down
#   jog_off {}                                     -> jog_off
#   trim {joint, deg}                              -> set_trim, and saved
#   level {}                                       -> level_imu; the result comes back in status
#   calibration {}                                 -> the saved trims and IMU mounting
# Sketch -> page:
#   telemetry  20 times a second: mode, servos on, roll and pitch, the twelve joint angles (from the sketch's
#              "telemetry" notification)
#   status     once a second: the sketch's status() (timing, IMU, link loss, trims)
#
# When the last page closes, the sticks are centred, so a walk stops even before Leika's own timeout.
#
# Calibration lives in data/spot.json (kept across restarts and redeploys): trims, and the IMU mounting as levelling
# left it. The sketch starts without them; the status loop pushes them back whenever the sketch's differ.
import json
import math
import os
import threading
import time

from arduino.app_bricks.web_ui import WebUI
from arduino.app_utils import App, Bridge, Logger

logger = Logger("spot")
ui = WebUI()

TELEMETRY_HZ = 20
MODES = {"off": 0, "rest": 3, "stand": 4, "walk": 5}
GAITS = {"trot": 0, "crawl": 1, "auto": 2}
DEFAULTS = {"h": 0.7, "s": 0.5, "s1": 0.5}  # Leika's app defaults: body height, speed, step height

DATA = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")
CALIBRATION_FILE = os.path.join(DATA, "spot.json")
LEVEL_DONE = 2


def load_calibration():
    try:
        with open(CALIBRATION_FILE) as f:
            c = json.load(f)
    except (OSError, ValueError):
        c = {}
    trims = c.get("trims")
    if not (isinstance(trims, list) and len(trims) == 12):
        trims = [0.0] * 12
    mounting = c.get("imu_mounting")
    if not (isinstance(mounting, list) and len(mounting) == 9):
        mounting = None
    return {"trims": [float(t) for t in trims], "imu_mounting": mounting}


def save_calibration():
    try:
        os.makedirs(DATA, exist_ok=True)
        tmp = CALIBRATION_FILE + ".tmp"
        with open(tmp, "w") as f:
            json.dump(_calibration, f, indent=1)
        os.replace(tmp, CALIBRATION_FILE)
    except OSError as e:
        logger.warning(f"could not save calibration: {e}")


_calibration = load_calibration()
_clients = set()
_lock = threading.Lock()
_last = {"input": dict(DEFAULTS), "telemetry_on": False, "status_at": 0.0}


def call(fn, *args):
    try:
        return Bridge.call(fn, *args, timeout=2)
    except Exception as e:  # the sketch is starting, or the call timed out
        logger.warning(f"{fn}{args} failed: {e}")
        return None


def clamp(v, lo, hi):
    try:
        v = float(v)
    except (TypeError, ValueError):
        return 0.0
    if math.isnan(v):
        return 0.0
    return max(lo, min(hi, v))


# ---------------------------------------------------------------- page -> sketch


def on_mode(sid, data):
    mode = MODES.get(str((data or {}).get("mode")))
    if mode is None:
        return {"ok": False, "error": "unknown mode"}
    return {"ok": bool(call("set_mode", mode))}


def on_gait(sid, data):
    gait = GAITS.get(str((data or {}).get("gait")))
    if gait is None:
        return {"ok": False, "error": "unknown gait"}
    return {"ok": bool(call("set_gait", gait))}


def on_input(sid, data):
    d = data or {}
    v = {
        "lx": clamp(d.get("lx", 0), -1, 1),
        "ly": clamp(d.get("ly", 0), -1, 1),
        "rx": clamp(d.get("rx", 0), -1, 1),
        "ry": clamp(d.get("ry", 0), -1, 1),
        "h": clamp(d.get("h", DEFAULTS["h"]), 0, 1),
        "s": clamp(d.get("s", DEFAULTS["s"]), 0, 1),
        "s1": clamp(d.get("s1", DEFAULTS["s1"]), 0, 1),
    }
    with _lock:
        _last["input"] = v
    call("set_input", v["lx"], v["ly"], v["rx"], v["ry"], v["h"], v["s"], v["s1"])
    # no reply: the page sends this ten times a second


def on_imu_motion(sid, data):
    return {"ok": bool(call("imu_motion", bool((data or {}).get("on"))))}


def on_jog(sid, data):
    d = data or {}
    joint = int(clamp(d.get("joint", -1), -1, 11))
    deg = clamp(d.get("deg", 0), -180, 180)
    ok = call("jog", joint, deg)
    return {"ok": bool(ok), "error": None if ok else "only while the robot is off"}


def on_jog_off(sid, data):
    return {"ok": bool(call("jog_off"))}


def on_trim(sid, data):
    d = data or {}
    joint = int(clamp(d.get("joint", -1), -1, 11))
    if joint < 0:
        return {"ok": False, "error": "pick a joint"}
    deg = round(clamp(d.get("deg", 0), -30, 30), 1)
    with _lock:
        _calibration["trims"][joint] = deg
        save_calibration()
        trims = list(_calibration["trims"])
    return {"ok": bool(call("set_trim", joint, deg)), "trims": trims}


def on_level(sid, data):
    ok = call("level_imu")
    return {"ok": bool(ok), "error": None if ok else "not while walking, or no IMU"}


def on_calibration(sid, data):
    with _lock:
        return dict(_calibration)


def on_connect(sid):
    with _lock:
        _clients.add(sid)


def on_disconnect(sid):
    with _lock:
        _clients.discard(sid)
        last = dict(_last["input"])
        alone = not _clients
    if alone:
        call("set_input", 0.0, 0.0, 0.0, 0.0, last["h"], last["s"], last["s1"])


ui.on_connect(on_connect)
ui.on_disconnect(on_disconnect)
ui.on_message("mode", on_mode)
ui.on_message("gait", on_gait)
ui.on_message("input", on_input)
ui.on_message("imu_motion", on_imu_motion)
ui.on_message("jog", on_jog)
ui.on_message("jog_off", on_jog_off)
ui.on_message("trim", on_trim)
ui.on_message("level", on_level)
ui.on_message("calibration", on_calibration)

# ---------------------------------------------------------------- sketch -> page


def roll_pitch(w, x, y, z):
    roll = math.degrees(math.atan2(2 * (w * x + y * z), 1 - 2 * (x * x + y * y)))
    pitch = math.degrees(math.asin(max(-1.0, min(1.0, 2 * (w * y - z * x)))))
    return round(roll, 1), round(pitch, 1)


def on_telemetry(ticks, mode, awake, jogging, qw, qx, qy, qz, *angles):
    roll, pitch = roll_pitch(qw, qx, qy, qz)
    ui.send_message("telemetry", {
        "ticks": ticks, "mode": mode, "awake": bool(awake), "jog": bool(jogging),
        "roll": roll, "pitch": pitch, "angles": [round(a, 1) for a in angles],
    })


Bridge.provide("telemetry", on_telemetry)


def reconcile(status):
    """Brings the sketch's trims and IMU mounting in line with the saved ones, or saves a fresh levelling."""
    with _lock:
        trims = list(_calibration["trims"])
        saved = _calibration["imu_mounting"]
    for joint, (want, have) in enumerate(zip(trims, status.get("trims", []))):
        if abs(want - have) > 0.05:
            call("set_trim", joint, float(want))
    mounting = status.get("imu_mounting")
    if not (isinstance(mounting, list) and len(mounting) == 9):
        return
    differs = saved is None or any(abs(a - b) > 1e-4 for a, b in zip(mounting, saved))
    if not differs:
        return
    if status.get("level") == LEVEL_DONE:
        with _lock:
            _calibration["imu_mounting"] = [float(v) for v in mounting]
            save_calibration()
        logger.info(f"IMU levelled ({status.get('level_tilt')} degrees of tilt taken out); saved")
    elif saved is not None and status.get("level") != 1:  # not while a levelling runs
        call("set_imu_mounting", *[float(v) for v in saved])


def loop():
    now = time.monotonic()
    if now - _last["status_at"] < 1:
        time.sleep(0.1)
        return
    _last["status_at"] = now
    raw = call("status")
    if raw is None:
        _last["telemetry_on"] = False
        return
    if not _last["telemetry_on"]:
        _last["telemetry_on"] = bool(call("set_telemetry", TELEMETRY_HZ))
    try:
        status = json.loads(raw)
    except ValueError as e:
        logger.warning(f"status: {e}")
        return
    reconcile(status)
    ui.send_message("status", status)


App.run(user_loop=loop)
