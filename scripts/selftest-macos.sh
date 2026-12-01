#!/bin/bash
# The plugin checked in a real OBS, with no person clicking and without touching the settings of the
# person running it: OBS starts on a fresh settings folder that holds one profile and the plugin,
# the plugin presses its own button once (STORMCLIP_SELFTEST), and this reads the log and the files.
#
#   cmake --preset macos && cmake --build --preset macos && scripts/selftest-macos.sh
#   AS_DOWNLOADED=1 scripts/selftest-macos.sh release/RelWithDebInfo/stormclip.plugin
#
# AS_DOWNLOADED=1 marks the copy the way a browser marks a download, so macOS checks it before OBS may
# load it: a plugin that is not notarized fails here, as it would on someone else's Mac.
#
# The folder is left behind for a look; its path is printed.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
plugin="${1:-$root/build_macos/RelWithDebInfo/stormclip.plugin}"
obs="${OBS_APP:-/Applications/OBS.app}/Contents/MacOS/OBS"

[ -d "$plugin" ] || { echo "No plugin at $plugin. Build it first." >&2; exit 2; }
[ -x "$obs" ] || { echo "No OBS at $obs. Set OBS_APP to OBS.app." >&2; exit 2; }
if pgrep -x OBS >/dev/null; then
  echo "OBS is running. Close it first: this starts an OBS of its own." >&2
  exit 2
fi

home="$(mktemp -d "${TMPDIR:-/tmp}/stormclip-selftest.XXXXXX")"
config="$home/Library/Application Support/obs-studio"
profile="$config/basic/profiles/Untitled"
mkdir -p "$config/plugins" "$profile" "$home/frames"
cp -R "$plugin" "$config/plugins/"
if [ "${AS_DOWNLOADED:-0}" = 1 ]; then
  xattr -r -w com.apple.quarantine "0083;$(printf '%x' "$(date +%s)");Safari;" "$config/plugins/$(basename "$plugin")"
fi

# OBS's Mac permissions dialog would wait for a click before the main window opens.
cat >"$config/global.ini" <<'EOF'
[General]
MacOSPermissionsDialogLastShown=1
EOF

cat >"$config/user.ini" <<'EOF'
[General]
FirstRun=true
ConfirmOnExit=false

[Basic]
Profile=Untitled
ProfileDir=Untitled
ConfigOnNewProfile=true
EOF

# A profile that is nothing like the preset: software encoder, 8000 kbps, B-frames, a 1440p output.
cat >"$profile/basic.ini" <<'EOF'
[General]
Name=Untitled

[Output]
Mode=Advanced

[AdvOut]
Encoder=obs_x264
TrackIndex=1
Track1Bitrate=320

[Video]
BaseCX=2560
BaseCY=1440
OutputCX=2560
OutputCY=1440
FPSType=0
FPSCommon=30
EOF
echo '{"rate_control":"VBR","bitrate":8000,"keyint_sec":0,"bf":2}' >"$profile/streamEncoder.json"

# CFFIXED_USER_HOME moves the home folder for this one process, so OBS reads and writes only in there.
CFFIXED_USER_HOME="$home" STORMCLIP_SELFTEST="$home/frames" "$obs" --multi --minimize-to-tray --disable-updater \
  --disable-missing-files-check >"$home/obs.out" 2>&1 &
pid=$!
# Whatever happens below, the OBS started here does not stay open.
trap 'kill "$pid" 2>/dev/null || true' EXIT

log=""
for _ in $(seq 1 60); do
  log="$(find "$config/logs" -name '*.txt' 2>/dev/null | head -1 || true)"
  if [ -n "$log" ] && grep -q "selftest done" "$log"; then break; fi
  kill -0 "$pid" 2>/dev/null || break
  sleep 1
done
kill "$pid" 2>/dev/null || true
wait "$pid" 2>/dev/null || true

fail=0
# check "what is true" file pattern...: every pattern is found in the file.
check() {
  local what="$1" file="$2" pattern
  shift 2
  for pattern in "$@"; do
    if [ ! -f "$file" ] || ! grep -q -- "$pattern" "$file"; then
      echo "FAIL  $what"
      fail=1
      return
    fi
  done
  echo "ok    $what"
}

made="$config/basic/profiles/StormClip"
log="${log:-$home/no-log}"
echo "Settings folder: $home"
grep "\[stormclip\]" "$log" 2>/dev/null | grep -v "selftest frame" | sed 's/^[0-9:.]* //' || true

frames="$(find "$home/frames" -name 'frame-*.png' | wc -l)"
if [ "$frames" -ge 40 ]; then echo "ok    every frame of the change was drawn"; else
  echo "FAIL  every frame of the change was drawn ($frames of 40)"
  fail=1
fi
check "the dock was shown on this first run" "$log" "first run: the dock is shown"
check "and that was noted, so it is not forced open again" "$config/plugin_config/stormclip/dock-shown" "1"
check "the plugin loaded" "$log" "\[stormclip\] loaded"
check "the StormClip profile is in use and holds the preset" "$log" "selftest after: profile=StormClip matches=1"
check "it streams in Advanced mode" "$made/basic.ini" "^Mode=Advanced"
check "its encoder file holds the preset" "$made/streamEncoder.json" '"bitrate": *6000' '"keyint_sec": *2'
check "a 1440p output became 1080p" "$made/basic.ini" "^OutputCX=1920" "^OutputCY=1080"
check "the audio track is 160 kbps" "$made/basic.ini" "^Track1Bitrate=160"
check "OBS itself holds the new encoder settings, not only the files" "$log" "selftest live encoder: id=[^ ]* bitrate=6000 keyint_sec=2"
check "the profile it started from still has its own settings" "$profile/basic.ini" "^Encoder=obs_x264" "^OutputCY=1440"
check "the profile it started from still has its own encoder file" "$profile/streamEncoder.json" "8000"
exit "$fail"
