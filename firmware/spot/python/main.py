# spot, Linux side. For now (Phase 2 of the port) it only logs the robot's status every 10 s; the sketch is driven
# from the Serial Monitor (type h there). Phase 3 replaces this with the web app's service.
import json
import time

from arduino.app_utils import App, Bridge, Logger

logger = Logger("spot")
_last = 0.0


def loop():
    global _last
    if time.monotonic() - _last < 10:
        time.sleep(0.5)
        return
    _last = time.monotonic()
    try:
        s = json.loads(Bridge.call("status"))
    except Exception as e:  # the sketch is still starting
        logger.info(f"waiting for the sketch: {e}")
        return
    logger.info(
        f"mode {s['mode']} servos {'on' if s['awake'] else 'off'}{' (jog)' if s['jog'] else ''} | "
        f"tick {s['tick_us']} us (max {s['tick_max_us']}), late max {s['late_max_us']} us, overruns {s['overruns']} | "
        f"pca {s['pca']} imu {s['imu']}"
    )


App.run(user_loop=loop)
