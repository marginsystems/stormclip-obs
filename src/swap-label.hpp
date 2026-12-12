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

// A line of text that never changes in one frame. A new line where there was none opens by its
// height with the words already at full strength; words that replace other words slide over them;
// and what sits below moves with the line's height. All of it on one spring.

#pragma once

#include <QLabel>
#include <QPointer>
#include <QVariantAnimation>
#include <QWidget>

namespace stormclip {

class SwapLabel : public QWidget {
	Q_OBJECT

public:
	explicit SwapLabel(QWidget *parent = nullptr);

	void setText(const QString &text);
	QString text() const { return text_; }
	/** Dimmer words, for a line that explains another. */
	void setSecondary(bool secondary);
	/** One line, cut with an ellipsis when it does not fit: for a name. Set it before the first words. */
	void setSingleLine(bool singleLine);

protected:
	void resizeEvent(QResizeEvent *event) override;

private:
	QString fitted(const QLabel *label, const QString &text) const;
	QLabel *makeLabel(const QString &text);
	int heightFor(const QLabel *label) const;
	void frame(qreal progress);
	void settle();

	QString text_;
	bool secondary_ = false;
	bool singleLine_ = false;
	QLabel *shown_ = nullptr;
	QPointer<QLabel> leaving_;
	QString leavingText_;
	QVariantAnimation *motion_ = nullptr;
	int fromHeight_ = 0;
	int toHeight_ = 0;
	/** The incoming words slide over outgoing ones; a first line only opens. */
	bool slide_ = false;
};

} // namespace stormclip
