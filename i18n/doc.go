// Package i18n provides support for looking up messages
// according to a set of locale preferences.
//
// Create a Bundle to use for the lifetime of your application.
//
//	bundle := i18n.NewBundle(language.English)
//
// Load translations into your bundle during initialization.
//
//	bundle.LoadMessageFile("en-US.yaml")
//
// Create a Localizer to use for a set of language preferences.
//
//	func(w http.ResponseWriter, r *http.Request) {
//	    lang := r.FormValue("lang")
//	    accept := r.Header.Get("Accept-Language")
//	    localizer := i18n.NewLocalizer(bundle, lang, accept)
//	}
//
// Use the Localizer to lookup messages.
//
//	    localizer.MustLocalize(&i18n.LocalizeConfig{
//		        DefaultMessage: &i18n.Message{
//		            ID: "HelloWorld",
//		            Other: "Hello World!",
//		        },
//	    })
//
// # Message parameter contracts
//
// Translations can break the template parameters of a message (typos, wrong
// nesting, ranging over a non-list) without anyone noticing until that
// particular language or plural branch is rendered. A MessageContract lets
// you declare the parameters of a message once; every translation and every
// plural form of that message is then checked against the same contract.
//
//	bundle.MustRegisterMessageContracts(&i18n.MessageContract{
//	    ID: "OrderSummary",
//	    Params: []*i18n.Param{
//	        {Name: "Name", Type: i18n.ParamString},
//	        {Name: "Total", Type: i18n.ParamNumber, Optional: true},
//	        {
//	            Name: "Items", Type: i18n.ParamList,
//	            Elem: &i18n.Param{
//	                Type: i18n.ParamObject,
//	                Fields: []*i18n.Param{
//	                    {Name: "Name", Type: i18n.ParamString},
//	                },
//	            },
//	        },
//	    },
//	})
//
// Messages are statically checked against their contract while loading,
// using text/template's own parser (including the root object "$", nested
// fields and range/with scopes), and the runtime data is checked before the
// selected template executes. Messages without a contract keep the existing
// behavior. A custom TemplateParser must implement
// template.ContractCapableParser to be used with a contracted message.
package i18n
