package main

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/BurntSushi/toml"
	"github.com/nicksnyder/go-i18n/v2/i18n"
	"golang.org/x/text/language"
)

func newExampleBundle(t *testing.T) *i18n.Bundle {
	t.Helper()
	bundle := i18n.NewBundle(language.English)
	bundle.RegisterUnmarshalFunc("toml", toml.Unmarshal)
	bundle.MustRegisterMessageContracts(&i18n.MessageContract{
		ID: "OrderSummary",
		Params: []*i18n.Param{
			{Name: "OrderNumber", Type: i18n.ParamString},
			{Name: "Name", Type: i18n.ParamString},
			{Name: "Total", Type: i18n.ParamNumber},
			{
				Name: "Items", Type: i18n.ParamList,
				Elem: &i18n.Param{
					Type: i18n.ParamObject,
					Fields: []*i18n.Param{
						{Name: "Name", Type: i18n.ParamString},
						{Name: "Quantity", Type: i18n.ParamNumber},
						{Name: "Tags", Type: i18n.ParamList,
							Elem: &i18n.Param{Type: i18n.ParamString}},
					},
				},
			},
		},
	})
	bundle.MustLoadMessageFile("active.es.toml")
	return bundle
}

func orderData() map[string]interface{} {
	return map[string]interface{}{
		"OrderNumber": "A-1042",
		"Name":        "Bob",
		"Total":       2,
		"Items": []map[string]interface{}{
			{"Name": "Coffee mug", "Quantity": 2, "Tags": []string{"kitchen", "sale"}},
			{"Name": "Notebook", "Quantity": 1, "Tags": []string{"office"}},
		},
	}
}

func orderDefaultMessage() *i18n.Message {
	return &i18n.Message{
		ID: "OrderSummary",
		One: "Order {{.OrderNumber}} — {{.Name}} bought one item:\n" +
			"{{range $item := .Items}}- {{$item.Quantity}}x {{$item.Name}}" +
			"{{range $tag := $item.Tags}} ({{$tag}}){{end}}\n{{end}}",
		Other: "Order {{.OrderNumber}} — {{.Name}} bought {{.Total}} items:\n" +
			"{{range $item := .Items}}- {{$item.Quantity}}x {{$item.Name}}" +
			"{{range $tag := $item.Tags}} ({{$tag}}){{end}}\n{{end}}",
	}
}

// TestExampleOrderSummary renders the contracted page message in two
// languages, across plural branches and with nested range variables.
func TestExampleOrderSummary(t *testing.T) {
	bundle := newExampleBundle(t)

	en := i18n.NewLocalizer(bundle, "en")
	es := i18n.NewLocalizer(bundle, "es")

	// English "other" branch (two items) using the in-code default message.
	enOther, err := en.Localize(&i18n.LocalizeConfig{
		MessageID:      "OrderSummary",
		DefaultMessage: orderDefaultMessage(),
		PluralCount:    2,
		TemplateData:   orderData(),
	})
	if err != nil {
		t.Fatalf("en other: %v", err)
	}
	for _, want := range []string{"bought 2 items", "2x Coffee mug (kitchen) (sale)", "1x Notebook (office)"} {
		if !strings.Contains(enOther, want) {
			t.Fatalf("en other missing %q:\n%s", want, enOther)
		}
	}

	// English "one" branch.
	data := orderData()
	data["Items"] = []map[string]interface{}{
		{"Name": "Coffee mug", "Quantity": 1, "Tags": []string{"kitchen"}},
	}
	data["Total"] = 1
	enOne, err := en.Localize(&i18n.LocalizeConfig{
		MessageID:      "OrderSummary",
		DefaultMessage: orderDefaultMessage(),
		PluralCount:    1,
		TemplateData:   data,
	})
	if err != nil {
		t.Fatalf("en one: %v", err)
	}
	if !strings.Contains(enOne, "bought one item") || !strings.Contains(enOne, "1x Coffee mug (kitchen)") {
		t.Fatalf("en one rendered wrong:\n%s", enOne)
	}

	// Spanish branches come from active.es.toml and are checked against the
	// same contract while loading.
	esOther, err := es.Localize(&i18n.LocalizeConfig{
		MessageID:    "OrderSummary",
		PluralCount:  2,
		TemplateData: orderData(),
	})
	if err != nil {
		t.Fatalf("es other: %v", err)
	}
	if !strings.Contains(esOther, "compró 2 artículos") || !strings.Contains(esOther, "(sale)") {
		t.Fatalf("es other rendered wrong:\n%s", esOther)
	}
}

// TestExampleBrokenTranslationFailsAndLeavesBundleUsable shows that a
// translation violating the contract fails to load and does not replace
// previously loaded messages.
func TestExampleBrokenTranslationFailsAndLeavesBundleUsable(t *testing.T) {
	bundle := newExampleBundle(t)

	dir := t.TempDir()
	brokenPath := filepath.Join(dir, "active.es.toml")
	broken := []byte(`
[OrderSummary]
other = "Pedido {{.OrdrNumber}}"
`)
	if err := os.WriteFile(brokenPath, broken, 0o600); err != nil {
		t.Fatal(err)
	}

	if _, err := bundle.LoadMessageFile(brokenPath); err == nil ||
		!strings.Contains(err.Error(), "OrdrNumber") {
		t.Fatalf("expected a contract error naming OrdrNumber; got %v", err)
	}

	// The previously loaded Spanish translation still renders.
	got, err := i18n.NewLocalizer(bundle, "es").Localize(&i18n.LocalizeConfig{
		MessageID:    "OrderSummary",
		PluralCount:  2,
		TemplateData: orderData(),
	})
	if err != nil {
		t.Fatalf("bundle unusable after failed load: %v", err)
	}
	if !strings.Contains(got, "compró 2 artículos") {
		t.Fatalf("existing translation was lost:\n%s", got)
	}
}
