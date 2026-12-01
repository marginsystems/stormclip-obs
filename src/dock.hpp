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

// The StormClip dock: whether OBS is set to stream with the preset, and the one button that sets it.

#pragma once

#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <string>

namespace stormclip {

class SwapLabel;

/** True only when STORMCLIP_SELFTEST points to an existing folder opted in with a .stormclip-selftest sentinel. */
bool isSelfTestArmed();

class Dock : public QWidget {
	Q_OBJECT

public:
	explicit Dock(QWidget *parent = nullptr);

	/** Stop timers and block further frontend calls when OBS begins exiting. */
	void prepareShutdown();

public slots:
	/** Read OBS again: the profile, the encoder, whether something is running. */
	void refresh();
	/**
	 * Press the button once and write what happened to OBS's log. Run with STORMCLIP_SELFTEST armed
	 * (scripts/selftest-macos.sh), so the whole path is checked in a real OBS without a person clicking.
	 */
	void selfTest();

private slots:
	void apply();

private:
	SwapLabel *status_ = nullptr;
	SwapLabel *detail_ = nullptr;
	SwapLabel *note_ = nullptr;
	QPushButton *button_ = nullptr;
	QPointer<QTimer> selfTestTimer_;
	std::string lastProfile_;
	bool applying_ = false;
	bool pendingRestart_ = false;
	bool shuttingDown_ = false;
};

} // namespace stormclip
