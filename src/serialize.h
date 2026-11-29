/*
 * serialize.h
 *
 *  Copyright (C) Georg Martius - January 2013
 *   georg dot martius at web dot de
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  This file is part of vid.stab video stabilization library
 *
 *  vid.stab is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU Lesser General Public License as published
 *  by the Free Software Foundation; either version 2.1 of the License, or
 *  (at your option) any later version.
 *
 *  vid.stab is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public License
 *  along with vid.stab; see the file COPYING.LESSER.  If not, see
 *  <https://www.gnu.org/licenses/>.
 *
 */

#ifndef __SERIALIZE_H
#define __SERIALIZE_H

#define LIBVIDSTAB_FILE_FORMAT_VERSION 1

#include "transformtype.h"
#include "motiondetect.h"
#include "transform.h"
#include "vidstab_api.h"

/*
 * IMPORTANT - contract for all FILE* passed to the functions below:
 *
 * The stream MUST be opened in BINARY mode, i.e. fopen(path, "wb") for
 * writing and fopen(path, "rb") for reading.
 *
 * The default (BINARY_SERIALIZATION_MODE) transform file format contains
 * arbitrary binary data (int16/int32/double). On platforms that distinguish
 * text and binary streams (Windows/MSVCRT, but also OS/2, DOS, ...) a stream
 * opened in text mode mangles that data:
 *   - reading stops at the first 0x1A (Ctrl-Z) byte, which is interpreted as
 *     end-of-file. Such a byte occurs in practically every transform file
 *     (~0.15% of all bytes, mostly inside the double mantissas), so the file
 *     is silently truncated after a few frames and parsing fails with
 *     "Cannot parse localmotion!" - see issue #104.
 *   - 0x0A bytes are expanded to 0x0D 0x0A on writing, so the file is not
 *     portable to a reader that (correctly) uses a binary stream.
 * Note that on POSIX systems text and binary mode are identical, which is why
 * a caller that forgets the "b" only breaks on Windows.
 */

/// Vector of LocalMotions
typedef VSVector VSManyLocalMotions;
/// helper macro to access a localmotions vector in the VSVector of all Frames
#define VSMLMGet(manylocalmotions,index) \
    ((LocalMotions*)vs_vector_get(manylocalmotions,index))

/// guess the serialization mode of the local motions file
VS_API int vsGuessSerializationMode(FILE* f);

/// stores local motions to file
VS_API int vsStoreLocalmotions(FILE* f, const LocalMotions* lms, const int serializationMode);

/// restores local motions from file
VS_API LocalMotions vsRestoreLocalmotions(FILE* f, const int serializationMode);


/// writes the header to the file that is to be holding the local motions
VS_API int vsPrepareFile(const VSMotionDetect* td, FILE* f);

/// appends the given localmotions to the file
VS_API int vsWriteToFile(const VSMotionDetect* td, FILE* f, const LocalMotions* lms);

/// reads the header of the file and return the version number (used by readLocalmotionsFile)
VS_API int vsReadFileVersion(FILE* f, const int serializationMode);

/*
 * reads the next set of localmotions from the file, return VS_ERROR on error or
 * if nothing is read (used by readLocalmotionsFile)
 */
VS_API int vsReadFromFile(FILE* f, LocalMotions* lms, const int serializationMode);

/*
 * reads the entire file of localmotions, return VS_ERROR on error or if nothing is read
 *
 *  The format is as follows:
 *   The file must begin with 'VID.STAB version\n'
 *   Lines with # at the beginning are comments and will be ignored
 *   Data lines have the structure: Frame NUM (<LocalMotions>)
 *   where LocalMotions ::= List [(LM v.x v.y f.x f.y f.size contrast match),...]
 */
VS_API int vsReadLocalMotionsFile(FILE* f, VSManyLocalMotions* lms);

// read the transformations from the given file (Deprecated format)
VS_API int vsReadOldTransforms(const VSTransformData* td, FILE* f , VSTransformations* trans);

/*
 * Timed transform file format (text).
 *
 * The first line is exactly:
 *
 *     VID.STAB.TIMED 1 N
 *
 * where N is the number of records (N may be 0).  It is followed by exactly N
 * lines, one per sample, holding eight space-separated fields in this order:
 *
 *     PTS x y alpha zoom barrel rshutter extra
 *
 * PTS is an integer number of microseconds (int64_t), non-negative and
 * strictly increasing; the other seven fields are the members of VSTransform,
 * six doubles written with enough precision to round-trip exactly and the
 * integer 'extra' flag last.
 *
 * Unlike the legacy format above, this stream is text by definition, but the
 * FILE* contract is the same: open it with "wb"/"rb" so Windows does not
 * translate the line endings.
 */

/// writes a timestamped transform sequence (see format above); VS_ERROR on failure
VS_API int vsWriteTimedTransforms(FILE* f, const VSTransformations* trans);

/* reads a timestamped transform sequence into an empty, initialized
 * VSTransformations (vsTransformationsInit() and nothing else).  Any parse
 * failure (bad version, missing or extra lines, malformed numbers, PTS not
 * strictly increasing, ...) returns VS_ERROR and leaves the object empty, so
 * vsTransformationsCleanup() remains valid on it. */
VS_API int vsReadTimedTransforms(FILE* f, VSTransformations* trans);


#endif
