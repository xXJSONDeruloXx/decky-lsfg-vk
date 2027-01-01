"""Read the latest per-game Hexagon presentation sample."""
import json
import os
import re
import stat
import time


def read_hexagon_status(home, appid):
    idle = {"state": "idle"}
    if not isinstance(appid, str) or not re.fullmatch(r"[0-9]{1,20}", appid):
        return idle
    path = home / ".cache" / "decky-hexagon" / f"status-{appid}.json"
    try:
        fd = os.open(path, os.O_RDONLY | getattr(os, "O_NONBLOCK", 0) | getattr(os, "O_NOFOLLOW", 0))
        try:
            if not stat.S_ISREG(os.fstat(fd).st_mode):
                return idle
            sample = json.loads(os.read(fd, 1024))
        finally:
            os.close(fd)
        if not isinstance(sample, dict) or sample.get("model") not in ("3.1", "4"):
            return idle
        state = sample["state"]
        if state not in ("active", "ready", "off", "starting", "waiting"):
            return idle
        fields = ("time_ns", "target", "rate", "inputs", "generated", "elapsed_ms")
        if any(type(sample[k]) is not int for k in fields):
            return idle
        if not 0 <= time.monotonic_ns() - sample["time_ns"] < 3_000_000_000:
            return idle
        result = {"state": state, "model": sample["model"]}
        if state in ("active", "ready"):
            frames, extra, ms = sample["inputs"], sample["generated"], sample["elapsed_ms"]
            if not 2 <= sample["rate"] <= sample["target"] <= 4:
                return idle
            if not (0 <= extra <= frames * 3 and 0 <= frames <= 100000 and 0 <= ms <= 2500):
                return idle
            if state == "active" and not (extra and ms):
                return idle
            result.update(rate=sample["rate"], target=sample["target"])
            if frames and ms:
                result.update(source=round(frames * 1000 / ms, 1),
                              submitted=round((frames + extra) * 1000 / ms, 1),
                              generated=round(extra * 1000 / ms, 1))
        return result
    except (KeyError, ValueError, OSError, RecursionError):
        return idle
