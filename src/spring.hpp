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

// The springs everything in the dock moves on.

#pragma once

#include <QtGlobal>

#include <cmath>

namespace stormclip {

constexpr int kSpringMs = 420;

/** A spring that is let go at 0 and comes to rest at 1. */
inline qreal springTo(qreal t, qreal damping, qreal frequency)
{
	if (t >= 1.0)
		return 1.0;
	const qreal value = 1.0 - std::exp(-damping * t) * std::cos(frequency * t);
	// The spring has not quite stopped at the end of its time: ease the last of it out so the end is exact.
	const qreal rest = 1.0 - std::exp(-damping) * std::cos(frequency);
	return value + (1.0 - rest) * t;
}

/** For a line of words: quick off the mark, a small overshoot, then still. */
inline qreal dockSpring(qreal t)
{
	return springTo(t, 7.0, 9.0);
}

/** For a whole part of a card, which carries everything below it: the same start, with next to no overshoot. */
inline qreal boxSpring(qreal t)
{
	return springTo(t, 9.0, 5.0);
}

} // namespace stormclip
