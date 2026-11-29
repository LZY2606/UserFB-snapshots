// Command aligned cuts two non-adjacent absolute-time ranges out of a
// video playlist and a commentary playlist whose segment lengths
// differ, and prints the assembled highlight playlists.
package main

import (
	"fmt"
	"log"
	"strings"
	"time"

	m3u8 "github.com/grafov/m3u8"
)

// Video track: four segments of two seconds each, anchored on the
// second segment.
const video = `#EXTM3U
#EXT-X-VERSION:3
#EXT-X-TARGETDURATION:2
#EXT-X-MEDIA-SEQUENCE:0
#EXTINF:2.0,opening
video-0.ts
#EXT-X-PROGRAM-DATE-TIME:2026-01-01T12:00:02Z
#EXTINF:2.0,buildup
video-1.ts
#EXTINF:2.0,climax
video-2.ts
#EXTINF:2.0,credits
video-3.ts
#EXT-X-ENDLIST
`

// Commentary track: eight segments of one second each, anchored in
// the middle of the window.
const commentary = `#EXTM3U
#EXT-X-VERSION:3
#EXT-X-TARGETDURATION:1
#EXT-X-MEDIA-SEQUENCE:0
#EXTINF:1.0,
voice-0.ts
#EXTINF:1.0,
voice-1.ts
#EXTINF:1.0,
voice-2.ts
#EXTINF:1.0,
voice-3.ts
#EXT-X-PROGRAM-DATE-TIME:2026-01-01T12:00:04Z
#EXTINF:1.0,
voice-4.ts
#EXTINF:1.0,
voice-5.ts
#EXTINF:1.0,
voice-6.ts
#EXTINF:1.0,
voice-7.ts
#EXT-X-ENDLIST
`

func decode(name, raw string) *m3u8.MediaPlaylist {
	p, err := m3u8.NewMediaPlaylist(0, 8)
	if err != nil {
		log.Fatalf("%s: %v", name, err)
	}
	if err := p.DecodeFrom(strings.NewReader(raw), true); err != nil {
		log.Fatalf("%s: %v", name, err)
	}
	return p
}

func main() {
	inputs := map[string]*m3u8.MediaPlaylist{
		"video":      decode("video", video),
		"commentary": decode("commentary", commentary),
	}
	base := time.Date(2026, 1, 1, 12, 0, 0, 0, time.UTC)
	cuts := []m3u8.WallRange{
		// Two non-adjacent ranges on the shared wall clock.
		{Start: base.Add(2 * time.Second), End: base.Add(4 * time.Second)},
		{Start: base.Add(6 * time.Second), End: base.Add(8 * time.Second)},
	}
	origin := time.Date(2026, 2, 1, 20, 0, 0, 0, time.UTC)
	highlights, err := m3u8.AssembleAligned(inputs, cuts, origin)
	if err != nil {
		log.Fatalf("assemble: %v", err)
	}
	for _, name := range []string{"video", "commentary"} {
		fmt.Printf("=== %s highlight ===\n%s", name, highlights[name].Encode())
	}
}
