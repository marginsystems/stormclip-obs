/*
StormClip for OBS Studio
Copyright (C) 2026 Mergestorm, Inc. <contact@mergestorm.ai>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

// OS-backed credential storage for the StormClip API key:
// macOS Keychain, Windows Credential Manager, or a 0600 user-only file on Linux.

#pragma once

#include <string>

namespace stormclip {

/** Load the stored StormClip API key, or empty string if none is saved. */
std::string loadApiKey();

/** Store or update the StormClip API key. Returns true on success. */
bool saveApiKey(const std::string &apiKey);

/** Remove any stored StormClip API key. Returns true if cleared or already absent. */
bool clearApiKey();

} // namespace stormclip
