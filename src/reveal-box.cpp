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

#include "reveal-box.hpp"

#include "spring.hpp"

#include <QEasingCurve>
#include <QEvent>
#include <QResizeEvent>

#include <algorithm>
#include <cmath>

namespace stormclip {

namespace {

/** A change of height this small is a step of words that are moving by themselves, so the box keeps up with it. */
constexpr int kStep = 12;

/** Past this much of its way a motion has too little left to carry a new end: it starts again from where it is. */
constexpr qreal kNearlyThere = 0.85;

} // namespace

RevealBox::RevealBox(int gapAbove, QWidget *parent) : QWidget(parent)
{
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	setFixedHeight(0);

	content_ = new QWidget(this);
	layout_ = new QVBoxLayout(content_);
	layout_->setContentsMargins(0, gapAbove, 0, 0);
	content_->hide();
	content_->installEventFilter(this);

	QEasingCurve curve;
	curve.setCustomType(boxSpring);
	motion_ = new QVariantAnimation(this);
	motion_->setDuration(kSpringMs);
	motion_->setStartValue(0.0);
	motion_->setEndValue(1.0);
	motion_->setEasingCurve(curve);
	connect(motion_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
		const qreal height = fromHeight_ + (toHeight_ - fromHeight_) * value.toReal();
		setFixedHeight(std::max(0, static_cast<int>(std::lround(height))));
	});
	connect(motion_, &QVariantAnimation::finished, this, [this]() { settle(); });
}

QSize RevealBox::sizeHint() const
{
	return QSize(layout_->sizeHint().width(), height());
}

QSize RevealBox::minimumSizeHint() const
{
	return QSize(layout_->minimumSize().width(), 0);
}

/** Lay the content out at this width, and say how tall it wants to be. */
int RevealBox::fitContent()
{
	if (fitting_)
		return content_->height();
	fitting_ = true;
	// A row that came or went inside another row is told upwards by an event that has not run yet. Settle the
	// innermost rows first, or the first height measured here is the old one.
	const QList<QWidget *> inside = content_->findChildren<QWidget *>();
	for (auto it = inside.crbegin(); it != inside.crend(); ++it) {
		(*it)->ensurePolished();
		if (QLayout *rows = (*it)->layout())
			rows->activate();
	}
	int wanted = content_->height();
	// Lines that wrap take their height from the width they are given, which changes what the layout asks for.
	for (int pass = 0; pass < 3; ++pass) {
		layout_->activate();
		const int forWidth = layout_->hasHeightForWidth() ? layout_->heightForWidth(width()) : -1;
		wanted = std::max(forWidth > 0 ? forWidth : layout_->sizeHint().height(),
				  layout_->minimumSize().height());
		if (content_->size() == QSize(width(), wanted))
			break;
		content_->setGeometry(0, 0, width(), wanted);
	}
	fitting_ = false;
	return wanted;
}

void RevealBox::setOpen(bool open)
{
	if (open == open_)
		return;
	open_ = open;
	if (open_)
		content_->show();

	// Set before the dock was ever shown: there is nothing to move from.
	if (!isVisible()) {
		motion_->stop();
		settle();
		return;
	}
	motion_->stop();
	fromHeight_ = height();
	toHeight_ = open_ ? fitContent() : 0;
	motion_->start();
}

void RevealBox::settle()
{
	if (!open_)
		content_->hide();
	setFixedHeight(open_ ? fitContent() : 0);
}

bool RevealBox::movingInside() const
{
	const QList<RevealBox *> boxes = content_->findChildren<RevealBox *>();
	return std::any_of(boxes.cbegin(), boxes.cend(),
			   [](const RevealBox *box) { return box->motion_->state() == QAbstractAnimation::Running; });
}

/** The content is another height now: get there without a jump, whether the box was still or on its way. */
void RevealBox::follow(int wanted)
{
	const bool running = motion_->state() == QAbstractAnimation::Running;
	if (wanted == (running ? toHeight_ : height()))
		return;
	const qreal done = running ? motion_->currentValue().toReal() : 1.0;
	if (running && done < kNearlyThere) {
		// Same motion, new end: move its start so that the height right now stays what it is.
		fromHeight_ = static_cast<int>(std::lround((height() - wanted * done) / (1.0 - done)));
		toHeight_ = wanted;
		return;
	}
	if (!isVisible() || movingInside() || std::abs(wanted - height()) <= kStep) {
		motion_->stop();
		setFixedHeight(wanted);
		return;
	}
	motion_->stop();
	fromHeight_ = height();
	toHeight_ = wanted;
	motion_->start();
}

bool RevealBox::eventFilter(QObject *watched, QEvent *event)
{
	// Something in the content changed its size. A closing box does not care: it only covers what was there.
	if (watched == content_ && event->type() == QEvent::LayoutRequest && open_ && !fitting_)
		follow(fitContent());
	return QWidget::eventFilter(watched, event);
}

void RevealBox::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	if (event->size().width() == event->oldSize().width())
		return;
	// The dock was made wider or narrower: the person's own drag, so the box follows it at once.
	const int wanted = fitContent();
	if (!open_)
		return;
	if (motion_->state() == QAbstractAnimation::Running)
		toHeight_ = wanted;
	else
		setFixedHeight(wanted);
}

} // namespace stormclip
