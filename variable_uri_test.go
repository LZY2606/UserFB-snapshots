package m3u8

/*
 Regression test for EXT-X-DEFINE variable declarations and expansion
 of variable references in URI templates of master and media playlists.
*/

import (
	"bytes"
	"strings"
	"testing"

	"github.com/grafov/m3u8/task_support/taskcheck"
)

const variableMasterSource = `#EXTM3U
#EXT-X-VERSION:6
#EXT-X-DEFINE:NAME="cdn",VALUE="cdn1.example.com"
#EXT-X-DEFINE:NAME="base",VALUE="vod%20live"
#EXT-X-DEFINE:QUERYPARAM="session"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="English",DEFAULT=YES,URI="https://{$cdn}/{$base}/audio/{$session}/prog.m3u8"
#EXT-X-STREAM-INF:BANDWIDTH=1280000,AUDIO="aud"
https://{$cdn}/{$base}/video/{$session}/prog.m3u8
#EXT-X-I-FRAME-STREAM-INF:BANDWIDTH=86000,URI="https://{$cdn}/{$base}/iframe/{$session}/iframes.m3u8"
`

const variableMediaSource = `#EXTM3U
#EXT-X-VERSION:6
#EXT-X-DEFINE:IMPORT="cdn"
#EXT-X-DEFINE:QUERYPARAM="session"
#EXT-X-TARGETDURATION:6
#EXT-X-MEDIA-SEQUENCE:100
#EXT-X-MAP:URI="https://{$cdn}/init/{$session}/init-a.mp4"
#EXT-X-KEY:METHOD=AES-128,URI="https://{$cdn}/keys/{$session}/key-a.bin"
#EXTINF:6.0,
{$session}/seg-100.ts
#EXT-X-MAP:URI="https://{$cdn}/init/{$session}/init-b.mp4"
#EXT-X-KEY:METHOD=AES-128,URI="https://{$cdn}/keys/{$session}/key-b.bin"
#EXTINF:6.0,
{$session}/seg-101.ts
#EXT-X-ENDLIST
`

func decodeMaster(c *taskcheck.C, source string) *MasterPlaylist {
	playlist, listType, err := Decode(*bytes.NewBufferString(source), true)
	c.Check(err == nil, "master playlist decode failed: %v", err)
	c.Check(listType == MASTER, "expected MASTER playlist, got %v", listType)
	master, ok := playlist.(*MasterPlaylist)
	c.Check(ok, "decoded playlist is not a *MasterPlaylist")
	return master
}

func decodeMedia(c *taskcheck.C, source string) *MediaPlaylist {
	playlist, listType, err := Decode(*bytes.NewBufferString(source), true)
	c.Check(err == nil, "media playlist decode failed: %v", err)
	c.Check(listType == MEDIA, "expected MEDIA playlist, got %v", listType)
	media, ok := playlist.(*MediaPlaylist)
	c.Check(ok, "decoded playlist is not a *MediaPlaylist")
	return media
}

func TestVariableURI(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Session A: decode the master playlist and resolve it with the
		// address it was requested from.
		masterA := decodeMaster(c, variableMasterSource)

		c.Check(len(masterA.Defines) == 3, "master should declare 3 variables, got %d", len(masterA.Defines))
		if len(masterA.Defines) == 3 {
			c.Check(masterA.Defines[0].Kind == DefineValue && masterA.Defines[0].Name == "cdn" && masterA.Defines[0].Value == "cdn1.example.com",
				"unexpected first define: %+v", masterA.Defines[0])
			c.Check(masterA.Defines[1].Kind == DefineValue && masterA.Defines[1].Name == "base" && masterA.Defines[1].Value == "vod%20live",
				"unexpected second define: %+v", masterA.Defines[1])
			c.Check(masterA.Defines[2].Kind == DefineQueryParam && masterA.Defines[2].Name == "session",
				"unexpected third define: %+v", masterA.Defines[2])
		}
		c.Check(len(masterA.Variants) == 2, "master should have 2 variants, got %d", len(masterA.Variants))
		c.Check(masterA.Variants[0].URI == "https://{$cdn}/{$base}/video/{$session}/prog.m3u8",
			"variant URI template changed: %q", masterA.Variants[0].URI)

		err := masterA.ResolveVariables("https://origin.example.com/master.m3u8?session=alpha")
		c.Check(err == nil, "master ResolveVariables failed: %v", err)
		c.Check(masterA.Variants[0].ResolvedURI == "https://cdn1.example.com/vod%20live/video/alpha/prog.m3u8",
			"unexpected resolved variant URI: %q", masterA.Variants[0].ResolvedURI)
		c.Check(masterA.Variants[1].ResolvedURI == "https://cdn1.example.com/vod%20live/iframe/alpha/iframes.m3u8",
			"unexpected resolved I-frame variant URI: %q", masterA.Variants[1].ResolvedURI)
		c.Check(strings.Contains(masterA.Variants[0].ResolvedURI, "vod%20live"),
			"percent-encoded path was re-encoded: %q", masterA.Variants[0].ResolvedURI)
		if len(masterA.Variants[0].Alternatives) > 0 {
			c.Check(masterA.Variants[0].Alternatives[0].ResolvedURI == "https://cdn1.example.com/vod%20live/audio/alpha/prog.m3u8",
				"unexpected resolved alternative URI: %q", masterA.Variants[0].Alternatives[0].ResolvedURI)
		} else {
			c.Check(false, "variant should have at least 1 alternative, got %d", len(masterA.Variants[0].Alternatives))
		}
		// The raw templates stay in the model next to the resolved URIs.
		c.Check(masterA.Variants[0].URI == "https://{$cdn}/{$base}/video/{$session}/prog.m3u8",
			"variant URI template not preserved: %q", masterA.Variants[0].URI)

		// Encode the master and read it back: declarations and templates
		// must survive the round trip.
		encodedMaster := masterA.Encode().String()
		c.Check(strings.Contains(encodedMaster, "#EXT-X-DEFINE:NAME=\"cdn\",VALUE=\"cdn1.example.com\""),
			"encoded master lost NAME/VALUE define:\n%s", encodedMaster)
		c.Check(strings.Contains(encodedMaster, "#EXT-X-DEFINE:QUERYPARAM=\"session\""),
			"encoded master lost QUERYPARAM define:\n%s", encodedMaster)
		c.Check(strings.Contains(encodedMaster, "https://{$cdn}/{$base}/video/{$session}/prog.m3u8"),
			"encoded master lost URI template:\n%s", encodedMaster)

		// Session B: the same master template read back from the encoded
		// form, requested with another query parameter.
		masterB := decodeMaster(c, encodedMaster)
		c.Check(len(masterB.Defines) == 3, "re-read master should declare 3 variables, got %d", len(masterB.Defines))
		err = masterB.ResolveVariables("https://origin.example.com/master.m3u8?session=beta")
		c.Check(err == nil, "re-read master ResolveVariables failed: %v", err)
		c.Check(masterB.Variants[0].ResolvedURI == "https://cdn1.example.com/vod%20live/video/beta/prog.m3u8",
			"session B variant URI mismatch: %q", masterB.Variants[0].ResolvedURI)

		// Session A: first program media playlist, same template path as
		// session B but expanded with its own master and request address.
		mediaA := decodeMedia(c, variableMediaSource)
		c.Check(len(mediaA.Defines) == 2, "media should declare 2 variables, got %d", len(mediaA.Defines))
		if len(mediaA.Defines) == 2 {
			c.Check(mediaA.Defines[0].Kind == DefineImport && mediaA.Defines[0].Name == "cdn",
				"unexpected media import define: %+v", mediaA.Defines[0])
			c.Check(mediaA.Defines[1].Kind == DefineQueryParam && mediaA.Defines[1].Name == "session",
				"unexpected media queryparam define: %+v", mediaA.Defines[1])
		}
		c.Check(mediaA.Count() == 2, "media should have 2 segments, got %d", mediaA.Count())

		err = mediaA.ResolveVariables("https://cdn1.example.com/vod%20live/video/alpha/prog.m3u8?session=alpha", masterA)
		c.Check(err == nil, "media ResolveVariables failed: %v", err)
		segsA := mediaA.GetAllSegments()
		c.Check(len(segsA) == 2, "expected 2 segments, got %d", len(segsA))
		if len(segsA) == 2 {
			// Relative template stays relative, base is not lost.
			c.Check(segsA[0].ResolvedURI == "alpha/seg-100.ts",
				"unexpected resolved segment URI: %q", segsA[0].ResolvedURI)
			c.Check(segsA[1].ResolvedURI == "alpha/seg-101.ts",
				"unexpected resolved segment URI: %q", segsA[1].ResolvedURI)
			// EXT-X-MAP and EXT-X-KEY assigned to adjacent different segments.
			c.Check(segsA[0].Map != nil && segsA[0].Map.ResolvedURI == "https://cdn1.example.com/init/alpha/init-a.mp4",
				"unexpected segment 100 map: %+v", segsA[0].Map)
			c.Check(segsA[1].Map != nil && segsA[1].Map.ResolvedURI == "https://cdn1.example.com/init/alpha/init-b.mp4",
				"unexpected segment 101 map: %+v", segsA[1].Map)
			c.Check(segsA[0].Key != nil && segsA[0].Key.ResolvedURI == "https://cdn1.example.com/keys/alpha/key-a.bin",
				"unexpected segment 100 key: %+v", segsA[0].Key)
			c.Check(segsA[1].Key != nil && segsA[1].Key.ResolvedURI == "https://cdn1.example.com/keys/alpha/key-b.bin",
				"unexpected segment 101 key: %+v", segsA[1].Key)
			// Raw templates are still available in the model.
			c.Check(segsA[0].URI == "{$session}/seg-100.ts", "segment URI template not preserved: %q", segsA[0].URI)
			c.Check(segsA[1].Key != nil && segsA[1].Key.URI == "https://{$cdn}/keys/{$session}/key-b.bin",
				"segment key URI template not preserved: %q", segsA[1].Key.URI)
		}
		c.Check(mediaA.Map != nil && mediaA.Map.ResolvedURI == "https://cdn1.example.com/init/alpha/init-a.mp4",
			"unexpected default map: %+v", mediaA.Map)
		c.Check(mediaA.Key != nil && mediaA.Key.ResolvedURI == "https://cdn1.example.com/keys/alpha/key-a.bin",
			"unexpected default key: %+v", mediaA.Key)

		// Encode the media playlist and read it back: declarations and
		// templates must survive the round trip.
		encodedMedia := mediaA.Encode().String()
		c.Check(strings.Contains(encodedMedia, "#EXT-X-DEFINE:IMPORT=\"cdn\""),
			"encoded media lost IMPORT define:\n%s", encodedMedia)
		c.Check(strings.Contains(encodedMedia, "#EXT-X-DEFINE:QUERYPARAM=\"session\""),
			"encoded media lost QUERYPARAM define:\n%s", encodedMedia)
		c.Check(strings.Contains(encodedMedia, "{$session}/seg-100.ts"),
			"encoded media lost segment URI template:\n%s", encodedMedia)
		c.Check(strings.Contains(encodedMedia, "https://{$cdn}/keys/{$session}/key-b.bin"),
			"encoded media lost key URI template:\n%s", encodedMedia)

		// Session B: second program gets the same template from the same
		// path (here via the re-encoded playlist) but expands it with its
		// own master and request address.
		mediaB := decodeMedia(c, encodedMedia)
		c.Check(len(mediaB.Defines) == 2, "re-read media should declare 2 variables, got %d", len(mediaB.Defines))
		err = mediaB.ResolveVariables("https://cdn1.example.com/vod%20live/video/beta/prog.m3u8?session=beta", masterB)
		c.Check(err == nil, "session B media ResolveVariables failed: %v", err)
		segsB := mediaB.GetAllSegments()
		c.Check(len(segsB) == 2, "expected 2 segments in session B playlist, got %d", len(segsB))
		if len(segsB) == 2 {
			c.Check(segsB[0].ResolvedURI == "beta/seg-100.ts",
				"session B segment URI mismatch: %q", segsB[0].ResolvedURI)
			c.Check(segsB[1].Key != nil && segsB[1].Key.ResolvedURI == "https://cdn1.example.com/keys/beta/key-b.bin",
				"session B segment key mismatch: %+v", segsB[1].Key)
		}
		c.Check(mediaB.Map != nil && mediaB.Map.ResolvedURI == "https://cdn1.example.com/init/beta/init-a.mp4",
			"session B default map mismatch: %+v", mediaB.Map)
		// The two sessions expanded the same template into different paths.
		if len(segsA) == 2 && len(segsB) == 2 {
			c.Check(segsA[1].Key.ResolvedURI != segsB[1].Key.ResolvedURI,
				"sessions should expand to different key paths, both are %q", segsB[1].Key.ResolvedURI)
		}

		// Substitution is a single textual pass: a value that looks like
		// a variable reference is not expanded again.
		noRecursion := decodeMaster(c, `#EXTM3U
#EXT-X-DEFINE:NAME="inner",VALUE="{$outer}"
#EXT-X-DEFINE:NAME="outer",VALUE="real"
#EXT-X-STREAM-INF:BANDWIDTH=100
https://example.com/{$inner}/prog.m3u8
`)
		err = noRecursion.ResolveVariables("https://example.com/master.m3u8")
		c.Check(err == nil, "no-recursion master ResolveVariables failed: %v", err)
		c.Check(noRecursion.Variants[0].ResolvedURI == "https://example.com/{$outer}/prog.m3u8",
			"substituted value was expanded recursively: %q", noRecursion.Variants[0].ResolvedURI)

		// An empty query parameter value is accepted and is different
		// from a missing parameter.
		emptySession := decodeMaster(c, variableMasterSource)
		err = emptySession.ResolveVariables("https://origin.example.com/master.m3u8?session=")
		c.Check(err == nil, "empty session parameter should be accepted: %v", err)
		c.Check(emptySession.Variants[0].ResolvedURI == "https://cdn1.example.com/vod%20live/video//prog.m3u8",
			"empty session parameter not substituted: %q", emptySession.Variants[0].ResolvedURI)

		missingSession := decodeMaster(c, variableMasterSource)
		err = missingSession.ResolveVariables("https://origin.example.com/master.m3u8")
		c.Check(err != nil && strings.Contains(err.Error(), "EXT-X-DEFINE") && strings.Contains(err.Error(), "session"),
			"missing session parameter should report EXT-X-DEFINE error, got: %v", err)

		multiSession := decodeMaster(c, variableMasterSource)
		err = multiSession.ResolveVariables("https://origin.example.com/master.m3u8?session=a&session=b")
		c.Check(err != nil && strings.Contains(err.Error(), "session"),
			"multiple session parameters should be rejected, got: %v", err)

		// Duplicate declaration in one playlist scope.
		duplicate := decodeMaster(c, `#EXTM3U
#EXT-X-DEFINE:NAME="cdn",VALUE="one.example.com"
#EXT-X-DEFINE:NAME="cdn",VALUE="two.example.com"
#EXT-X-STREAM-INF:BANDWIDTH=100
https://{$cdn}/prog.m3u8
`)
		err = duplicate.ResolveVariables("https://example.com/master.m3u8")
		c.Check(err != nil && strings.Contains(err.Error(), "EXT-X-DEFINE") && strings.Contains(err.Error(), "cdn"),
			"duplicate declaration should report EXT-X-DEFINE error, got: %v", err)

		// IMPORT without a master playlist, and IMPORT of a variable the
		// master playlist does not define.
		noMaster := decodeMedia(c, variableMediaSource)
		err = noMaster.ResolveVariables("https://example.com/prog.m3u8?session=x", nil)
		c.Check(err != nil && strings.Contains(err.Error(), "IMPORT") && strings.Contains(err.Error(), "cdn"),
			"IMPORT without master should report an error, got: %v", err)

		bareMaster := decodeMaster(c, `#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=100
https://example.com/prog.m3u8
`)
		missingImport := decodeMedia(c, variableMediaSource)
		err = missingImport.ResolveVariables("https://example.com/prog.m3u8?session=x", bareMaster)
		c.Check(err != nil && strings.Contains(err.Error(), "IMPORT") && strings.Contains(err.Error(), "cdn"),
			"IMPORT of undefined variable should report an error, got: %v", err)

		// Unknown variable in a segment URI: the error names the segment,
		// the model and the URIs resolved before the failure stay usable.
		unknown := decodeMedia(c, `#EXTM3U
#EXT-X-TARGETDURATION:6
#EXT-X-MEDIA-SEQUENCE:7
#EXTINF:6.0,
seg-7.ts
#EXTINF:6.0,
{$unknown}/seg-8.ts
#EXT-X-ENDLIST
`)
		err = unknown.ResolveVariables("https://example.com/prog.m3u8", nil)
		c.Check(err != nil && strings.Contains(err.Error(), "segment 8") && strings.Contains(err.Error(), "unknown"),
			"unknown variable should report the segment location, got: %v", err)
		unknownSegs := unknown.GetAllSegments()
		c.Check(len(unknownSegs) == 2 && unknownSegs[0].ResolvedURI == "seg-7.ts",
			"URI resolved before the failure should stay usable: %+v", unknownSegs)
		c.Check(len(unknownSegs) == 2 && unknownSegs[1].URI == "{$unknown}/seg-8.ts",
			"raw template of the failed segment should stay in the model: %q", unknownSegs[1].URI)
	})
}
