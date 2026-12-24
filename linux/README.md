# Linux host

Native C11 Linux host with Wayland capture/input and an X11 preview path, PipeWire audio, hardware HEVC/H.264 encoding (NVENC, VA-API, and x264/OpenH264 software fallback), native Wayland Hub UI, clipboard sync, sleep inhibit, Wake-on-LAN, and in-app updates.

## Install

The fork CI `.deb` package version is `2.4.0-x11.29+ubuntu24.04`, newer than `x11.28` for in-place upgrades. Download the `linux-deb-*-ci` artifact from the [CI Checks workflow](https://github.com/nova-boop/tailremote-custom/actions/workflows/ci-checks.yml).

This fork includes X11 desktop capture and input, `--udp-port-range` and `--webrtc-address` options, `--autostart` for saving the current command in a user service, browser file transfer, and mobile viewport matching on supported virtual displays. See the [autostart and XFCE keyboard guide](../docs/LINUX-AUTOSTART-XFCE-KEYBOARD.md) for startup, login-session, keyboard, and service commands.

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

For saved CLI arguments and user-service autostart, see [Linux autostart and XFCE notes](../docs/LINUX-AUTOSTART-XFCE-KEYBOARD.md). Linux does not currently provide a system service for accessing the X11 greeter before a user logs in.

The WebRTC media socket is allocated from UDP ports `20000-20100` by default. Restrict or change this range with `tailremote up --udp-port-range 40000-40019`; each concurrent session reserves one port from the range. If all ports are occupied, new sessions fail to start. Permit the selected UDP range from trusted viewers through host firewalls. When viewers cannot route to an automatically advertised host address, set an address reachable by them with `--webrtc-address 192.168.0.109`; this changes SDP ICE candidates and does not configure router forwarding or firewall rules.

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

### X11 Preview

- Cinnamon and other X11 sessions use XRandR output enumeration, XGetImage capture, and XTest pointer/keyboard injection.
- X11 capture currently uses CPU readback and does not support virtual displays. `--headless` requires Hyprland, Sway, or an active GNOME/KDE desktop portal; it cannot create an X11 display or a desktop session on a bare Ubuntu Server install. Clipboard uses `xclip` on X11 and `wl-clipboard` on Wayland; the native control panel still uses the existing Wayland path.
- Validate the preview on the target desktop before relying on it for unattended access. The Linux host currently requires a logged-in X11 graphical session; there is no system service for capturing a pre-login LightDM greeter.

## Mobile viewer resolution

On phones, TailRemote automatically matches an available virtual display to the browser viewport when connecting, then updates it after fullscreen or orientation changes. This may briefly renegotiate the stream. Physical displays are not automatically changed; they use the viewer's Fit scaling mode. Virtual display support depends on the host platform and compositor; X11 does not currently provide a virtual display.

### Not Supported

- Legacy distributions without PipeWire and `xdg-desktop-portal` for Wayland sessions.

## Requesting New Distros or Compositors

To keep issues organized, please upvote or comment on the pinned **[Linux Support Tracking Issue (#1)](https://github.com/LewisOrton/tailremote/issues/1)** for additional distributions, package formats (`.rpm`, Nix, Flatpak), Wayland compositors, or architectures. Open a separate issue only for concrete bugs on **Tested & Supported** setups above.

## Build from source

Requires CMake 3.20+, Ninja, pkg-config, a C11 compiler, Wayland development headers (`wayland-protocols`), X11 development libraries (`libx11-dev`, `libxrandr-dev`, `libxtst-dev`, `libxfixes-dev`), and OpenSSL (`libssl-dev` / `openssl`). Install PipeWire (`libpipewire-0.3-dev`) for audio/portal capture and `libsystemd` (`libsystemd-dev`) for `xdg-desktop-portal` support, plus `libei` (`libei-dev`) for virtual display input (`libxkbcommon`, `xclip`, and `wl-clipboard` are runtime dependencies):

```sh
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build linux/build
```

Run the C contract test suite with:

```sh
ctest --test-dir linux/build --output-on-failure
```
