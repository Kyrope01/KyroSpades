/*
	Copyright (c) 2024 KyroSpades contributors

	This file is part of KyroSpades.

	KyroSpades is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	KyroSpades is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef NETFLOAT_H
#define NETFLOAT_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Values that arrive over the network are checked before they reach the
   simulation. The checks read the exponent bits directly instead of
   using isfinite(): the compiler is allowed to fold isfinite() to true
   when fast-math assumptions are enabled, which would turn every one of
   these guards into a no-op and let a hostile server's NaN straight into
   the camera, the physics and the damage markers. */

/* True when the float is neither NaN nor infinity. */
static inline bool net_finite_f32(float v) {
	uint32_t bits;
	memcpy(&bits, &v, sizeof(bits));
	return (bits & 0x7F800000u) != 0x7F800000u;
}

/* A coordinate off the wire has to be finite and inside a sane span.
   OpenSpades maps are 512x512x64, so this is far above any real value
   while still rejecting the huge magnitudes a hostile server could use. */
#define NET_MAX_COORD 65536.0F

static inline bool net_coord_f32(float v) {
	return net_finite_f32(v) && v > -NET_MAX_COORD && v < NET_MAX_COORD;
}

/* An orientation component is a direction cosine: finite and small. */
static inline bool net_axis_f32(float v) {
	return net_finite_f32(v) && v > -2.0F && v < 2.0F;
}

#endif
