/*
Variable URI (EXT-X-DEFINE) tests.

Copyright 2013-2019 The Project Developers.
See the AUTHORS and LICENSE files at the top-level directory of this distribution
and at https://github.com/grafov/m3u8/

ॐ तारे तुत्तारे तुरे स्व
*/
package m3u8

import (
	"bytes"
	"strings"
	"testing"

	"github.com/grafov/m3u8/task_support/taskcheck"
)

const masterWithDefines = `#EXTM3U
#EXT-X-VERSION:8
#EXT-X-DEFINE:NAME="cdn",VALUE="cdn-a"
#EXT-X-DEFINE:QUERYPARAM=token
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="main",DEFAULT=YES,URI="audio/{$cdn}/audio.m3u8?token={$token}"
#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO="aud",CODECS="avc1.4d401f"
video/{$cdn}/index.m3u8?token={$token}
#EXT-X-I-FRAME-STREAM-INF:BANDWIDTH=100000,URI="iframe/{$cdn}/iframe.m3u8?token={$token}"
`

// Two EXT-X-KEY and two EXT-X-MAP tags attached to adjacent segments,
// percent encoded segment paths and one plain segment without variables.
const videoPlaylistWithDefines = `#EXTM3U
#EXT-X-VERSION:8
#EXT-X-DEFINE:IMPORT="cdn"
#EXT-X-DEFINE:QUERYPARAM=token
#EXT-X-MAP:URI="init/{$cdn}/map.mp4"
#EXT-X-KEY:METHOD=AES-128,URI="keys/{$cdn}/key1.bin?token={$token}"
#EXTINF:4.000,chapter {$title}
seg/{$cdn}/seg%2Fone.ts?token={$token}
#EXT-X-KEY:METHOD=AES-128,URI="keys/{$cdn}/key2.bin?token={$token}"
#EXT-X-MAP:URI="init/{$cdn}/map2.mp4"
#EXTINF:4.000,
seg/{$cdn}/seg%2Ftwo.ts?token={$token}
#EXTINF:4.000,
seg/cdn-a/seg3.ts
#EXT-X-ENDLIST
`

const audioPlaylistWithDefines = `#EXTM3U
#EXT-X-VERSION:8
#EXT-X-DEFINE:IMPORT="cdn"
#EXT-X-DEFINE:QUERYPARAM=token
#EXT-X-MAP:URI="ainit/{$cdn}/amap.mp4"
#EXTINF:5.000,audio {$title}
audio/{$cdn}/a1.aac?token={$token}
#EXT-X-ENDLIST
`

func decodePlaylist(c *taskcheck.C, label, text string) (Playlist, ListType) {
	var buf bytes.Buffer
	buf.WriteString(text)
	p, listType, err := Decode(buf, true)
	c.Check(err == nil, "%s: decode failed: %v", label, err)
	return p, listType
}

func roundTrip(c *taskcheck.C, label string, p Playlist) Playlist {
	encoded := p.Encode().String()
	var buf bytes.Buffer
	buf.WriteString(encoded)
	next, _, err := Decode(buf, true)
	c.Check(err == nil, "%s: decode after Encode failed: %v", label, err)
	return next
}

// findAlternative returns the alternative rendition carrying tpl, since
// the library attaches alternatives to several variants.
func findAlternative(variants []*Variant, tpl string) *Alternative {
	for _, v := range variants {
		for _, alt := range v.Alternatives {
			if alt.URITpl == tpl {
				return alt
			}
		}
	}
	return nil
}

func TestVariableURI(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- master: parse, save and parse again via public Decode/Encode ----
		rawMaster, listType := decodePlaylist(c, "master", masterWithDefines)
		c.Check(listType == MASTER, "master playlist detected as MASTER, got %d", listType)
		master := rawMaster.(*MasterPlaylist)

		c.Check(master.Scope != nil && len(master.Scope.Defines) == 2,
			"master keeps both EXT-X-DEFINE tags, got %+v", master.Scope)
		c.Check(master.Scope.Defines[0].Name == "cdn" && master.Scope.Defines[0].Value == "cdn-a",
			"master NAME/VALUE define preserved: %+v", master.Scope.Defines[0])
		c.Check(master.Scope.Defines[1].QueryParam == "token",
			"master QUERYPARAM define preserved: %+v", master.Scope.Defines[1])

		c.Check(len(master.Variants) == 2, "master has variant and i-frame variant")
		var stream, iframe *Variant
		for _, v := range master.Variants {
			if v.Iframe {
				iframe = v
			} else {
				stream = v
			}
		}
		c.Check(stream != nil && stream.URITpl == "video/{$cdn}/index.m3u8?token={$token}",
			"variant raw template stored: %+v", stream)
		c.Check(iframe != nil && iframe.URITpl == "iframe/{$cdn}/iframe.m3u8?token={$token}",
			"i-frame raw template stored: %+v", iframe)
		alt := findAlternative(master.Variants, "audio/{$cdn}/audio.m3u8?token={$token}")
		c.Check(alt != nil, "alternative rendition parsed and attached")
		if alt != nil {
			c.Check(alt.URITpl == "audio/{$cdn}/audio.m3u8?token={$token}",
				"alternative raw template stored: %+v", alt)
			c.Check(alt.Name == "main", "alternative NAME attribute is not treated as a URI")
		}

		encodedMaster := master.Encode().String()
		c.Check(strings.Contains(encodedMaster, `#EXT-X-DEFINE:NAME="cdn",VALUE="cdn-a"`),
			"encoded master keeps NAME/VALUE define:\n%s", encodedMaster)
		c.Check(strings.Contains(encodedMaster, "#EXT-X-DEFINE:QUERYPARAM=token"),
			"encoded master keeps QUERYPARAM define:\n%s", encodedMaster)
		c.Check(strings.Contains(encodedMaster, "video/{$cdn}/index.m3u8?token={$token}"),
			"encoded master keeps the variant template:\n%s", encodedMaster)
		c.Check(strings.Contains(encodedMaster, "iframe/{$cdn}/iframe.m3u8?token={$token}"),
			"encoded master keeps the i-frame template:\n%s", encodedMaster)
		c.Check(strings.Contains(encodedMaster, "audio/{$cdn}/audio.m3u8?token={$token}"),
			"encoded master keeps the alternative template:\n%s", encodedMaster)

		reMaster := roundTrip(c, "master", master).(*MasterPlaylist)
		c.Check(len(reMaster.Scope.Defines) == 2, "re-decoded master keeps defines")
		c.Check(reMaster.Scope.Defines[0].Name == "cdn" && reMaster.Scope.Defines[1].QueryParam == "token",
			"re-decoded master define forms preserved")

		// ---- media playlists: parse, save and parse again ----
		rawVideo, videoType := decodePlaylist(c, "video", videoPlaylistWithDefines)
		c.Check(videoType == MEDIA, "video playlist detected as MEDIA")
		video := rawVideo.(*MediaPlaylist)
		videoSegs := video.GetAllSegments()
		c.Check(len(videoSegs) == 3, "video playlist has three segments")

		c.Check(video.Scope != nil && len(video.Scope.Defines) == 2,
			"media keeps IMPORT and QUERYPARAM defines: %+v", video.Scope)
		c.Check(video.Scope.Defines[0].Import == "cdn",
			"IMPORT define preserved: %+v", video.Scope.Defines[0])
		c.Check(video.Scope.Defines[1].QueryParam == "token",
			"media QUERYPARAM define preserved: %+v", video.Scope.Defines[1])

		// MAP and KEY allocated to adjacent different segments at model level.
		c.Check(video.Map != nil && video.Map.URITpl == "init/{$cdn}/map.mp4",
			"default MAP template stored: %+v", video.Map)
		c.Check(videoSegs[0].Map != nil && videoSegs[0].Map.URITpl == "init/{$cdn}/map.mp4",
			"segment 1 carries the first MAP")
		c.Check(videoSegs[1].Map != nil && videoSegs[1].Map.URITpl == "init/{$cdn}/map2.mp4",
			"segment 2 carries a different MAP: %+v", videoSegs[1].Map)
		c.Check(videoSegs[0].Key != nil && videoSegs[0].Key.URITpl == "keys/{$cdn}/key1.bin?token={$token}",
			"segment 1 carries key1: %+v", videoSegs[0].Key)
		c.Check(videoSegs[1].Key != nil && videoSegs[1].Key.URITpl == "keys/{$cdn}/key2.bin?token={$token}",
			"segment 2 carries adjacent different key2: %+v", videoSegs[1].Key)
		c.Check(videoSegs[0].URITpl == "seg/{$cdn}/seg%2Fone.ts?token={$token}",
			"segment 1 raw template stored")
		c.Check(videoSegs[1].URITpl == "seg/{$cdn}/seg%2Ftwo.ts?token={$token}",
			"segment 2 raw template stored")
		c.Check(videoSegs[2].URITpl == "", "plain segment keeps no template")
		c.Check(videoSegs[0].Title == "chapter {$title}",
			"EXTINF title is not substituted: %q", videoSegs[0].Title)

		encodedVideo := video.Encode().String()
		c.Check(strings.Contains(encodedVideo, `#EXT-X-DEFINE:IMPORT="cdn"`),
			"encoded media keeps IMPORT define:\n%s", encodedVideo)
		c.Check(strings.Contains(encodedVideo, "#EXT-X-DEFINE:QUERYPARAM=token"),
			"encoded media keeps QUERYPARAM define:\n%s", encodedVideo)
		c.Check(strings.Contains(encodedVideo, "init/{$cdn}/map.mp4"),
			"encoded media keeps MAP template:\n%s", encodedVideo)
		c.Check(strings.Contains(encodedVideo, "keys/{$cdn}/key2.bin?token={$token}"),
			"encoded media keeps adjacent KEY template:\n%s", encodedVideo)
		c.Check(strings.Contains(encodedVideo, "seg/{$cdn}/seg%2Fone.ts?token={$token}"),
			"encoded media keeps segment template and percent encoding:\n%s", encodedVideo)
		c.Check(strings.Contains(encodedVideo, "chapter {$title}"),
			"encoded media keeps the untouched EXTINF title:\n%s", encodedVideo)

		reVideo := roundTrip(c, "video", video).(*MediaPlaylist)
		c.Check(len(reVideo.Scope.Defines) == 2 && reVideo.Scope.Defines[0].Import == "cdn",
			"re-decoded media keeps IMPORT define")
		reVideoSegs := reVideo.GetAllSegments()
		c.Check(reVideoSegs[1].Key != nil && reVideoSegs[1].Key.URITpl == "keys/{$cdn}/key2.bin?token={$token}",
			"re-decoded adjacent KEY template survives round trip: %+v", reVideoSegs[1].Key)
		c.Check(reVideo.Map != nil && reVideo.Map.URITpl == "init/{$cdn}/map.mp4",
			"re-decoded default MAP template survives round trip")
		c.Check(reVideoSegs[0].URITpl == "seg/{$cdn}/seg%2Fone.ts?token={$token}",
			"re-decoded segment template survives round trip")

		rawAudio, audioType := decodePlaylist(c, "audio", audioPlaylistWithDefines)
		c.Check(audioType == MEDIA, "audio playlist detected as MEDIA")
		audio := rawAudio.(*MediaPlaylist)
		reAudio := roundTrip(c, "audio", audio).(*MediaPlaylist)
		c.Check(reAudio.GetAllSegments()[0].URITpl == "audio/{$cdn}/a1.aac?token={$token}",
			"audio segment template survives round trip")
		c.Check(reAudio.GetAllSegments()[0].Title == "audio {$title}",
			"audio EXTINF title untouched after round trip")

		// ---- two sessions, same templates, different request addresses ----
		session := func(token string) {
			masterURL := "https://cdn.example.com/p/master.m3u8?token=" + token
			masterIssues, err := reMaster.ResolveVariables(masterURL)
			c.Check(err == nil && len(masterIssues) == 0,
				"session %q master resolution: %v issues=%v", token, err, masterIssues)

			var gotStream, gotIframe, gotAlt string
			for _, v := range reMaster.Variants {
				if v.Iframe {
					gotIframe = v.URI
				} else {
					gotStream = v.URI
				}
			}
			if alt := findAlternative(reMaster.Variants, "audio/{$cdn}/audio.m3u8?token={$token}"); alt != nil {
				gotAlt = alt.URI
			}
			c.Check(gotStream == "https://cdn.example.com/p/video/cdn-a/index.m3u8?token="+token,
				"session %q variant URI: %q", token, gotStream)
			c.Check(gotIframe == "https://cdn.example.com/p/iframe/cdn-a/iframe.m3u8?token="+token,
				"session %q i-frame URI: %q", token, gotIframe)
			c.Check(gotAlt == "https://cdn.example.com/p/audio/cdn-a/audio.m3u8?token="+token,
				"session %q alternative URI: %q", token, gotAlt)
			// Templates remain on the model after expansion.
			c.Check(reMaster.Variants[0].URITpl != "" && reMaster.Variants[1].URITpl != "",
				"session %q master templates still available", token)

			videoURL := "https://cdn.example.com/p/video/index.m3u8?token=" + token
			videoIssues, verr := reVideo.ResolveVariables(videoURL, reMaster)
			c.Check(verr == nil && len(videoIssues) == 0,
				"session %q video resolution: %v issues=%v", token, verr, videoIssues)
			segs := reVideo.GetAllSegments()
			c.Check(segs[0].URI == "https://cdn.example.com/p/video/seg/cdn-a/seg%2Fone.ts?token="+token,
				"session %q segment 1 URI: %q", token, segs[0].URI)
			c.Check(segs[1].URI == "https://cdn.example.com/p/video/seg/cdn-a/seg%2Ftwo.ts?token="+token,
				"session %q segment 2 URI: %q", token, segs[1].URI)
			c.Check(strings.Contains(segs[0].URI, "seg%2Fone.ts") && !strings.Contains(segs[0].URI, "%25"),
				"session %q percent encoding layer preserved: %q", token, segs[0].URI)
			c.Check(segs[2].URI == "seg/cdn-a/seg3.ts",
				"session %q plain URI without variables is left untouched: %q", token, segs[2].URI)
			c.Check(reVideo.Map.URI == "https://cdn.example.com/p/video/init/cdn-a/map.mp4",
				"session %q MAP URI: %q", token, reVideo.Map.URI)
			c.Check(segs[0].Map != nil && segs[0].Map.URI == "https://cdn.example.com/p/video/init/cdn-a/map.mp4",
				"session %q segment 1 MAP URI: %+v", token, segs[0].Map)
			c.Check(segs[0].Key.URI == "https://cdn.example.com/p/video/keys/cdn-a/key1.bin?token="+token,
				"session %q key1 URI: %q", token, segs[0].Key.URI)
			c.Check(segs[1].Key.URI == "https://cdn.example.com/p/video/keys/cdn-a/key2.bin?token="+token,
				"session %q adjacent key2 URI: %q", token, segs[1].Key.URI)
			c.Check(segs[0].URITpl == "seg/{$cdn}/seg%2Fone.ts?token={$token}",
				"session %q segment template still stored", token)

			audioURL := "https://cdn.example.com/p/audio/index.m3u8?token=" + token
			audioIssues, aerr := reAudio.ResolveVariables(audioURL, reMaster)
			c.Check(aerr == nil && len(audioIssues) == 0,
				"session %q audio resolution: %v issues=%v", token, aerr, audioIssues)
			audioSeg := reAudio.GetAllSegments()[0]
			c.Check(audioSeg.URI == "https://cdn.example.com/p/audio/audio/cdn-a/a1.aac?token="+token,
				"session %q audio URI against its own base: %q", token, audioSeg.URI)
			c.Check(reAudio.Map.URI == "https://cdn.example.com/p/audio/ainit/cdn-a/amap.mp4",
				"session %q audio MAP URI: %q", token, reAudio.Map.URI)
		}
		session("alpha")
		session("beta")

		// ---- adjacent MAPs expand independently on the parsed model ----
		// The writer intentionally suppresses per-segment MAPs once a default
		// Map exists, so both assignments are verified here before encoding.
		adjMasterP, _ := decodePlaylist(c, "adj-master", masterWithDefines)
		adjMaster := adjMasterP.(*MasterPlaylist)
		adjMasterURL := "https://cdn.example.com/p/master.m3u8?token=gamma"
		mIssues, mErr := adjMaster.ResolveVariables(adjMasterURL)
		c.Check(mErr == nil && len(mIssues) == 0, "adj master resolution: %v", mIssues)
		adjVideoP, _ := decodePlaylist(c, "adj-video", videoPlaylistWithDefines)
		adjVideo := adjVideoP.(*MediaPlaylist)
		adjIssues, adjErr := adjVideo.ResolveVariables(
			"https://cdn.example.com/p/video/index.m3u8?token=gamma", adjMaster)
		c.Check(adjErr == nil && len(adjIssues) == 0,
			"adjacent MAP resolution: %v issues=%v", adjErr, adjIssues)
		adjSegs := adjVideo.GetAllSegments()
		c.Check(adjSegs[0].Map.URI == "https://cdn.example.com/p/video/init/cdn-a/map.mp4",
			"segment 1 MAP expanded: %q", adjSegs[0].Map.URI)
		c.Check(adjSegs[1].Map.URI == "https://cdn.example.com/p/video/init/cdn-a/map2.mp4",
			"adjacent segment 2 MAP expanded independently: %q", adjSegs[1].Map.URI)

		// ---- per-segment MAP writer branch: playlist without a default Map ----
		noDefault, npErr := NewMediaPlaylist(2, 2)
		c.Check(npErr == nil, "build no-default-map playlist: %v", npErr)
		c.Check(noDefault.Append("seg/{$cdn}/one.ts", 4, "") == nil, "append segment 1")
		c.Check(noDefault.SetMap("init/{$cdn}/map1.mp4", 0, 0) == nil, "set segment 1 map")
		c.Check(noDefault.Append("seg/{$cdn}/two.ts", 4, "") == nil, "append segment 2")
		c.Check(noDefault.SetMap("init/{$cdn}/map2.mp4", 0, 0) == nil, "set segment 2 map")
		noDefault.Scope = &Scope{Defines: []*Define{{Name: "cdn", Value: "cdn-z"}}, resolved: map[string]string{}}
		noDefault.Close()
		encodedNoDefault := noDefault.Encode().String()
		c.Check(strings.Contains(encodedNoDefault, "init/{$cdn}/map1.mp4"),
			"no-default playlist keeps segment 1 MAP template:\n%s", encodedNoDefault)
		c.Check(strings.Contains(encodedNoDefault, "init/{$cdn}/map2.mp4"),
			"no-default playlist keeps adjacent segment 2 MAP template:\n%s", encodedNoDefault)
		reNoDefault := roundTrip(c, "no-default-map", noDefault).(*MediaPlaylist)
		reNdSegs := reNoDefault.GetAllSegments()
		c.Check(reNdSegs[0].Map != nil && reNdSegs[1].Map != nil &&
			reNdSegs[1].Map.URITpl == "init/{$cdn}/map2.mp4",
			"adjacent segment MAP survives round trip: %+v %+v", reNdSegs[0].Map, reNdSegs[1].Map)
		ndIssues, ndErr := noDefault.ResolveVariables("", nil)
		c.Check(ndErr == nil && len(ndIssues) == 0, "no-default playlist resolution: %v", ndErr)
		ndSegs := noDefault.GetAllSegments()
		c.Check(ndSegs[0].Map.URI == "init/cdn-z/map1.mp4" && ndSegs[1].Map.URI == "init/cdn-z/map2.mp4",
			"both adjacent per-segment MAPs expand: %q %q", ndSegs[0].Map.URI, ndSegs[1].Map.URI)

		// ---- duplicate declarations: located issue, model and URIs stay usable ----
		dupText := `#EXTM3U
#EXT-X-DEFINE:NAME="cdn",VALUE="cdn-a"
#EXT-X-DEFINE:NAME="cdn",VALUE="cdn-b"
#EXT-X-STREAM-INF:BANDWIDTH=1
v/{$cdn}/x.m3u8
`
		dupPlaylist, _ := decodePlaylist(c, "duplicate", dupText)
		dup := dupPlaylist.(*MasterPlaylist)
		issues, err := dup.ResolveVariables("")
		c.Check(err != nil && len(issues) == 1, "duplicate declaration reported once")
		c.Check(issues[0].Tag == "EXT-X-DEFINE" && issues[0].Variable == "cdn",
			"duplicate issue located on EXT-X-DEFINE with the name: %+v", issues[0])
		c.Check(strings.Contains(issues[0].Message, "duplicate"),
			"duplicate issue explains itself: %q", issues[0].Message)
		c.Check(len(dup.Scope.Defines) == 2, "raw define model still available after error")
		c.Check(dup.Variants[0].URITpl == "v/{$cdn}/x.m3u8",
			"raw template still available after error")
		c.Check(dup.Variants[0].URI == "v/cdn-a/x.m3u8",
			"first declaration still expands: %q", dup.Variants[0].URI)

		// ---- missing IMPORT and unknown variable: located, previous URIs kept ----
		missingImportText := `#EXTM3U
#EXT-X-DEFINE:IMPORT="cdn"
#EXTINF:4.000,
{$cdn}/one.ts
#EXT-X-ENDLIST
`
		missing, _ := decodePlaylist(c, "missing-import", missingImportText)
		media := missing.(*MediaPlaylist)
		issues, err = media.ResolveVariables("", nil)
		c.Check(err != nil && len(issues) == 2, "missing import plus unknown reference reported")
		c.Check(issues[0].Tag == "EXT-X-DEFINE" && issues[0].Variable == "cdn",
			"missing IMPORT located on EXT-X-DEFINE: %+v", issues[0])
		c.Check(issues[1].Tag == "EXTINF" && issues[1].Segment == 1 && issues[1].Variable == "cdn",
			"unknown URI variable located on segment #1: %+v", issues[1])
		c.Check(media.GetAllSegments()[0].URI == "{$cdn}/one.ts",
			"failed URI keeps its previous value (the raw template): %q", media.GetAllSegments()[0].URI)
		c.Check(media.GetAllSegments()[0].URITpl == "{$cdn}/one.ts",
			"raw model still available after failed expansion")

		unknownText := `#EXTM3U
#EXT-X-DEFINE:NAME="good",VALUE="ok"
#EXTINF:4.000,
{$good}/one.ts
#EXTINF:4.000,
{$bad}/two.ts
#EXT-X-ENDLIST
`
		unknown, _ := decodePlaylist(c, "unknown-var", unknownText)
		unknownMedia := unknown.(*MediaPlaylist)
		issues, err = unknownMedia.ResolveVariables("", nil)
		c.Check(err != nil && len(issues) == 1, "unknown variable reported")
		c.Check(issues[0].Tag == "EXTINF" && issues[0].Segment == 2 && issues[0].Variable == "bad",
			"unknown variable located at segment #2: %+v", issues[0])
		c.Check(unknownMedia.GetAllSegments()[0].URI == "ok/one.ts",
			"previously computed URI stays usable: %q", unknownMedia.GetAllSegments()[0].URI)
		c.Check(unknownMedia.GetAllSegments()[1].URI == "{$bad}/two.ts",
			"failed segment URI left untouched: %q", unknownMedia.GetAllSegments()[1].URI)

		// ---- QUERYPARAM: single value only, empty and missing distinguished ----
		queryText := `#EXTM3U
#EXT-X-DEFINE:QUERYPARAM=token
#EXTINF:4.000,
{$token}/one.ts
#EXT-X-ENDLIST
`
		query, _ := decodePlaylist(c, "queryparam", queryText)
		queryMedia := query.(*MediaPlaylist)

		issues, err = queryMedia.ResolveVariables("https://host.tv/p/list.m3u8?token=a&token=b", nil)
		c.Check(err != nil && len(issues) == 2, "multiple query values rejected, declaration plus reference")
		c.Check(issues[0].Tag == "EXT-X-DEFINE" && issues[0].Variable == "token",
			"multi-value issue located on EXT-X-DEFINE: %+v", issues[0])
		c.Check(strings.Contains(issues[0].Message, "values"),
			"multi-value issue explains itself: %q", issues[0].Message)
		c.Check(issues[1].Tag == "EXTINF" && issues[1].Segment == 1 && issues[1].Variable == "token",
			"unresolved reference located at segment #1: %+v", issues[1])
		c.Check(queryMedia.GetAllSegments()[0].URI == "{$token}/one.ts",
			"multi-value failure leaves URI untouched")

		issues, err = queryMedia.ResolveVariables("https://host.tv/p/list.m3u8?token=", nil)
		c.Check(err != nil && len(issues) == 2, "empty query value rejected, declaration plus reference")
		emptyMessage := issues[0].Message
		c.Check(strings.Contains(emptyMessage, "empty"),
			"empty value issue explains itself: %q", emptyMessage)

		issues, err = queryMedia.ResolveVariables("https://host.tv/p/list.m3u8", nil)
		c.Check(err != nil && len(issues) == 2, "missing query parameter rejected, declaration plus reference")
		missingMessage := issues[0].Message
		c.Check(strings.Contains(missingMessage, "absent"),
			"missing value issue explains itself: %q", missingMessage)
		c.Check(emptyMessage != missingMessage,
			"empty and missing query values produce distinct problems")

		issues, err = queryMedia.ResolveVariables("https://host.tv/p/list.m3u8?token=only", nil)
		c.Check(err == nil && len(issues) == 0, "single query value accepted")
		c.Check(queryMedia.GetAllSegments()[0].URI == "https://host.tv/p/only/one.ts",
			"single query value expanded and resolved against the base: %q", queryMedia.GetAllSegments()[0].URI)

		// ---- substitution is single pass: values introducing refs do not recurse ----
		nestedText := `#EXTM3U
#EXT-X-DEFINE:NAME="inner",VALUE="X"
#EXT-X-DEFINE:NAME="outer",VALUE="{$inner}"
#EXTINF:4.000,
{$outer}/one.ts
#EXT-X-ENDLIST
`
		nested, _ := decodePlaylist(c, "nested", nestedText)
		nestedMedia := nested.(*MediaPlaylist)
		issues, err = nestedMedia.ResolveVariables("", nil)
		c.Check(err == nil && len(issues) == 0, "nested-looking value is not an error")
		c.Check(nestedMedia.GetAllSegments()[0].URI == "{$inner}/one.ts",
			"substitution happens once, no recursive expansion: %q",
			nestedMedia.GetAllSegments()[0].URI)

		// ---- plain playlists without variables keep reading and writing as before ----
		plainText := `#EXTM3U
#EXT-X-VERSION:3
#EXT-X-TARGETDURATION:8
#EXT-X-MEDIA-SEQUENCE:0
#EXTINF:8.000,
plain/one.ts
#EXT-X-ENDLIST
`
		plain, _ := decodePlaylist(c, "plain", plainText)
		plainMedia := plain.(*MediaPlaylist)
		plainEncoded := plainMedia.Encode().String()
		c.Check(!strings.Contains(plainEncoded, "EXT-X-DEFINE"),
			"plain playlist output gains no DEFINE tags:\n%s", plainEncoded)
		c.Check(plainMedia.GetAllSegments()[0].URITpl == "",
			"plain segment stores no template")
		issues, err = plainMedia.ResolveVariables("https://host.tv/p/list.m3u8", nil)
		c.Check(err == nil && len(issues) == 0, "plain playlist resolves without issues")
		c.Check(plainMedia.GetAllSegments()[0].URI == "plain/one.ts",
			"plain URI is left exactly as written: %q", plainMedia.GetAllSegments()[0].URI)

		// ---- media playlists never inherit the whole master table ----
		inheritMasterP, _ := decodePlaylist(c, "inherit-master", masterWithDefines)
		inheritMaster := inheritMasterP.(*MasterPlaylist)
		imIssues, imErr := inheritMaster.ResolveVariables(
			"https://cdn.example.com/p/master.m3u8?token=alpha")
		c.Check(imErr == nil && len(imIssues) == 0, "inherit master resolution: %v", imErr)
		cdnValue, cdnOK := inheritMaster.Scope.ResolvedValue("cdn")
		c.Check(cdnOK && cdnValue == "cdn-a", "master really resolved the cdn variable")

		noImportText := `#EXTM3U
#EXT-X-DEFINE:QUERYPARAM=token
#EXTINF:4.000,
{$cdn}/one.ts?token={$token}
#EXT-X-ENDLIST
`
		noImportP, _ := decodePlaylist(c, "no-import", noImportText)
		noImport := noImportP.(*MediaPlaylist)
		niIssues, niErr := noImport.ResolveVariables(
			"https://cdn.example.com/p/video/index.m3u8?token=alpha", inheritMaster)
		c.Check(niErr != nil && len(niIssues) == 1,
			"unimported master variable is not inherited, one reference issue")
		c.Check(niIssues[0].Tag == "EXTINF" && niIssues[0].Segment == 1 && niIssues[0].Variable == "cdn",
			"unimported reference located precisely: %+v", niIssues[0])
		c.Check(noImport.GetAllSegments()[0].URI == "{$cdn}/one.ts?token={$token}",
			"unimported URI left as the raw template: %q", noImport.GetAllSegments()[0].URI)
	})
}
