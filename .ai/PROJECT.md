# Project Knowledge

Lasting knowledge. For current progress, see `HANDOFF.md`.

## Overview

TailRemote is a remote desktop. A small native host runs on the computer (or phone) to be controlled, and any
browser views it over WebRTC, on the local network or a VPN, without a relay server.

This fork is based on upstream v2.4.0. It adds an X11 host, an Android host, game controllers, on-screen touch
controls, a game mouse, monitor resolution switching and a different touch interface.

## Technology stack

| Part | Built with |
| --- | --- |
| Web viewer | Plain JavaScript modules and CSS, no framework and no build step. WebRTC into a `<video>` |
| Linux host | C11, CMake + Ninja. Wayland/portal/PipeWire upstream, XCB for X11 |
| Android host | Kotlin for Android's own services, C through the NDK for everything shared, no libraries |
| WebRTC | In-tree `tailrtc/` (C11) on Mbed TLS 3.6.4 |
| macOS, Windows hosts | Swift, C++. Unchanged from upstream and not built or tested in this fork |

No database. Settings are JSON on Linux and SharedPreferences on Android. The viewer's settings are in the
browser's `localStorage`, per host and display.

## Project structure

- `web/`: the viewer, served by every host. `app.js` ties it together, `session.js` is the connection,
  `input*.js` mouse, keyboard and touch, `panels.js` the toolbar menus.
  Added here: `gamepad.js`, `touch-controls.js`, `display-mode.js`, `phone-host.js`.
- `linux/src/host/`: HTTP API, sessions, WebRTC offers. **Also compiled into the Android app.**
- `linux/src/x11/`: X11 backend. `tr_x11_capture.c`, `_input.c`, `_clipboard.c`, `_mode.c` (RandR).
- `linux/src/host/tr_host_clipboard.c`: tells viewers what was copied. The watching is in `tr_x11_clipboard.c`
  (XFixes) and `tr_clipboard_datacontrol.c` (Wayland). On Android, `Copied.kt` does it.
- `linux/src/tr_outmode.c`: changing and restoring the monitor's resolution. `linux/src/tr_gamepad.c`: uinput.
- `android/app/src/main/cpp/`: screen, encoder and JNI, plus `tr_android_stubs.c` for what a phone lacks.
- `android/app/src/main/java/.../`: `HostService` (lifetime, sharing), `ControlService` + `Touch` + `Keys`
  (accessibility), `Received` (files to Downloads), `MainActivity`.
- `android/app/src/debug/`: `TouchTestActivity`, only in test builds. Shows and logs the touches it gets.
- `startpage/`: a separate small server and page that lists all devices, run with Docker. Python standard library only.
- `tests/*.test.mjs`: web tests. `linux/tests/`: C tests.

## Architecture

1. The browser loads the page from port 7444 and signs in with a six-character access code.
2. It posts a WebRTC offer to the host. Video and sound come back as media, input goes over a data channel.
3. Input messages are small and binary. The types are in `web/input-sender.js` (0x01 to 0x0a, and more above)
   and are read in `linux/src/host/tr_host_media.c`. The two must match.
4. `/api/status` tells the page what the host can do (`platform`, `accessibility`, `gamepads`, `monitorModes`,
   `relativeMouse`...). The page shows controls accordingly.
5. A new viewer replaces the current one: the old page gets `session-replaced`. This is upstream's design.

**X11** is used only when no Wayland compositor is reachable and `DISPLAY` is set.

**Clipboard**, host to viewer: a change on the host sends message 0x12 with the text, or only a flag when it is over
8 KB and the page fetches `/api/clipboard`. 0x15 means something else was copied, so the next paste must not replace
it. Changes right after a viewer's own paste are ignored. Viewer to host: the page posts its clipboard before Ctrl+V.
On `http://` pages browsers offer no clipboard API, so the page answers a `copy` event (`copyTextQuietly`).

**Video encoder** (Linux, `linux/src/encoder/`): NVENC, then VA-API, then the processor (H.264 only). What the card can
do (`tr_encoder_supports_hevc`, in `/api/status`) is remembered, as looking wakes a sleeping laptop GPU. Whether HEVC
can start now (`tr_encoder_hevc_ready`) is asked for each new viewer that wants it, before the codec is agreed on. If it
fails after that, `tr_encoder_create` returns an H.264 encoder, the host sends `display-configuration-changed`, the
viewer connects again, and HEVC is not tried for 60 seconds.

**Android** picture path: MediaProjection > virtual display > SurfaceTexture > one OpenGL thread > each
viewer's MediaCodec encoder. The last picture stays in the texture and is sent again every 250 ms on a still
screen, which answers key-frame requests and lets the picture sharpen. With no viewers, the virtual display has
no surface, so it costs nothing.

**Android** input path: data channel > shared C > JNI > accessibility service > `dispatchGesture`. A held finger
is a chain of short gestures that continue each other.

## Development commands

```sh
# Web tests, from the repository root
node --test tests/*.test.mjs

# Linux. Packages are listed in linux/README.md
./tailrtc/scripts/build_mbedtls_min.sh
cmake -S linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILREMOTE_NO_UPDATES=ON
ninja -C build && ctest --test-dir build --output-on-failure
build/tailremote up --direct --no-serve --web-dir web

# Android, from android/ (JDK 17+, Gradle 8.14, SDK 36, NDK 28.2.13676358, CMake 3.31.6). No Gradle wrapper yet
gradle :app:assembleDebug -Pandroid.injected.build.abi=arm64-v8a   # quick, one processor type
gradle :app:assembleRelease                                        # both, app/build/outputs/apk/release/

# Start page, on Linux, from startpage/
python3 test_server.py
docker compose up -d --build
```

## Important decisions

- **X11 support instead of moving to Wayland:** the owner's main machine should not change its desktop.
- **`TAILREMOTE_NO_UPDATES=ON` for our builds:** the updater would replace them with the official package, which
  has no X11.
- **Game mouse is off by default** and starts on a click, never by itself.
- **Monitor resolution is always restored:** about 10 seconds after the last viewer leaves, on stop, and after a
  crash. The original is saved before anything changes. A size picked by hand in the meantime is kept.
- **Android reuses the Linux host code** instead of a rewrite in Kotlin, so fixes reach both. Differences are
  small `#ifdef __ANDROID__` blocks, a forced header (`tr_android_compat.h`) and the stubs file.
- **Android 8 (API 26) is the oldest version:** continued gestures, needed to hold a finger down, start there.
- **A finger on a phone's picture is a finger on the phone.** `prefs.touch` is `direct` by default only when the
  host is Android and the viewer is a touch device. Computers keep the trackpad style.
- **Received files go through a private folder first,** then to MediaStore Downloads, as the shared C code cannot
  write there. `Received.kt` skips names starting with a dot: those are unfinished uploads.

- **The start page only links to devices.** It does not proxy, embed or log in: TailRemote forbids embedding, and
  holding access codes would let anyone on the network control everything. It uses `.local` links only when it was
  itself opened by a `.local` name, as Android browsers often cannot open those.

## Known issues and pitfalls

Android:

- Since Android 15 QPR1, locking the phone ends screen sharing for every app. The system exempts apps that have
  the `PROJECT_MEDIA` app-op, which also removes the question at each start. See `android/README.md`.
- Opening the app within moments of an update can leave the accessibility service stuck at "binding", while
  Android still shows it as on. Left alone, it reconnects within a second. Turning it off and on should fix a
  stuck one (untested). Wait a few seconds after `adb install` before `am start`.
- On a phone with a screen lock, `BOOT_COMPLETED` arrives only after the first unlock.
- `getrandom` and `renameat2` are missing in older Android C libraries. Do not replace them with direct system
  calls: Android 8 kills the app for that.
- `startForeground` with the media projection type must come before `getMediaProjection` since Android 14.
- In Git Bash on Windows, set `MSYS_NO_PATHCONV=1` before `adb` commands with phone paths.
- **The release APK is signed with a debug key** on the owner's computer (certificate SHA-256 starts
  `8f73c170`). An APK signed with any other key cannot update an installed app; it has to be removed first.
  Raise `versionCode` in `android/app/build.gradle.kts` for each release.

Linux:

- KDE's portal inverts vertical scrolling. The fork corrects it in
  `linux/src/capture/tr_portal_dbus_input.c`; do not "fix" it a second time in the page.
- A program that fills the NVIDIA card's memory, such as a local AI model, stops NVENC from starting: the log says
  `[nvenc] cuCtxCreate failed`. The host then uses H.264 on another chip. Some free Intel drivers have no HEVC encoder.
- Virtual controllers need access to `/dev/uinput`. The rule is in `linux/README.md`.
- Sound on X11, the wlroots path of Game mouse, and resolution switching with several monitors are untested.
- `linux/README.md` still has upstream's line that X11 is not supported. It does not apply to this fork.

Testing in a browser:

- A laptop with a trackpad and a touch screen reports a fine pointer, so `touchViewer` is false and the page is in
  mouse mode. Browsers turn a tap into mouse events there, but not a swipe. For an Android host the finger is
  passed on anyway (`web/input-touch.js`, `tests/input-touch.test.mjs`). For other hosts swipes still do nothing.
- A page in a hidden or background tab is slowed to a few frames a second. The picture can go black and gestures
  look broken. Bring it to the front before trusting what you see or measure.
- The viewer needs real `TouchEvent`s for touch and real `MouseEvent`s for dragging. Synthetic pointer events are
  not enough.
- The `<video>` element's id is `screen`.

## Conventions

- C: small files by topic, `tr_` prefix, short comments that say why.
- Web: no dependencies. Texts through `t('key')`, translated in all languages.
- New host features are announced in `/api/status`, and the page hides what a host does not offer.
- New behaviour that could surprise someone is off by default.
