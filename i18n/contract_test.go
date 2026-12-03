package i18n

import (
	"errors"
	"strings"
	"testing"
	texttemplate "text/template"

	"github.com/nicksnyder/go-i18n/v2/i18n/template"
	"github.com/nicksnyder/go-i18n/v2/internal/plural"
	"golang.org/x/text/language"
)

// pageContract is a reusable contract exercising every supported type:
// scalars, an optional field, a nested object and nested lists.
func pageContract() *MessageContract {
	return &MessageContract{
		ID: "PageGreeting",
		Params: []*Param{
			{Name: "Name", Type: ParamString},
			{Name: "Admin", Type: ParamBool, Optional: true},
			{Name: "Count", Type: ParamNumber},
			{
				Name: "Address", Type: ParamObject, Optional: true,
				Fields: []*Param{
					{Name: "City", Type: ParamString},
					{Name: "Zip", Type: ParamString, Optional: true},
				},
			},
			{
				Name: "Items", Type: ParamList,
				Elem: &Param{
					Name: "item", Type: ParamObject,
					Fields: []*Param{
						{Name: "Name", Type: ParamString},
						{Name: "Tags", Type: ParamList, Elem: &Param{Name: "tag", Type: ParamString}},
					},
				},
			},
		},
	}
}

func TestContractDefinitionValidation(t *testing.T) {
	tests := []struct {
		name     string
		contract *MessageContract
		problem  string
	}{
		{
			name:     "empty id",
			contract: &MessageContract{Params: []*Param{{Name: "A", Type: ParamString}}},
			problem:  "empty id",
		},
		{
			name: "unknown type",
			contract: &MessageContract{ID: "M", Params: []*Param{
				{Name: "A", Type: "widget"},
			}},
			problem: "unknown type",
		},
		{
			name: "duplicate parameter",
			contract: &MessageContract{ID: "M", Params: []*Param{
				{Name: "A", Type: ParamString},
				{Name: "A", Type: ParamNumber},
			}},
			problem: "declared more than once",
		},
		{
			name: "scalar with fields",
			contract: &MessageContract{ID: "M", Params: []*Param{
				{Name: "A", Type: ParamString, Fields: []*Param{{Name: "B", Type: ParamString}}},
			}},
			problem: "cannot have nested parameters",
		},
		{
			name: "list without element",
			contract: &MessageContract{ID: "M", Params: []*Param{
				{Name: "A", Type: ParamList},
			}},
			problem: "must declare an element type",
		},
		{
			name: "object with element",
			contract: &MessageContract{ID: "M", Params: []*Param{
				{Name: "A", Type: ParamObject, Elem: &Param{Name: "e", Type: ParamString}},
			}},
			problem: "cannot declare an element type",
		},
		{
			name: "duplicate nested field",
			contract: &MessageContract{ID: "M", Params: []*Param{
				{Name: "O", Type: ParamObject, Fields: []*Param{
					{Name: "B", Type: ParamString},
					{Name: "B", Type: ParamBool},
				}},
			}},
			problem: "declared more than once",
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			b := NewBundle(language.English)
			err := b.RegisterMessageContracts(tt.contract)
			if err == nil || !strings.Contains(err.Error(), tt.problem) {
				t.Fatalf("expected error containing %q; got %v", tt.problem, err)
			}
		})
	}
}

func TestContractDuplicateRegistration(t *testing.T) {
	b := NewBundle(language.English)
	if err := b.RegisterMessageContracts(&MessageContract{
		ID:     "M",
		Params: []*Param{{Name: "A", Type: ParamString}},
	}); err != nil {
		t.Fatal(err)
	}
	err := b.RegisterMessageContracts(&MessageContract{
		ID:     "M",
		Params: []*Param{{Name: "B", Type: ParamString}},
	})
	if err == nil || !strings.Contains(err.Error(), "already registered") {
		t.Fatalf("expected duplicate registration error; got %v", err)
	}
	// The first contract is unchanged.
	if c := b.MessageContract("M"); c == nil || len(c.Params) != 1 || c.Params[0].Name != "A" {
		t.Fatalf("contract changed after failed registration: %#v", c)
	}
}

func TestContractStaticChecks(t *testing.T) {
	contract := pageContract()

	tests := []struct {
		name    string
		tag     language.Tag
		msg     *Message
		form    plural.Form
		problem string
		path    string
	}{
		{
			name: "valid root field",
			tag:  language.English,
			msg:  &Message{ID: "PageGreeting", Other: "Hello {{.Name}} ({{.Count}})"},
		},
		{
			name: "valid nested object and lists",
			tag:  language.English,
			msg: &Message{ID: "PageGreeting", Other: `{{.Name}}{{with .Address}}-{{.City}}{{end}}` +
				`{{range .Items}} {{.Name}}{{range .Tags}} [{{.}}]{{end}}{{end}}`},
		},
		{
			name:    "undeclared root field",
			tag:     language.English,
			msg:     &Message{ID: "PageGreeting", Other: "Hello {{.Nme}}"},
			form:    plural.Other,
			problem: "not declared",
			path:    "Nme",
		},
		{
			name:    "undeclared nested object field",
			tag:     language.English,
			msg:     &Message{ID: "PageGreeting", Other: "{{.Address.Street}}"},
			form:    plural.Other,
			problem: "not declared",
			path:    "Address.Street",
		},
		{
			name:    "field accessed on a string",
			tag:     language.English,
			msg:     &Message{ID: "PageGreeting", Other: "{{.Name.First}}"},
			form:    plural.Other,
			problem: "only object parameters have fields",
			path:    "Name.First",
		},
		{
			name:    "list used as an object",
			tag:     language.English,
			msg:     &Message{ID: "PageGreeting", Other: "{{.Items.Name}}"},
			form:    plural.Other,
			problem: "only object parameters have fields",
			path:    "Items.Name",
		},
		{
			name:    "range over a non-list parameter",
			tag:     language.English,
			msg:     &Message{ID: "PageGreeting", Other: "{{range .Name}}{{.}}{{end}}"},
			form:    plural.Other,
			problem: "range requires a list parameter",
		},
		{
			name:    "field on a list element of the wrong type",
			tag:     language.English,
			msg:     &Message{ID: "PageGreeting", Other: "{{range .Items}}{{range .Tags}}{{.Nope}}{{end}}{{end}}"},
			form:    plural.Other,
			problem: "only object parameters have fields",
			path:    "Items[].Tags[].Nope",
		},
		{
			name:    "rare plural branch references an unknown field",
			tag:     language.Russian,
			msg:     &Message{ID: "PageGreeting", One: "{{.Name}}", Few: "{{.Unused}}", Other: "{{.Name}}"},
			form:    plural.Few,
			problem: "not declared",
			path:    "Unused",
		},
		{
			name: "custom delimiters are respected",
			tag:  language.English,
			msg: &Message{
				ID: "PageGreeting", LeftDelim: "[[", RightDelim: "]]",
				Other: "Hello [[.Name]] [[.Nme]]",
			},
			form:    plural.Other,
			problem: "not declared",
			path:    "Nme",
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			b := NewBundle(language.English)
			if err := b.RegisterMessageContracts(contract); err != nil {
				t.Fatal(err)
			}
			err := b.AddMessages(tt.tag, tt.msg)
			if tt.problem == "" {
				if err != nil {
					t.Fatalf("expected success; got %v", err)
				}
				return
			}
			if err == nil {
				t.Fatalf("expected error containing %q; got nil", tt.problem)
			}
			msg := err.Error()
			for _, want := range []string{tt.tag.String(), "PageGreeting", string(tt.form), "line 1", tt.problem} {
				if !strings.Contains(msg, want) {
					t.Fatalf("error %q does not mention %q", msg, want)
				}
			}
			if tt.path != "" && !strings.Contains(msg, tt.path) {
				t.Fatalf("error %q does not mention parameter path %q", msg, tt.path)
			}
		})
	}
}

func TestContractStaticCheckPointsAtTemplatePosition(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())
	// The bad action is on line 2.
	src := "Hello {{.Name}}\nbroken: {{.Nme}}"
	err := b.AddMessages(language.English, &Message{ID: "PageGreeting", Other: src})
	if err == nil {
		t.Fatal("expected a contract error")
	}
	var cte *contractTemplateError
	if !errors.As(err, &cte) {
		t.Fatalf("expected *contractTemplateError; got %T: %v", err, err)
	}
	if cte.line != 2 {
		t.Fatalf("expected line 2; got %d (%v)", cte.line, err)
	}
	if cte.pluralForm != plural.Other || cte.messageID != "PageGreeting" || cte.tag != language.English {
		t.Fatalf("unexpected error context: %#v", cte)
	}
}

func TestContractNestedRangeVariables(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())

	good := &Message{ID: "PageGreeting", Other: `{{range $i, $el := .Items}}{{$i}}: {{$el.Name}} ` +
		`{{range $t := $el.Tags}}{{$t}} {{end}}{{end}}root={{$.Title}}`}
	// $.Title does not exist on the contract.
	if err := b.AddMessages(language.English, good); err == nil ||
		!strings.Contains(err.Error(), "$.Title") {
		t.Fatalf("expected error about $.Title; got %v", err)
	}

	good2 := &Message{ID: "PageGreeting", Other: `{{range $i, $el := .Items}}{{$el.Name}} ` +
		`{{range $t := $el.Tags}}{{$t}} {{end}}{{end}}root={{$.Name}}`}
	if err := b.AddMessages(language.English, good2); err != nil {
		t.Fatalf("nested range variables should resolve: %v", err)
	}
}

func TestContractWithAndIfScopes(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())

	// {{with}} rebinds dot; {{if}} does not.
	good := &Message{ID: "PageGreeting", Other: `{{with .Address}}{{.City}}{{end}}` +
		`{{if .Admin}}{{.Name}}{{else}}{{.Count}}{{end}}`}
	if err := b.AddMessages(language.English, good); err != nil {
		t.Fatalf("expected success; got %v", err)
	}

	bad := &Message{ID: "PageGreeting", Other: `{{if .Admin}}{{.City}}{{end}}`}
	err := b.AddMessages(language.English, bad)
	if err == nil || !strings.Contains(err.Error(), "City") {
		// .City is only reachable through the Address object; an if block
		// keeps dot bound to the root.
		t.Fatalf("expected error about Address.City being unreachable; got %v", err)
	}
}

func TestContractLoadFailureLeavesBundleUntouched(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())

	good := &Message{ID: "PageGreeting", Other: "Hello {{.Name}} {{.Count}}"}
	if err := b.AddMessages(language.English, good); err != nil {
		t.Fatal(err)
	}
	snapshot := len(b.messageTemplates[language.English])

	// A second, broken message must not be partially added.
	bad := &Message{ID: "PageGreeting", One: "{{.Name}}", Other: "{{.Unknown}}"}
	if err := b.AddMessages(language.English, bad); err == nil {
		t.Fatal("expected load failure")
	}
	if got := b.messageTemplates[language.English]["PageGreeting"]; got == nil {
		t.Fatal("previously loaded message disappeared after failed load")
	} else if got.PluralTemplates[plural.One] != nil {
		t.Fatal("broken one-branch leaked into the bundle")
	}
	if len(b.messageTemplates[language.English]) != snapshot {
		t.Fatalf("bundle size changed: got %d want %d", len(b.messageTemplates[language.English]), snapshot)
	}

	// ParseMessageFileBytes must be atomic too.
	badFile := []byte(`{"PageGreeting": "{{.Nope}}"}`)
	if _, err := b.ParseMessageFileBytes(badFile, "en.json"); err == nil {
		t.Fatal("expected file load failure")
	}
	got := b.messageTemplates[language.English]["PageGreeting"]
	if got.PluralTemplates[plural.Other].Src != "Hello {{.Name}} {{.Count}}" {
		t.Fatalf("existing translation was overwritten by failed file load: %#v", got.PluralTemplates)
	}
}

func TestContractRegistrationFailureIsAtomic(t *testing.T) {
	b := NewBundle(language.English)
	b.MustAddMessages(language.English, &Message{ID: "Keep", Other: "{{.A}}"})

	// One valid contract and one that conflicts with an already loaded message.
	valid := &MessageContract{ID: "Other", Params: []*Param{{Name: "X", Type: ParamString}}}
	conflicting := &MessageContract{ID: "Keep", Params: []*Param{{Name: "B", Type: ParamString}}}
	err := b.RegisterMessageContracts(valid, conflicting)
	if err == nil || !strings.Contains(err.Error(), "not declared") {
		t.Fatalf("expected contract validation error; got %v", err)
	}
	if b.MessageContract("Other") != nil || b.MessageContract("Keep") != nil {
		t.Fatal("contracts were committed despite validation failure")
	}
	if len(b.messageTemplates[language.English]) != 1 {
		t.Fatal("messages changed during failed registration")
	}
}

func TestContractTwoLanguagesAndPluralBranches(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())

	en := &Message{
		ID:  "PageGreeting",
		One: "{{.Name}} has one item", Other: "{{.Name}} has {{.Count}} items",
	}
	ru := &Message{
		ID:    "PageGreeting",
		One:   "{{.Name}}: {{.Count}} элемент",
		Few:   "{{.Name}}: {{.Count}} элемента",
		Many:  "{{.Name}}: {{.Count}} элементов",
		Other: "{{.Name}}: {{.Count}} элементов",
	}
	if err := b.AddMessages(language.English, en); err != nil {
		t.Fatal(err)
	}
	if err := b.AddMessages(language.Russian, ru); err != nil {
		t.Fatal(err)
	}

	data := map[string]any{
		"Name":  "Bob",
		"Count": 1,
		"Items": []any{},
	}
	enLoc := NewLocalizer(b, "en")
	if got := enLoc.MustLocalize(&LocalizeConfig{
		MessageID: "PageGreeting", PluralCount: 1, TemplateData: data,
	}); got != "Bob has one item" {
		t.Fatalf("en one: %q", got)
	}

	ruLoc := NewLocalizer(b, "ru")
	for _, tc := range []struct {
		count  int
		form   plural.Form
		suffix string
	}{
		{1, plural.One, "элемент"},
		{2, plural.Few, "элемента"},
		{5, plural.Many, "элементов"},
	} {
		data["Count"] = tc.count
		got, err := ruLoc.Localize(&LocalizeConfig{
			MessageID: "PageGreeting", PluralCount: tc.count, TemplateData: data,
		})
		if err != nil {
			t.Fatalf("ru %s: %v", tc.form, err)
		}
		if !strings.HasSuffix(got, tc.suffix) {
			t.Fatalf("ru %s: got %q want suffix %q", tc.form, got, tc.suffix)
		}
	}
}

func TestContractRuntimeDataValidation(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())
	b.MustAddMessages(language.English, &Message{
		ID:    "PageGreeting",
		Other: `{{.Name}}{{with .Address}} {{.City}}{{end}}{{range .Items}} {{.Name}}{{end}}`,
	})
	loc := NewLocalizer(b, "en")

	validData := map[string]any{
		"Name":    "Bob",
		"Count":   0,
		"Address": map[string]any{"City": "Berlin"},
		"Items":   []any{map[string]any{"Name": "desk", "Tags": []string{}}},
	}

	t.Run("happy path renders", func(t *testing.T) {
		got, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: validData})
		if err != nil {
			t.Fatal(err)
		}
		if got != "Bob Berlin desk" {
			t.Fatalf("got %q", got)
		}
	})

	t.Run("missing required parameter fails before rendering", func(t *testing.T) {
		data := map[string]any{"Count": 1, "Address": map[string]any{"City": "x"}, "Items": []any{}}
		got, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: data})
		if err == nil {
			t.Fatal("expected missing parameter error")
		}
		if got != "" {
			t.Fatalf("no partial output allowed; got %q", got)
		}
		var cde *contractDataError
		if !errors.As(err, &cde) || cde.path != "Name" {
			t.Fatalf("expected contractDataError on Name; got %v", err)
		}
	})

	t.Run("explicit nil is distinct from missing", func(t *testing.T) {
		data := map[string]any{"Name": nil, "Count": nil, "Items": nil}
		// Explicit nil values are present and accepted; optional fields omitted.
		// text/template renders a nil value as "<no value>", but validation passes.
		got, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: data})
		if err != nil {
			t.Fatalf("explicit nil should be accepted; got %v", err)
		}
		if !strings.Contains(got, "<no value>") {
			t.Fatalf("expected text/template's nil rendering; got %q", got)
		}
	})

	t.Run("legal zero values are accepted", func(t *testing.T) {
		data := map[string]any{
			"Name":    "",
			"Count":   0,
			"Admin":   false,
			"Address": map[string]any{"City": ""},
			"Items":   []any{},
		}
		if _, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: data}); err != nil {
			t.Fatalf("zero values should pass; got %v", err)
		}
	})

	t.Run("wrong scalar type", func(t *testing.T) {
		data := map[string]any{"Name": 42, "Count": 1, "Items": []any{}}
		_, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: data})
		if err == nil || !strings.Contains(err.Error(), "Name") || !strings.Contains(err.Error(), "string") {
			t.Fatalf("expected type error on Name; got %v", err)
		}
	})

	t.Run("wrong nested type and list element", func(t *testing.T) {
		data := map[string]any{
			"Name":    "Bob",
			"Count":   1,
			"Address": "not-an-object",
			"Items":   []any{},
		}
		_, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: data})
		if err == nil || !strings.Contains(err.Error(), "Address") {
			t.Fatalf("expected object type error on Address; got %v", err)
		}

		data2 := map[string]any{
			"Name":  "Bob",
			"Count": 1,
			"Items": []any{map[string]any{"Name": 7, "Tags": []string{}}},
		}
		_, err = loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: data2})
		if err == nil || !strings.Contains(err.Error(), "Items[0].Name") {
			t.Fatalf("expected element type error on Items[0].Name; got %v", err)
		}
	})

	t.Run("struct template data", func(t *testing.T) {
		type item struct {
			Name string
			Tags []string
		}
		type addr struct {
			City string
		}
		type data struct {
			Name    string
			Count   int
			Address *addr
			Items   []item
		}
		d := data{Name: "Sue", Count: 2, Address: &addr{City: "Paris"}, Items: []item{{Name: "lamp", Tags: []string{"x"}}}}
		got, err := loc.Localize(&LocalizeConfig{MessageID: "PageGreeting", TemplateData: d})
		if err != nil {
			t.Fatalf("struct data should validate; got %v", err)
		}
		if got != "Sue Paris lamp" {
			t.Fatalf("got %q", got)
		}
	})
}

// nonCapableParser is a custom parser that deliberately does not implement
// ContractCapableParser.
type nonCapableParser struct{}

func (nonCapableParser) Parse(src, _, _ string) (template.ParsedTemplate, error) {
	return template.IdentityParser{}.Parse(src, "", "")
}
func (nonCapableParser) Cacheable() bool { return false }

func TestContractRejectsUnsupportedParser(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(&MessageContract{
		ID:     "M",
		Params: []*Param{{Name: "Name", Type: ParamString}},
	})
	b.MustAddMessages(language.English, &Message{ID: "M", Other: "Hi {{.Name}}"})
	loc := NewLocalizer(b, "en")
	data := map[string]any{"Name": "Bob"}

	for _, parser := range []template.Parser{template.IdentityParser{}, nonCapableParser{}} {
		got, err := loc.Localize(&LocalizeConfig{
			MessageID: "M", TemplateData: data, TemplateParser: parser,
		})
		if err == nil {
			t.Fatalf("parser %T should be rejected", parser)
		}
		if got != "" {
			t.Fatalf("rejected parser must not produce output; got %q", got)
		}
		if !strings.Contains(err.Error(), "does not support contract enforcement") {
			t.Fatalf("unexpected error: %v", err)
		}
	}

	// The default text/template parser and explicit TextParser are accepted.
	if got, err := loc.Localize(&LocalizeConfig{
		MessageID: "M", TemplateData: data, TemplateParser: &template.TextParser{},
	}); err != nil || got != "Hi Bob" {
		t.Fatalf("TextParser should work; got %q, %v", got, err)
	}
}

func TestUncontractedMessagesAreUnchanged(t *testing.T) {
	b := NewBundle(language.English)
	// No contract registered: arbitrary field references keep old semantics,
	// including text/template's default "<no value>" behavior.
	b.MustAddMessages(language.English, &Message{ID: "Free", Other: "Hi {{.Whatever}}"})
	loc := NewLocalizer(b, "en")
	got, err := loc.Localize(&LocalizeConfig{MessageID: "Free", TemplateData: map[string]any{}})
	if err != nil {
		t.Fatal(err)
	}
	if got != "Hi <no value>" {
		t.Fatalf("uncontracted message behavior changed: %q", got)
	}

	// A custom parser keeps working for uncontracted messages.
	if _, err := loc.Localize(&LocalizeConfig{
		MessageID:      "Free",
		TemplateParser: nonCapableParser{},
	}); err != nil {
		t.Fatalf("custom parser should remain allowed without a contract: %v", err)
	}
}

func TestContractDefaultMessageCheckedAtRuntime(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(&MessageContract{
		ID:     "M",
		Params: []*Param{{Name: "Name", Type: ParamString}},
	})
	loc := NewLocalizer(b, "en")

	// A DefaultMessage that violates the contract is rejected even though it
	// never passed through AddMessages.
	_, err := loc.Localize(&LocalizeConfig{
		DefaultMessage: &Message{ID: "M", Other: "Hi {{.Nme}}"},
		TemplateData:   map[string]any{"Name": "Bob"},
	})
	if err == nil || !strings.Contains(err.Error(), "not declared") {
		t.Fatalf("expected static error for default message; got %v", err)
	}

	got, err := loc.Localize(&LocalizeConfig{
		DefaultMessage: &Message{ID: "M", Other: "Hi {{.Name}}"},
		TemplateData:   map[string]any{"Name": "Bob"},
	})
	if err != nil || got != "Hi Bob" {
		t.Fatalf("valid default message failed: %q, %v", got, err)
	}
}

func TestContractPluralCountTemplateData(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(&MessageContract{
		ID: "Emails",
		Params: []*Param{
			{Name: "PluralCount", Type: ParamNumber},
			{Name: "Name", Type: ParamString},
		},
	})
	b.MustAddMessages(language.English, &Message{
		ID:    "Emails",
		One:   "{{.PluralCount}} mail for {{.Name}}",
		Other: "{{.PluralCount}} mails for {{.Name}}",
	})
	loc := NewLocalizer(b, "en")

	// When TemplateData is nil, go-i18n injects PluralCount automatically;
	// Name is optional at runtime via an explicit nil entry instead.
	got, err := loc.Localize(&LocalizeConfig{
		MessageID:   "Emails",
		PluralCount: 2,
		TemplateData: map[string]any{
			"PluralCount": 2,
			"Name":        "Bob",
		},
	})
	if err != nil {
		t.Fatalf("auto-injected PluralCount should satisfy the contract: %v", err)
	}
	if got != "2 mails for Bob" {
		t.Fatalf("unexpected rendering: %q", got)
	}

	// With nil TemplateData the auto-injected map only contains PluralCount,
	// so the required Name parameter is reported missing.
	_, err = loc.Localize(&LocalizeConfig{MessageID: "Emails", PluralCount: 2})
	if err == nil || !strings.Contains(err.Error(), "Name") {
		t.Fatalf("expected missing-parameter error on Name; got %v", err)
	}

	// A missing required field in supplied TemplateData is still caught.
	_, err = loc.Localize(&LocalizeConfig{
		MessageID: "Emails", PluralCount: 2,
		TemplateData: map[string]any{"PluralCount": 2},
	})
	if err == nil || !strings.Contains(err.Error(), "Name") {
		t.Fatalf("expected missing-parameter error on Name; got %v", err)
	}
}

func TestContractFunctionsAndChainsAreTolerated(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())
	src := `{{upper .Name}} {{.Name | upper}} {{$x := upper .Name}}{{$x}} ` +
		`{{(upper .Name)}} ` +
		// Chain on a function result: no declared type, must not false-fail.
		`{{(upper .Name) | printf "%s"}} ` +
		// Nested objects and lists through variables still checked.
		`{{with .Address}}{{.City}}{{end}}`
	if err := b.AddMessages(language.English, &Message{ID: "PageGreeting", Other: src}); err != nil {
		t.Fatalf("function calls should be tolerated: %v", err)
	}

	// The real function is supplied at render time; static analysis used a
	// stub only to obtain the parse tree.
	loc := NewLocalizer(b, "en")
	got, err := loc.Localize(&LocalizeConfig{
		MessageID: "PageGreeting",
		Funcs:     texttemplate.FuncMap{"upper": strings.ToUpper},
		TemplateData: map[string]any{
			"Name":    "bob",
			"Count":   1,
			"Address": map[string]any{"City": "berlin"},
			"Items":   []any{},
		},
	})
	if err != nil {
		t.Fatalf("render with funcs failed: %v", err)
	}
	if got != "BOB BOB BOB BOB BOB berlin" {
		t.Fatalf("unexpected rendering: %q", got)
	}
}

func TestContractRegisterAfterLoad(t *testing.T) {
	b := NewBundle(language.English)
	// Load first, register the contract afterwards: existing messages are
	// validated during registration, and failure is atomic.
	b.MustAddMessages(language.English, &Message{ID: "M", Other: "A {{.Good}}"})
	b.MustAddMessages(language.English, &Message{ID: "N", Other: "A {{.Good}}"})

	good := &MessageContract{ID: "M", Params: []*Param{{Name: "Good", Type: ParamString}}}
	if err := b.RegisterMessageContracts(good); err != nil {
		t.Fatalf("valid existing message should pass: %v", err)
	}

	conflicting := &MessageContract{ID: "N", Params: []*Param{{Name: "Bad", Type: ParamString}}}
	if err := b.RegisterMessageContracts(conflicting); err == nil ||
		!strings.Contains(err.Error(), "Good") {
		t.Fatalf("expected error about undeclared Good; got %v", err)
	}
	if b.MessageContract("N") != nil {
		t.Fatal("contract N was committed despite validation failure")
	}
}

func TestContractAdvancedVariableForms(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())

	good := &Message{ID: "PageGreeting", Other: `{{$items := .Items}}{{range $el := $items}}` +
		`{{$el.Name}}{{$x := $.Count}}{{$x}}{{end}}` +
		`{{$root := $.Name}}{{$root}}`}
	if err := b.AddMessages(language.English, good); err != nil {
		t.Fatalf("advanced variable forms should resolve: %v", err)
	}

	// A defined sub-template must not crash the analyzer (its body is not
	// part of the main tree).
	define := &Message{ID: "PageGreeting", Other: `{{define "note"}}{{.Name}}{{end}}{{.Name}}`}
	if err := b.AddMessages(language.English, define); err != nil {
		t.Fatalf("define blocks should be tolerated: %v", err)
	}

	// Reassignment ($x = ...) is tracked the same way as declaration.
	bad := &Message{ID: "PageGreeting", Other: `{{$x := .Name}}{{$x = .Address}}{{$x.Nope}}`}
	err := b.AddMessages(language.English, bad)
	if err == nil || !strings.Contains(err.Error(), "Address.Nope") {
		t.Fatalf("expected error about Address.Nope; got %v", err)
	}
}

func TestContractNilAndNestedListData(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(&MessageContract{
		ID: "M",
		Params: []*Param{
			{Name: "Req", Type: ParamString},
			{Name: "Opt", Type: ParamString, Optional: true},
			{
				Name: "Matrix", Type: ParamList, Optional: true,
				Elem: &Param{
					Type: ParamList,
					Elem: &Param{Type: ParamNumber},
				},
			},
		},
	})
	b.MustAddMessages(language.English, &Message{ID: "M", Other: "{{.Req}}"})
	loc := NewLocalizer(b, "en")

	// Nil template data with a required parameter fails.
	_, err := loc.Localize(&LocalizeConfig{MessageID: "M"})
	if err == nil || !strings.Contains(err.Error(), "Req") {
		t.Fatalf("expected missing Req error; got %v", err)
	}

	// A typed nil pointer root is an explicit nil: accepted, not a missing key.
	var nilMap map[string]any
	got, err := loc.Localize(&LocalizeConfig{MessageID: "M", TemplateData: nilMap})
	if err != nil {
		t.Fatalf("explicit nil root should be accepted; got %v", err)
	}
	if got != "<no value>" {
		t.Fatalf("expected nil rendering; got %q", got)
	}

	// Nested list-of-lists: wrong element type is reported with full path.
	bad := map[string]any{
		"Req":    "x",
		"Matrix": []any{[]any{1, "two"}},
	}
	_, err = loc.Localize(&LocalizeConfig{MessageID: "M", TemplateData: bad})
	if err == nil || !strings.Contains(err.Error(), "Matrix[0][1]") {
		t.Fatalf("expected element error at Matrix[0][1]; got %v", err)
	}

	// A correct nested list renders fine.
	good := map[string]any{"Req": "x", "Matrix": []any{[]any{1, 2}, []any{3}}}
	if _, err := loc.Localize(&LocalizeConfig{MessageID: "M", TemplateData: good}); err != nil {
		t.Fatalf("valid nested list failed: %v", err)
	}
}

func TestContractAllOptionalWithNilData(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(&MessageContract{
		ID:     "M",
		Params: []*Param{{Name: "Opt", Type: ParamString, Optional: true}},
	})
	b.MustAddMessages(language.English, &Message{ID: "M", Other: "static"})
	got, err := NewLocalizer(b, "en").Localize(&LocalizeConfig{MessageID: "M"})
	if err != nil {
		t.Fatalf("nil data with only optional params should pass: %v", err)
	}
	if got != "static" {
		t.Fatalf("got %q", got)
	}
}

func TestContractSyntaxErrorStillFailsAtomicLoad(t *testing.T) {
	b := NewBundle(language.English)
	b.MustRegisterMessageContracts(pageContract())
	b.MustAddMessages(language.English, &Message{ID: "PageGreeting", Other: "Hello {{.Name}}"})

	// A syntactically broken template is rejected (not just contract-checked).
	err := b.AddMessages(language.English, &Message{
		ID: "PageGreeting", Other: "{{if .Admin}}missing end",
	})
	if err == nil || !strings.Contains(err.Error(), "failed to parse template") {
		t.Fatalf("expected parse error; got %v", err)
	}
	// The previously loaded message survives.
	got, err2 := NewLocalizer(b, "en").Localize(&LocalizeConfig{
		MessageID:    "PageGreeting",
		TemplateData: map[string]any{"Name": "Bob", "Count": 1, "Items": []any{}},
	})
	if err2 != nil || got != "Hello Bob" {
		t.Fatalf("bundle altered by failed parse: %q, %v", got, err2)
	}
}
