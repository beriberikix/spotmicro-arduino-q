# motion_spike, Linux side: measures the Bridge and reads the sketch's control-loop timing. Phase 0 of the port.
#
# Once the sketch answers, it runs three measurements and logs each result (App Lab's console) and writes them all
# to data/spike_results.txt:
#   1. Round trip: 200 echo calls to the sketch, one after another.
#   2. Loop alone: 10 s of the 100 Hz loop with nothing sent to Linux.
#   3. Loop + telemetry: 10 s with the sketch sending every tick (13 values) as a "tick" notification, counting what
#      arrives here.
# Then it repeats the loop stats every 30 s, so a longer run shows the worst case.
import os
import statistics
import threading
import time

from arduino.app_utils import App, Bridge, Logger

logger = Logger("motion_spike")
DATA = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")
RESULTS = os.path.join(DATA, "spike_results.txt")

_ticks = {"count": 0, "first": None, "last": None, "gaps": 0}
_lock = threading.Lock()


def on_tick(n, *angles):
    with _lock:
        if _ticks["first"] is None:
            _ticks["first"] = n
        elif _ticks["last"] is not None and n != _ticks["last"] + 1:
            _ticks["gaps"] += 1
        _ticks["last"] = n
        _ticks["count"] += 1


Bridge.provide("tick", on_tick)


def report(lines, text):
    logger.info(text)
    lines.append(text)


def wait_for_sketch():
    while True:
        try:
            Bridge.call("echo", 1)
            return
        except Exception as e:  # the sketch is still starting
            logger.info(f"waiting for the sketch: {e}")
            time.sleep(1)


def round_trip(lines, n=200):
    times = []
    for i in range(n):
        start = time.perf_counter()
        Bridge.call("echo", i)
        times.append((time.perf_counter() - start) * 1000)
    times.sort()
    report(lines, f"round trip ms over {n}: min={times[0]:.2f} median={statistics.median(times):.2f} "
                  f"p95={times[int(n * 0.95)]:.2f} max={times[-1]:.2f}")


def loop_window(lines, label, seconds=10, telemetry=False):
    with _lock:
        _ticks.update(count=0, first=None, last=None, gaps=0)
    Bridge.call("reset")
    Bridge.call("ticks", telemetry)
    time.sleep(seconds)
    Bridge.call("ticks", False)
    stats = Bridge.call("stats")
    report(lines, f"{label}: {stats}")
    if telemetry:
        time.sleep(0.5)  # let the last notifications arrive
        with _lock:
            count, gaps = _ticks["count"], _ticks["gaps"]
        report(lines, f"{label}: received {count} ticks in {seconds} s ({count / seconds:.1f}/s), {gaps} gaps")


def main():
    wait_for_sketch()
    lines = [time.strftime("motion_spike results %Y-%m-%d %H:%M:%S")]
    round_trip(lines)
    loop_window(lines, "loop alone")
    loop_window(lines, "loop + telemetry", telemetry=True)
    round_trip(lines)  # again, with the loop warm
    try:
        os.makedirs(DATA, exist_ok=True)
        with open(RESULTS, "w") as f:
            f.write("\n".join(lines) + "\n")
        logger.info(f"results written to {RESULTS}")
    except OSError as e:
        logger.warning(f"could not write results: {e}")
    while True:
        time.sleep(30)
        logger.info(f"loop: {Bridge.call('stats')}")


threading.Thread(target=main, daemon=True).start()
App.run()
