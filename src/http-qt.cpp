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

#include "api-model.hpp"

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QUrl>

#include <memory>

namespace stormclip {

namespace {

constexpr int kTimeoutMs = 15000;
constexpr size_t kMaxResponseBytes = 256 * 1024;

QPointer<QNetworkAccessManager> gManager;
bool gShuttingDown = false;

bool isHttpStatusError(QNetworkReply::NetworkError err)
{
	switch (err) {
	case QNetworkReply::NoError:
	case QNetworkReply::ContentAccessDenied:
	case QNetworkReply::ContentOperationNotPermittedError:
	case QNetworkReply::ContentNotFoundError:
	case QNetworkReply::AuthenticationRequiredError:
	case QNetworkReply::ContentReSendError:
	case QNetworkReply::ContentConflictError:
	case QNetworkReply::ContentGoneError:
	case QNetworkReply::UnknownContentError:
	case QNetworkReply::ProtocolInvalidOperationError:
	case QNetworkReply::InternalServerError:
	case QNetworkReply::OperationNotImplementedError:
	case QNetworkReply::ServiceUnavailableError:
	case QNetworkReply::UnknownServerError:
		return true;
	default:
		return false;
	}
}

} // namespace

void httpSend(HttpRequest request, HttpCallback onDone)
{
	if (gShuttingDown) {
		if (onDone)
			onDone({0, {}, "Plugin shutting down"});
		return;
	}
	if (!isAllowedApiUrl(request.url)) {
		if (onDone)
			onDone({0, {}, "Refused non-HTTPS URL"});
		return;
	}
	if (!gManager)
		gManager = new QNetworkAccessManager();

	QNetworkRequest qreq(QUrl(QString::fromUtf8(request.url.c_str())));
	qreq.setTransferTimeout(kTimeoutMs);
	qreq.setRawHeader("Accept", "application/json");
	qreq.setRawHeader("User-Agent", "StormClip-OBS/0.2.1");
	if (!request.bearerToken.empty())
		qreq.setRawHeader("Authorization",
				  QByteArray("Bearer ") + QByteArray::fromStdString(request.bearerToken));
	if (!request.body.empty())
		qreq.setRawHeader("Content-Type", "application/json");

	const QByteArray payload = QByteArray::fromStdString(request.body);
	QNetworkReply *reply = nullptr;
	if (request.method == "POST")
		reply = gManager->post(qreq, payload);
	else if (request.method == "PUT")
		reply = gManager->put(qreq, payload);
	else if (request.method == "DELETE")
		reply = gManager->deleteResource(qreq);
	else
		reply = gManager->get(qreq);

	struct State {
		HttpCallback cb;
		std::string body;
		bool overflow = false;
	};
	auto state = std::make_shared<State>();
	state->cb = std::move(onDone);

	QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply, state]() {
		if (state->overflow) {
			reply->readAll();
			return;
		}
		const QByteArray chunk = reply->read(static_cast<qint64>(kMaxResponseBytes - state->body.size() + 1));
		if (state->body.size() + static_cast<size_t>(chunk.size()) > kMaxResponseBytes) {
			state->overflow = true;
			state->body.clear();
			reply->abort();
			return;
		}
		state->body.append(chunk.constData(), static_cast<size_t>(chunk.size()));
	});

	QObject::connect(reply, &QNetworkReply::finished, reply, [reply, state]() {
		HttpResponse resp;
		const QVariant statusVar = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
		if (statusVar.isValid())
			resp.status = statusVar.toInt();

		if (!state->overflow && reply->bytesAvailable() > 0) {
			const QByteArray tail =
				reply->read(static_cast<qint64>(kMaxResponseBytes - state->body.size() + 1));
			if (state->body.size() + static_cast<size_t>(tail.size()) > kMaxResponseBytes) {
				state->overflow = true;
				state->body.clear();
			} else {
				state->body.append(tail.constData(), static_cast<size_t>(tail.size()));
			}
		}

		if (state->overflow) {
			resp.status = 0;
			resp.error = "Response too large";
		} else if (!isHttpStatusError(reply->error()) || resp.status == 0) {
			resp.status = 0;
			resp.error = reply->errorString().toStdString();
		} else {
			resp.body = std::move(state->body);
		}
		reply->deleteLater();
		if (!gShuttingDown && state->cb)
			state->cb(std::move(resp));
	});
}

void httpInit()
{
	gShuttingDown = false;
}

void httpShutdown()
{
	gShuttingDown = true;
	if (gManager) {
		delete gManager.data();
		gManager = nullptr;
	}
}

} // namespace stormclip
