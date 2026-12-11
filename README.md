<p align="center">
  <img src="docs/logo.png" width="140" alt="FoxPlay logo">
</p>

<h1 align="center">FoxPlay</h1>

<p align="center">
  <b>A fast, clean PS5 Remote Play app for Windows.</b><br>
  Low latency · HDR10 · one button to play · no pairing codes
</p>

<p align="center">
  <a href="../../releases/latest"><b>⬇ Download the latest version</b></a>
</p>

<p align="center">
  <img src="docs/home.png" width="820" alt="FoxPlay home screen">
</p>

## Features

- **Low latency.** Hardware decoding straight on the GPU, every frame shown the moment it's decoded, controller input sent within 1 ms. On a wired network the PC side adds only a few milliseconds.
- **The cleanest picture.** 1080p shown pixel for pixel, correct colours, 10-bit output, H.265 by default, optional sharpening.
- **HDR10.** When Windows HDR is on, HDR games stream in HDR and reach your screen untouched. Menus stay at a comfortable brightness.
- **One button to play.** FoxPlay finds your PS5 on your network, wakes it from rest mode and connects. Press **Play** or ✕ on your controller.
- **Knows why a session ended.** If the PS5 goes into rest mode, the connection drops or Remote Play is busy, FoxPlay says so in plain words and offers **Reconnect**.
- **Xbox and other controllers.** Play with an Xbox, Switch Pro or other controller: View works as the touchpad (or Create), View + Menu together is the PS button, rumble included.
- **Play away from home.** When your PS5 isn't on the same network, FoxPlay connects through PlayStation Network, like Sony's app: no port forwarding. Sign in once in *Settings → Play away from home*.
- **Sign in with PlayStation.** Pair your PS5 by signing in. No 8-digit codes or Account IDs to look up (the code method is still there as a backup).
- **Full DualSense support.** Rumble, adaptive triggers, lightbar, touchpad, motion, and haptics over USB.
- **Controller status.** Battery level, USB/Bluetooth, and a light that flashes on every button press, on the home screen and while playing.
- **Screenshots and clips.** F12 saves a full-quality screenshot (no menus on it). Turn on *Instant replay* and F10 saves the last 15, 30 or 60 seconds as an MP4, straight from the stream with no quality loss.
- **Smooth motion.** Optional frame generation: FoxPlay creates in-between frames so a 30 fps stream looks like 60 fps (or 60 like 120). Costs about half a frame of delay; off by default.
- **Game profiles.** Give a game its own picture and latency settings (e.g. lowest latency for shooters, best quality for story games). Pick the profile on the home screen (or in Settings) before you press Play.
- **Live stats.** Press F1 to see frame rate, latency and dropped frames.
- **Automatic updates.** FoxPlay tells you when a new version is out; one click downloads, checks and installs it, then FoxPlay restarts.

<p align="center">
  <img src="docs/settings.png" width="820" alt="FoxPlay settings">
</p>

## Install

1. Download **FoxPlay-Setup.exe** from the [latest release](../../releases/latest).
2. Run it. Windows may show *"Windows protected your PC"* because the installer isn't code-signed: click **More info → Run anyway**.
3. Open FoxPlay, choose **Sign in with PlayStation**, and you're ready.

FoxPlay installs for your Windows user only (no admin rights needed). Everything it needs is included; it sets up Microsoft Edge WebView2 for the sign-in window if your PC doesn't have it yet.
**Uninstall** via *Settings → Apps*. It removes everything, including settings and sign-in data.

### Before your first session
- On the PS5: **Settings → System → Remote Play → Enable Remote Play**.
- To wake the PS5 from rest mode: **Settings → System → Power Saving → Features Available in Rest Mode → Stay Connected to the Internet** and **Enable Turning On PS5 from Network**.
- For HDR: turn HDR on in Windows (*Settings → Display*) and on the PS5.
- A wired network connection on the PC and the PS5 gives the best result.

## While playing

| Key / button | What it does |
|---|---|
| Move the mouse | Control bar: full screen, settings, stats, disconnect |
| **Ctrl+O** or hold **L1 + R1 + L3 + R3** | Stream menu: resume, controller status, settings, rest mode, disconnect |
| **F1** | Stats overlay |
| **F12** | Screenshot (Pictures › FoxPlay) |
| **F10** | Save a clip of the last moments (Videos › FoxPlay; turn on *Instant replay* in Settings) |
| **F11** | Full screen on/off |

## Requirements

- Windows 10 or 11 (64-bit)
- A PS5 on the same home network
- A GPU with H.265/HEVC decoding (most GPUs from 2016 onwards); HDR needs an HDR screen
- A DualSense or DualShock 4 controller (USB or Bluetooth)

## Privacy

FoxPlay only talks to your PS5, to PlayStation Network (sign-in, and setting up the connection when you play away from home), and to GitHub to check this repository for a new version (at start and every 6 hours; you can turn this off in *Settings → Updates*). It has no tracking.

Your password is only ever typed into Sony's own sign-in page; FoxPlay never sees or stores it. To play away from home, FoxPlay keeps Sony's renewable sign-in token, encrypted for your Windows user, like Sony's own app keeps you signed in. *Settings → Play away from home → Sign out* deletes it. Pairing data is encrypted the same way.

## Building from source

Built with MSYS2 (MinGW-w64), CMake and Ninja.

```bash
git clone --recurse-submodules <this repository>
cd FoxPlay
tools/build_ffmpeg.sh     # optional: small FFmpeg with only what FoxPlay uses
tools/build.sh            # builds and copies the app to app/
tools/make_release.sh     # builds the installer in dist/
```

Run these from an MSYS2 **MINGW64** shell. The packages it needs are listed at the top of `tools/build.sh`.

## Credits and licence

FoxPlay is built on [libchiaki](https://github.com/streetpea/chiaki-ng) from chiaki-ng, the open-source PlayStation Remote Play implementation. It also uses SDL3, FFmpeg, Dear ImGui, OpenSSL, libcurl and Opus; see [THIRD-PARTY-NOTICES](installer/THIRD-PARTY-NOTICES.txt).

FoxPlay is licensed under the **GNU AGPL v3.0**, the same licence as libchiaki. See [LICENSE](LICENSE).

FoxPlay is not affiliated with or endorsed by Sony Interactive Entertainment. PlayStation, PS5, DualSense and DualShock are trademarks of Sony Interactive Entertainment Inc.
