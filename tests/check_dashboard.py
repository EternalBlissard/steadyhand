#!/usr/bin/env python3
"""Layout check for host/dashboard.html.

Runs headless Chromium at 1920x1080 on the page with ?probe=1, reads the probe JSON from the
dumped DOM, writes a screenshot to build/dashboard/frame.png and tests the layout rules.
Prints one line per check and ends with "dashboard  PASS" or "dashboard  FAIL".

Chromium: the CHROME environment variable, else the newest build in the Playwright cache.
Not a pytest file on purpose: it needs a browser, so it is not part of the host tests.
"""
import glob
import html
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAGE = ROOT / "host" / "dashboard.html"
OUT_DIR = ROOT / "build" / "dashboard"
SHOT = OUT_DIR / "frame.png"
W, H = 1920, 1080
REGIONS = ["region-source", "region-hand", "region-incident", "region-diagnostics", "region-faults"]
EPS = 0.01


def find_chrome():
    env = os.environ.get("CHROME")
    if env:
        return env if os.access(env, os.X_OK) else None
    cache = Path.home() / ".cache" / "ms-playwright"
    found = []
    for pattern in ("chromium-*/chrome-linux*/chrome",
                    "chromium_headless_shell-*/chrome-headless-shell-linux*/chrome-headless-shell"):
        for path in glob.glob(str(cache / pattern)):
            m = re.search(r"-(\d+)/", path)
            if m and os.access(path, os.X_OK):
                found.append((int(m.group(1)), path))
    return max(found)[1] if found else None


def run_chrome(chrome, profile, *args):
    cmd = [chrome, "--headless", "--no-sandbox", "--disable-gpu", "--no-first-run",
           f"--user-data-dir={profile}", f"--window-size={W},{H}",
           "--force-device-scale-factor=1", *args]
    return subprocess.run(cmd, capture_output=True, text=True, timeout=120)


def png_size(path):
    with open(path, "rb") as f:
        head = f.read(24)
    if len(head) < 24 or head[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    return struct.unpack(">II", head[16:24])


def overlap(a, b):
    return (min(a["x"] + a["w"], b["x"] + b["w"]) - max(a["x"], b["x"]) > EPS and
            min(a["y"] + a["h"], b["y"] + b["h"]) - max(a["y"], b["y"]) > EPS)


def main():
    chrome = find_chrome()
    if not chrome:
        print("dashboard  FAIL: no Chromium found (set CHROME, or install a Playwright Chromium build)")
        return 1
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    url = PAGE.as_uri() + "?probe=1"

    with tempfile.TemporaryDirectory(prefix="dashboard-check-") as profile:
        dom = run_chrome(chrome, profile, "--dump-dom", url)
        if SHOT.exists():
            SHOT.unlink()   # a stale screenshot must not pass for a new one
        shot = run_chrome(chrome, profile, f"--screenshot={SHOT}", PAGE.as_uri())

    m = re.search(r'<pre id="probe"[^>]*>(.*?)</pre>', dom.stdout, re.S)
    if not m or not m.group(1).strip():
        print(f"dashboard  FAIL: no probe output from {chrome} (exit {dom.returncode})")
        print(dom.stderr[-2000:])
        return 1
    probe = json.loads(html.unescape(m.group(1)))

    failed = 0

    def check(name, ok, detail):
        nonlocal failed
        failed += 0 if ok else 1
        print(f"{'ok  ' if ok else 'FAIL'}  {name}: {detail}")

    check("viewport", probe["innerWidth"] == W and probe["innerHeight"] == H,
          f'{probe["innerWidth"]}x{probe["innerHeight"]}')
    check("no scroll", probe["scrollWidth"] <= W and probe["scrollHeight"] <= H,
          f'scroll {probe["scrollWidth"]}x{probe["scrollHeight"]}')

    regions = probe["regions"]
    missing = [r for r in REGIONS if not regions.get(r)]
    check("regions exist", not missing, "all five" if not missing else "missing " + ", ".join(missing))
    present = {r: regions[r] for r in REGIONS if regions.get(r)}
    empty = [r for r, b in present.items() if b["w"] <= 0 or b["h"] <= 0]
    check("regions have area", not empty and not missing, "all" if not empty else "empty " + ", ".join(empty))
    outside = [r for r, b in present.items()
               if b["x"] < -EPS or b["y"] < -EPS or b["x"] + b["w"] > W + EPS or b["y"] + b["h"] > H + EPS]
    check("regions inside frame", not outside and not missing,
          "all" if not outside else "outside " + ", ".join(outside))
    names = list(present)
    clashes = [f"{a}/{b}" for i, a in enumerate(names) for b in names[i + 1:]
               if overlap(present[a], present[b])]
    check("regions do not overlap", not clashes and not missing,
          "none" if not clashes else ", ".join(clashes))

    if "region-hand" in present:
        share = present["region-hand"]["w"] / W
        check("hand width", 0.53 <= share <= 0.57, f"{share:.1%} of the frame (53%-57%)")
    else:
        check("hand width", False, "region-hand missing")

    small = probe["smallestText"]
    check("smallest text", small is not None and small["px"] >= 18,
          f'{small["px"]:g} px at {small["element"]}' if small else "no text found")
    check("mode badge", probe["modeBadgePx"] == 44, f'{probe["modeBadgePx"]:g} px (44)')
    check("force value", probe["forceValuePx"] == 40, f'{probe["forceValuePx"]:g} px (40)')

    size = png_size(SHOT) if SHOT.exists() else None
    check("screenshot", size == (W, H),
          f"{size[0]}x{size[1]} at {SHOT.relative_to(ROOT)}" if size
          else f"not written (exit {shot.returncode})")

    print("dashboard  PASS" if failed == 0 else f"dashboard  FAIL ({failed} check(s))")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
