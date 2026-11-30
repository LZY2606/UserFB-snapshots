// Copyright 2021 The ebml-go authors.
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

// Command seek-reader demonstrates a re-seekable Matroska reading session.
//
// It builds a tiny two-track file in memory, seeks to tick 205 and reads one
// frame from each track in parallel, printing the track number, payload and
// timestamp of each frame.
package main

import (
	"bytes"
	"fmt"
	"os"
	"sync"

	"github.com/at-wat/ebml-go"
	"github.com/at-wat/ebml-go/mkvcore"
)

func buildFile() ([]byte, error) {
	type tracks struct {
		TrackEntry []mkvcore.TrackEntry
	}
	type cluster struct {
		Timecode    uint64
		SimpleBlock []ebml.Block
	}
	x := struct {
		Segment struct {
			Tracks  tracks
			Cluster []cluster
		}
	}{}
	x.Segment.Tracks = tracks{TrackEntry: []mkvcore.TrackEntry{
		{TrackNumber: 1, TrackType: 1, CodecID: "V_VP8"},
		{TrackNumber: 2, TrackType: 2, CodecID: "A_OPUS"},
	}}
	x.Segment.Cluster = []cluster{
		{
			Timecode: 100,
			SimpleBlock: []ebml.Block{
				{TrackNumber: 1, Keyframe: true, Data: [][]byte{[]byte("V0")}},
				{TrackNumber: 2, Timecode: -10, Data: [][]byte{[]byte("A0")}},
			},
		},
		{
			Timecode: 200,
			SimpleBlock: []ebml.Block{
				{TrackNumber: 1, Keyframe: true, Data: [][]byte{[]byte("V1")}},
				{TrackNumber: 2, Timecode: 10, Data: [][]byte{[]byte("A1")}},
			},
		},
	}
	var b bytes.Buffer
	if err := ebml.Marshal(&x, &b); err != nil {
		return nil, err
	}
	return b.Bytes(), nil
}

func main() {
	data, err := buildFile()
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	s, err := mkvcore.NewSeekableBlockReader(bytes.NewReader(data), 1<<20)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	defer s.Close()

	if err := s.Seek(205); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	tracks := s.Tracks()
	lines := make([]string, len(tracks))
	var wg sync.WaitGroup
	for i, r := range tracks {
		wg.Add(1)
		go func(i int, r mkvcore.BlockReadCloserWithTrackEntry) {
			defer wg.Done()
			b, _, ts, err := r.Read()
			if err != nil {
				fmt.Fprintln(os.Stderr, err)
				os.Exit(1)
			}
			lines[i] = fmt.Sprintf("%d %s %d", r.TrackEntry().TrackNumber, b, ts)
		}(i, r)
	}
	wg.Wait()
	for _, l := range lines {
		fmt.Println(l)
	}
}
