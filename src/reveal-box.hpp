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

// A part of a card that opens and closes by its height, so what sits below it moves there instead of
// jumping. Its content keeps its own size and its full strength the whole way; the box only uncovers it.

#pragma once

#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QWidget>

namespace stormclip {

class RevealBox : public QWidget {
	Q_OBJECT

public:
	/** Closed until told otherwise. `gapAbove` opens and closes with it, so put it in a layout with no spacing. */
	explicit RevealBox(int gapAbove, QWidget *parent = nullptr);

	QWidget *content() const { return content_; }
	QVBoxLayout *contentLayout() const { return layout_; }

	void setOpen(bool open);
	bool isOpen() const { return open_; }

	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

protected:
	bool eventFilter(QObject *watched, QEvent *event) override;
	void resizeEvent(QResizeEvent *event) override;

private:
	int fitContent();
	void follow(int wanted);
	bool movingInside() const;
	void settle();

	QWidget *content_ = nullptr;
	QVBoxLayout *layout_ = nullptr;
	QVariantAnimation *motion_ = nullptr;
	bool open_ = false;
	bool fitting_ = false;
	int fromHeight_ = 0;
	int toHeight_ = 0;
};

} // namespace stormclip
