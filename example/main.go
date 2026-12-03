// Command example runs a sample webserver that uses go-i18n/v2/i18n.
package main

import (
	"fmt"
	"html/template"
	"log"
	"net/http"
	"strconv"

	"github.com/BurntSushi/toml"
	"github.com/nicksnyder/go-i18n/v2/i18n"
	"golang.org/x/text/language"
)

var page = template.Must(template.New("").Parse(`
<!DOCTYPE html>
<html>
<body>

<h1>{{.Title}}</h1>

{{range .Paragraphs}}<p>{{.}}</p>{{end}}

</body>
</html>
`))

func main() {
	bundle := i18n.NewBundle(language.English)
	bundle.RegisterUnmarshalFunc("toml", toml.Unmarshal)

	// Declare the parameter contract of OrderSummary before loading any
	// translation. Every language and plural branch of this message is now
	// checked against this contract while loading: a typo such as
	// {{.OrdrNumber}} or ranging over a non-list parameter fails the load
	// (and MustLoadMessageFile panics) instead of surfacing at runtime in
	// one particular language or plural form.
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
						{
							Name: "Tags", Type: i18n.ParamList,
							Elem: &i18n.Param{Type: i18n.ParamString},
						},
					},
				},
			},
		},
	})

	// No need to load active.en.toml since we are providing default translations.
	// bundle.MustLoadMessageFile("active.en.toml")
	bundle.MustLoadMessageFile("active.es.toml")

	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		lang := r.FormValue("lang")
		accept := r.Header.Get("Accept-Language")
		localizer := i18n.NewLocalizer(bundle, lang, accept)

		name := r.FormValue("name")
		if name == "" {
			name = "Bob"
		}

		unreadEmailCount, _ := strconv.ParseInt(r.FormValue("unreadEmailCount"), 10, 64)

		helloPerson := localizer.MustLocalize(&i18n.LocalizeConfig{
			DefaultMessage: &i18n.Message{
				ID:    "HelloPerson",
				Other: "Hello {{.Name}}",
			},
			TemplateData: map[string]string{
				"Name": name,
			},
		})

		myUnreadEmails := localizer.MustLocalize(&i18n.LocalizeConfig{
			DefaultMessage: &i18n.Message{
				ID:          "MyUnreadEmails",
				Description: "The number of unread emails I have",
				One:         "I have {{.PluralCount}} unread email.",
				Other:       "I have {{.PluralCount}} unread emails.",
			},
			PluralCount: unreadEmailCount,
		})

		personUnreadEmails := localizer.MustLocalize(&i18n.LocalizeConfig{
			DefaultMessage: &i18n.Message{
				ID:          "PersonUnreadEmails",
				Description: "The number of unread emails a person has",
				One:         "{{.Name}} has {{.UnreadEmailCount}} unread email.",
				Other:       "{{.Name}} has {{.UnreadEmailCount}} unread emails.",
			},
			PluralCount: unreadEmailCount,
			TemplateData: map[string]interface{}{
				"Name":             name,
				"UnreadEmailCount": unreadEmailCount,
			},
		})

		items := []map[string]interface{}{
			{"Name": "Coffee mug", "Quantity": 2, "Tags": []string{"kitchen", "sale"}},
			{"Name": "Notebook", "Quantity": 1, "Tags": []string{"office"}},
		}
		orderSummary := localizer.MustLocalize(&i18n.LocalizeConfig{
			// OrderSummary has a parameter contract, so the runtime data is
			// validated against it before the selected plural branch renders.
			MessageID: "OrderSummary",
			DefaultMessage: &i18n.Message{
				ID: "OrderSummary",
				One: "Order {{.OrderNumber}} — {{.Name}} bought one item:\n" +
					"{{range $item := .Items}}- {{$item.Quantity}}x {{$item.Name}}" +
					"{{range $tag := $item.Tags}} ({{$tag}}){{end}}\n{{end}}",
				Other: "Order {{.OrderNumber}} — {{.Name}} bought {{.Total}} items:\n" +
					"{{range $item := .Items}}- {{$item.Quantity}}x {{$item.Name}}" +
					"{{range $tag := $item.Tags}} ({{$tag}}){{end}}\n{{end}}",
			},
			PluralCount: len(items),
			TemplateData: map[string]interface{}{
				"OrderNumber": "A-1042",
				"Name":        name,
				"Total":       len(items),
				"Items":       items,
			},
		})

		err := page.Execute(w, map[string]interface{}{
			"Title": helloPerson,
			"Paragraphs": []string{
				myUnreadEmails,
				personUnreadEmails,
				orderSummary,
			},
		})
		if err != nil {
			panic(err)
		}
	})

	fmt.Println("Listening on http://localhost:8080")
	log.Fatal(http.ListenAndServe(":8080", nil))
}
