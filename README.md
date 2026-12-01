# Unleashed + Countdown Timer + Alarm Clock

Builds Unleashed firmware with two background apps, added to the main menu
next to Clock and U2F:

- **Countdown Timer** - 5 minutes to 10 hours, runs in the background, rings
  with a random tone until you press OK.
- **Alarm Clock** - one recurring alarm with day-of-week toggles, runs in the
  background, survives a reboot, rings with a random tone until you press OK.
  Pressing any other button snoozes it 5 minutes.

## Repo layout (all in the repo root, except the workflow)

    countdown.h
    countdown_service.c
    countdown_settings.c
    countdown.fam.in
    alarm_clock.h
    alarm_clock_service.c
    alarm_app.c
    alarm_clock.fam.in
    patch_firmware.py
    README.md
    .github/workflows/build-firmware.yml   <- create this one with "Create new file"

Do NOT add a file called `application.fam` to the repo root.

## Build (from your phone)

1. Repo > **Actions** tab.
2. **Build Unleashed + Countdown Timer** > **Run workflow**.
3. Tag box: type your firmware tag (e.g. `unlshd-095`), or leave blank for
   the newest release. Run.
4. Takes roughly 10 to 20 minutes. Open the finished run and download the
   artifact. It contains a `.tgz` (for qFlipper) and a `.zip` of the update
   folder.

If the run fails, open the failed step and send me the log text.

## Flash

- qFlipper: **Install from file** and pick the `.tgz`.
- Back up your SD card first.
- If it ever fails to boot, qFlipper > Repair restores the firmware.

## Using the Countdown Timer

- Main menu > Countdown Timer. Up/Down is 5 min, Left/Right is 1 hour (5 min
  to 10 h). OK starts.
- You can leave the screen. The timer keeps running and shows e.g. `42m` in
  the status bar.
- Reopen it to pause/resume (OK) or stop (hold OK).
- At 0 a full screen alarm appears over any app, with a random tone,
  vibration and screen wake. Only OK stops it.
- 1 minute before the end you get a double chirp.

## Using the Alarm Clock

- Main menu > Alarm Clock.
- Up/Down moves between **Time**, **Days**, **Alarm on/off** and **Save &
  Exit**.
  - On Time, Left/Right changes the minute (the hour carries over at 00/59).
  - On Days, Left/Right moves the highlighted day, OK toggles it on or off.
  - On Alarm, OK toggles it on or off.
  - On Save & Exit, OK saves and closes the screen. Back at any point leaves
    without saving.
- The schedule is saved to the SD card, so it survives a reboot.
- When it's due, a full screen alarm appears over any app, with a random
  tone, vibration and screen wake.
  - **OK stops it.** It won't ring again until its next scheduled day.
  - **Any other button snoozes it for 5 minutes.**
- A small `A 07:00` (or `zz 4:32` while snoozed) shows in the status bar
  while the alarm is armed or snoozed.

Keep **Settings > System > Auto Power Off** off, so a long countdown or an
overnight alarm isn't cut off.

## A note on the Alarm Clock specifically

This one is newer and less proven than the Countdown Timer:
- It works out the day of the week itself, from the calendar date, rather
  than trusting the firmware's own notion of which number means which day -
  so it shouldn't be thrown off by that, but it does rely on the Flipper's
  clock being set correctly.
- It saves its schedule to `/ext/apps_data/alarm_clock/config.bin` on the SD
  card. If that ever behaves oddly, deleting that one file resets it to
  off, 07:00, every day, with no other effect on the SD card.
