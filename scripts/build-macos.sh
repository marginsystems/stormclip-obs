#!/bin/bash
# The Mac build, made on a Mac: one plugin for Apple Silicon and Intel.
#
#   scripts/build-macos.sh
#   CODESIGN_IDENT="Developer ID Application: Name (TEAMID)" scripts/build-macos.sh
#
# Without CODESIGN_IDENT the plugin is signed for this Mac only (ad hoc), which is enough to load it
# here. With a Developer ID it is signed for other people's Macs; the certificate stays in the keychain
# of the Mac that builds, and no CI runner ever holds it.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

if [ -n "${CODESIGN_IDENT:-}" ] && [ -z "${CODESIGN_TEAM:-}" ]; then
  # The team is the id in the brackets at the end of the certificate's name.
  CODESIGN_TEAM="$(sed -En 's/.+\((.+)\)$/\1/p' <<<"$CODESIGN_IDENT")"
  export CODESIGN_TEAM
fi

cmake --preset macos
cmake --build --preset macos

plugin="$root/build_macos/RelWithDebInfo/stormclip.plugin"
codesign --verify --deep --strict "$plugin"
echo "Built $plugin"
lipo -archs "$plugin/Contents/MacOS/stormclip"
codesign -dv "$plugin" 2>&1 | grep -E "^(Authority|TeamIdentifier|Signature|Timestamp|flags|CodeDirectory)" || true
