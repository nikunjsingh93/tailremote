# Development Handoff

## Last updated

- Date: 2026-12-26
- Agent: Claude Code
- Branch: `x11-host` (the fork's default branch)

## Current state

- The X11 and KDE Wayland hosts work and are in daily use.
- The first Android version works on a Samsung phone with Android 17: picture, touch, typing, files, locking.
- Release `android-v2.4.0-4` has the newest APK.

## Recently completed

- Hosts whose NVIDIA card is full no longer stay at "connecting": they switch to H.264 (see Video encoder in
  `PROJECT.md`). No new Android release: nothing changes there
- Copying text on the host puts it on the viewer's computer: X11, Wayland and Android (2.4.0-3). Pasting the other
  way existed on Linux, and now has a background path on KDE Plasma and works on Android
- One finger swipes on laptops with a touch screen, for Android hosts. Unit tested, not yet tried on a real one
- Start page (`startpage/`): lists all devices and opens them. Runs as a container on the owner's server
- `tailremote-code`: prints the access code in a terminal, for hosts without the Hub panel
- Android host app, and the finger mode and Back/Home/Recents buttons in the viewer
- Sharing that survives a lock and comes back by itself after an update, with the `PROJECT_MEDIA` app-op
- Several named touch layouts, on-screen gamepad, controllers through uinput
- Monitor resolution switching, Game mouse, Reverse scrolling, the KDE scrolling fix

## Files changed most recently

- Encoder choice: `linux/src/encoder/tr_encoder.c`, `tr_encoder_nvenc_probe.c`, `linux/src/host/tr_host_offer.c`,
  `linux/tests/test_encoder_fallback.c` (new)
- Clipboard: `linux/src/host/tr_host_clipboard.c`, `linux/src/tr_clipboard_datacontrol.*`,
  `linux/protocols/ext-data-control-v1.xml`, `android/.../Copied.kt` (all new), `Keys.kt`, `web/clipboard-data.js`
- `startpage/`: all new. `linux/packaging/tailremote-code` and its part in `linux/README.md`
- `android/`: all new
- `web/phone-host.js` (new), `web/input-touch.js` (finger mode), `web/mobile-ui.js` (movable buttons are now
  reusable), `web/app.js`, `web/input.js`, `web/style.css`, `web/i18n*`
- `linux/src/host/tr_host.c`, `tr_host_status.c`: small Android differences only

## Work in progress

None. Everything is committed.

## Known issues

- Android has no sound: `tr_audio_*` in `tr_android_stubs.c` does nothing.
- Swipes from a laptop's touch screen do nothing on Linux hosts.

## Verification

Done on 2026-12-24, the first three again on 2026-12-26:

- `node --test tests/*.test.mjs`: 66 passed, 0 failed
- `gradle :app:assembleRelease`: built, for arm64-v8a and armeabi-v7a
- Linux build and `ctest`, with the X11 backend and for KDE Wayland: 19 of 19 passed in both
- Clipboard end to end on X11, over plain http with Chromium: short and long text, pictures, own pastes, no recent
  click. `test_datacontrol` passed in a virtual KWin session. On Android 13, copying with the phone's own Copy button is
  noticed and reaches the viewer's computer, as does Ctrl+C. Ctrl+V pastes into the phone. Tried with accents and
  with more than 8 KB. The key presses were scripted.
- On the Android 17 phone: tap, hold, swipe, two-finger scroll, pinch, rotation, typing, H.264 and HEVC, waking by
  tap, uploading a file and a folder, sharing through a lock, coming back after an update while locked. A touch
  showed in the browser after 77 ms (median of 20, Wi-Fi).

- Start page: `python3 test_server.py` 8 of 8, found three Linux hosts by itself, list kept over a restart. Not yet
  tried with an Android host.

Pasting: Ctrl+C on the page only counts as a copy once the host says that something was copied (in a terminal it stops a
program). A host that cannot watch its clipboard, such as GNOME on Wayland, never says so: there, pasting later than 0.7 s
after a copy on that computer brings the viewer's text. Pasting by mouse always uses the computer's own clipboard.

A full NVIDIA card, on 2026-12-26: tried on two laptops where an AI model left under 40 MB free. Both encoded H.264 on the
Intel chip, and on the X11 one a browser that supports HEVC got a picture. Not tried: the picture from the KDE Wayland
one, the card filling up during a session, and going back to HEVC. `test_encoder_fallback` covers the last two with
stand-in encoders.

Not tested: Android 8 to 12 and 14 to 16, the 32-bit build on a device, starting after a real reboot, and
the "Share the screen again?" notification.

## Next steps

1. Try the app on older phones: Android 9, 10 and 13. Look first at the encoder settings
   (`make_format` in `tr_android_encoder.c` has fallbacks) and at the 32-bit build.
2. Test starting after a reboot, copying on other Android versions, and the notification after unlocking.
3. Sound on Android 10 and newer, with `AudioPlaybackCapture`. It needs the microphone permission. Encode with the
   in-tree `shared/TailOpus.c`.
4. A proper release signing key, and a Gradle wrapper. Do the key early: changing it means reinstalling the app.

## Additional context

- The owner tests on their own phones and computers. Permission questions on a phone are for the owner to answer.
- The hosts' addresses and how they are deployed are deliberately not in this public repository. Ask the owner.
