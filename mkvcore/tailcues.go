// Copyright 2026 The ebml-go authors.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package mkvcore

import (
	"io"

	"github.com/at-wat/ebml-go"
)

// tailCueTrackPosition is the tail-index form of a CueTrackPositions entry.
// CueRelativePosition points at the first keyframe block of the Cluster,
// measured from the start of the Cluster contents.
type tailCueTrackPosition struct {
	CueTrack            uint64 `ebml:"CueTrack"`
	CueClusterPosition  uint64 `ebml:"CueClusterPosition"`
	CueRelativePosition uint64 `ebml:"CueRelativePosition"`
}

type tailCuePoint struct {
	CueTime           uint64                 `ebml:"CueTime"`
	CueTrackPositions []tailCueTrackPosition `ebml:"CueTrackPositions"`
}

type tailCueSet struct {
	CuePoint []tailCuePoint `ebml:"CuePoint"`
}

// tailCueEntry tracks a Cluster cue while recording. indexed reports whether a
// keyframe block has been seen in the Cluster; Clusters without one are not
// emitted into the index.
type tailCueEntry struct {
	point   tailCuePoint
	indexed bool
}

// writeTailCues appends the Cues element built from the recorded entries.
// It never seeks; the element is written at the current end of the stream.
// Nothing is written when no Cluster contains an indexable block.
func writeTailCues(w io.Writer, entries []tailCueEntry, opts []ebml.MarshalOption) error {
	var points []tailCuePoint
	for _, e := range entries {
		if e.indexed {
			points = append(points, e.point)
		}
	}
	if len(points) == 0 {
		return nil
	}
	data := struct {
		Cues tailCueSet `ebml:"Cues"`
	}{
		Cues: tailCueSet{CuePoint: points},
	}
	return ebml.Marshal(&data, w, opts...)
}
