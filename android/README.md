# TailRemote for Android

View and control an Android phone or tablet from a browser on another device, without root. It uses the same
C code and the same web page as the Linux host, with the phone's hardware video encoder.

Android 8 or newer. Tested on Android 17 only so far.

## Setting it up

1. Install the app. Open it and tap **Start**, then allow sharing the **entire screen**.
2. Tap **Open Accessibility settings** and turn on TailRemote. Without this the browser can only watch.
   From Android 13, an app that was not installed by a store may first need
   **App info > (three dots) > Allow restricted settings**.
3. In a browser on the same network (or VPN), open the address the app shows and enter its access code.

Port 7444 must not be forwarded to the internet: the page is plain HTTP.

## In the browser

| | With a mouse and keyboard | On a touch screen |
| --- | --- | --- |
| Tap, hold, drag | Left button | One finger |
| Scroll | Wheel | One finger, or two |
| Pinch | Trackpad pinch | Two fingers |
| Back, Home, Recent apps | Buttons beside the picture | Movable group of buttons |
| Type | Into the text field that is selected on the phone | Keyboard button |

Files that you send arrive in the phone's Downloads (before Android 10: `Android/data/io.github.nikunjsingh93.tailremote/files/Download`).

## A phone that nobody is holding

Android asks each time screen sharing starts, and since Android 15 QPR1 it also ends sharing when the phone locks.
One command over USB debugging lifts both, for this app only:

```sh
adb shell appops set io.github.nikunjsingh93.tailremote PROJECT_MEDIA allow
```

Also turn on **Start when the phone turns on** in the app. It then shares by itself after an update or a restart,
and connecting or tapping wakes the screen. A phone with a screen lock starts it only after it has been unlocked
once since the restart. To undo it, use `default` in place of `allow`.

With this, anyone who has the access code can see the screen without a tap on the phone.

## Limits

- No sound yet.
- One viewer at a time: a new one replaces the current one.
- Apps that forbid screenshots, such as many banking apps, show as black.
- Only what accessibility allows can be controlled. A few system dialogs do not accept it.

## Building

Needs the Android SDK (platform 36), NDK 28.2.13676358 and CMake 3.31.6. The first build downloads Mbed TLS.

```sh
cd android
gradle :app:assembleRelease
```

The APK is signed with your own debug key. A test build (`assembleDebug`) also has a page that shows the touches it gets:

```sh
adb shell am start -n io.github.nikunjsingh93.tailremote/.TouchTestActivity --ez landscape true
```
