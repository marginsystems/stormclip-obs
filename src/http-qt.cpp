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

#include <QByteArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QUrl>

#include <algorithm>
#include <memory>

namespace stormclip {

namespace {

constexpr int kTimeoutMs = 15000;
constexpr qint64 kMaxResponseBytes = 256 * 1024;

QPointer<QNetworkAccessManager> gManager;
bool gShuttingDown = false;

bool isAllowedUrl(const std::string &url)
{
	return url.rfind("https://", 0) == 0 || url.rfind("http://127.0.0.1", 0) == 0 ||
	       url.rfind("http://localhost", 0) == 0;
}

} // namespace

void httpSend(HttpRequest request, HttpCallback onDone)
{
	if (gShuttingDown) {
		if (onDone)
			onDone({0, {}, "Plugin shutting down"});
		return;
	}
	if (!isAllowedUrl(request.url)) {
		if (onDone)
			onDone({0, {}, "Refused non-HTTPS URL"});
		return;
	}
	if (!gManager)
		gManager = new QNetworkAccessManager();

	QNetworkRequest qreq(QUrl(QString::fromUtf8(request.url.c_str())));
	qreq.setTransferTimeout(kTimeoutMs);
	qreq.setRawHeader("Accept", "application/json");
	qreq.setRawHeader("User-Agent", "StormClip-OBS/0.2.0");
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

	auto cb = std::make_shared<HttpCallback>(std::move(onDone));
	QObject::connect(reply, &QNetworkReply::finished, reply, [reply, cb]() {
		HttpResponse resp;
		const QVariant statusVar = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
		if (statusVar.isValid())
			resp.status = statusVar.toInt();
		if (reply->error() != QNetworkReply::NoError && resp.status == 0) {
			resp.error = reply->errorString().toStdString();
		} else {
			const QByteArray raw = reply->read(kMaxResponseBytes);
			resp.body.assign(raw.constData(), static_cast<size_t>(raw.size()));
		}
		reply->deleteLater();
		if (!gShuttingDown && cb && *cb)
			(*cb)(std::move(resp));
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
