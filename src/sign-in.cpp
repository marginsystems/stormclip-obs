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

#include "sign-in.hpp"

#include "api-model.hpp"

#include <QByteArray>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QMetaObject>
#include <QPointer>
#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>
#include <chrono>
#include <utility>

namespace stormclip {

namespace {

#if defined(__APPLE__)
constexpr const char *kClient = "obs-mac";
#elif defined(_WIN32)
constexpr const char *kClient = "obs-windows";
#else
constexpr const char *kClient = "obs-linux";
#endif

/** The server holds a wait for seconds. One answered sooner than this is asked again only after a pause. */
constexpr int kQuickMs = 1000;
constexpr int kLongestPauseMs = 8000;

/** Trouble that goes by itself: the network, a server being replaced, or one that asks for a pause. */
bool passes(const HttpResponse &resp)
{
	return !resp.error.empty() || resp.status == 0 || resp.status == 429 || resp.status >= 500;
}

int64_t nowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		       std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

/** 32 bytes from the system's secure source, as the 43 characters that follow the dot in an API key. */
std::string newSecret()
{
	QByteArray bytes(32, Qt::Uninitialized);
	for (int i = 0; i < bytes.size(); i += 4) {
		const quint32 word = QRandomGenerator::system()->generate();
		for (int k = 0; k < 4; ++k)
			bytes[i + k] = static_cast<char>((word >> (8 * k)) & 0xff);
	}
	const std::string out =
		bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals).toStdString();
	bytes.fill('\0');
	return out;
}

std::string sha256Hex(const std::string &text)
{
	return QCryptographicHash::hash(QByteArray::fromStdString(text), QCryptographicHash::Sha256)
		.toHex()
		.toStdString();
}

} // namespace

SignIn::SignIn(QObject *parent) : QObject(parent) {}

SignIn::~SignIn()
{
	shutDown();
}

void SignIn::post(const char *path, std::string body, Answer answer)
{
	HttpRequest req;
	req.method = "POST";
	req.url = apiBase_ + path;
	req.body = std::move(body);
	QPointer<SignIn> self(this);
	auto alive = alive_;
	const uint64_t seq = seq_;
	httpSend(std::move(req), [self, alive, seq, answer = std::move(answer)](HttpResponse resp) {
		if (!answer || !alive->load())
			return;
		QMetaObject::invokeMethod(
			qApp,
			[self, alive, seq, answer, resp = std::move(resp)]() {
				if (alive->load() && self && self->seq_ == seq)
					answer(resp);
			},
			Qt::QueuedConnection);
	});
}

void SignIn::start(const std::string &apiBase)
{
	if (!alive_->load())
		return;
	stop();
	++seq_;
	running_ = true;
	apiBase_ = apiBase;
	secret_ = newSecret();
	post("/v1/device", buildSignInBody(kClient, sha256Hex(secret_)), [this](const HttpResponse &resp) {
		const auto begun = resp.error.empty() && resp.status == 201 ? parseSignInStart(resp.body)
									    : std::nullopt;
		if (!begun) {
			fail(resp.error.empty() && resp.status == 404 ? Failure::Unsupported : Failure::Refused, resp);
			return;
		}
		id_ = begun->id;
		code_ = QString::fromStdString(begun->code);
		endsAtMs_ = nowMs() + int64_t(begun->expiresInSec) * 1000;
		misses_ = 0;
		wait();
		if (onCode)
			onCode();
	});
}

void SignIn::wait()
{
	const int64_t asked = nowMs();
	post("/v1/device/wait", buildSignInIdBody(id_), [this, asked](const HttpResponse &resp) {
		const auto said = resp.error.empty() && resp.status == 200 ? parseSignInWait(resp.body) : std::nullopt;
		if (!said && !passes(resp)) {
			fail(Failure::Refused, resp);
			return;
		}
		if (!said) {
			// The request lives on at the server, so ask again until it is over.
			if (nowMs() >= endsAtMs_) {
				fail(Failure::Expired, resp);
				return;
			}
			waitAgain(std::min(kLongestPauseMs, kQuickMs << std::min(misses_++, 3)));
			return;
		}
		misses_ = 0;
		switch (said->status) {
		case SignInStatus::Waiting:
			waitAgain(nowMs() - asked < kQuickMs ? kQuickMs : 0);
			return;
		case SignInStatus::Denied:
			fail(Failure::Denied, resp);
			return;
		case SignInStatus::Expired:
			fail(Failure::Expired, resp);
			return;
		case SignInStatus::Approved:
			break;
		}
		// The request stays open until the dock has put the key to use: stop() takes the key back until then.
		const std::string key = "sck_" + said->keyId + "." + secret_;
		if (onApproved)
			onApproved(key);
	});
}

void SignIn::waitAgain(int afterMs)
{
	QTimer::singleShot(afterMs, this, [this, seq = seq_]() {
		if (alive_->load() && seq_ == seq)
			wait();
	});
}

void SignIn::fail(Failure failure, const HttpResponse &said)
{
	// Kept: forgetting the request is what drops this answer's owner.
	const HttpResponse answer = said;
	// The yes may have been said and its answer lost on the way, so the server forgets the request too.
	stop();
	if (onFailed)
		onFailed(failure, answer);
}

void SignIn::stop()
{
	if (!running_)
		return;
	const std::string id = id_;
	forget();
	if (!id.empty() && alive_->load())
		post("/v1/device/cancel", buildSignInIdBody(id), nullptr);
}

void SignIn::finish()
{
	forget();
}

void SignIn::forget()
{
	++seq_;
	running_ = false;
	id_.clear();
	code_.clear();
	std::fill(secret_.begin(), secret_.end(), '\0');
	secret_.clear();
}

void SignIn::shutDown()
{
	// A key approved but not saved yet would stay live with nobody holding it.
	stop();
	alive_->store(false);
	forget();
}

} // namespace stormclip
