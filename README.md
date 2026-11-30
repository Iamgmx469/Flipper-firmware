# Unleashed + background Countdown Timer

Builds Unleashed firmware with a countdown timer that runs from boot, so it keeps
counting and rings no matter which app is open.

It adds **Settings > Countdown Timer**, right below **Clock & Alarm**.

## Repo layout (all in the repo root, except the workflow)

    countdown.h
    countdown_service.c
    countdown_settings.c
    countdown.fam.in
    patch_firmware.py
    README.md
    .github/workflows/build-firmware.yml   <- create this one with "Create new file"

Do NOT add a file called `application.fam` to the repo root.

## Build (from your phone)

1. Repo > **Actions** tab > enable workflows if asked.
2. **Build Unleashed + Countdown Timer** > **Run workflow**.
3. Tag box: type `unlshd-095` (or leave blank for the newest release). Run.
4. Takes roughly 10 to 20 minutes. Open the finished run and download the artifact.
   It contains a `.tgz` (for qFlipper) and a `.zip` of the update folder.

If the run fails, open the failed step and send me the log text.

## Flash

- qFlipper: **Install from file** and pick the `.tgz`.
- Back up your SD card first.
- If it ever fails to boot, qFlipper > Repair restores the firmware.

## Using it

- Settings > Countdown Timer. Up/Down is 5 min, Left/Right is 1 hour (5 min to 10 h). OK starts.
- You can leave the screen. The timer keeps running and shows e.g. `42m` in the status bar.
- Reopen it to pause/resume (OK) or stop (hold OK).
- At 0 a full screen alarm appears over any app, with a random tone, vibration and screen wake.
  Only OK stops it.
- 1 minute before the end you get a double chirp.

Keep **Settings > System > Auto Power Off** off for long timers.
