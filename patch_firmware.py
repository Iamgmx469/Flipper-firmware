#!/usr/bin/env python3
"""Add the Countdown Timer and Alarm Clock apps to an Unleashed firmware checkout.

Both are added in the same run, every run, because the workflow clones a
fresh copy of Unleashed each time - nothing from a previous build carries
over.

usage: patch_firmware.py <firmware_dir> <countdown_files_dir>
"""
import re
import shutil
import sys
from pathlib import Path

fw = Path(sys.argv[1]).resolve()
src = Path(sys.argv[2]).resolve()
apps = fw / "applications"

# Each app we add: its own subfolder under applications/services/, the
# source files it needs, its .fam template, a regex used to pick a nicer
# built-in icon if one exists, and how far past Clock's menu slot to sit.
APP_SPECS = [
    {
        "folder": "countdown",
        "files": ["countdown.h", "countdown_service.c", "countdown_settings.c"],
        "fam_in": "countdown.fam.in",
        "icon_pattern": None, # just reuse Clock/U2F's icon
        "order_offset": 1,
    },
    {
        "folder": "alarm_clock",
        "files": ["alarm_clock.h", "alarm_clock_service.c", "alarm_app.c"],
        "fam_in": "alarm_clock.fam.in",
        "icon_pattern": re.compile(r"alarm|bell|notif", re.I),
        "order_offset": 2,
    },
]


def fail(msg):
    print("\nPATCH FAILED: " + msg, file=sys.stderr)
    sys.exit(1)


if not apps.is_dir():
    fail(f"{apps} not found - is this a firmware checkout?")


def all_fams():
    return list(apps.rglob("application.fam"))


def app_block(appid, fams):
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


def all_provides(fams):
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


def all_icons(fams):
    """Every icon="..." value declared anywhere, each paired with its App's appid."""
    out = []
    for fam in fams:
        text = fam.read_text()
        for m in re.finditer(r'\bicon\s*=\s*["\']([^"\']+)["\']', text):
            start = text.rfind("App(", 0, m.start())
            am = re.search(r'appid\s*=\s*["\']([^"\']+)["\']', text[start : m.start()])
            out.append((am.group(1) if am else "?", m.group(1)))
    return out


def dump_diagnostics(fams):
    print("\n--- provides-lists (for debugging) ---")
    for fam, appid, items, _ in all_provides(fams):
        if {"gui", "loader", "clock", "u2f", "desktop", "storage"} & set(items):
            print(f"{fam.relative_to(fw)}  appid={appid}")
            print("    " + ", ".join(items))
    print("--- end ---\n")


def insert_into(fw, hit, appid_to_add, label):
    fam, aid, _items, m = hit
    text = fam.read_text()
    new = text[: m.start(1)] + f'\n        "{appid_to_add}",' + text[m.start(1) :]
    fam.write_text(new)
    print(f'registered "{appid_to_add}" in {fam.relative_to(fw)} (list of "{aid}", {label})')


def find_services_list(fams):
    hits = [h for h in all_provides(fams) if "loader" in h[2] and "desktop" in h[2]]
    if len(hits) > 1:
        pref = [h for h in hits if h[1] == "basic_services"]
        hits = pref if len(pref) == 1 else hits
    if len(hits) != 1:
        dump_diagnostics(fams)
        fail(f"expected exactly one services list, found {len(hits)}")
    return hits[0]


def find_main_menu_list(fams):
    for ref in ("clock", "u2f"):
        hits = [h for h in all_provides(fams) if ref in h[2]]
        if hits:
            if len(hits) > 1:
                pref = [h for h in hits if h[1] == "main_apps"]
                hits = pref if len(pref) == 1 else hits
            if len(hits) == 1:
                return hits[0]
    dump_diagnostics(fams)
    fail("expected exactly one main menu list (containing clock or u2f)")


# 1) work out the shared menu slot (order) and a default icon from Clock/U2F
fams = all_fams()
order = None
default_icon = None
for ref in ("clock", "u2f"):
    fam, block = app_block(ref, fams)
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
        order = int(mo.group(1))
    if default_icon is None and mi:
        default_icon = mi.group(1)

if default_icon is None:
    dump_diagnostics(fams)
    fail("could not find an icon name on the Clock or U2F app to reuse")
if order is None:
    order = 80
    print("no order found on Clock/U2F, using default base order=80")
print(f"base order={order}, default icon={default_icon}")

icons = all_icons(fams)

# 2) copy each app's files and write its .fam from its template
for spec in APP_SPECS:
    dest = apps / "services" / spec["folder"]
    dest.mkdir(parents=True, exist_ok=True)
    for name in spec["files"]:
        if not (src / name).is_file():
            fail(f"missing {name} in {src}")
        shutil.copy(src / name, dest / name)

    icon = default_icon
    if spec["icon_pattern"] is not None:
        nicer = [ic for _aid, ic in icons if spec["icon_pattern"].search(ic)]
        if nicer:
            icon = nicer[0]
            print(f'using a nicer icon for {spec["folder"]}: "{icon}"')
        else:
            print(f'no icon matched for {spec["folder"]}, falling back to "{icon}"')

    app_order = order + spec["order_offset"]
    tpl = (src / spec["fam_in"]).read_text()
    tpl = tpl.replace("__ORDER__", str(app_order)).replace("__ICON__", icon)
    (dest / "application.fam").write_text(tpl)
    print(f'wrote {dest.relative_to(fw)}/application.fam (order={app_order}, icon={icon})')

# 3) register every service and every main-menu app, re-scanning the tree
#    fresh before each lookup since earlier edits change file contents.
for spec in APP_SPECS:
    dest = apps / "services" / spec["folder"]
    fam_text = (dest / "application.fam").read_text()
    service_id = re.search(r'appid\s*=\s*["\']([^"\']+)["\']', fam_text).group(1)
    app_id = re.search(r'appid\s*=\s*["\']([^"\']+)["\']', fam_text[fam_text.find("\nApp(") :]).group(1)

    fams = all_fams()
    insert_into(fw, find_services_list(fams), service_id, "services")

    fams = all_fams()
    insert_into(fw, find_main_menu_list(fams), app_id, "main menu")

print("\npatch OK")
