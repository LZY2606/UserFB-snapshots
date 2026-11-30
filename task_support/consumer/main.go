package main

import (
	"bytes"
	"fmt"
	"github.com/grafov/m3u8"
	"net/url"
	"strings"
)

func target(raw string) *m3u8.MasterPlaylist {
	p, kind, err := m3u8.DecodeFrom(strings.NewReader(raw), true)
	if err != nil || kind != m3u8.MASTER {
		panic(err)
	}
	return p.(*m3u8.MasterPlaylist)
}
func main() {
	text := `#EXTM3U
#EXT-X-CONTENT-STEERING:SERVER-URI="map.json",PATHWAY-ID="primary"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="original",NAME="FR",URI="audio.m3u8?a=src",STABLE-RENDITION-ID="fr"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aux",NAME="FR",URI="aux.m3u8",STABLE-RENDITION-ID="other"
#EXT-X-STREAM-INF:BANDWIDTH=100,AUDIO="original",PATHWAY-ID="primary",STABLE-VARIANT-ID="profile"
v.m3u8?a=src&keep=one
#EXT-X-STREAM-INF:BANDWIDTH=100,AUDIO="aux",PATHWAY-ID="secondary",STABLE-VARIANT-ID="profile"
v2.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=200,STABLE-VARIANT-ID="different"
v3.m3u8
`
	original := target(text)
	withMetadata := original.ContentSteering
	if withMetadata == nil || withMetadata.ServerURI != "map.json" || withMetadata.PathwayID != "primary" {
		panic("steering doesn't survive decode")
	}
	before := append([]byte{}, original.Encode().Bytes()...)
	restore := target(string(before))
	base, _ := url.Parse("https://media.example/root/master.m3u8")
	manifest := []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["primary","secondary","clone"],"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"clone","URI-REPLACEMENT":{"HOST":"other.example","PARAMS":{"a":"new value"}}}]}`)
	first, err := m3u8.PlanPathway(restore, base, manifest, "profile", "fr", nil)
	if err != nil || first.PathwayID != "primary" || first.VariantURL != "https://media.example/root/v.m3u8?a=src&keep=one" {
		panic(fmt.Sprintf("normal plan: %#v %v", first, err))
	}
	fallback, err := m3u8.PlanPathway(restore, base, manifest, "profile", "fr", map[string]bool{"primary": true})
	check := func(raw, path string, preserved bool) {
		u, err := url.Parse(raw)
		if err != nil || u.Scheme != "https" || u.Host != "other.example" || u.Path != path || u.Query().Get("a") != "new value" {
			panic("unexpected clone URL " + raw)
		}
		keep := u.Query().Get("keep")
		if (preserved && keep != "one") || (!preserved && keep != "") {
			panic("unrelated query changed")
		}
	}
	if err != nil || fallback.PathwayID != "clone" {
		panic(fmt.Sprintf("fallback: %#v %v", fallback, err))
	}
	check(fallback.VariantURL, "/root/v.m3u8", true)
	check(fallback.RenditionURL, "/root/audio.m3u8", false)
	if _, err = m3u8.PlanPathway(restore, base, manifest, "profile", "missing", nil); err == nil {
		panic("missing track accepted")
	}
	if _, err = m3u8.PlanPathway(restore, base, []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"primary","URI-REPLACEMENT":{"HOST":"other.example"}}]}`), "profile", "fr", nil); err == nil {
		panic("conflicting clone accepted")
	}
	implicit, err := m3u8.PlanPathway(restore, base, []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["."]}`), "different", "", nil)
	if err != nil || implicit.PathwayID != "." || implicit.VariantURL != "https://media.example/root/v3.m3u8" || implicit.RenditionURL != "" {
		panic("default path absent")
	}
	if !bytes.Equal(before, restore.Encode().Bytes()) {
		panic("master was changed")
	}
	fmt.Println("HLS_STEERING_OK roundtrip=1 failed_path=1 preserved_query=1 invalid_clone=1")
}
