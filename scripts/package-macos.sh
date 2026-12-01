#!/bin/bash
# The Mac download, made on a Mac: builds the plugin, signs it, and has Apple notarize it, so it opens
# on someone else's Mac with no warning.
#
#   CODESIGN_IDENT="Developer ID Application: Name (TEAMID)" \
#   CODESIGN_IDENT_INSTALLER="Developer ID Installer: Name (TEAMID)" \
#   NOTARY_KEY_ID=ABC123DEFG NOTARY_ISSUER=<issuer id> \
#   scripts/package-macos.sh
#
# What comes out, in release/:
#   - with both certificates: stormclip-<version>-macos-universal.pkg, an installer a person double-clicks.
#   - with the application certificate only: stormclip-<version>-macos-universal.zip, the plugin itself,
#     which a person moves into OBS's plugins folder. An installer cannot be notarized without the
#     installer certificate, and macOS refuses to open one that is not.
#   - with no certificate or no notary key: the same files, unsigned, for this Mac only. It says so.
#
# Notarization signs in with an App Store Connect API key: NOTARY_KEY_ID and NOTARY_ISSUER, and the key
# file at NOTARY_KEY (default ~/.appstoreconnect/private_keys/AuthKey_<id>.p8). Or NOTARY_PROFILE, the
# name of a profile saved with `xcrun notarytool store-credentials`.
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"

config="RelWithDebInfo"
name="$(/usr/bin/plutil -extract name raw -o - buildspec.json)"
version="$(/usr/bin/plutil -extract version raw -o - buildspec.json)"
out="$root/release/$name-$version-macos-universal"
stage="$root/release/$config"

ident="${CODESIGN_IDENT:-}"
installer_ident="${CODESIGN_IDENT_INSTALLER:-}"

notary=()
if [ -n "${NOTARY_PROFILE:-}" ]; then
  notary=(--keychain-profile "$NOTARY_PROFILE")
elif [ -n "${NOTARY_KEY_ID:-}" ] && [ -n "${NOTARY_ISSUER:-}" ]; then
  key="${NOTARY_KEY:-$HOME/.appstoreconnect/private_keys/AuthKey_${NOTARY_KEY_ID}.p8}"
  [ -f "$key" ] || { echo "No notary key file at $key" >&2; exit 2; }
  notary=(--key "$key" --key-id "$NOTARY_KEY_ID" --issuer "$NOTARY_ISSUER")
fi
if [ "${#notary[@]}" -gt 0 ] && [[ "$ident" != "Developer ID Application:"* ]]; then
  echo "Notarization needs CODESIGN_IDENT to be a Developer ID Application certificate." >&2
  exit 2
fi

scripts/build-macos.sh
# Start from a clean staging folder so a stapled ticket or file from an earlier run cannot carry over.
rm -rf "$stage"
# The install step copies the plugin to release/ and wraps that copy in an installer package.
cmake --install build_macos --config "$config" --prefix "$stage" >/dev/null
plugin="$stage/$name.plugin"
codesign --verify --deep --strict "$plugin"

# Sends one file to Apple and waits for the answer. Apple's log is printed when it says no.
notarize() {
  local file="$1" answer id
  answer="$(xcrun notarytool submit "$file" "${notary[@]}" --wait 2>&1)" || true
  echo "$answer" | grep -E "^ *(id|status):" | tail -2 || true
  if ! echo "$answer" | grep -q "status: Accepted"; then
    id="$(echo "$answer" | sed -En 's/^ *id: *([0-9a-f-]+)$/\1/p' | head -1)"
    echo "Apple did not accept $file" >&2
    [ -n "$id" ] && xcrun notarytool log "$id" "${notary[@]}" >&2 || echo "$answer" >&2
    exit 1
  fi
}

notarized=0
if [ -n "$installer_ident" ]; then
  productsign --timestamp --sign "$installer_ident" "$stage/$name.pkg" "$out.pkg"
  if [ "${#notary[@]}" -gt 0 ]; then
    notarize "$out.pkg"
    xcrun stapler staple "$out.pkg"
    # The check macOS itself makes when a downloaded installer is opened.
    spctl --assess --type install -vv "$out.pkg"
    notarized=1
  fi
  made="$out.pkg"
else
  # Do not leave an unsigned release-named .pkg in release/ when no installer certificate is set.
  rm -f "$out.pkg"
  if [ "${#notary[@]}" -gt 0 ]; then
    # Apple takes a zip of the bundle; the answer is then attached to the bundle, and that is zipped.
    ditto -c -k --norsrc --keepParent "$plugin" "$out.zip"
    notarize "$out.zip"
    xcrun stapler staple "$plugin"
    xcrun stapler validate "$plugin"
    codesign --verify --deep --strict "$plugin"
    notarized=1
  fi
  ditto -c -k --norsrc --keepParent "$plugin" "$out.zip"
  made="$out.zip"
fi

echo
echo "Made $made"
if [ "$notarized" = 1 ]; then
  echo "Signed and notarized: it opens on any Mac."
else
  echo "NOT notarized: other people's Macs will refuse it. Fine for this Mac only."
fi
if [ -z "$installer_ident" ]; then
  echo "No installer certificate (CODESIGN_IDENT_INSTALLER), so only the zip was written to release/."
fi
