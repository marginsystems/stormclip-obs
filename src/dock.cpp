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
#include <QDockWidget>
#include <QFileInfo>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace stormclip {

namespace {

const char *const kDashboard = "https://stormclip.live/dashboard";

QString tr_(const char *key)
{
	return QString::fromUtf8(obs_module_text(key));
}

} // namespace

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

	refresh();
}

void Dock::refresh()
{
	const Preset preset;
	const Current current = readCurrent();
	if (current.encoder.id.empty()) {
		status_->setText(tr_("Dock.NoEncoder"));
		detail_->setText(QString());
		button_->setEnabled(false);
		return;
	}
	status_->setText(tr_(current.matches ? "Dock.Matches" : "Dock.Differs"));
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
	const Applied applied = applyPreset();
	switch (applied.outcome) {
	case Outcome::Applied:
		note_->setText(applied.previousProfile.empty()
				       ? tr_("Dock.Applied")
				       : tr_("Dock.AppliedKept").arg(QString::fromStdString(applied.previousProfile)));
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
	refresh();
}

void Dock::selfTest()
{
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

	// STORMCLIP_SELFTEST can name a folder: every frame of the change is then saved there as a picture.
	const QString folder = qEnvironmentVariable("STORMCLIP_SELFTEST");
	const bool save = QFileInfo(folder).isDir();
	auto *frames = new QTimer(this);
	auto *count = new int(0);
	const auto capture = [this, folder, save, count]() {
		if (save)
			grab().save(QStringLiteral("%1/frame-%2.png").arg(folder).arg(*count, 2, 10, QLatin1Char('0')));
		obs_log(LOG_INFO, "selftest frame %02d: status=%dpx detail=%dpx note=%dpx", *count, status_->height(),
			detail_->height(), note_->height());
		(*count)++;
	};
	connect(frames, &QTimer::timeout, this, [this, frames, count, capture]() {
		// The first frame is the dock at rest, laid out; the button is pressed right after it.
		capture();
		if (*count == 1)
			button_->click();
		if (*count < 40)
			return;
		frames->stop();
		frames->deleteLater();
		delete count;

		const Current after = readCurrent();
		obs_log(LOG_INFO, "selftest after: profile=%s matches=%d note=%s", after.profile.c_str(), after.matches,
			note_->text().toUtf8().constData());
		// What OBS itself now holds for the stream, not what the files say.
		OBSEncoderAutoRelease live = obs_get_encoder_by_name("advanced_video_stream");
		OBSDataAutoRelease settings = live ? obs_encoder_get_settings(live) : nullptr;
		obs_log(LOG_INFO, "selftest live encoder: id=%s bitrate=%lld keyint_sec=%lld",
			live ? obs_encoder_get_id(live) : "none",
			settings ? obs_data_get_int(settings, "bitrate") : -1LL,
			settings ? obs_data_get_int(settings, "keyint_sec") : -1LL);
		obs_log(LOG_INFO, "selftest done");
	});
	// Not before the dock has been laid out at its size.
	QTimer::singleShot(200, frames, [frames]() { frames->start(16); });
}

} // namespace stormclip
