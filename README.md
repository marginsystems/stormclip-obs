# StormClip for OBS Studio

A plugin that connects OBS Studio to [StormClip](https://stormclip.live), the service that turns a stream into captioned vertical clips. It is made by Mergestorm, Inc. It is a third-party plugin and is not affiliated with or endorsed by the OBS Project.

If StormClip for OBS is useful to you, please [star the repository](https://github.com/marginsystems/stormclip-obs): it helps other developers find it.

## What it does today (0.4.0)

It adds a **StormClip** dock to OBS Studio with five cards:

1. **Stream preset:** one click (**Use StormClip settings**) makes a profile named `StormClip` as a copy of the profile you are using, and sets stream settings that Twitch, Kick and YouTube all accept:

| Setting | Value |
| --- | --- |
| Encoder | Your machine's CBR-capable hardware H.264 encoder (Apple Silicon on macOS 13+, NVIDIA, AMD, Intel or Linux VA-API), or x264 / OpenH264 when there is none |
| Rate control | CBR, 6000 kbps |
| Keyframe interval | 2 seconds |
| Profile | High, B-frames off |
| Output size | Your output size, scaled down to 1080p when it is larger |
| Audio | 160 kbps on the stream's track |

2. **StormClip account & Restream ingest:** press **Sign in with your browser**, check that the page at clipswarm.ai shows the code the dock shows, and approve. Any browser will do, on this computer or on your phone (open `clipswarm.ai/connect` and type the code). You can paste an API key instead (`sck_...` from Dashboard → Integrations → API keys). The key is stored in your macOS Keychain or Windows Credential Manager; on Ubuntu it is stored in a user-only (0600) file named `api-key` in OBS's module config folder, not in a keychain), see which account the dock is on, **Switch account** the same way (the current one stays connected until the new one is approved, and not while you are streaming) or **Log out** (a key the browser sign-in made is revoked), get told when OBS is not set to stream through this account's Restream, see live Restream relay & Twitch/Kick/YouTube destination status, pick your nearest StormClip edge server, link OBS to StormClip Restream in one click, and update your stream title directly from OBS.
3. **Instant live clip & OBS hotkey:** trigger a clip of the last `1m`, `2m`, or `5m` of your live StormClip recording right from the dock (the dock offers all three durations). The **StormClip: Clip Last Minute** hotkey in **OBS Settings → Hotkeys** is fixed at `1m` and has no duration choice.
4. **Clean clip audio (multitrack music exclusion):** one click enables OBS's Custom Server VOD Track (a separate clip audio track distinct from your live stream track, at `128` kbps in Advanced mode or your stream audio bitrate in Simple mode) inside the `StormClip` profile so Restream carries a clean audio track alongside your live mix. Check any music source (such as Spotify or Background Music) in the dock to exclude it from the clip audio track without changing its live stream routing.
5. **Clip layout & Clean Facecam Layer:** reads your active OBS Program scene graph (including groups, nested scenes, crops, and bounds) and sends tiny JSON layout snapshots to StormClip (`PUT /v1/live/layout`) only when you go live, switch scenes, or move/resize/toggle a video source, so 9:16 stacked/crop/fit clips use exact coordinates with zero extra video bandwidth. Override any video source's role (`Facecam`, `Gameplay`, `Ignore`) in the dock for console capture cards, browser cameras, or VTuber windows. Optionally enable **Clean Facecam Layer** to send your active facecam at 720p (1200 kbps) on Enhanced RTMP v2 Video Track 1 while adjusting the main composed stream to 4800 kbps (same 6000 kbps total upload): ClipSwarm strips Track 1 before forwarding to Twitch/Kick/YouTube and uses the sharp 720p facecam directly for the top half of vertical stacked clips.

Your own profile is never changed. Where the stream goes, your scenes and your audio setup carry over to the new profile as they are. To go back, pick your old profile in OBS's Profile menu.

The dock appears at the right side of OBS the first time the plugin runs. After that it is wherever you leave it; if you close it, it is in the Docks menu.

## Optional camera-free screen

Track 0 is the broadcast, including the webcam inset. Clean Facecam Layer adds only the camera on Track 1. To supply the picture behind the inset for full-screen stacked clips, you can opt into a separate 1280×720 screen on Track 2. This adds 2400 kbps of video upload (8400 kbps total before audio) and requires a third encoder session.

1. Create a scene named **ClipSwarm Clean Screen** containing only the screen or gameplay and the privacy covers you want recorded. Fit the full picture within the canvas. Leave the webcam out.
2. Review that scene before opting in. **The scene is sent to ClipSwarm for the entire stream, even while another scene or a break screen is live.** A cover on the broadcast alone does not protect this scene. The plugin checks for the active webcam only at stream start. It does not recheck edits while live. Adding a webcam later, including in a nested scene, will record it on Track 2 and can put the camera in the clip twice. Keep the dedicated scene and its nested scenes unchanged until the stream ends.
3. Enable Clean Facecam Layer on the StormClip profile. In the plugin config directory (on macOS, `~/Library/Application Support/obs-studio/plugin_config/stormclip/`), create `clean-screen.json` containing `{"enabled":true}`. Set enabled to false before the next stream to turn it off.
4. Start a ClipSwarm Restream with a visible camera. The OBS log should show the clean screen attached on Track 2. Check `stream_layout` on the recorded job for both video layers (`"cleanScreen":true` means both the Track 1 facecam and the Track 2 screen attached). Forwarding the main picture alone to streaming platforms depends on ClipSwarm stripping Track 2. This plugin cannot enforce that, so confirm your ClipSwarm ingest supports it before you enable the screen.

The screen is off by default. Without the designated scene, a supported ClipSwarm ingest endpoint and an attached camera, the plugin does not attach the extra layer. Older recordings cannot recover the pixels behind the camera.

## Requirements

OBS Studio 31.1.1 or later on macOS 12 or later (Apple Silicon and Intel) and Windows 10 or 11 (x64); on Ubuntu 24.04 (x86_64), the current OBS Studio release from `ppa:obsproject/obs-studio`.

## Install

Downloads are on the [releases page](https://github.com/marginsystems/stormclip-obs/releases). Until the first release is there, build it from source. Close OBS Studio before you install, and start it again afterwards.

**Windows:** run `stormclip-<version>-windows-x64-Installer.exe`. It has one screen with an Install button. The setup program is not code-signed yet, so Windows shows "Windows protected your PC" first: choose More info, then Run anyway. To remove the plugin, use Windows' own list of installed apps. For a **portable** copy of OBS Studio (which ignores `ProgramData`), unzip `stormclip-<version>-windows-x64.zip` into your portable OBS folder's `plugins\` folder. That gives `plugins\stormclip\` with `bin\64bit\` and `data\` inside, which is the layout OBS 33+ reads. On OBS 31–32, move `plugins\stormclip\bin\64bit\*` into `obs-plugins\64bit\` and `plugins\stormclip\data\` into `data\obs-plugins\stormclip\` by hand.

**macOS:** open `stormclip-<version>-macos-universal.pkg` when the release has one. Otherwise unzip `stormclip-<version>-macos-universal.zip` and move `stormclip.plugin` into `~/Library/Application Support/obs-studio/plugins/` (in Finder: Go, Go to Folder; make the `plugins` folder when it is not there). Both are signed and notarized by Apple, so macOS opens them without a warning. To remove the plugin, delete `stormclip.plugin` from that folder.

**Ubuntu 24.04:** install the `.deb` with `sudo apt install ./<file>.deb` (for native PPA OBS Studio; Flatpak OBS runs sandboxed and does not load system `.deb` plugins).

## Build

The project is built with CMake, from [OBS's plugin template](https://github.com/obsproject/obs-plugintemplate). The first configure downloads OBS's sources and its prebuilt dependencies, which takes a few minutes.

**macOS** (Xcode 16 or later, CMake 3.28 or later):

```bash
scripts/build-macos.sh
```

The plugin is at `build_macos/RelWithDebInfo/stormclip.plugin`. Copy it to `~/Library/Application Support/obs-studio/plugins/`. To sign it for other people's Macs, name a Developer ID certificate from your keychain:

```bash
CODESIGN_IDENT="Developer ID Application: Name (TEAMID)" scripts/build-macos.sh
```

**Windows** (Visual Studio 2022):

```powershell
cmake --preset windows-x64
cmake --build --preset windows-x64
```

**Ubuntu 24.04** (`ninja-build`, `pkg-config`, `build-essential`, and the OBS development packages):

```bash
cmake --preset ubuntu-x86_64
cmake --build --preset ubuntu-x86_64
```

Where each platform is built: Windows and Linux on GitHub Actions, and the Mac plugin on a Mac, so the signing certificate never leaves it.

## Package

**Windows.** Every build on GitHub Actions also makes the setup program (`cmake/windows/resources/installer.iss`, Inno Setup 6), runs it, and starts OBS Studio with the installed plugin in it (`.github/scripts/Test-Windows.ps1`).

**macOS.** On a Mac that has the certificates:

```bash
CODESIGN_IDENT="Developer ID Application: Name (TEAMID)" \
CODESIGN_IDENT_INSTALLER="Developer ID Installer: Name (TEAMID)" \
NOTARY_KEY_ID=<key id> NOTARY_ISSUER=<issuer id> \
scripts/package-macos.sh
```

It builds the plugin, signs it, has Apple notarize it and leaves the download in `release/`: an installer package when there is an installer certificate, a zip of the plugin when there is only the application certificate. The notary key is an App Store Connect API key; the script's first lines say where it looks for the file.

## Test

The logic that needs no OBS (which encoder to choose, each encoder's settings, the output size) has its own tests:

```bash
cmake -S tests -B build_tests
cmake --build build_tests
ctest --test-dir build_tests --output-on-failure
```

On a Mac, the whole plugin is checked in a real OBS:

```bash
scripts/selftest-macos.sh
```

It starts OBS on a fresh settings folder of its own, so the settings of the person running it are never read or written. The plugin presses its own button, and the script checks OBS's log and the profile files, and saves every frame of the dock's change as a picture. OBS must not be running when you start it.

To check the plugin the way someone who downloaded it gets it, give the script the packaged copy and mark it as a download:

```bash
AS_DOWNLOADED=1 scripts/selftest-macos.sh release/RelWithDebInfo/stormclip.plugin
```

On Windows the same check runs on GitHub Actions after the setup program, against the oldest OBS Studio the plugin supports and a current one.

## How it is written

Most of this code is written with Claude Code, Anthropic's coding agent, at Mergestorm's direction. Changes land through pull requests with the tests above.

## License

GNU General Public License, version 2 or (at your option) any later version. See [LICENSE](LICENSE).
