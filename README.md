# go-i18n
[![Build status](https://github.com/nicksnyder/go-i18n/actions/workflows/build.yml/badge.svg)](https://github.com/nicksnyder/go-i18n/actions/workflows/build.yml) [![codecov](https://codecov.io/gh/nicksnyder/go-i18n/graph/badge.svg?token=A9aMfR9vxG)](https://codecov.io/gh/nicksnyder/go-i18n)

go-i18n is a Go [package](#package-i18n) and a [command](#command-goi18n) that helps you translate Go programs into multiple languages.

- Supports [pluralized strings](http://cldr.unicode.org/index/cldr-spec/plural-rules) for all 200+ languages in the [Unicode Common Locale Data Repository (CLDR)](https://www.unicode.org/cldr/charts/28/supplemental/language_plural_rules.html).
  - Code and tests are [automatically generated](https://github.com/nicksnyder/go-i18n/tree/main/internal/plural/codegen) from [CLDR data](http://cldr.unicode.org/index/downloads).
- Supports strings with named variables using [text/template](http://golang.org/pkg/text/template/) syntax.
- Supports message files of any format (e.g. JSON, TOML, YAML).

## Package i18n

[![Go Reference](https://pkg.go.dev/badge/github.com/nicksnyder/go-i18n/v2/i18n.svg)](https://pkg.go.dev/github.com/nicksnyder/go-i18n/v2/i18n)

The i18n package provides support for looking up messages according to a set of locale preferences.

```go
import "github.com/nicksnyder/go-i18n/v2/i18n"
```

Create a Bundle to use for the lifetime of your application.

```go
bundle := i18n.NewBundle(language.English)
```

Load translations into your bundle during initialization.

```go
bundle.RegisterUnmarshalFunc("toml", toml.Unmarshal)
bundle.LoadMessageFile("es.toml")
```

Create a Localizer to use for a set of language preferences.

```go
func(w http.ResponseWriter, r *http.Request) {
    lang := r.FormValue("lang")
    accept := r.Header.Get("Accept-Language")
    localizer := i18n.NewLocalizer(bundle, lang, accept)
}
```

Use the Localizer to lookup messages.

```go
localizer.Localize(&i18n.LocalizeConfig{
    DefaultMessage: &i18n.Message{
        ID: "PersonCats",
        One: "{{.Name}} has {{.Count}} cat.",
        Other: "{{.Name}} has {{.Count}} cats.",
    },
    TemplateData: map[string]interface{}{
        "Name": "Nick",
        "Count": 2,
    },
    PluralCount: 2,
}) // Nick has 2 cats.
```

### Message parameter contracts

A translated template can misspell a parameter, nest fields incorrectly or
range over a non-list value, and the mistake only shows up when that language
or plural branch is rendered. A `MessageContract` declares the parameters of
a message once — as strings, booleans, numbers, objects or lists, each
required or optional. Every language and every plural branch of the message
shares the same contract; messages without one keep the existing behavior.

```go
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
```

Contracted messages are checked in two places:

1. **At load time.** Each template is parsed with `text/template`'s own
   parser (not regular expressions) and the resulting parse tree is walked to
   verify every field access, including the root object `$`, nested fields and
   the variables introduced by `range`/`with`. An error names the language,
   message ID, plural branch and template line/column, and a failed load does
   not change the messages already in the bundle.
2. **At render time.** `TemplateData` is validated before the selected plural
   template runs, distinguishing a missing key, an explicit `nil` and a legal
   zero value (`0`, `false`, `""`). Validation failures return an error and an
   empty string instead of a partially rendered sentence.

The default `text/template` parser supports contracts. A custom
`TemplateParser` must implement
`template.ContractCapableParser`; otherwise using it with a contracted
message fails explicitly rather than silently skipping the checks.

## Command goi18n

[![Go Reference](https://pkg.go.dev/badge/github.com/nicksnyder/go-i18n/v2/goi18n.svg)](https://pkg.go.dev/github.com/nicksnyder/go-i18n/v2/goi18n)

The goi18n command manages message files used by the i18n package.

```
go install -v github.com/nicksnyder/go-i18n/v2/goi18n@latest
goi18n -help
```

### Extracting messages

Use `goi18n extract` to extract all i18n.Message struct literals in Go source files to a message file for translation.

```toml
# active.en.toml
[PersonCats]
description = "The number of cats a person has"
one = "{{.Name}} has {{.Count}} cat."
other = "{{.Name}} has {{.Count}} cats."
```

### Translating a new language

1. Create an empty message file for the language that you want to add (e.g. `translate.es.toml`).
2. Run `goi18n merge active.en.toml translate.es.toml` to populate `translate.es.toml` with the messages to be translated.

   ```toml
   # translate.es.toml
   [HelloPerson]
   hash = "sha1-5b49bfdad81fedaeefb224b0ffc2acc58b09cff5"
   other = "Hello {{.Name}}"
   ```

3. After `translate.es.toml` has been translated, rename it to `active.es.toml`.

   ```toml
   # active.es.toml
   [HelloPerson]
   hash = "sha1-5b49bfdad81fedaeefb224b0ffc2acc58b09cff5"
   other = "Hola {{.Name}}"
   ```

4. Load `active.es.toml` into your bundle.

   ```go
   bundle.RegisterUnmarshalFunc("toml", toml.Unmarshal)
   bundle.LoadMessageFile("active.es.toml")
   ```

### Translating new messages

If you have added or changed messages in your program:

1. Run `goi18n extract` to update `active.en.toml` with the new messages.
2. Run `goi18n merge active.*.toml` to generate updated `translate.*.toml` files.
3. Translate all the messages in the `translate.*.toml` files.
4. Run `goi18n merge active.*.toml translate.*.toml` to merge the translated messages into the active message files.
5. Delete the `translate.*.toml` files. They are not needed until you add or change messages again.

`translate.*.toml` files are regenerated from scratch on every merge, so they only contain the messages that still need to be translated:

- messages that are new,
- messages whose source text or description changed since they were translated (detected using `hash`), and
- messages that are missing a translation for one of the language's [plural forms](https://www.unicode.org/cldr/charts/latest/supplemental/language_plural_rules.html) (e.g. French needs `one`, `many`, and `other`). The forms that are already translated are included too, so the translator can see them for context.

Messages that are already translated stay in `active.*.toml` and are not repeated in `translate.*.toml`, so you never need to translate them again.

The `hash` that `goi18n merge` writes for each translated message records which version of the source message it was translated from. Keep it in your `active.*.toml` files: without it, `goi18n merge` cannot tell when the source message has changed and will not ask for the translation to be updated. Hashes are only used by `goi18n merge` and have no effect at runtime. The source language's `active.*.toml` file does not need hashes, so it has none.

## For more information and examples:

- Read the [documentation](https://pkg.go.dev/github.com/nicksnyder/go-i18n/v2).
- Look at the [code examples](https://github.com/nicksnyder/go-i18n/blob/main/i18n/example_test.go) and [tests](https://github.com/nicksnyder/go-i18n/blob/main/i18n/localizer_test.go).
- Look at an example [application](https://github.com/nicksnyder/go-i18n/tree/main/example).

## License

go-i18n is available under the MIT license. See the [LICENSE](LICENSE) file for more info.
