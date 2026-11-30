package m3u8

import (
	"bytes"
	"net/url"
	"testing"
)

const steeringMasterText = `#EXTM3U
#EXT-X-CONTENT-STEERING:SERVER-URI="map.json",PATHWAY-ID="primary"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio-primary",NAME="FR",URI="audio-p.m3u8?a=src",STABLE-RENDITION-ID="fr"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio-secondary",NAME="FR",URI="audio-s.m3u8",STABLE-RENDITION-ID="fr"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="audio-secondary",NAME="EN",URI="audio-en.m3u8",STABLE-RENDITION-ID="en"
#EXT-X-STREAM-INF:BANDWIDTH=100,AUDIO="audio-primary",PATHWAY-ID="primary",STABLE-VARIANT-ID="profile"
v-primary.m3u8?a=src&keep=one
#EXT-X-STREAM-INF:BANDWIDTH=100,AUDIO="audio-secondary",PATHWAY-ID="secondary",STABLE-VARIANT-ID="profile"
v-secondary.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=200,STABLE-VARIANT-ID="other"
v-default.m3u8
`

const steeringManifestText = `{"VERSION":1,"PATHWAY-PRIORITY":["primary","secondary","clone"],` +
	`"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"clone","URI-REPLACEMENT":` +
	`{"HOST":"other.example","PARAMS":{"a":"new value"}}}]}`

func mustDecodeMaster(t *testing.T, text string) *MasterPlaylist {
	t.Helper()
	p, kind, err := DecodeFrom(bytes.NewBufferString(text), true)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if kind != MASTER {
		t.Fatalf("expected master playlist, got kind %v", kind)
	}
	return p.(*MasterPlaylist)
}

func mustParseBase(t *testing.T, raw string) *url.URL {
	t.Helper()
	u, err := url.Parse(raw)
	if err != nil {
		t.Fatalf("parse base: %v", err)
	}
	return u
}

func TestSteeringPlan(t *testing.T) {
	master := mustDecodeMaster(t, steeringMasterText)
	base := mustParseBase(t, "https://media.example/root/master.m3u8")
	manifest := []byte(steeringManifestText)

	// The new attributes survive decode.
	if master.ContentSteering == nil ||
		master.ContentSteering.ServerURI != "map.json" ||
		master.ContentSteering.PathwayID != "primary" {
		t.Fatalf("content steering not decoded: %#v", master.ContentSteering)
	}
	var primary, secondary, implicit *Variant
	for _, v := range master.Variants {
		switch v.PathwayID {
		case "primary":
			primary = v
		case "secondary":
			secondary = v
		case "":
			implicit = v
		}
	}
	if primary == nil || primary.StableVariantID != "profile" {
		t.Fatalf("primary variant not decoded")
	}
	if secondary == nil || secondary.StableVariantID != "profile" {
		t.Fatalf("secondary variant not decoded")
	}
	if implicit == nil || implicit.StableVariantID != "other" {
		t.Fatalf("implicit pathway variant not decoded")
	}

	renditionIDs := make(map[string]bool)
	for _, alt := range primary.Alternatives {
		if alt.Type == "AUDIO" && alt.GroupId == "audio-primary" {
			renditionIDs[alt.StableRenditionID] = true
		}
	}
	if !renditionIDs["fr"] {
		t.Fatalf("stable rendition id not decoded: %#v", primary.Alternatives)
	}

	before := append([]byte(nil), master.Encode().Bytes()...)

	// Healthy primary pathway chosen from the head of the priority list.
	plan, err := PlanPathway(master, base, manifest, "profile", "fr", nil)
	if err != nil {
		t.Fatalf("primary plan: %v", err)
	}
	if plan.PathwayID != "primary" {
		t.Fatalf("expected primary pathway, got %q", plan.PathwayID)
	}
	if plan.VariantURL != "https://media.example/root/v-primary.m3u8?a=src&keep=one" {
		t.Fatalf("unexpected variant URL %q", plan.VariantURL)
	}
	if plan.RenditionURL != "https://media.example/root/audio-p.m3u8?a=src" {
		t.Fatalf("unexpected rendition URL %q", plan.RenditionURL)
	}

	// When primary fails, the secondary pathway must still satisfy the same
	// stable rendition even though its AUDIO group has a different name.
	fallback, err := PlanPathway(master, base, manifest, "profile", "fr", map[string]bool{"primary": true})
	if err != nil {
		t.Fatalf("secondary fallback: %v", err)
	}
	if fallback.PathwayID != "secondary" {
		t.Fatalf("expected secondary pathway, got %q", fallback.PathwayID)
	}
	if fallback.VariantURL != "https://media.example/root/v-secondary.m3u8" {
		t.Fatalf("unexpected secondary variant URL %q", fallback.VariantURL)
	}
	if fallback.RenditionURL != "https://media.example/root/audio-s.m3u8" {
		t.Fatalf("unexpected secondary rendition URL %q", fallback.RenditionURL)
	}

	// With both real pathways failed the clone of primary is used. Host and
	// only the named query parameter change; unrelated query items survive.
	cloned, err := PlanPathway(master, base, manifest, "profile", "fr",
		map[string]bool{"primary": true, "secondary": true})
	if err != nil {
		t.Fatalf("clone fallback: %v", err)
	}
	if cloned.PathwayID != "clone" {
		t.Fatalf("expected clone pathway, got %q", cloned.PathwayID)
	}
	assertSteeringURL(t, cloned.VariantURL, "other.example", "/root/v-primary.m3u8", "new value", true)
	assertSteeringURL(t, cloned.RenditionURL, "other.example", "/root/audio-p.m3u8", "new value", false)

	// An unknown priority entry is skipped.
	skipped, err := PlanPathway(master, base,
		[]byte(`{"VERSION":1,"PATHWAY-PRIORITY":["ghost","primary"]}`), "profile", "fr", nil)
	if err != nil || skipped.PathwayID != "primary" {
		t.Fatalf("unknown priority entry not skipped: %#v %v", skipped, err)
	}

	// Variants without PATHWAY-ID belong to the default "." pathway, and a
	// request without a rendition yields an empty RenditionURL.
	defaultPlan, err := PlanPathway(master, base,
		[]byte(`{"VERSION":1,"PATHWAY-PRIORITY":["."]}`), "other", "", nil)
	if err != nil {
		t.Fatalf("default pathway: %v", err)
	}
	if defaultPlan.PathwayID != "." ||
		defaultPlan.VariantURL != "https://media.example/root/v-default.m3u8" ||
		defaultPlan.RenditionURL != "" {
		t.Fatalf("unexpected default pathway plan %#v", defaultPlan)
	}

	// Encoding and re-reading the master must not change the planned choice:
	// stable IDs keep the same logical variant/rendition identity.
	reloaded := mustDecodeMaster(t, master.Encode().String())
	encodedPlan, err := PlanPathway(reloaded, base, manifest, "profile", "fr",
		map[string]bool{"primary": true, "secondary": true})
	if err != nil {
		t.Fatalf("plan after re-encode: %v", err)
	}
	if encodedPlan != cloned {
		t.Fatalf("round-trip changed plan: %#v != %#v", encodedPlan, cloned)
	}

	if !bytes.Equal(before, master.Encode().Bytes()) {
		t.Fatalf("PlanPathway mutated the master playlist")
	}

	// Missing rendition, missing variant, and a failed pathway with no other
	// option must all be errors.
	if _, err := PlanPathway(master, base, manifest, "profile", "missing", nil); err == nil {
		t.Fatalf("missing rendition accepted")
	}
	if _, err := PlanPathway(master, base, manifest, "missing", "", nil); err == nil {
		t.Fatalf("missing variant accepted")
	}
	if _, err := PlanPathway(master, base,
		[]byte(`{"VERSION":1,"PATHWAY-PRIORITY":["primary"]}`), "profile", "fr",
		map[string]bool{"primary": true}); err == nil {
		t.Fatalf("exhausted pathway accepted")
	}

	// Clone declarations: duplicate ID, collision with a real pathway,
	// unknown base and cycles are all errors.
	invalidManifests := map[string]string{
		"duplicate clone": `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[` +
			`{"BASE-ID":"primary","ID":"c"},{"BASE-ID":"primary","ID":"c"}]}`,
		"clone shadows pathway": `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[` +
			`{"BASE-ID":"primary","ID":"primary"}]}`,
		"unknown base": `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[` +
			`{"BASE-ID":"ghost","ID":"c"}]}`,
		"cycle": `{"VERSION":1,"PATHWAY-PRIORITY":["primary"],"PATHWAY-CLONES":[` +
			`{"BASE-ID":"b","ID":"a"},{"BASE-ID":"a","ID":"b"}]}`,
	}
	for name, raw := range invalidManifests {
		if _, err := PlanPathway(master, base, []byte(raw), "profile", "fr", nil); err == nil {
			t.Fatalf("%s accepted", name)
		}
	}

	// Malformed JSON, missing priority and unsupported versions are errors.
	for name, raw := range map[string]string{
		"malformed":        `{"VERSION":1,`,
		"missing version":  `{"PATHWAY-PRIORITY":["primary"]}`,
		"wrong version":    `{"VERSION":2,"PATHWAY-PRIORITY":["primary"]}`,
		"missing priority": `{"VERSION":1}`,
	} {
		if _, err := PlanPathway(master, base, []byte(raw), "profile", "fr", nil); err == nil {
			t.Fatalf("%s accepted", name)
		}
	}

	testSteeringStableIdentityAmbiguity(t, base)
}

func assertSteeringURL(t *testing.T, raw, host, path, paramValue string, preservedKeep bool) {
	t.Helper()
	u, err := url.Parse(raw)
	if err != nil {
		t.Fatalf("parse planned URL %q: %v", raw, err)
	}
	if u.Scheme != "https" || u.Host != host || u.Path != path {
		t.Fatalf("unexpected planned URL %q", raw)
	}
	if got := u.Query().Get("a"); got != paramValue {
		t.Fatalf("query parameter a = %q, want %q in %q", got, paramValue, raw)
	}
	if preservedKeep && u.Query().Get("keep") != "one" {
		t.Fatalf("unrelated query was not preserved in %q", raw)
	}
	if !preservedKeep && u.Query().Get("keep") != "" {
		t.Fatalf("unexpected keep query in %q", raw)
	}
}

func testSteeringStableIdentityAmbiguity(t *testing.T, base *url.URL) {
	t.Helper()
	manifest := []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["primary"]}`)

	// A single EXT-X-MEDIA declaration hung under several variants sharing an
	// AUDIO group is one declaration, not an ambiguity.
	shared := mustDecodeMaster(t, `#EXTM3U
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="FR",URI="audio.m3u8",STABLE-RENDITION-ID="fr"
#EXT-X-STREAM-INF:BANDWIDTH=100,AUDIO="g",PATHWAY-ID="primary",STABLE-VARIANT-ID="high"
high.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=200,AUDIO="g",PATHWAY-ID="primary",STABLE-VARIANT-ID="low"
low.m3u8
`)
	if _, err := PlanPathway(shared, base, manifest, "high", "fr", nil); err != nil {
		t.Fatalf("shared rendition declaration rejected: %v", err)
	}

	// Two independent declarations of the same stable rendition ID inside the
	// same AUDIO group are ambiguous.
	ambiguousRendition := mustDecodeMaster(t, `#EXTM3U
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="FR",URI="a.m3u8",STABLE-RENDITION-ID="fr"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="g",NAME="FR2",URI="b.m3u8",STABLE-RENDITION-ID="fr"
#EXT-X-STREAM-INF:BANDWIDTH=100,AUDIO="g",PATHWAY-ID="primary",STABLE-VARIANT-ID="high"
high.m3u8
`)
	if _, err := PlanPathway(ambiguousRendition, base, manifest, "high", "fr", nil); err == nil {
		t.Fatalf("ambiguous stable rendition accepted")
	}

	// Two variants with the same stable variant ID on one pathway are
	// ambiguous.
	ambiguousVariant := mustDecodeMaster(t, `#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=100,PATHWAY-ID="primary",STABLE-VARIANT-ID="dup"
a.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=200,PATHWAY-ID="primary",STABLE-VARIANT-ID="dup"
b.m3u8
`)
	if _, err := PlanPathway(ambiguousVariant, base, manifest, "dup", "", nil); err == nil {
		t.Fatalf("ambiguous stable variant accepted")
	}

	// The same stable IDs in different pathways are not ambiguous.
	splitPathways := mustDecodeMaster(t, `#EXTM3U
#EXT-X-STREAM-INF:BANDWIDTH=100,PATHWAY-ID="primary",STABLE-VARIANT-ID="dup"
a.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=100,PATHWAY-ID="secondary",STABLE-VARIANT-ID="dup"
b.m3u8
`)
	splitManifest := []byte(`{"VERSION":1,"PATHWAY-PRIORITY":["primary","secondary"]}`)
	plan, err := PlanPathway(splitPathways, base, splitManifest, "dup", "", nil)
	if err != nil || plan.VariantURL != "https://media.example/root/a.m3u8" {
		t.Fatalf("cross-pathway stable IDs mishandled: %#v %v", plan, err)
	}
}
