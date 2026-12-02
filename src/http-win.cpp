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

#include "http.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace stormclip {

namespace {

constexpr size_t kMaxResponseBytes = 256 * 1024;
constexpr int kTimeoutMs = 15000;

std::mutex gMutex;
std::condition_variable gCv;
bool gShuttingDown = false;
int gInFlight = 0;
std::vector<HINTERNET> gActiveSessions;

std::wstring toWide(const std::string &utf8)
{
	if (utf8.empty())
		return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	if (n <= 0)
		return {};
	std::wstring out(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
	return out;
}

bool isAllowedUrl(const std::string &url)
{
	return url.rfind("https://", 0) == 0 || url.rfind("http://127.0.0.1", 0) == 0 ||
	       url.rfind("http://localhost", 0) == 0;
}

HttpResponse executeSync(const HttpRequest &request)
{
	HttpResponse resp;
	const std::wstring wUrl = toWide(request.url);
	URL_COMPONENTS comps{};
	comps.dwStructSize = sizeof(comps);
	comps.dwSchemeLength = static_cast<DWORD>(-1);
	comps.dwHostNameLength = static_cast<DWORD>(-1);
	comps.dwUrlPathLength = static_cast<DWORD>(-1);
	comps.dwExtraInfoLength = static_cast<DWORD>(-1);
	if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &comps)) {
		resp.error = "Invalid URL";
		return resp;
	}

	const std::wstring host(comps.lpszHostName, comps.dwHostNameLength);
	std::wstring path(comps.lpszUrlPath, comps.dwUrlPathLength);
	if (comps.dwExtraInfoLength > 0)
		path.append(comps.lpszExtraInfo, comps.dwExtraInfoLength);
	if (path.empty())
		path = L"/";

	HINTERNET session = WinHttpOpen(L"StormClip-OBS/0.2.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
					WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session) {
		resp.error = "Could not open HTTP session";
		return resp;
	}

	{
		std::lock_guard<std::mutex> lock(gMutex);
		if (gShuttingDown) {
			WinHttpCloseHandle(session);
			resp.error = "Plugin shutting down";
			return resp;
		}
		gActiveSessions.push_back(session);
	}

	auto closeSessionOnce = [session]() {
		bool owned = false;
		{
			std::lock_guard<std::mutex> lock(gMutex);
			auto it = std::find(gActiveSessions.begin(), gActiveSessions.end(), session);
			if (it != gActiveSessions.end()) {
				gActiveSessions.erase(it);
				owned = true;
			}
		}
		if (owned)
			WinHttpCloseHandle(session);
	};

	WinHttpSetTimeouts(session, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs);

	HINTERNET connect = WinHttpConnect(session, host.c_str(), comps.nPort, 0);
	HINTERNET req = nullptr;
	if (!connect) {
		resp.error = "Could not connect to StormClip";
	} else {
		const DWORD flags = (comps.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
		const std::wstring wMethod = toWide(request.method);
		req = WinHttpOpenRequest(connect, wMethod.c_str(), path.c_str(), nullptr, WINHTTP_NO_REFERER,
					 WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
		if (!req) {
			resp.error = "Could not create HTTP request";
		} else {
			std::wstring headers = L"Accept: application/json\r\n";
			if (!request.bearerToken.empty())
				headers += L"Authorization: Bearer " + toWide(request.bearerToken) + L"\r\n";
			if (!request.body.empty())
				headers += L"Content-Type: application/json\r\n";

			const DWORD bodyLen = static_cast<DWORD>(request.body.size());
			LPVOID bodyPtr = bodyLen > 0 ? const_cast<char *>(request.body.data())
						     : WINHTTP_NO_REQUEST_DATA;
			if (!WinHttpSendRequest(req, headers.c_str(), static_cast<DWORD>(headers.size()), bodyPtr,
						bodyLen, bodyLen, 0) ||
			    !WinHttpReceiveResponse(req, nullptr)) {
				resp.error = "Network request failed";
			} else {
				DWORD status = 0;
				DWORD statusSize = sizeof(status);
				if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
							WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
							WINHTTP_NO_HEADER_INDEX)) {
					resp.status = static_cast<int>(status);
				}

				char buf[4096];
				DWORD avail = 0;
				while (resp.body.size() < kMaxResponseBytes && WinHttpQueryDataAvailable(req, &avail) &&
				       avail > 0) {
					const DWORD toRead = static_cast<DWORD>(std::min<size_t>(
						{avail, sizeof(buf), kMaxResponseBytes - resp.body.size()}));
					DWORD read = 0;
					if (!WinHttpReadData(req, buf, toRead, &read) || read == 0)
						break;
					resp.body.append(buf, read);
				}
			}
		}
	}

	if (req)
		WinHttpCloseHandle(req);
	if (connect)
		WinHttpCloseHandle(connect);
	closeSessionOnce();
	return resp;
}

} // namespace

void httpInit()
{
	std::lock_guard<std::mutex> lock(gMutex);
	gShuttingDown = false;
}

void httpSend(HttpRequest request, HttpCallback onDone)
{
	if (!isAllowedUrl(request.url)) {
		if (onDone)
			onDone({0, {}, "Refused non-HTTPS URL"});
		return;
	}

	{
		std::lock_guard<std::mutex> lock(gMutex);
		if (gShuttingDown) {
			if (onDone)
				onDone({0, {}, "Plugin shutting down"});
			return;
		}
		++gInFlight;
	}

	std::thread([req = std::move(request), cb = std::move(onDone)]() {
		HttpResponse resp = executeSync(req);
		bool deliver = false;
		{
			std::lock_guard<std::mutex> lock(gMutex);
			deliver = !gShuttingDown;
		}
		if (deliver && cb)
			cb(std::move(resp));
		{
			std::lock_guard<std::mutex> lock(gMutex);
			--gInFlight;
			gCv.notify_all();
		}
	}).detach();
}

void httpShutdown()
{
	std::vector<HINTERNET> toClose;
	{
		std::lock_guard<std::mutex> lock(gMutex);
		gShuttingDown = true;
		toClose.swap(gActiveSessions);
	}
	for (HINTERNET s : toClose)
		WinHttpCloseHandle(s);

	std::unique_lock<std::mutex> lock(gMutex);
	gCv.wait_for(lock, std::chrono::seconds(3), []() { return gInFlight == 0; });
}

} // namespace stormclip
