/*
 * Copyright (C) 2026 Bilibili. All Rights Reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Color configuration carried by AVC SPS video_signal_type (VUI) descriptors.
// The value numbering matches both H.264 (ITU-T H.264) and the ISO BMFF
// 'nclx' ColourInformationBox (ISO/IEC 14496-12), so the SPS values can be
// copied into the MP4 colr box without conversion.

// colour_primaries / transfer_characteristics / matrix_coefficients value 2
// means "unspecified" in both specifications.
export const COLOR_UNSPECIFIED = 2;

// Normalize one SPSParser `color` descriptor into the tuple used for
// comparison and for the nclx box.
// Returns null when that SPS does not declare a video signal at all
// (video_signal_type_present_flag == 0).
export function normalizeSpsColor(color) {
    if (color == null || color.videoSignalPresent !== true) {
        return null;
    }

    return {
        primaries: (typeof color.primaries === 'number') ? color.primaries : COLOR_UNSPECIFIED,
        transfer: (typeof color.transfer === 'number') ? color.transfer : COLOR_UNSPECIFIED,
        matrix: (typeof color.matrix === 'number') ? color.matrix : COLOR_UNSPECIFIED,
        // video_full_range_flag: 1 means full range, 0 means limited range.
        fullRange: color.fullRange === true ? 1 : 0
    };
}

export function colorConfigKey(color) {
    return color.primaries + ',' + color.transfer + ',' + color.matrix + ',' + color.fullRange;
}

export function isSameColorConfig(a, b) {
    if (a == null || b == null) {
        return a === b;
    }
    if (a.conflict === true || b.conflict === true) {
        return a.conflict === true && b.conflict === true;
    }
    return colorConfigKey(a) === colorConfigKey(b);
}

// Aggregate the color descriptors of every NON-EMPTY SPS in one avcC.
//
// Returns one of:
//   null
//       Every SPS leaves video signal undeclared. The legacy behaviour is
//       preserved: no colr box is emitted and colour is not guessed from
//       resolution.
//   { conflict: true }
//       The candidate configuration is ambiguous: SPSs disagree on the
//       primaries / transfer / matrix / range tuple, or some SPSs declare a
//       video signal while others do not. The caller must reject this
//       candidate and keep the previously active configuration.
//   { primaries, transfer, matrix, fullRange }
//       All SPSs unanimously declare the same tuple. An explicit video
//       signal without colour_description_present is compared as the three
//       unspecified values (2, 2, 2) together with the explicit range.
export function resolveColorConfiguration(spsColors) {
    let declaredCount = 0;
    let key = null;
    let resolved = null;

    for (let i = 0; i < spsColors.length; i++) {
        let tuple = normalizeSpsColor(spsColors[i]);
        if (tuple === null) {
            continue;
        }
        declaredCount++;
        let tupleKey = colorConfigKey(tuple);
        if (key === null) {
            key = tupleKey;
            resolved = tuple;
        } else if (key !== tupleKey) {
            return {conflict: true};
        }
    }

    if (declaredCount === 0) {
        return null;
    }

    // Mixing undeclared SPSs with explicitly declared ones is a conflict.
    if (declaredCount !== spsColors.length) {
        return {conflict: true};
    }

    return {
        primaries: resolved.primaries,
        transfer: resolved.transfer,
        matrix: resolved.matrix,
        fullRange: resolved.fullRange
    };
}
