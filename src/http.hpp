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

// Asynchronous HTTPS client for StormClip API calls, backed by each platform's native TLS stack:
// NSURLSession on macOS, WinHTTP on Windows, and Qt6 Network (system OpenSSL) on Linux.

#pragma once

#include <functional>
#include <string>

namespace stormclip {

struct HttpRequest {
	std::string method = "GET";
	std::string url;
	std::string bearerToken;
	std::string body;
};

struct HttpResponse {
	int status = 0;
	std::string body;
	std::string error;
};

using HttpCallback = std::function<void(HttpResponse)>;

/**
 * Send an asynchronous HTTP(S) request. `onDone` may be invoked from a background thread;
 * callers touching Qt widgets must marshal back onto the UI thread with a shutdown guard.
 */
void httpSend(HttpRequest request, HttpCallback onDone);

/** Reset shutdown state on module load. */
void httpInit();

/** Cancel in-flight requests and wait for background workers before plugin unload. */
void httpShutdown();

} // namespace stormclip
