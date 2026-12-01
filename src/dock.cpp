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

#include "dock.hpp"

#include "setup.hpp"
#include "swap-label.hpp"

#include <obs-module.h>
#include <obs.hpp>
#include <plugin-support.h>

#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QFileInfo>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <memory>

namespace stormclip {

namespace {

const char *const kDashboard = "https://stormclip.live/dashboard";
const char *const kSelfTestSentinel = ".stormclip-selftest";

QString tr_(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

struct ScopeReset {
	bool &flag;
	~ScopeReset() { flag = false; }
};

} // namespace

bool isSelfTestArmed()
{
	const QString folder = qEnvironmentVariable("STORMCLIP_SELFTEST");
	if (folder.isEmpty() || !QFileInfo(folder).isDir())
		return false;
	return QFileInfo(QDir(folder).filePath(QString::fromUtf8(kSelfTestSentinel))).isFile();
}

Dock::Dock(QWidget *parent) : QWidget(parent)
{
	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(12, 12, 12, 12);
	layout->setSpacing(8);

	status_ = new SwapLabel(this);
	detail_ = new SwapLabel(this);
	detail_->setSecondary(true);
	button_ = new QPushButton(tr_("Dock.Apply"), this);
	note_ = new SwapLabel(this);
	note_->setSecondary(true);
	// A button in OBS's own look, like every other control of its docks; a link would be drawn in Qt's blue.
	auto *open = new QPushButton(tr_("Dock.Open"), this);

	layout->addWidget(status_);
	layout->addWidget(detail_);
	layout->addWidget(button_);
	layout->addWidget(note_);
	layout->addStretch(1);
	layout->addWidget(open);

	connect(button_, &QPushButton::clicked, this, &Dock::apply);
	connect(open, &QPushButton::clicked, this,
		[]() { QDesktopServices::openUrl(QUrl(QString::fromUtf8(kDashboard))); });
}

void Dock::prepareShutdown()
{
	shuttingDown_ = true;
	if (selfTestTimer_)
		selfTestTimer_->stop();
	if (button_)
		button_->setEnabled(false);
}

void Dock::refresh()
{
	if (applying_ || shuttingDown_)
		return;
	const Preset preset;
	const Current current = readCurrent();
	if (!lastProfile_.empty() && current.profile != lastProfile_) {
		pendingRestart_ = false;
		note_->setText(QString());
	}
	lastProfile_ = current.profile;

	if (current.encoder.id.empty()) {
		status_->setText(tr_("Dock.NoEncoder"));
		detail_->setText(QString());
		button_->setEnabled(false);
		return;
	}
	const bool activeMatch = current.matches && !pendingRestart_;
	status_->setText(tr_(activeMatch ? "Dock.Matches" : "Dock.Differs"));
	detail_->setText(tr_("Dock.Preset")
				 .arg(preset.maxHeight)
				 .arg(preset.videoKbps)
				 .arg(preset.keyframeSec)
				 .arg(tr_(current.encoder.hardware ? "Dock.Hardware" : "Dock.Software")));
	button_->setEnabled(!current.busy);
	if (current.busy)
		note_->setText(tr_("Dock.Busy"));
	else if (note_->text() == tr_("Dock.Busy"))
		note_->setText(QString());
}

void Dock::apply()
{
	if (applying_ || shuttingDown_)
		return;
	applying_ = true;
	button_->setEnabled(false);
	Applied applied;
	{
		ScopeReset reset{applying_};
		applied = applyPreset();
	}
	if (shuttingDown_)
		return;

	pendingRestart_ = applied.outcome == Outcome::AppliedAfterRestart || applied.outcome == Outcome::FailedInPlace;
	switch (applied.outcome) {
	case Outcome::Applied:
		if (applied.previousProfile.empty())
			note_->setText(tr_("Dock.Applied"));
		else if (applied.reusedExisting)
			note_->setText(
				tr_("Dock.AppliedExisting").arg(QString::fromStdString(applied.previousProfile)));
		else
			note_->setText(tr_("Dock.AppliedKept").arg(QString::fromStdString(applied.previousProfile)));
		break;
	case Outcome::AppliedAfterRestart:
		note_->setText(tr_("Dock.Restart"));
		break;
	case Outcome::Busy:
		note_->setText(tr_("Dock.Busy"));
		break;
	case Outcome::NoEncoder:
		note_->setText(tr_("Dock.NoEncoder"));
		break;
	case Outcome::Failed:
		note_->setText(tr_("Dock.Failed"));
		break;
	case Outcome::FailedInPlace:
		note_->setText(tr_("Dock.FailedInPlace"));
		break;
	}
	// Update lastProfile_ before refresh() so switching into StormClip does not clear the note we just set.
	lastProfile_ = readCurrent().profile;
	refresh();
}

void Dock::selfTest()
{
	if (!isSelfTestArmed() || shuttingDown_)
		return;
	const Current before = readCurrent();
	obs_log(LOG_INFO, "selftest before: profile=%s encoder=%s matches=%d busy=%d", before.profile.c_str(),
		before.encoder.id.c_str(), before.matches, before.busy);

	// The lines only move while the dock is shown. This shows it as a window of its own that is never
	// put on the screen, so a test run draws every frame and shows the person at the Mac nothing.
	if (auto *holder = qobject_cast<QDockWidget *>(parentWidget())) {
		holder->setAttribute(Qt::WA_DontShowOnScreen);
		holder->setFloating(true);
		holder->resize(320, 240);
		holder->show();
	}

	const QString folder = qEnvironmentVariable("STORMCLIP_SELFTEST");
	auto *frames = new QTimer(this);
	selfTestTimer_ = frames;
	auto count = std::make_shared<int>(0);
	const auto capture = [this, folder, count]() {
		grab().save(QStringLiteral("%1/frame-%2.png").arg(folder).arg(*count, 2, 10, QLatin1Char('0')));
		obs_log(LOG_INFO, "selftest frame %02d: status=%dpx detail=%dpx note=%dpx", *count, status_->height(),
			detail_->height(), note_->height());
		(*count)++;
	};
	connect(frames, &QTimer::timeout, this, [this, frames, count, capture]() {
		if (shuttingDown_) {
			frames->stop();
			frames->deleteLater();
			return;
		}
		// The first frame is the dock at rest, laid out; the button is pressed right after it.
		capture();
		if (*count == 1)
			button_->click();
		if (*count < 40)
			return;
		frames->stop();
		frames->deleteLater();

		const Current after = readCurrent();
		obs_log(LOG_INFO, "selftest after: profile=%s matches=%d note=%s", after.profile.c_str(), after.matches,
			note_->text().toUtf8().constData());
		// What OBS itself now holds for the stream, not what the files say.
		OBSEncoderAutoRelease live = obs_get_encoder_by_name("advanced_video_stream");
		OBSDataAutoRelease settings = live ? obs_encoder_get_settings(live) : nullptr;
		const char *rc = settings ? obs_data_get_string(settings, "rate_control") : "";
		const char *profile = settings ? obs_data_get_string(settings, "profile") : "";
		const long long bf =
			(settings && obs_data_has_user_value(settings, "bf")) ? obs_data_get_int(settings, "bf") : -1LL;
		long long bframes = -1LL;
		if (settings && obs_data_has_user_value(settings, "bframes")) {
			obs_data_item_t *item = obs_data_item_byname(settings, "bframes");
			if (item) {
				if (obs_data_item_gettype(item) == OBS_DATA_BOOLEAN)
					bframes = obs_data_item_get_bool(item) ? 1LL : 0LL;
				else if (obs_data_item_gettype(item) == OBS_DATA_NUMBER)
					bframes = obs_data_item_get_int(item);
				obs_data_item_release(&item);
			}
		}
		obs_log(LOG_INFO,
			"selftest live encoder: id=%s rate_control=%s bitrate=%lld keyint_sec=%lld profile=%s bf=%lld bframes=%lld",
			live ? obs_encoder_get_id(live) : "none", (rc && *rc) ? rc : "none",
			settings ? obs_data_get_int(settings, "bitrate") : -1LL,
			settings ? obs_data_get_int(settings, "keyint_sec") : -1LL,
			(profile && *profile) ? profile : "none", bf, bframes);
		obs_log(LOG_INFO, "selftest done");
	});
	// Not before the dock has been laid out at its size.
	QTimer::singleShot(200, frames, [this, frames]() {
		if (!shuttingDown_)
			frames->start(16);
	});
}

} // namespace stormclip
