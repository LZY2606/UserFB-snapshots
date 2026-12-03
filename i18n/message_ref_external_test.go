package i18n_test

import (
	"errors"
	"testing"

	"github.com/nicksnyder/go-i18n/v2/i18n"
	"github.com/nicksnyder/go-i18n/v2/i18n/template"
	"golang.org/x/text/language"
)

// TestFeatureMessageRefPublicAPI exercises the feature purely through the
// exported API (as an external consumer or an external test package would).
func TestFeatureMessageRefPublicAPI(t *testing.T) {
	b := i18n.NewBundle(language.English)
	if err := b.AddMessages(language.English,
		&i18n.Message{
			ID:    "items",
			One:   "{{.Label}}: {{.Count}} item",
			Other: "{{.Label}}: {{.Count}} items",
		},
		&i18n.Message{
			ID:    "cart",
			Other: `Cart: {{msg "items" .Args .Count}}`,
		},
		&i18n.Message{
			ID:    "ext_bad",
			Other: `outer {{msg "ext_mid"}}`,
		},
		&i18n.Message{
			ID:    "ext_mid",
			Other: `middle {{msg "ext_missing"}}`,
		},
	); err != nil {
		t.Fatal(err)
	}
	l := i18n.NewLocalizer(b, "en")

	// Headline syntax from the task specification.
	got, err := l.Localize(&i18n.LocalizeConfig{
		MessageID: "cart",
		TemplateData: map[string]interface{}{
			"Args":  map[string]interface{}{"Label": "Widget", "Count": 2},
			"Count": 2,
		},
	})
	if err != nil {
		t.Fatalf("headline msg call failed: %v", err)
	}
	if want := "Cart: Widget: 2 items"; got != want {
		t.Fatalf("want %q; got %q", want, got)
	}

	// The complete chain and the bottom exported error are reachable via
	// errors.As from outside the package.
	_, err = l.Localize(&i18n.LocalizeConfig{MessageID: "ext_bad"})
	var chain *i18n.MessageRefChainError
	if !errors.As(err, &chain) {
		t.Fatalf("expected *i18n.MessageRefChainError; got %T: %v", err, err)
	}
	if len(chain.Chain) != 3 {
		t.Fatalf("chain length = %d; chain = %v", len(chain.Chain), chain.Chain)
	}
	if chain.Chain[0].MessageID != "ext_bad" ||
		chain.Chain[1].MessageID != "ext_mid" ||
		chain.Chain[2].MessageID != "ext_missing" {
		t.Fatalf("unexpected chain ids: %v", chain.Chain)
	}
	if chain.Chain[1].Position == "" || chain.Chain[2].Position == "" {
		t.Fatalf("every reference frame should record a call position: %v", chain.Chain)
	}
	var notFound *i18n.MessageNotFoundErr
	if !errors.As(err, &notFound) {
		t.Fatalf("expected *i18n.MessageNotFoundErr via errors.As; got %v", err)
	}
	if notFound.MessageID != "ext_missing" {
		t.Fatalf("bottom error id = %q", notFound.MessageID)
	}

	// Explicit enablement with an unsupported user parser reports the typed
	// unsupported error and does not fall back to another engine.
	_, err = l.Localize(&i18n.LocalizeConfig{
		MessageID:         "cart",
		EnableMessageRefs: true,
		TemplateParser:    template.IdentityParser{},
	})
	if !errors.Is(err, i18n.ErrMessageRefsParserUnsupported) {
		t.Fatalf("expected ErrMessageRefsParserUnsupported; got %v", err)
	}
	var unsupported *i18n.MessageRefParserUnsupportedError
	if !errors.As(err, &unsupported) {
		t.Fatalf("expected *i18n.MessageRefParserUnsupportedError; got %T", err)
	}

	// Depth configuration is exposed on LocalizeConfig and the exported
	// depth-limit error is reachable from outside the package.
	_, err = l.Localize(&i18n.LocalizeConfig{
		MessageID:          "ext_bad",
		MessageRefMaxDepth: 1,
	})
	var depthErr *i18n.MessageRefDepthLimitError
	if !errors.As(err, &depthErr) {
		t.Fatalf("expected *i18n.MessageRefDepthLimitError with MaxDepth=1; got %T: %v", err, err)
	}
	if depthErr.MaxDepth != 1 {
		t.Fatalf("MaxDepth = %d; want 1", depthErr.MaxDepth)
	}
}
