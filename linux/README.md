# Linux host

Native C11 Wayland host with PipeWire audio, Wayland/portal capture and input, hardware HEVC/H.264 encoding (NVENC, VA-API, and x264/OpenH264 software fallback), native Wayland Hub UI, clipboard sync (`wl-clipboard`), sleep inhibit, Wake-on-LAN, and in-app updates.

## X11 support (added in this fork)

This branch is a modified version of [TailRemote](https://github.com/LewisOrton/tailremote) v2.4.0, changed in December 2026 to add a native X11 host. It is not an official TailRemote release; please report X11 problems here, not upstream.

The X11 backend lives in `src/x11/` and is used only when no Wayland compositor is reachable and `DISPLAY` is set, so Wayland sessions behave as before.

- **Capture:** MIT-SHM, with DAMAGE so a still screen costs almost nothing, RandR monitors and an XFixes cursor
- **Input:** XTEST mouse, wheel, keyboard and text, including characters the keyboard layout lacks
- **Clipboard:** text, HTML, images and copied files, without `wl-clipboard`

Text copied on the host, with a shortcut or a menu, also goes to the viewer's clipboard. This fork added that for X11 and Wayland. On Wayland it uses `ext-data-control-v1` (KDE Plasma and others), or else `wl-paste --watch`. On a plain `http://` page the browser allows it only within a few seconds of a click or key press; after that the page shows a Copy button.

Extra build packages on Ubuntu / Debian:

```bash
sudo apt install libxcb1-dev libxcb-shm0-dev libxcb-randr0-dev libxcb-xfixes0-dev \
  libxcb-damage0-dev libxcb-xtest0-dev libxcb-dpms0-dev xvfb xauth xclip
cmake -S linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILREMOTE_NO_UPDATES=ON
ninja -C build && ctest --test-dir build --output-on-failure
build/tailremote up --direct --no-serve --web-dir web
```

`TAILREMOTE_NO_UPDATES=ON` turns off the in-app updater, which would otherwise offer the official package without X11 support. `-DTAILREMOTE_X11=OFF` leaves the X11 backend out.

Limits: the root window must be 24-bit, the Hub panel still needs Wayland, and sound has not been tested on X11.

## Showing the access code (added in this fork)

The Hub panel, which shows the access code, needs Wayland. On X11 or over SSH, use the small `tailremote-code` command. Install it once, from this repository, as the user that runs TailRemote:

```bash
install -Dm700 linux/packaging/tailremote-code ~/.local/bin/tailremote-code
```

Then log in to the computer, in its own terminal or over SSH, and type:

```bash
tailremote-code
```

It prints only the code. If the command is not found, log out and in again: some systems add `~/.local/bin` only when that folder exists at login. In one line from another computer, give the full path: `ssh user@computer .local/bin/tailremote-code`.

A browser asks for the code once and then stays signed in for a year. Anyone with the code can control the computer, so do not post it anywhere.

## Mouse settings (added in this fork)

On computers, the **Mouse** menu in the viewer toolbar has two settings, both off by default. Touch screens get their own, described below.

- **Game mouse:** for 3D games. The browser holds the pointer and the host receives relative movement, so the camera keeps turning past the screen edge. Esc frees the pointer and is also passed to the game; click the picture to continue. Browser shortcuts such as Ctrl+W still belong to the browser. Works on X11 and on Wayland through the RemoteDesktop portal; the wlroots path is untested.
- **Reverse scrolling:** flips the wheel direction, remembered per computer in that browser.

On KDE Plasma the portal inverts vertical scrolling; this fork corrects it, so the wheel moves the same way as on other desktops.

## Phones and tablets (changed in this fork)

- The mouse at the bottom of the screen is off by default. Turn it on with **On-screen mouse** in the toolbar's Mouse menu, which also switches the pointer between **Trackpad** and **Direct tap**.
- The keyboard button starts at the top right and can be dragged anywhere. The browser remembers the spot.
- A toolbar button hides or shows the floating keyboard button.
- **Gamepad > On screen** draws a gamepad, or **My keys**: buttons, D-pads, sticks and a look pad for any key, mouse button or gamepad control. **Edit layout** moves, resizes, adds, changes and deletes them. Keep as many named layouts as you have games: pick one under **Layout**, or start a **New** one from a ready-made layout (WASD + mouse, arrow keys, RetroArch, driving, full, classic or racing gamepad), a copy or an empty screen. Each browser keeps its own layouts per computer.

## Game controllers (added in this fork)

Connect a controller to the device you are viewing on, by USB or Bluetooth, and press a button. The host plugs in a virtual Xbox 360 controller, with rumble, for up to four controllers. It works on X11 and Wayland alike. Plain `http://` links are fine in Chrome; Firefox wants `https://`.

The host needs write access to `/dev/uinput`. If the Gamepad menu says the computer does not allow virtual controllers, run this once on it. It is the rule Steam installs, and lets the person logged in at the computer create input devices:

```sh
echo 'KERNEL=="uinput", SUBSYSTEM=="misc", TAG+="uaccess", OPTIONS+="static_node=uinput"' | sudo tee /etc/udev/rules.d/60-tailremote-gamepad.rules
sudo modprobe uinput && sudo udevadm control --reload && sudo udevadm trigger /dev/uinput
```

If a browser disappears in the middle of a push, the controller lets go after two seconds.

## Monitor resolution (added in this fork)

The display menu can change the resolution of the real monitor, on X11 (RandR) and on KDE Plasma (`kscreen-doctor`). Nothing changes until you pick something.

- **Host resolution:** every size the monitor offers, plus sizes in the viewer's own shape when the monitor lists none, such as 21:9 for an ultrawide or 1600×720 for a phone. On X11 these are squeezed onto the monitor with a RandR transform, so they look stretched to someone sitting there, and can be larger than the monitor. On KDE they are custom modes, limited to the size of the panel.
- **Match my screen:** the closest size to the screen you are viewing on.
- **Restore:** the monitor also goes back by itself about 10 seconds after the last viewer leaves (about 45 if the connection just drops), when the host stops, and after a crash or reboot. A resolution someone has picked by hand in the meantime is left alone.

Rotated monitors get the listed sizes only. With several monitors, X11 keeps those to the right and below attached; this is untested, as are other desktops on Wayland, which do not get the menu.

## Install

- **Arch Linux / Omarchy (x86_64):**
  ```sh
  sudo pacman -U tailremote-*.pkg.tar.zst
  systemctl --user enable --now tailremote-host.service
  ```
- **Ubuntu 24.04+ / Debian (amd64 / arm64):**
  ```sh
  sudo apt install ./tailremote*amd64.deb   # or tailremote*arm64.deb
  systemctl --user enable --now tailremote-host.service
  ```

Enable HTTPS Certificates in your [Tailscale Admin Console](https://login.tailscale.com/admin/dns) (or switch TailRemote to **LAN / VPN** mode), then run `tailremote status` or open the Hub UI (`tailremote`) to connect.

## Support Matrix

### Tested & Supported

These environments are actively tested on real x86_64 and ARM64 (`.deb`) setups and receive full bugfix support:

| Environment | Packaging | Capture & Input | Audio | Virtual Display | Hardware Video |
| :--- | :--- | :--- | :---: | :---: | :--- |
| **Hyprland** (Omarchy / Arch) | `.pkg.tar.zst` | Native Wayland / wlroots | **Yes** | **Yes** | NVENC / VA-API / SW |
| **Sway** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | Native Wayland / wlroots | **Yes** | **Yes** | NVENC / VA-API / SW |
| **GNOME Wayland** (Ubuntu 24.04+ / Arch) | `.deb` / `.pkg.tar.zst` | `xdg-desktop-portal` + PipeWire | **Yes** | **Yes**¹ | NVENC / VA-API / SW |
| **KDE Plasma 6 Wayland** (Arch / Ubuntu / Debian) | `.pkg.tar.zst` / `.deb` | `xdg-desktop-portal` + PipeWire | **Yes** | **Yes**² | NVENC / VA-API / SW |

<sub>¹ GNOME virtual displays use `xdg-desktop-portal` with live Match Screen resize; requires a one-time local approval (remembered automatically) and an active unlocked session.</sub><br />
<sub>² KDE virtual displays require Plasma 6.5+ (live Match Screen resize requires Plasma 6.8+) and a one-time local approval (remembered automatically).</sub><br />
<sub>System audio uses PipeWire across all supported sessions. Display wake (DPMS) works on Hyprland and Sway; sleep inhibit works everywhere.</sub>

### Best-Effort

May work via standard Wayland protocols, without per-compositor guarantees:

- Other Wayland compositors implementing `xdg-desktop-portal` (`ScreenCast` + `RemoteDesktop`) + PipeWire, or standard `wlroots` screencopy / virtual-pointer / virtual-keyboard protocols (e.g. Niri, River, COSMIC).
- Other Linux distributions (e.g. Fedora, NixOS, openSUSE) built from source with CMake + Ninja.

### Not Supported

- **X11 sessions** (Wayland only).
- Legacy distributions without PipeWire and `xdg-desktop-portal`.

## Requesting New Distros or Compositors

To keep issues organized, please upvote or comment on the pinned **[Linux Support Tracking Issue (#1)](https://github.com/LewisOrton/tailremote/issues/1)** for additional distributions, package formats (`.rpm`, Nix, Flatpak), Wayland compositors, or architectures. Open a separate issue only for concrete bugs on **Tested & Supported** setups above.

## Build from source

Requires CMake 3.20+, Ninja, pkg-config, a C11 compiler, Wayland development headers (`wayland-protocols`), and OpenSSL (`libssl-dev` / `openssl`). Install PipeWire (`libpipewire-0.3-dev`) for audio/portal capture and `libsystemd` (`libsystemd-dev`) for `xdg-desktop-portal` support, plus `libei` (`libei-dev`) for virtual display input (`libxkbcommon` and `wl-clipboard` are runtime dependencies):

```sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

Run the C contract test suite with:

```sh
ctest --test-dir linux/build --output-on-failure
```
