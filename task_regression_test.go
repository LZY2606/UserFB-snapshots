package m3u8

import (
	"net/url"
	"strings"
	"testing"
)

const steeringMaster = `#EXTM3U
#EXT-X-VERSION:6
#EXT-X-CONTENT-STEERING:SERVER-URI="steering.json",PATHWAY-ID="primary"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio-primary",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="audio/en.m3u8?a=primary&keep=one",STABLE-RENDITION-ID="en"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio-secondary",NAME="English",LANGUAGE="en",DEFAULT=YES,URI="audio2/en.m3u8",STABLE-RENDITION-ID="en"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio-secondary",NAME="English-AD",LANGUAGE="en",URI="audio2/ad.m3u8",STABLE-RENDITION-ID="en-ad"
#EXT-X-STREAM-INF:BANDWIDTH=1280000,RESOLUTION=640x360,AUDIO="audio-primary",PATHWAY-ID="primary",STABLE-VARIANT-ID="low"
low/index.m3u8?token=low
#EXT-X-STREAM-INF:BANDWIDTH=2560000,RESOLUTION=1280x720,AUDIO="audio-primary",PATHWAY-ID="primary",STABLE-VARIANT-ID="high"
high/index.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=1280000,RESOLUTION=640x360,AUDIO="audio-secondary",PATHWAY-ID="secondary",STABLE-VARIANT-ID="low"
low2/index.m3u8?token=low2
#EXT-X-STREAM-INF:BANDWIDTH=2560000,RESOLUTION=1280x720,AUDIO="audio-secondary",PATHWAY-ID="secondary",STABLE-VARIANT-ID="high"
high2/index.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=1280000,RESOLUTION=640x360,STABLE-VARIANT-ID="low"
low3/index.m3u8
`

const steeringManifestJSON = `{
  "VERSION": 1,
  "PATHWAY-PRIORITY": ["primary", "secondary", "clone1"],
  "PATHWAY-CLONES": [
    {"BASE-ID": "primary", "ID": "clone1", "URI-REPLACEMENT": {"HOST": "edge.example.net", "PARAMS": {"token": "clone-token"}}}
  ]
}`

func decodeSteeringMaster(t *testing.T, text string) *MasterPlaylist {
	t.Helper()
	p, kind, err := DecodeFrom(strings.NewReader(text), true)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if kind != MASTER {
		t.Fatalf("expected master, got %v", kind)
	}
	return p.(*MasterPlaylist)
}

func mustBase(t *testing.T, raw string) *url.URL {
	t.Helper()
	u, err := url.Parse(raw)
	if err != nil {
		t.Fatalf("parse base: %v", err)
	}
	return u
}

func TestSteeringPlan(t *testing.T) {
	master := decodeSteeringMaster(t, steeringMaster)
	base := mustBase(t, "https://media.example.com/root/master.m3u8")
	manifest := []byte(steeringManifestJSON)

	// 1. Simple selection, exact variant and rendition URLs, query preserved.
	plan, err := PlanPathway(master, base, manifest, "low", "en", nil)
	if err != nil {
		t.Fatalf("primary plan: %v", err)
	}
	if plan.PathwayID != "primary" {
		t.Errorf("pathway = %q, want primary", plan.PathwayID)
	}
	if plan.VariantURL != "https://media.example.com/root/low/index.m3u8?token=low" {
		t.Errorf("variant URL = %q", plan.VariantURL)
	}
	if plan.RenditionURL != "https://media.example.com/root/audio/en.m3u8?a=primary&keep=one" {
		t.Errorf("rendition URL = %q", plan.RenditionURL)
	}

	// 2. Failed priority path falls through to the next pathway. The
	// secondary pathway declares a differently named AUDIO group but the
	// same stable rendition ID.
	plan, err = PlanPathway(master, base, manifest, "low", "en", map[string]bool{"primary": true})
	if err != nil {
		t.Fatalf("fallback plan: %v", err)
	}
	if plan.PathwayID != "secondary" {
		t.Errorf("pathway = %q, want secondary", plan.PathwayID)
	}
	if plan.VariantURL != "https://media.example.com/root/low2/index.m3u8?token=low2" {
		t.Errorf("variant URL = %q", plan.VariantURL)
	}
	if plan.RenditionURL != "https://media.example.com/root/audio2/en.m3u8" {
		t.Errorf("rendition URL = %q", plan.RenditionURL)
	}

	// 3. Clone pathway: variants come from the base pathway, but host and
	// the named query param are replaced while unrelated params stay.
	plan, err = PlanPathway(master, base, manifest, "low", "en", map[string]bool{"primary": true, "secondary": true})
	if err != nil {
		t.Fatalf("clone plan: %v", err)
	}
	if plan.PathwayID != "clone1" {
		t.Errorf("pathway = %q, want clone1", plan.PathwayID)
	}
	got, err := url.Parse(plan.VariantURL)
	if err != nil {
		t.Fatalf("clone variant URL: %v", err)
	}
	if got.Host != "edge.example.net" || got.Path != "/root/low/index.m3u8" {
		t.Errorf("clone variant host/path = %q %q", got.Host, got.Path)
	}
	if got.Query().Get("token") != "clone-token" {
		t.Errorf("token = %q, want clone-token", got.Query().Get("token"))
	}
	rend, err := url.Parse(plan.RenditionURL)
	if err != nil {
		t.Fatalf("clone rendition URL: %v", err)
	}
	if rend.Host != "edge.example.net" || rend.Query().Get("a") != "primary" || rend.Query().Get("keep") != "one" {
		t.Errorf("clone rendition URL = %q", plan.RenditionURL)
	}

	// 4. Higher quality variant on the same pathways.
	plan, err = PlanPathway(master, base, manifest, "high", "en", nil)
	if err != nil {
		t.Fatalf("high plan: %v", err)
	}
	if plan.VariantURL != "https://media.example.com/root/high/index.m3u8" {
		t.Errorf("high variant URL = %q", plan.VariantURL)
	}

	// 5. No rendition selected: empty rendition and empty rendition URL.
	plan, err = PlanPathway(master, base, manifest, "high", "", nil)
	if err != nil {
		t.Fatalf("no-rendition plan: %v", err)
	}
	if plan.RenditionURL != "" {
		t.Errorf("rendition URL = %q, want empty", plan.RenditionURL)
	}

	// 6. Missing stable rendition: every pathway rejected.
	if _, err = PlanPathway(master, base, manifest, "high", "nope", nil); err == nil {
		t.Error("expected error for missing rendition")
	}

	// 7. Missing stable variant: error.
	if _, err = PlanPathway(master, base, manifest, "missing", "", nil); err == nil {
		t.Error("expected error for missing variant")
	}

	// 8. Variant without PATHWAY-ID belongs to the default "." pathway.
	implicit, err := PlanPathway(master, base, []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["."]}`), "low", "", nil)
	if err != nil {
		t.Fatalf("default pathway plan: %v", err)
	}
	if implicit.PathwayID != "." {
		t.Errorf("pathway = %q, want .", implicit.PathwayID)
	}
	if implicit.VariantURL != "https://media.example.com/root/low3/index.m3u8" {
		t.Errorf("default variant URL = %q", implicit.VariantURL)
	}

	// 9. Encode / decode round trip preserves every steering field, so the
	// same stable tier keeps its identity after re-encoding.
	encoded := master.Encode().Bytes()
	round := decodeSteeringMaster(t, string(encoded))
	if round.ContentSteering == nil || round.ContentSteering.ServerURI != "steering.json" || round.ContentSteering.PathwayID != "primary" {
		t.Fatalf("content steering lost in round trip: %#v", round.ContentSteering)
	}
	planAfter, err := PlanPathway(round, base, manifest, "low", "en", nil)
	if err != nil {
		t.Fatalf("plan after round trip: %v", err)
	}
	if planAfter.PathwayID != plan.PathwayID || planAfter.VariantURL != "https://media.example.com/root/low/index.m3u8?token=low" {
		t.Errorf("round trip plan changed: %#v", planAfter)
	}
	for _, v := range round.Variants {
		if v.StableVariantID == "" {
			t.Errorf("variant lost identity on round trip: %#v", v)
		}
	}

	// 10. Invalid manifests are rejected rather than silently ignored.
	badManifests := map[string]string{
		"bad version":     `{"VERSION":2,"PATHWAY-PRIORITY":["primary"]}`,
		"duplicate clone": `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"c","URI-REPLACEMENT":{"HOST":"a"}},{"BASE-ID":"primary","ID":"c","URI-REPLACEMENT":{"HOST":"b"}}]}`,
		"cycle":           `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[{"BASE-ID":"b","ID":"a"},{"BASE-ID":"a","ID":"b"}]}`,
		"unknown base":    `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[{"BASE-ID":"ghost","ID":"c","URI-REPLACEMENT":{"HOST":"a"}}]}`,
	}
	for name, bad := range badManifests {
		if _, err := PlanPathway(master, base, []byte(bad), "low", "", nil); err == nil {
			t.Errorf("%s: expected error", name)
		}
	}

	// 11. Ambiguous stable variant ID inside one pathway is an error, while
	// the same declaration attached to several variants is not.
	ambiguous := decodeSteeringMaster(t, `#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=1,PATHWAY-ID="p",STABLE-VARIANT-ID="dup"
a.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=2,PATHWAY-ID="p",STABLE-VARIANT-ID="dup"
b.m3u8
`)
	if _, err := PlanPathway(ambiguous, base, []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["p"]}`), "dup", "", nil); err == nil {
		t.Error("expected ambiguity error for duplicated stable variant id")
	}

	// 12. Ambiguous stable rendition ID inside one pathway is an error.
	ambiguousRendition := decodeSteeringMaster(t, `#EXTM3U
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="A",URI="a.m3u8",STABLE-RENDITION-ID="r"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="B",URI="b.m3u8",STABLE-RENDITION-ID="r"
#EXT-X-STREAM-INF:BANDWIDTH=1,AUDIO="g",PATHWAY-ID="p",STABLE-VARIANT-ID="v"
v.m3u8
`)
	if _, err := PlanPathway(ambiguousRendition, base, []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["p"]}`), "v", "r", nil); err == nil {
		t.Error("expected ambiguity error for duplicated stable rendition id")
	}
}
