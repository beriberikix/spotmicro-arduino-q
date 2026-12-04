# spot, Linux side: serves the control page (Web UI brick, http://<board>:7000) and passes it to the sketch.
#
# Page -> sketch (Socket.IO message -> Bridge call):
#   mode {mode: "off"|"rest"|"stand"|"walk"}      -> set_mode
#   gait {gait: "trot"|"crawl"|"auto"}             -> set_gait
#   input {lx, ly, rx, ry, h, s, s1}               -> set_input. The page resends it every 100 ms while a stick is
#                                                     off centre; Leika stops a walk whose input goes quiet for 0.5 s.
#   imu_motion {on}                                -> imu_motion
# Sketch -> page:
#   telemetry  20 times a second: mode, servos on, roll and pitch, the twelve joint angles (from the sketch's
#              "telemetry" notification)
#   status     once a second: the sketch's status() (timing, IMU, link loss, trims)
#
# When the last page closes, the sticks are centred, so a walk stops even before Leika's own timeout.
import json
import math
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
        ui.send_message("status", json.loads(raw))
    except ValueError as e:
        logger.warning(f"status: {e}")


App.run(user_loop=loop)
