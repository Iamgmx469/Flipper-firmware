#!/usr/bin/env python3
"""Add the Countdown Timer service + settings entry to an Unleashed firmware checkout.

usage: patch_firmware.py <firmware_dir> <countdown_files_dir>
"""
import re
import shutil
import sys
from pathlib import Path

fw = Path(sys.argv[1]).resolve()
src = Path(sys.argv[2]).resolve()
apps = fw / "applications"
dest = apps / "services" / "countdown"


def fail(msg):
    print("\nPATCH FAILED: " + msg, file=sys.stderr)
    sys.exit(1)


if not apps.is_dir():
    fail(f"{apps} not found - is this a firmware checkout?")

# 1) copy sources
dest.mkdir(parents=True, exist_ok=True)
for name in ("countdown.h", "countdown_service.c", "countdown_settings.c"):
    if not (src / name).is_file():
        fail(f"missing {name} in {src}")
    shutil.copy(src / name, dest / name)

fams = [f for f in apps.rglob("application.fam") if dest not in f.parents]
print(f"found {len(fams)} application.fam files")

# 2) find where "Clock & Alarm" sits so we can appear right after it
order = 100
for fam in fams:
    text = fam.read_text()
    m = re.search(r'appid\s*=\s*["\']clock_settings["\']', text)
    if not m:
        continue
    start = text.rfind("App(", 0, m.start())
    end = text.find("\nApp(", m.start())
    block = text[start : end if end != -1 else len(text)]
    mo = re.search(r"order\s*=\s*(\d+)", block)
    if mo:
        order = int(mo.group(1)) + 1
    print(f"clock_settings found in {fam.relative_to(fw)}, using order={order}")
    break
else:
    print("clock_settings not found, using default order=100")

tpl = (src / "countdown.fam.in").read_text().replace("__ORDER__", str(order))
(dest / "application.fam").write_text(tpl)


# 3) register the two apps in the firmware's metapackage lists
def register(label, predicate, appid):
    hits = []
    for fam in fams:
        text = fam.read_text()
        for m in re.finditer(r"provides\s*=\s*\[(.*?)\]", text, re.S):
            items = re.findall(r'["\']([^"\']+)["\']', m.group(1))
            if predicate(items):
                hits.append((fam, m))
    if len(hits) != 1:
        print(f"\ncandidates for {label}:")
        for fam, m in hits:
            print("  ", fam.relative_to(fw))
        fail(f"expected exactly one provides-list for {label}, found {len(hits)}")
    fam, m = hits[0]
    text = fam.read_text()
    new = text[: m.start(1)] + f'\n        "{appid}",' + text[m.start(1) :]
    fam.write_text(new)
    print(f'registered "{appid}" in {fam.relative_to(fw)} ({label})')


register(
    "services",
    lambda i: "notification" in i and "gui" in i and "loader" in i,
    "countdown_srv",
)
register("settings menu", lambda i: "clock_settings" in i, "countdown_settings")

print("\npatch OK")
