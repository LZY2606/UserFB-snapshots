package i18n

import (
	"errors"
	"fmt"
	"strings"
	"sync"
	"testing"
	gotmpl "text/template"
	"time"

	"github.com/nicksnyder/go-i18n/v2/i18n/template"
	"github.com/nicksnyder/go-i18n/v2/internal/plural"
	"golang.org/x/text/language"
)

// mrftPlTag is the Polish tag used by the multi-language regression tests.
// Polish has One/Few/Many/Other plural branches, unlike English One/Other.
var mrftPlTag = language.MustParse("pl")

func mrftMustAdd(t *testing.T, b *Bundle, tag language.Tag, msgs ...*Message) {
	t.Helper()
	if err := b.AddMessages(tag, msgs...); err != nil {
		t.Fatalf("AddMessages(%s): %v", tag, err)
	}
}

// TestFeatureMessageRefDefaultSyntax covers the built-in
// {{msg "id" .Args .Count}} call on the default text/template path with two
// languages, different plural branches and independent parent/child data.
func TestFeatureMessageRefDefaultSyntax(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{
			ID:    "feat.items",
			One:   "en-one label={{.Label}} n={{.Count}}",
			Other: "en-other label={{.Label}} n={{.Count}}",
		},
		&Message{
			ID:    "feat.page",
			Other: "Page {{.Title}} | {{msg \"feat.items\" .Args .Count}}",
		},
	)
	mrftMustAdd(t, b, mrftPlTag,
		&Message{
			ID:    "feat.items",
			One:   "pl-one label={{.Label}} n={{.Count}}",
			Few:   "pl-few label={{.Label}} n={{.Count}}",
			Many:  "pl-many label={{.Label}} n={{.Count}}",
			Other: "pl-other label={{.Label}} n={{.Count}}",
		},
		&Message{
			ID:    "feat.page",
			Other: "Strona {{.Title}} | {{msg \"feat.items\" .Args .Count}}",
		},
	)

	pl := NewLocalizer(b, "pl")
	en := NewLocalizer(b, "en")

	plCases := []struct {
		count int
		want  string
	}{
		{1, "Strona Dom | pl-one label=Widget n=1"},
		{2, "Strona Dom | pl-few label=Widget n=2"},
		{5, "Strona Dom | pl-many label=Widget n=5"},
		{12, "Strona Dom | pl-many label=Widget n=12"},
		{22, "Strona Dom | pl-few label=Widget n=22"},
	}
	for _, tc := range plCases {
		got, err := pl.Localize(&LocalizeConfig{
			MessageID: "feat.page",
			TemplateData: map[string]interface{}{
				"Title": "Dom",
				"Count": tc.count,
				"Args": map[string]interface{}{
					"Label": "Widget",
					"Count": tc.count,
				},
			},
		})
		if err != nil {
			t.Fatalf("pl count=%d unexpected error: %v", tc.count, err)
		}
		if got != tc.want {
			t.Errorf("pl count=%d:\nwant %q\n got %q", tc.count, tc.want, got)
		}
	}

	enCases := []struct {
		count int
		want  string
	}{
		{1, "Page Home | en-one label=Widget n=1"},
		{2, "Page Home | en-other label=Widget n=2"},
	}
	for _, tc := range enCases {
		got, err := en.Localize(&LocalizeConfig{
			MessageID: "feat.page",
			TemplateData: map[string]interface{}{
				"Title": "Home",
				"Count": tc.count,
				"Args": map[string]interface{}{
					"Label": "Widget",
					"Count": tc.count,
				},
			},
		})
		if err != nil {
			t.Fatalf("en count=%d unexpected error: %v", tc.count, err)
		}
		if got != tc.want {
			t.Errorf("en count=%d:\nwant %q\n got %q", tc.count, tc.want, got)
		}
	}
}

// TestFeatureMessageRefOptionalCountAndNoArgs verifies that the third argument
// (PluralCount) and the second argument (TemplateData) can both be omitted.
func TestFeatureMessageRefOptionalCountAndNoArgs(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.plain", Other: "plain-phrase"},
		&Message{
			ID:    "feat.counted",
			One:   "counted-one {{.Label}}",
			Other: "counted-other {{.Label}}",
		},
		&Message{
			ID:    "feat.opt",
			Other: "[{{msg \"feat.plain\"}}][{{msg \"feat.plain\" .Data}}][{{msg \"feat.counted\" .Data}}]",
		},
	)
	l := NewLocalizer(b, "en")
	got, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.opt",
		TemplateData: map[string]interface{}{
			"Data": map[string]string{"Label": "L"},
		},
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	want := "[plain-phrase][plain-phrase][counted-other L]"
	if got != want {
		t.Fatalf("want %q; got %q", want, got)
	}
}

// TestFeatureMessageRefDoesNotInheritParentData proves each reference passes
// exactly the second argument as the child's TemplateData: the child never
// sees the parent's variables.
func TestFeatureMessageRefDoesNotInheritParentData(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{
			ID:    "feat.child",
			Other: "child-only={{.ChildOnly}} name={{.Name}}",
		},
		&Message{
			ID:    "feat.parent",
			Other: "parent-only={{.ParentOnly}} child=[{{msg \"feat.child\" .Child}}]",
		},
	)
	l := NewLocalizer(b, "en")
	got, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.parent",
		TemplateData: map[string]interface{}{
			"ParentOnly": "PARENT_SECRET",
			"Child": map[string]interface{}{
				"ChildOnly": "CHILD_VALUE",
				"Name":      "child-name",
			},
		},
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	want := "parent-only=PARENT_SECRET child=[child-only=CHILD_VALUE name=child-name]"
	if got != want {
		t.Fatalf("want %q; got %q", want, got)
	}
	if strings.Contains(got, "PARENT_SECRET") && !strings.Contains(got, "parent-only=PARENT_SECRET") {
		t.Fatalf("child unexpectedly inherited parent data: %q", got)
	}

	// With missingkey=error the child referencing a key that exists only in the
	// parent data must fail inside the child execution, proving the child data
	// is the explicit argument rather than the parent data.
	b2 := NewBundle(language.English)
	mrftMustAdd(t, b2, language.English,
		&Message{
			ID:    "feat.child_leak",
			Other: "child={{.ChildOnly}} parent={{.ParentOnly}}",
		},
		&Message{
			ID:    "feat.parent_leak",
			Other: "p={{.ParentOnly}} {{msg \"feat.child_leak\" .Child}}",
		},
	)
	l2 := NewLocalizer(b2, "en")
	_, err = l2.Localize(&LocalizeConfig{
		MessageID:      "feat.parent_leak",
		TemplateParser: &template.TextParser{Option: "missingkey=error"},
		TemplateData: map[string]interface{}{
			"ParentOnly": "PARENT_SECRET",
			"Child":      map[string]interface{}{"ChildOnly": "CHILD_VALUE"},
		},
	})
	if err == nil {
		t.Fatal("expected child template execution error due to missing ParentOnly in child data")
	}
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("expected *MessageRefChainError; got %T: %v", err, err)
	}
	var execErr gotmpl.ExecError
	if !errors.As(err, &execErr) {
		t.Fatalf("expected underlying text/template ExecError; got %T: %v", err, err)
	}
	if !strings.Contains(execErr.Error(), "ParentOnly") {
		t.Fatalf("expected bottom error to mention ParentOnly; got %v", execErr)
	}
}

// TestFeatureMessageRefFallbackLanguageInconsistent verifies that a reference
// resolves with the same Localizer preferences but each message falls back to
// the bundle default language on its own, and that the child's plural rule is
// selected with the language actually resolved for the child.
func TestFeatureMessageRefFallbackLanguageInconsistent(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{
			ID:    "feat.common",
			One:   "common-en-one n={{.N}}",
			Other: "common-en-other n={{.N}}",
		},
		&Message{
			ID:    "feat.commonbad",
			Other: "CB {{msg \"feat.missing-deep\"}}",
		},
	)
	mrftMustAdd(t, b, mrftPlTag,
		&Message{
			ID:    "feat.plpage",
			Other: "PLPAGE {{msg \"feat.common\" .Args .Count}}",
		},
		&Message{
			ID:    "feat.plbadpage",
			Other: "PBP {{msg \"feat.commonbad\"}}",
		},
	)

	l := NewLocalizer(b, "pl")

	// count=2: Polish would select Few, but feat.common only exists in the
	// bundle default language English, so the English Other branch must render.
	got, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.plpage",
		TemplateData: map[string]interface{}{
			"Args":  map[string]string{"N": "2"},
			"Count": 2,
		},
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if want := "PLPAGE common-en-other n=2"; got != want {
		t.Fatalf("count=2 want %q; got %q", want, got)
	}

	got, err = l.Localize(&LocalizeConfig{
		MessageID: "feat.plpage",
		TemplateData: map[string]interface{}{
			"Args":  map[string]string{"N": "1"},
			"Count": 1,
		},
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if want := "PLPAGE common-en-one n=1"; got != want {
		t.Fatalf("count=1 want %q; got %q", want, got)
	}

	// White-box contract: the resolved tag for the fallback child is English and
	// its plural form comes from the English rule, not the Polish preference.
	childTag, childMT, _ := l.getMessageTemplate("feat.common", nil)
	if childMT == nil {
		t.Fatal("expected feat.common template")
	}
	if childTag != language.English {
		t.Fatalf("expected child actual tag en; got %s", childTag)
	}
	ops2, err := plural.NewOperands(2)
	if err != nil {
		t.Fatal(err)
	}
	if form := l.pluralForm(childTag, ops2); form != plural.Other {
		t.Fatalf("english rule for 2 should be Other; got %q", form)
	}
	if form := l.pluralForm(mrftPlTag, ops2); form != plural.Few {
		t.Fatalf("polish rule for 2 should be Few; got %q", form)
	}

	// The error chain records the different actual languages per frame.
	_, err = l.Localize(&LocalizeConfig{MessageID: "feat.plbadpage"})
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("expected chain error; got %T: %v", err, err)
	}
	wantIDs := []string{"feat.plbadpage", "feat.commonbad", "feat.missing-deep"}
	if len(chain.Chain) != len(wantIDs) {
		t.Fatalf("chain length = %d (%v); want %d", len(chain.Chain), chain.Chain, len(wantIDs))
	}
	for i, id := range wantIDs {
		if chain.Chain[i].MessageID != id {
			t.Errorf("chain[%d].MessageID = %q; want %q", i, chain.Chain[i].MessageID, id)
		}
	}
	if chain.Chain[0].Tag != mrftPlTag {
		t.Errorf("root frame tag = %s; want pl", chain.Chain[0].Tag)
	}
	if chain.Chain[1].Tag != language.English {
		t.Errorf("fallback child frame tag = %s; want en", chain.Chain[1].Tag)
	}
	var notFound *MessageNotFoundErr
	if !errors.As(err, &notFound) {
		t.Fatalf("expected bottom *MessageNotFoundErr via errors.As; got %v", err)
	}
	if notFound.MessageID != "feat.missing-deep" {
		t.Errorf("MessageNotFoundErr.MessageID = %q", notFound.MessageID)
	}
}

// TestFeatureMessageRefMissingChain asserts the complete chain, call positions
// and preservation of the bottom MessageNotFoundErr.
func TestFeatureMessageRefMissingChain(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{
			ID:    "feat.root_missing",
			Other: "root-line1\n{{msg \"feat.mid_missing\" .D}}\n",
		},
		&Message{
			ID:    "feat.mid_missing",
			Other: "mid-line1\nmid-line2\n{{msg \"feat.gone\" .D}}\n",
		},
	)
	l := NewLocalizer(b, "en")
	_, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.root_missing",
		TemplateData: map[string]interface{}{
			"D": map[string]string{"k": "v"},
		},
	})
	if err == nil {
		t.Fatal("expected missing-message error")
	}
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("expected *MessageRefChainError; got %T: %v", err, err)
	}
	wantIDs := []string{"feat.root_missing", "feat.mid_missing", "feat.gone"}
	if len(chain.Chain) != len(wantIDs) {
		t.Fatalf("chain = %v; want ids %v", chain.Chain, wantIDs)
	}
	for i, want := range wantIDs {
		if chain.Chain[i].MessageID != want {
			t.Errorf("Chain[%d] = %q; want %q", i, chain.Chain[i].MessageID, want)
		}
		if chain.Chain[i].Depth != i {
			t.Errorf("Chain[%d].Depth = %d; want %d", i, chain.Chain[i].Depth, i)
		}
	}
	// The reference to feat.mid_missing is on line 2 of the root source; the
	// reference to feat.gone is on line 3 of the mid source.
	if !strings.HasPrefix(chain.Chain[1].Position, "2:") {
		t.Errorf("Chain[1].Position = %q; want line 2", chain.Chain[1].Position)
	}
	if !strings.HasPrefix(chain.Chain[2].Position, "3:") {
		t.Errorf("Chain[2].Position = %q; want line 3", chain.Chain[2].Position)
	}
	if chain.Chain[0].Position != "" {
		t.Errorf("root frame Position should be empty; got %q", chain.Chain[0].Position)
	}
	var notFound *MessageNotFoundErr
	if !errors.As(err, &notFound) {
		t.Fatalf("errors.As should find *MessageNotFoundErr; err=%v", err)
	}
	if notFound.MessageID != "feat.gone" {
		t.Errorf("bottom not-found id = %q; want feat.gone", notFound.MessageID)
	}
	if notFound.Tag != language.English {
		t.Errorf("bottom not-found tag = %s; want en", notFound.Tag)
	}
	if !strings.Contains(err.Error(), "feat.root_missing") ||
		!strings.Contains(err.Error(), "feat.mid_missing") ||
		!strings.Contains(err.Error(), "feat.gone") {
		t.Errorf("chain error text should list every id and position:\n%s", err.Error())
	}
}

// TestFeatureMessageRefBadPluralCountChain asserts invalid child counts produce
// a full chain with the original invalidPluralCountErr reachable via errors.As.
func TestFeatureMessageRefBadPluralCountChain(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.counter", One: "{{.Label}} one", Other: "{{.Label}} other"},
		&Message{
			ID:    "feat.badcount_root",
			Other: "{{msg \"feat.counter\" .Args .Bad}}",
		},
		&Message{
			ID:    "feat.badcount_mid",
			Other: "{{msg \"feat.counter\" .Args \"not-a-number\"}}",
		},
		&Message{
			ID:    "feat.badcount_deep_root",
			Other: "{{msg \"feat.badcount_mid\" .D}}",
		},
	)
	l := NewLocalizer(b, "en")

	_, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.badcount_root",
		TemplateData: map[string]interface{}{
			"Args": map[string]string{"Label": "Widget"},
			"Bad":  "xyz",
		},
	})
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("expected chain error; got %T: %v", err, err)
	}
	if len(chain.Chain) != 2 || chain.Chain[1].MessageID != "feat.counter" {
		t.Fatalf("unexpected chain: %v", chain.Chain)
	}
	var ipc *invalidPluralCountErr
	if !errors.As(err, &ipc) {
		t.Fatalf("expected bottom *invalidPluralCountErr; got %v", err)
	}
	if ipc.messageID != "feat.counter" || ipc.pluralCount != "xyz" {
		t.Errorf("unexpected invalid count error: %#v", ipc)
	}

	// Multi-layer: the bad count is a literal third argument two references deep.
	_, err = l.Localize(&LocalizeConfig{
		MessageID:    "feat.badcount_deep_root",
		TemplateData: map[string]interface{}{"D": map[string]any{}},
	})
	if !errors.As(err, &chain) {
		t.Fatalf("deep case expected chain; got %v", err)
	}
	wantIDs := []string{"feat.badcount_deep_root", "feat.badcount_mid", "feat.counter"}
	if len(chain.Chain) != len(wantIDs) {
		t.Fatalf("deep chain = %v; want %v", chain.Chain, wantIDs)
	}
	for i, want := range wantIDs {
		if chain.Chain[i].MessageID != want {
			t.Errorf("deep Chain[%d] = %q; want %q", i, chain.Chain[i].MessageID, want)
		}
	}
	if !errors.As(err, &ipc) || ipc.messageID != "feat.counter" {
		t.Fatalf("deep case should preserve invalidPluralCountErr; got %v", err)
	}

	// A float64 count is rejected by plural.NewOperands (floats must be strings).
	_, err = l.Localize(&LocalizeConfig{
		MessageID: "feat.badcount_root",
		TemplateData: map[string]interface{}{
			"Args": map[string]string{"Label": "Widget"},
			"Bad":  1.5,
		},
	})
	if !errors.As(err, &ipc) {
		t.Fatalf("float count should yield invalidPluralCountErr; got %v", err)
	}
}

// TestFeatureMessageRefTemplateExecErrorMultiLayer asserts template execution
// errors deep in a chain are wrapped with the full chain and the original
// text/template ExecError remains discoverable with errors.As.
func TestFeatureMessageRefTemplateExecErrorMultiLayer(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.e_bottom", Other: "B {{.MissingKey}}"},
		&Message{ID: "feat.e_mid", Other: "M {{msg \"feat.e_bottom\" .}}"},
		&Message{ID: "feat.e_root", Other: "R {{msg \"feat.e_mid\" .D}}"},
		// Parse-time failure in a referenced template.
		&Message{ID: "feat.parse_bad", Other: "{{if}}"},
		&Message{ID: "feat.parse_root", Other: "{{msg \"feat.parse_bad\"}}"},
	)
	l := NewLocalizer(b, "en")

	_, err := l.Localize(&LocalizeConfig{
		MessageID:      "feat.e_root",
		TemplateParser: &template.TextParser{Option: "missingkey=error"},
		TemplateData:   map[string]interface{}{"D": map[string]interface{}{}},
	})
	if err == nil {
		t.Fatal("expected template execution error")
	}
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("expected *MessageRefChainError; got %T: %v", err, err)
	}
	wantIDs := []string{"feat.e_root", "feat.e_mid", "feat.e_bottom"}
	if len(chain.Chain) != len(wantIDs) {
		t.Fatalf("chain = %v; want %v", chain.Chain, wantIDs)
	}
	for i, want := range wantIDs {
		if chain.Chain[i].MessageID != want {
			t.Errorf("Chain[%d] = %q; want %q", i, chain.Chain[i].MessageID, want)
		}
	}
	var execErr gotmpl.ExecError
	if !errors.As(err, &execErr) {
		t.Fatalf("expected preserved *text/template ExecError; got %T: %v", err, err)
	}
	if !strings.Contains(execErr.Error(), "MissingKey") {
		t.Fatalf("bottom ExecError should mention MissingKey; got %v", execErr)
	}
	if chain.Chain[2].Position == "" {
		t.Error("deepest frame should record the msg call position in its parent")
	}

	// Parse errors in a child are preserved as the bottom error in the chain.
	_, err = l.Localize(&LocalizeConfig{MessageID: "feat.parse_root"})
	if !errors.As(err, &chain) || len(chain.Chain) != 2 {
		t.Fatalf("parse-error chain should have root+child frames; got %v", err)
	}
	if !strings.Contains(err.Error(), "missing value for if") {
		t.Fatalf("expected preserved parse error text; got %v", err)
	}
}

// TestFeatureMessageRefCycleAB verifies A->B->A terminates with an explainable
// cycle error keyed by message id and actual language, including self-cycles.
func TestFeatureMessageRefCycleAB(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.cycA", Other: "A->{{msg \"feat.cycB\"}}"},
		&Message{ID: "feat.cycB", Other: "B->{{msg \"feat.cycA\"}}"},
		&Message{ID: "feat.self", Other: "self->{{msg \"feat.self\"}}"},
	)
	l := NewLocalizer(b, "en")

	done := make(chan struct{})
	var err error
	go func() {
		_, err = l.Localize(&LocalizeConfig{MessageID: "feat.cycA"})
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(5 * time.Second):
		t.Fatal("A->B->A cycle did not terminate")
	}
	if err == nil {
		t.Fatal("expected cycle error")
	}
	var cycle *MessageRefCycleError
	if !errors.As(err, &cycle) {
		t.Fatalf("expected *MessageRefCycleError; got %T: %v", err, err)
	}
	if cycle.MessageID != "feat.cycA" || cycle.Tag != language.English {
		t.Errorf("cycle key = %q@%s; want feat.cycA@en", cycle.MessageID, cycle.Tag)
	}
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("cycle error should carry the full chain; got %v", err)
	}
	wantIDs := []string{"feat.cycA", "feat.cycB", "feat.cycA"}
	if len(chain.Chain) != 3 {
		t.Fatalf("cycle chain = %v; want %v", chain.Chain, wantIDs)
	}
	for i, want := range wantIDs {
		if chain.Chain[i].MessageID != want {
			t.Errorf("cycle Chain[%d] = %q; want %q", i, chain.Chain[i].MessageID, want)
		}
	}
	if !strings.Contains(err.Error(), "cycle") {
		t.Errorf("cycle error should be explainable; got %v", err)
	}

	_, err = l.Localize(&LocalizeConfig{MessageID: "feat.self"})
	if !errors.As(err, &cycle) || cycle.MessageID != "feat.self" {
		t.Fatalf("self-cycle should be detected; got %v", err)
	}
	if !errors.As(err, &chain) || len(chain.Chain) != 2 {
		t.Fatalf("self-cycle chain should be [self,self]; got %v", err)
	}
}

// TestFeatureMessageRefDepthLimit verifies the configurable depth cap and the
// default of 32.
func TestFeatureMessageRefDepthLimit(t *testing.T) {
	// Configured small limit.
	b := NewBundle(language.English)
	mrftAddChain(t, b, "feat.sd", 6, "LEAF_SD")
	l := NewLocalizer(b, "en")
	_, err := l.Localize(&LocalizeConfig{
		MessageID:          "feat.sd0",
		MessageRefMaxDepth: 2,
	})
	var depthErr *MessageRefDepthLimitError
	if !errors.As(err, &depthErr) {
		t.Fatalf("expected *MessageRefDepthLimitError; got %T: %v", err, err)
	}
	if depthErr.MaxDepth != 2 || depthErr.Depth != 3 {
		t.Errorf("depth error = max %d depth %d; want max 2 depth 3", depthErr.MaxDepth, depthErr.Depth)
	}
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("depth error should carry chain; got %v", err)
	}
	wantIDs := []string{"feat.sd0", "feat.sd1", "feat.sd2", "feat.sd3"}
	if len(chain.Chain) != len(wantIDs) {
		t.Fatalf("depth chain = %v; want %v", chain.Chain, wantIDs)
	}

	// Default limit: exactly 32 reference edges (33 nodes) succeeds.
	b2 := NewBundle(language.English)
	mrftAddChain(t, b2, "feat.ok", 33, "LEAF_OK_32")
	l2 := NewLocalizer(b2, "en")
	got, err := l2.Localize(&LocalizeConfig{MessageID: "feat.ok0"})
	if err != nil {
		t.Fatalf("chain at default depth 32 should succeed; got %v", err)
	}
	if !strings.HasSuffix(got, "LEAF_OK_32") {
		t.Fatalf("expected leaf output at depth 32; got %q", got)
	}

	// 33 reference edges (34 nodes) exceeds the default cap of 32.
	b3 := NewBundle(language.English)
	mrftAddChain(t, b3, "feat.big", 34, "LEAF_BIG_33")
	l3 := NewLocalizer(b3, "en")
	_, err = l3.Localize(&LocalizeConfig{MessageID: "feat.big0"})
	if !errors.As(err, &depthErr) {
		t.Fatalf("expected default depth limit error; got %T: %v", err, err)
	}
	if depthErr.MaxDepth != DefaultMessageRefDepth || depthErr.Depth != 33 {
		t.Errorf("default depth error = max %d depth %d; want max 32 depth 33", depthErr.MaxDepth, depthErr.Depth)
	}

	// A non-positive configured value falls back to the default.
	_, err = l3.Localize(&LocalizeConfig{MessageID: "feat.big0", MessageRefMaxDepth: 0})
	if !errors.As(err, &depthErr) || depthErr.MaxDepth != 32 {
		t.Fatalf("zero depth should default to 32; got %v", err)
	}
}

// mrftAddChain adds n messages prefix+0 .. prefix+(n-1). Each non-leaf node
// renders its index and references the next node; the last node renders leaf.
func mrftAddChain(t *testing.T, b *Bundle, prefix string, n int, leaf string) {
	t.Helper()
	msgs := make([]*Message, 0, n)
	for i := 0; i < n; i++ {
		id := fmt.Sprintf("%s%d", prefix, i)
		if i == n-1 {
			msgs = append(msgs, &Message{ID: id, Other: leaf})
			continue
		}
		next := fmt.Sprintf("%s%d", prefix, i+1)
		msgs = append(msgs, &Message{
			ID:    id,
			Other: fmt.Sprintf("node%d {{msg %q}}", i, next),
		})
	}
	mrftMustAdd(t, b, language.English, msgs...)
}

// TestFeatureMessageRefDiamond verifies that the same child referenced from
// two sibling branches (and twice with different data) is not mistaken for a
// cycle because the reference stack is a proper push/pop call stack.
func TestFeatureMessageRefDiamond(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.dcommon", Other: "COMMON({{.V}})"},
		&Message{ID: "feat.dleft", Other: "L({{.V}})->{{msg \"feat.dcommon\" .}}"},
		&Message{ID: "feat.dright", Other: "R({{.V}})->{{msg \"feat.dcommon\" .}}"},
		&Message{ID: "feat.droot", Other: "ROOT:{{msg \"feat.dleft\" .D}}|{{msg \"feat.dright\" .D}}"},
		&Message{ID: "feat.dtwice", Other: "[{{msg \"feat.dcommon\" .M1}}]/[{{msg \"feat.dcommon\" .M2}}]"},
	)
	l := NewLocalizer(b, "en")

	got, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.droot",
		TemplateData: map[string]interface{}{
			"D": map[string]string{"V": "shared"},
		},
	})
	if err != nil {
		t.Fatalf("diamond chain unexpected error: %v", err)
	}
	want := "ROOT:L(shared)->COMMON(shared)|R(shared)->COMMON(shared)"
	if got != want {
		t.Fatalf("diamond want %q; got %q", want, got)
	}

	got, err = l.Localize(&LocalizeConfig{
		MessageID: "feat.dtwice",
		TemplateData: map[string]interface{}{
			"M1": map[string]string{"V": "one"},
			"M2": map[string]string{"V": "two"},
		},
	})
	if err != nil {
		t.Fatalf("same-child-twice unexpected error: %v", err)
	}
	if want := "[COMMON(one)]/[COMMON(two)]"; got != want {
		t.Fatalf("twice want %q; got %q", want, got)
	}
}

// mrftStubParser is a minimal template.Parser that records it was used and
// returns the source unchanged; it cannot host the built-in msg function.
type mrftStubParser struct {
	parsed int
}

func (p *mrftStubParser) Parse(src, _, _ string) (template.ParsedTemplate, error) {
	p.parsed++
	return mrftStubParsed{src: src}, nil
}

func (p *mrftStubParser) Cacheable() bool { return false }

type mrftStubParsed struct{ src string }

func (p mrftStubParsed) Execute(any) (string, error) { return p.src, nil }

// TestFeatureMessageRefUnsupportedParser verifies explicit enablement with a
// parser that cannot provide msg returns the typed unsupported error instead
// of silently switching engines, while legacy parser behavior is preserved
// when the feature is not explicitly enabled.
func TestFeatureMessageRefUnsupportedParser(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.usex", Other: "before {{msg \"feat.phrase\"}} after"},
		&Message{ID: "feat.phrase", Other: "PHRASE"},
	)
	l := NewLocalizer(b, "en")

	// Custom third-party parser + explicit enable -> typed unsupported error.
	stub := &mrftStubParser{}
	_, err := l.Localize(&LocalizeConfig{
		MessageID:         "feat.usex",
		EnableMessageRefs: true,
		TemplateParser:    stub,
	})
	if !errors.Is(err, ErrMessageRefsParserUnsupported) {
		t.Fatalf("expected errors.Is(err, ErrMessageRefsParserUnsupported); got %v", err)
	}
	var unsupported *MessageRefParserUnsupportedError
	if !errors.As(err, &unsupported) {
		t.Fatalf("expected *MessageRefParserUnsupportedError; got %T: %v", err, err)
	}
	if stub.parsed != 0 {
		t.Fatalf("unsupported parser must not be invoked; parsed=%d", stub.parsed)
	}

	// IdentityParser + explicit enable -> same unsupported error.
	_, err = l.Localize(&LocalizeConfig{
		MessageID:         "feat.usex",
		EnableMessageRefs: true,
		TemplateParser:    template.IdentityParser{},
	})
	if !errors.Is(err, ErrMessageRefsParserUnsupported) {
		t.Fatalf("IdentityParser explicit enable should be unsupported; got %v", err)
	}

	// Without explicit enable, a custom parser keeps its legacy behavior
	// (IdentityParser returns the raw source, including the literal msg text).
	raw := "before {{msg \"feat.phrase\"}} after"
	got, err := l.Localize(&LocalizeConfig{
		MessageID:      "feat.usex",
		TemplateParser: template.IdentityParser{},
	})
	if err != nil {
		t.Fatalf("legacy IdentityParser path should not error; got %v", err)
	}
	if got != raw {
		t.Fatalf("legacy parser output = %q; want raw source %q", got, raw)
	}

	// Explicit enable with the default text/template parser works.
	got, err = l.Localize(&LocalizeConfig{
		MessageID:         "feat.usex",
		EnableMessageRefs: true,
	})
	if err != nil {
		t.Fatalf("explicit enable with default parser should work; got %v", err)
	}
	if want := "before PHRASE after"; got != want {
		t.Fatalf("want %q; got %q", want, got)
	}

	// Explicit enable with a user-configured *template.TextParser works and
	// preserves the user's own functions.
	b2 := NewBundle(language.English)
	mrftMustAdd(t, b2, language.English,
		&Message{ID: "feat.up", Other: "{{userFn}}-{{msg \"feat.phrase2\"}}"},
		&Message{ID: "feat.phrase2", Other: "P2"},
	)
	l2 := NewLocalizer(b2, "en")
	got, err = l2.Localize(&LocalizeConfig{
		MessageID:         "feat.up",
		EnableMessageRefs: true,
		TemplateParser: &template.TextParser{
			Funcs: gotmpl.FuncMap{"userFn": func() string { return "USER" }},
		},
	})
	if err != nil {
		t.Fatalf("TextParser with user funcs + refs should work; got %v", err)
	}
	if want := "USER-P2"; got != want {
		t.Fatalf("want %q; got %q", want, got)
	}
}

// TestFeatureMessageRefCustomFuncsCoexist ensures caller-provided functions
// keep working in both root and referenced templates alongside msg.
func TestFeatureMessageRefCustomFuncsCoexist(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.cf_phrase", Other: `{{shout "phrase"}}`},
		&Message{ID: "feat.cf_root", Other: `root={{shout "hello"}} ref={{msg "feat.cf_phrase"}}`},
	)
	l := NewLocalizer(b, "en")
	got, err := l.Localize(&LocalizeConfig{
		MessageID: "feat.cf_root",
		Funcs: gotmpl.FuncMap{
			"shout": func(s string) string { return strings.ToUpper(s) + "!" },
		},
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if want := "root=HELLO! ref=PHRASE!"; got != want {
		t.Fatalf("want %q; got %q", want, got)
	}
}

// TestFeatureMessageRefEntryPoints confirms Localize and MustLocalize surface
// reference-chain errors through the standard entry points.
func TestFeatureMessageRefEntryPoints(t *testing.T) {
	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "feat.entry_root", Other: `{{msg "feat.entry_missing"}}`},
	)
	l := NewLocalizer(b, "en")
	_, err := l.Localize(&LocalizeConfig{MessageID: "feat.entry_root"})
	var chain *MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("Localize should return chain error; got %v", err)
	}
	func() {
		defer func() {
			r := recover()
			if r == nil {
				t.Fatal("MustLocalize should panic on chain error")
			}
			panicErr, ok := r.(error)
			if !ok {
				t.Fatalf("panic value %#v is not an error", r)
			}
			var chain *MessageRefChainError
			if !errors.As(panicErr, &chain) {
				t.Fatalf("MustLocalize panic should carry chain; got %v", r)
			}
		}()
		l.MustLocalize(&LocalizeConfig{MessageID: "feat.entry_root"})
	}()
}

// TestFeatureMessageRefConcurrentIsolation runs mixed successful, cycle,
// missing-message and bad-count chains across many goroutines released by a
// barrier. Every call uses the same Localizer and in-memory Bundle; a shared
// reference stack would leak frames between calls and produce mismatched
// outputs or wrong chain errors (and the race detector flags unsynchronized
// shared state).
func TestFeatureMessageRefConcurrentIsolation(t *testing.T) {
	const goroutines = 32
	const iterations = 25

	b := NewBundle(language.English)
	mrftMustAdd(t, b, language.English,
		&Message{ID: "cc.leaf", Other: "leaf g={{.G}} i={{.I}} k={{.K}}"},
		&Message{
			ID:    "cc.root",
			Other: "root g={{.G}} i={{.I}} k={{.K}} child={{msg \"cc.leaf\" .Leaf}}",
		},
		&Message{ID: "cc.cycleA", Other: "A>{{msg \"cc.cycleB\"}}"},
		&Message{ID: "cc.cycleB", Other: "B>{{msg \"cc.cycleA\"}}"},
		&Message{ID: "cc.missingRoot", Other: "M{{msg \"cc.nope\"}}"},
		&Message{ID: "cc.badRoot", Other: "B{{msg \"cc.leaf\" .Leaf .Bad}}"},
	)
	l := NewLocalizer(b, "en")

	start := make(chan struct{})
	var wg sync.WaitGroup
	var mu sync.Mutex
	var problems []string

	for g := 0; g < goroutines; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			<-start
			for i := 0; i < iterations; i++ {
				if problem := mrftConcurrentOnce(l, g, i); problem != "" {
					mu.Lock()
					problems = append(problems, fmt.Sprintf("g=%d i=%d: %s", g, i, problem))
					mu.Unlock()
				}
			}
		}(g)
	}
	close(start)
	wg.Wait()

	if len(problems) > 0 {
		t.Fatalf("concurrent chain isolation failures (%d):\n%s", len(problems), strings.Join(problems, "\n"))
	}
}

// mrftConcurrentOnce exercises one scenario chosen by (g+i)%4 and returns a
// non-empty description when the call result does not match expectations.
func mrftConcurrentOnce(l *Localizer, g, i int) string {
	scenario := (g + i) % 4
	switch scenario {
	case 0:
		k := g*1000 + i
		data := map[string]interface{}{
			"G": g, "I": i, "K": k,
			"Leaf": map[string]interface{}{"G": g, "I": i, "K": k},
		}
		got, err := l.Localize(&LocalizeConfig{MessageID: "cc.root", TemplateData: data})
		if err != nil {
			return fmt.Sprintf("success scenario error: %v", err)
		}
		want := fmt.Sprintf("root g=%d i=%d k=%d child=leaf g=%d i=%d k=%d", g, i, k, g, i, k)
		if got != want {
			return fmt.Sprintf("output mismatch:\nwant %q\n got %q", want, got)
		}
	case 1:
		_, err := l.Localize(&LocalizeConfig{MessageID: "cc.cycleA"})
		var cycle *MessageRefCycleError
		if !errors.As(err, &cycle) {
			return fmt.Sprintf("cycle scenario: expected cycle error, got %T %v", err, err)
		}
		var chain *MessageRefChainError
		if !errors.As(err, &chain) || len(chain.Chain) != 3 {
			return fmt.Sprintf("cycle scenario: expected 3-frame chain, got %v", err)
		}
		ids := []string{chain.Chain[0].MessageID, chain.Chain[1].MessageID, chain.Chain[2].MessageID}
		if strings.Join(ids, ",") != "cc.cycleA,cc.cycleB,cc.cycleA" {
			return fmt.Sprintf("cycle scenario: wrong chain %v", ids)
		}
	case 2:
		_, err := l.Localize(&LocalizeConfig{MessageID: "cc.missingRoot"})
		var nf *MessageNotFoundErr
		if !errors.As(err, &nf) || nf.MessageID != "cc.nope" {
			return fmt.Sprintf("missing scenario: expected cc.nope not-found, got %v", err)
		}
	case 3:
		_, err := l.Localize(&LocalizeConfig{
			MessageID: "cc.badRoot",
			TemplateData: map[string]interface{}{
				"Leaf": map[string]interface{}{"G": g, "I": i},
				"Bad":  fmt.Sprintf("bad-%d-%d", g, i),
			},
		})
		var ipc *invalidPluralCountErr
		if !errors.As(err, &ipc) || ipc.messageID != "cc.leaf" {
			return fmt.Sprintf("bad-count scenario: expected invalidPluralCountErr for cc.leaf, got %v", err)
		}
	}
	return ""
}
