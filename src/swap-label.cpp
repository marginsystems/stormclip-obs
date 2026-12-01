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

#include "swap-label.hpp"

#include <QEasingCurve>
#include <QGraphicsOpacityEffect>
#include <QResizeEvent>

#include <algorithm>
#include <cmath>

namespace stormclip {

namespace {

const int kDurationMs = 420;
/** How far the words travel while they swap, in pixels. */
const int kTravel = 6;

/** A spring that is let go at 0 and comes to rest at 1: quick off the mark, a small overshoot, then still. */
qreal spring(qreal t)
{
	if (t >= 1.0)
		return 1.0;
	const qreal damping = 7.0;
	const qreal frequency = 9.0;
	const qreal value = 1.0 - std::exp(-damping * t) * std::cos(frequency * t);
	// The spring has not quite stopped at the end of its time: ease the last of it out so the end is exact.
	const qreal rest = 1.0 - std::exp(-damping) * std::cos(frequency);
	return value + (1.0 - rest) * t;
}

void setOpacity(QLabel *label, qreal opacity)
{
	auto *effect = qobject_cast<QGraphicsOpacityEffect *>(label->graphicsEffect());
	if (effect)
		effect->setOpacity(std::clamp(opacity, 0.0, 1.0));
}

} // namespace

SwapLabel::SwapLabel(QWidget *parent) : QWidget(parent)
{
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	setFixedHeight(0);

	QEasingCurve curve;
	curve.setCustomType(spring);
	motion_ = new QVariantAnimation(this);
	motion_->setDuration(kDurationMs);
	motion_->setStartValue(0.0);
	motion_->setEndValue(1.0);
	motion_->setEasingCurve(curve);
	connect(motion_, &QVariantAnimation::valueChanged, this,
		[this](const QVariant &value) { frame(value.toReal()); });
	connect(motion_, &QVariantAnimation::finished, this, [this]() { settle(); });
}

void SwapLabel::setSecondary(bool secondary)
{
	secondary_ = secondary;
	if (shown_)
		shown_->setEnabled(!secondary_);
}

QLabel *SwapLabel::makeLabel(const QString &text)
{
	auto *label = new QLabel(text, this);
	label->setWordWrap(true);
	label->setTextFormat(Qt::PlainText);
	// OBS's themes draw a disabled label in their own dimmer text colour.
	label->setEnabled(!secondary_);
	label->setGraphicsEffect(new QGraphicsOpacityEffect(label));
	setOpacity(label, 1.0);
	label->setGeometry(0, 0, width(), heightFor(label));
	label->show();
	return label;
}

int SwapLabel::heightFor(const QLabel *label) const
{
	if (!label || label->text().isEmpty())
		return 0;
	const int forWidth = label->heightForWidth(std::max(width(), 1));
	return forWidth > 0 ? forWidth : label->sizeHint().height();
}

void SwapLabel::setText(const QString &text)
{
	if (text == text_)
		return;
	const bool hadText = !text_.isEmpty();
	text_ = text;

	// A line set before the dock was ever shown has nothing to move from.
	if (!isVisible()) {
		motion_->stop();
		// Deleted now, not when the event loop next turns: until then the old words would still be drawn.
		delete leaving_.data();
		delete shown_;
		shown_ = text.isEmpty() ? nullptr : makeLabel(text);
		setFixedHeight(heightFor(shown_));
		return;
	}

	if (motion_->state() == QAbstractAnimation::Running) {
		motion_->stop();
		settle();
	}
	fromHeight_ = height();
	leaving_ = shown_;
	shown_ = text.isEmpty() ? nullptr : makeLabel(text);
	toHeight_ = heightFor(shown_);
	slide_ = hadText && shown_;
	frame(0.0);
	motion_->start();
}

void SwapLabel::frame(qreal progress)
{
	setFixedHeight(std::max(0, static_cast<int>(std::lround(fromHeight_ + (toHeight_ - fromHeight_) * progress))));
	if (leaving_) {
		setOpacity(leaving_, 1.0 - progress);
		leaving_->move(0, slide_ ? static_cast<int>(std::lround(-kTravel * progress)) : 0);
	}
	if (shown_ && slide_) {
		setOpacity(shown_, progress);
		shown_->move(0, static_cast<int>(std::lround(kTravel * (1.0 - progress))));
	}
}

void SwapLabel::settle()
{
	delete leaving_.data();
	leaving_ = nullptr;
	if (shown_) {
		setOpacity(shown_, 1.0);
		shown_->move(0, 0);
	}
	setFixedHeight(heightFor(shown_));
}

void SwapLabel::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	if (event->size().width() == event->oldSize().width())
		return;
	// The dock was made wider or narrower: the words wrap again, and that is the person's own drag.
	if (leaving_)
		leaving_->resize(width(), heightFor(leaving_));
	if (shown_)
		shown_->resize(width(), heightFor(shown_));
	if (motion_->state() == QAbstractAnimation::Running)
		toHeight_ = heightFor(shown_);
	else
		setFixedHeight(heightFor(shown_));
}

} // namespace stormclip
