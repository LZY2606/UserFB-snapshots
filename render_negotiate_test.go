package render

import (
	"errors"
	"fmt"
	"html/template"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

//nolint:gochecknoglobals
var negotiateFuncs = []template.FuncMap{
	{
		"boom": func() (string, error) {
			return "", errors.New("boom")
		},
	},
}

func negotiateRender() *Render {
	return New(Options{
		Directory: "testdata/negotiate",
		Funcs:     negotiateFuncs,
	})
}

func negotiateReps(greeting Greeting) []Representation {
	return []Representation{
		{ContentType: ContentHTML, Template: "greeting", Data: greeting},
		{ContentType: ContentJSON, Data: greeting},
		{ContentType: ContentXML, Data: greeting},
	}
}

func negotiateRequest(t *testing.T, h http.Handler, method, accept string) *httptest.ResponseRecorder {
	t.Helper()

	res := httptest.NewRecorder()
	req, err := http.NewRequestWithContext(ctx, method, "/greeting", nil)
	if err != nil {
		t.Fatalf("couldn't create a request. err = %s", err)
	}

	if accept != "" {
		req.Header.Set("Accept", accept)
	}

	h.ServeHTTP(res, req)

	return res
}

func TestNegotiateEmptyAccept(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	res := negotiateRequest(t, h, http.MethodGet, "")

	expectNil(t, renErr)
	expect(t, res.Code, http.StatusOK)
	expect(t, res.Header().Get(ContentType), ContentHTML+"; charset=UTF-8")
	expect(t, res.Body.String(), "<h1>Hello hello</h1>\n")
	expect(t, res.Header().Get("Vary"), "Accept")
}

func TestNegotiateAcceptCombinations(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	cases := []struct {
		name        string
		accept      string
		contentType string
		body        string
	}{
		{"exact json", "application/json", ContentJSON, `{"one":"hello","two":"world"}`},
		{"exact xml", "text/xml", ContentXML, `<Greeting><One>hello</One><Two>world</Two></Greeting>`},
		{"quality factors", "text/html;q=0.5, application/json;q=0.9", ContentJSON, `{"one":"hello","two":"world"}`},
		{"quality factors reversed", "application/json;q=0.2, text/xml;q=0.8", ContentXML, `<Greeting><One>hello</One><Two>world</Two></Greeting>`},
		{"type wildcard", "application/*", ContentJSON, `{"one":"hello","two":"world"}`},
		{"full wildcard picks first declared", "*/*", ContentHTML, "<h1>Hello hello</h1>\n"},
		{"tie picks first declared", "application/json, text/html", ContentHTML, "<h1>Hello hello</h1>\n"},
		{"specific range beats wildcard", "text/*;q=0.1, text/html;q=0.9", ContentHTML, "<h1>Hello hello</h1>\n"},
		{"q zero excludes exact match", "text/html;q=0, */*;q=0.5", ContentJSON, `{"one":"hello","two":"world"}`},
		{"q zero excludes wildcard match", "application/*;q=0, text/*;q=0.4", ContentHTML, "<h1>Hello hello</h1>\n"},
		{"params on accept range", `application/json; charset=utf-8; q=0.7, text/html; q=0.1`, ContentJSON, `{"one":"hello","two":"world"}`},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			renErr = nil

			res := negotiateRequest(t, h, http.MethodGet, tc.accept)

			expectNil(t, renErr)
			expect(t, res.Code, http.StatusOK)
			expect(t, res.Header().Get(ContentType), tc.contentType+"; charset=UTF-8")
			expect(t, res.Body.String(), tc.body)
		})
	}
}

func TestNegotiateTieUsesDeclaredOrder(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK,
			Representation{ContentType: ContentJSON, Data: greeting},
			Representation{ContentType: ContentHTML, Template: "greeting", Data: greeting},
		)
	})

	res := negotiateRequest(t, h, http.MethodGet, "text/html, application/json")

	expectNil(t, renErr)
	expect(t, res.Header().Get(ContentType), ContentJSON+"; charset=UTF-8")
	expect(t, res.Body.String(), `{"one":"hello","two":"world"}`)
}

func TestNegotiateNotAcceptable(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	res := negotiateRequest(t, h, http.MethodGet, "image/png")

	expect(t, renErr, ErrNotAcceptable)
	expect(t, res.Code, http.StatusNotAcceptable)
	expect(t, res.Header().Get("Vary"), "Accept")
}

func TestNegotiateAllExcludedByQZero(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	res := negotiateRequest(t, h, http.MethodGet, "text/html;q=0, application/json;q=0, text/xml;q=0")

	expect(t, renErr, ErrNotAcceptable)
	expect(t, res.Code, http.StatusNotAcceptable)
}

func TestNegotiateVaryMergesWithExisting(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		// Simulate another middleware that already set a Vary value.
		w.Header().Add("Vary", "Origin")
		_ = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	res := negotiateRequest(t, h, http.MethodGet, "application/json")

	vary := res.Header().Values("Vary")
	expect(t, len(vary), 2)
	expect(t, vary[0], "Origin")
	expect(t, vary[1], "Accept")
}

func TestNegotiateVaryDoesNotDuplicateAccept(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		w.Header().Set("Vary", "Accept-Encoding, accept")
		_ = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	res := negotiateRequest(t, h, http.MethodGet, "application/json")

	vary := res.Header().Values("Vary")
	expect(t, len(vary), 1)
	expect(t, vary[0], "Accept-Encoding, accept")
}

func TestNegotiateHeadMatchesGet(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	get := negotiateRequest(t, h, http.MethodGet, "application/json;q=0.9, text/html;q=0.4")
	expectNil(t, renErr)

	renErr = nil

	head := negotiateRequest(t, h, http.MethodHead, "application/json;q=0.9, text/html;q=0.4")
	expectNil(t, renErr)

	expect(t, head.Code, get.Code)
	expect(t, head.Header().Get(ContentType), get.Header().Get(ContentType))
	expect(t, head.Header().Get("Vary"), get.Header().Get("Vary"))
	expect(t, head.Body.String(), "")
	expect(t, get.Body.String(), `{"one":"hello","two":"world"}`)
}

func TestNegotiateHeadNotAcceptable(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK, negotiateReps(greeting)...)
	})

	res := negotiateRequest(t, h, http.MethodHead, "image/png")

	expect(t, renErr, ErrNotAcceptable)
	expect(t, res.Code, http.StatusNotAcceptable)
}

func TestNegotiateRendersOnlySelected(t *testing.T) {
	render := negotiateRender()

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		// The JSON and XML candidates carry data that cannot be encoded; if
		// Negotiate rendered every candidate before choosing, this handler
		// would fail even though the client only asked for HTML.
		renErr = render.Negotiate(w, req, http.StatusOK,
			Representation{ContentType: ContentHTML, Template: "greeting", Data: Greeting{One: "hello", Two: "world"}},
			Representation{ContentType: ContentJSON, Data: map[string]interface{}{"bad": make(chan int)}},
			Representation{ContentType: ContentXML, Data: make(chan int)},
		)
	})

	res := negotiateRequest(t, h, http.MethodGet, "text/html")

	expectNil(t, renErr)
	expect(t, res.Code, http.StatusOK)
	expect(t, res.Body.String(), "<h1>Hello hello</h1>\n")
}

func TestNegotiateHTMLTemplateFuncError(t *testing.T) {
	render := New(Options{
		Directory: "testdata/negotiatefail",
		Funcs:     negotiateFuncs,
	})

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK,
			Representation{ContentType: ContentHTML, Template: "boom", Data: nil},
			Representation{ContentType: ContentJSON, Data: Greeting{One: "hello", Two: "world"}},
		)
	})

	res := negotiateRequest(t, h, http.MethodGet, "text/html")

	// The selected representation failed: the error surfaces, no success
	// status was sent, and Negotiate did not fall back to the JSON variant.
	expectNotNil(t, renErr)
	expect(t, strings.Contains(renErr.Error(), "boom"), true)
	expect(t, res.Code, http.StatusInternalServerError)
	expect(t, res.Header().Get(ContentType) == ContentJSON+"; charset=UTF-8", false)
	expect(t, strings.Contains(res.Body.String(), `{"one":"hello","two":"world"}`), false)
}

func TestNegotiateJSONEncodeError(t *testing.T) {
	render := negotiateRender()

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK,
			Representation{ContentType: ContentHTML, Template: "greeting", Data: nil},
			Representation{ContentType: ContentJSON, Data: map[string]interface{}{"bad": make(chan int)}},
		)
	})

	res := negotiateRequest(t, h, http.MethodGet, "application/json")

	expectNotNil(t, renErr)
	expect(t, res.Code, http.StatusInternalServerError)
	expect(t, res.Header().Get(ContentType) == ContentJSON+"; charset=UTF-8", false)
}

func TestNegotiatePerCallOptions(t *testing.T) {
	render := negotiateRender()
	greeting := Greeting{One: "hello", Two: "world"}

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusCreated,
			Representation{ContentType: ContentJSON, Data: greeting, CallOptions: CallOptions{ContentType: "application/vnd.greeting+json"}},
		)
	})

	res := negotiateRequest(t, h, http.MethodGet, "application/vnd.greeting+json, application/json")

	expectNil(t, renErr)
	expect(t, res.Code, http.StatusCreated)
	expect(t, res.Header().Get(ContentType), "application/vnd.greeting+json")
	expect(t, res.Body.String(), `{"one":"hello","two":"world"}`)
}

func TestNegotiateUnsupportedContentType(t *testing.T) {
	render := negotiateRender()

	var renErr error

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		renErr = render.Negotiate(w, req, http.StatusOK,
			Representation{ContentType: ContentText, Data: "hello"},
		)
	})

	res := negotiateRequest(t, h, http.MethodGet, "text/plain")

	expectNotNil(t, renErr)
	expect(t, res.Code, http.StatusOK) // nothing written yet; the app decides
}

// ExampleRender_Negotiate shows a single resource handler serving both an
// HTML page and its machine-readable JSON/XML interfaces. The client picks a
// representation with the Accept header; only the selected one is rendered.
func ExampleRender_Negotiate() {
	r := New(Options{Directory: "testdata/negotiate"})

	h := http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
		greeting := Greeting{One: "hello", Two: "world"}
		_ = r.Negotiate(w, req, http.StatusOK,
			Representation{ContentType: ContentHTML, Template: "greeting", Data: greeting},
			Representation{ContentType: ContentJSON, Data: greeting},
			Representation{ContentType: ContentXML, Data: greeting},
		)
	})

	get := func(accept string) {
		res := httptest.NewRecorder()
		req, _ := http.NewRequestWithContext(ctx, http.MethodGet, "/greeting", nil)
		req.Header.Set("Accept", accept)
		h.ServeHTTP(res, req)
		fmt.Println(res.Header().Get(ContentType))
		fmt.Println(strings.TrimSpace(res.Body.String()))
	}

	get("text/html")
	get("application/json")

	// Output:
	// text/html; charset=UTF-8
	// <h1>Hello hello</h1>
	// application/json; charset=UTF-8
	// {"one":"hello","two":"world"}
}
