/*******************************************************************************
 * Copyright 2009-2016 Jörg Müller
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 ******************************************************************************/

#pragma once

/**
 * @file PlaybackCurve.h
 * @ingroup sequence
 * The PlaybackPoint structure and the local playback speed curve of a
 * SequenceEntry.
 */

#include "Audaspace.h"

#include <vector>

AUD_NAMESPACE_BEGIN

/**
 * This structure describes one control point of a local playback speed curve.
 * The curve time is measured in seconds relative to the begin of the
 * SequenceEntry, so time 0 is the first output sample of the entry. The rate
 * is the local playback speed: a rate of 2 consumes two source seconds per
 * scene second, a rate of 0.5 consumes half a source second per scene second.
 */
struct AUD_API PlaybackPoint
{
	/**
	 * The curve time in seconds relative to the entry begin.
	 * Must be finite, non negative and strictly increasing between points.
	 */
	double time;

	/**
	 * The local playback speed at this point.
	 * Must be finite and within [0.125, 8].
	 */
	double rate;
};

/**
 * @page playback_curve_page Playback Speed Curves
 *
 * A SequenceEntry can own a local playback speed curve that continuously
 * changes the mapping between scene time and source time. In contrast to the
 * animated pitch property, the curve is evaluated per output sample and never
 * quantizes speed changes to animation frames, so speed ramps are heard as
 * smooth ramps instead of steps.
 *
 * ## Time mapping
 *
 * Let R be the scene sample rate and n the zero based output frame index.
 * The scene time of output frame n is
 *
 *   t(n) = n / R.
 *
 * For an entry covering the half open scene interval [begin, end), the local
 * curve time at frame n is
 *
 *   u(n) = t(n) - begin.
 *
 * The source second that has to be played at that frame is the entry skip
 * plus the integral of the curve rate over the local time:
 *
 *   s(n) = skip + integral_0^u(n) rate(v) dv.
 *
 * The rate is linearly interpolated between control points and held at the
 * rate of the last control point after it. The skip is an absolute source
 * offset: it is neither part of the curve time nor re-evaluated per read call
 * or per animation frame. The source frame position used for resampling is
 *
 *   x(n) = s(n) * sourceRate,
 *
 * which keeps its fractional part. The two neighbouring source frames are
 * linearly interpolated; positions outside the physical source material read
 * as zero. Changing the curve never changes the entry's [begin, end) length,
 * so source material beyond what fits into the entry is simply not played and
 * a too short source is padded with silence.
 *
 * ## Compatibility with the pitch path
 *
 * The curve replaces the animated AP_PITCH mapping while it is installed and
 * the resampling happens directly with the linear rule above, independent of
 * the chosen ResampleQuality. Entries without a curve keep using the existing
 * ReadDevice pitch/resampler pipeline untouched, and clearing the curve of an
 * entry restores that path at the next read without moving the output cursor.
 * Curved entries are still combined with the ordinary mix by plain addition,
 * so multiple curved, curved and plain entries superimpose as before. The
 * curved branch is intended for entries with relative positioning, the
 * default panning and a fixed unit volume, matching the simple sequencing
 * configuration; entry muting is honored while 3D attributes and other device
 * bindings are not applied on this branch.
 */

AUD_NAMESPACE_END
