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

// Signing in through the browser. The dock asks StormClip for a sign-in and shows its code; the person sees the same
// code on a page, in any browser, and approves. What comes back is an API key like one that was pasted, whose
// secret was made here: only its SHA-256 is ever sent, so neither the browser nor the answer carries the key.

#pragma once

#include "http.hpp"

#include <QObject>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace stormclip {

class SignIn : public QObject {
public:
	enum class Failure {
		Denied,      // said no on the page
		Expired,     // nobody answered in time
		Unsupported, // a server without browser sign-in
		Refused,     // the server or the network; the answer says which
	};

	explicit SignIn(QObject *parent = nullptr);
	~SignIn() override;

	/** Called on the UI thread, never after stop(), finish() or shutDown(). */
	std::function<void()> onCode;
	std::function<void(const std::string &key)> onApproved;
	std::function<void(Failure failure, const HttpResponse &said)> onFailed;

	/** Ask for a sign-in. One at a time: an earlier one is stopped. */
	void start(const std::string &apiBase);
	/** The person gave up, or the key could not be used: the server forgets the request and any key it made for it. */
	void stop();
	/** The key is saved and in use, so the request is done with. */
	void finish();
	/** OBS is closing: the server is told to forget an open request, and no answer is listened to any more. */
	void shutDown();

	bool running() const { return running_; }
	/** The code to show, empty until the server has answered. */
	QString code() const { return code_; }

private:
	using Answer = std::function<void(const HttpResponse &)>;
	void post(const char *path, std::string body, Answer answer);
	void wait();
	void waitAgain(int afterMs);
	void fail(Failure failure, const HttpResponse &said);
	void forget();

	std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
	/** Which request an answer belongs to: one that was stopped is not listened to. */
	uint64_t seq_ = 0;
	bool running_ = false;
	std::string apiBase_;
	std::string id_;
	std::string secret_;
	QString code_;
	int64_t endsAtMs_ = 0;
	int misses_ = 0;
};

} // namespace stormclip
