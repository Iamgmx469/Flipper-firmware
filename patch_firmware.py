#!/usr/bin/env python3
"""Add the Countdown Timer service + main menu app to an Unleashed firmware checkout.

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


def app_block(appid):
    """Return (fam path, text of the App(...) block) for an exact appid, or (None, None)."""
    for fam in fams:
        text = fam.read_text()
        m = re.search(r'appid\s*=\s*["\']' + re.escape(appid) + r'["\']', text)
        if not m:
            continue
        start = text.rfind("App(", 0, m.start())
        end = text.find("\nApp(", m.start())
        return fam, text[start : end if end != -1 else len(text)]
    return None, None


def all_provides():
    """Every provides=[...] list: (fam path, appid of its App block, items, regex match)."""
    out = []
    for fam in fams:
        text = fam.read_text()
        for m in re.finditer(r"provides\s*=\s*\[(.*?)\]", text, re.S):
            items = re.findall(r'["\']([^"\']+)["\']', m.group(1))
            start = text.rfind("App(", 0, m.start())
            am = re.search(r'appid\s*=\s*["\']([^"\']+)["\']', text[start : m.start()])
            out.append((fam, am.group(1) if am else "?", items, m))
    return out


def dump_diagnostics():
    print("\n--- provides-lists (for debugging) ---")
    for fam, appid, items, _ in all_provides():
        if {"gui", "loader", "clock", "u2f", "clock_settings", "archive", "subghz"} & set(items):
            print(f"{fam.relative_to(fw)}  appid={appid}")
            print("    " + ", ".join(items))
    print("--- end ---\n")


# 2) work out the main menu slot and icon from the Clock (or U2F) app
order = None
icon = None
for ref in ("clock", "u2f"):
    fam, block = app_block(ref)
    if block is None:
        print(f'main menu app "{ref}" not found')
        continue
    mo = re.search(r"\border\s*=\s*(\d+)", block)
    mi = re.search(r'\bicon\s*=\s*["\']([^"\']+)["\']', block)
    print(
        f'"{ref}" in {fam.relative_to(fw)}: '
        f'order={mo.group(1) if mo else None}, icon={mi.group(1) if mi else None}'
    )
    if order is None and mo:
        order = int(mo.group(1)) + 1
    if icon is None and mi:
        icon = mi.group(1)

if icon is None:
    dump_diagnostics()
    fail("could not find an icon name on the Clock or U2F app to reuse")
if order is None:
    order = 100
    print("no order found, using default 100")
print(f"using order={order}, icon={icon}")

tpl = (src / "countdown.fam.in").read_text()
tpl = tpl.replace("__ORDER__", str(order)).replace("__ICON__", icon)
(dest / "application.fam").write_text(tpl)


# 3) register the two apps in the firmware's metapackage lists
def insert_into(hit, appid_to_add, label):
    fam, aid, _items, m = hit
    text = fam.read_text()
    new = text[: m.start(1)] + f'\n        "{appid_to_add}",' + text[m.start(1) :]
    fam.write_text(new)
    print(f'registered "{appid_to_add}" in {fam.relative_to(fw)} (list of "{aid}", {label})')


provides = all_provides()

# services: the list that holds loader + desktop
hits = [h for h in provides if "loader" in h[2] and "desktop" in h[2]]
if len(hits) > 1:
    pref = [h for h in hits if h[1] == "basic_services"]
    hits = pref if len(pref) == 1 else hits
if len(hits) != 1:
    dump_diagnostics()
    fail(f"expected exactly one services list, found {len(hits)}")
insert_into(hits[0], "countdown_srv", "services")

# main menu: the list that holds the Clock app (or, failing that, U2F)
menu = []
for ref in ("clock", "u2f"):
    menu = [h for h in provides if ref in h[2]]
    if menu:
        break
if len(menu) > 1:
    pref = [h for h in menu if h[1] == "main_apps"]
    menu = pref if len(pref) == 1 else menu
if len(menu) != 1:
    dump_diagnostics()
    fail(f"expected exactly one main menu list, found {len(menu)}")
# re-read: the services edit may have changed a file this list lives in
fresh = [h for h in all_provides() if h[0] == menu[0][0] and h[1] == menu[0][1]]
insert_into(fresh[0] if fresh else menu[0], "countdown_app", "main menu")

print("\npatch OK")
