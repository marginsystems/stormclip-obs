# StormClip for OBS Studio

A plugin that connects OBS Studio to [StormClip](https://stormclip.live), the service that turns a stream into captioned vertical clips. It is made by Mergestorm, Inc. It is a third-party plugin and is not affiliated with or endorsed by the OBS Project.

## What it does today (0.1.0)

It adds a **StormClip** dock to OBS with one button, **Use StormClip settings**.

The button makes a profile named `StormClip`, as a copy of the profile you are using, and sets it to stream settings that Twitch, Kick and YouTube all accept:

| Setting | Value |
| --- | --- |
| Encoder | Your machine's hardware H.264 encoder (Apple, NVIDIA, AMD or Intel), or x264 when there is none |
| Rate control | CBR, 6000 kbps |
| Keyframe interval | 2 seconds |
| Profile | High, B-frames off |
| Output size | Your output size, scaled down to 1080p when it is larger |
| Audio | 160 kbps on the stream's track |

Your own profile is never changed. Where the stream goes, your scenes and your audio setup carry over to the new profile as they are. To go back, pick your old profile in OBS's Profile menu.

The dock appears at the right side of OBS the first time the plugin runs. After that it is wherever you leave it; if you close it, it is in the Docks menu.

## What is planned

- Connect your StormClip account from the dock, with no server address or stream key to paste.
- Send the stream to the nearest StormClip ingest.
- A hotkey that clips the last minute.
- Tell StormClip where your camera sits in the scene, so clips are framed without guessing.
- Send the game and the camera as separate pictures, so a clip can show the whole game and a sharp camera.

## Requirements

OBS Studio 31.1.1 or later, on macOS 12 or later (Apple Silicon and Intel), Windows 10 or 11 (x64), or Ubuntu 24.04 (x86_64).

## Install

There is no release yet. Until there is one, build it from source.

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

Where each platform is built: Windows on GitHub Actions, Linux on Mergestorm's Surge runners, and the Mac plugin on a Mac, so the signing certificate never leaves it.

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

## How it is written

Most of this code is written with Claude Code, Anthropic's coding agent, at Mergestorm's direction. Changes land through pull requests with the tests above.

## License

GNU General Public License, version 2 or (at your option) any later version. See [LICENSE](LICENSE).
