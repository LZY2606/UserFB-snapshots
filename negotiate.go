package render

import (
	"errors"
	"fmt"
	"net/http"
	"strconv"
	"strings"
)

// ErrNotAcceptable is returned by Negotiate when the request's Accept header
// matches none of the offered representations. A 406 response has already
// been written to the ResponseWriter when this error is returned.
var ErrNotAcceptable = errors.New("render: no acceptable representation")

// Representation is a single variant of a resource that Negotiate can serve.
// The slice order passed to Negotiate is the application's preference order:
// it breaks ties between representations the client weights equally.
type Representation struct {
	// ContentType is the media type offered for this variant, e.g. ContentHTML,
	// ContentJSON or ContentXML. Parameters (such as charset) are ignored when
	// matching against the Accept header.
	ContentType string
	// Template is the HTML template name. Only used by HTML representations.
	Template string
	// Data is the binding passed to the underlying HTML, JSON or XML call.
	Data interface{}
	// HTMLOptions are per-call rendering options for HTML representations.
	HTMLOptions HTMLOptions
	// CallOptions are per-call rendering options for JSON and XML representations.
	CallOptions CallOptions
}

// format identifies which built-in engine serves a representation.
type format int

const (
	formatUnknown format = iota
	formatHTML
	formatJSON
	formatXML
)

// mediaTypeOf returns the lowercase media type of a Content-Type value,
// stripping any parameters.
func mediaTypeOf(contentType string) string {
	mt, _, _ := strings.Cut(contentType, ";")

	return strings.ToLower(strings.TrimSpace(mt))
}

// formatForMediaType maps a media type to the engine that renders it.
func formatForMediaType(mt string) format {
	switch {
	case mt == "text/html", mt == "application/xhtml+xml":
		return formatHTML
	case mt == "application/json", strings.HasSuffix(mt, "+json"):
		return formatJSON
	case mt == "text/xml", mt == "application/xml", strings.HasSuffix(mt, "+xml"):
		return formatXML
	default:
		return formatUnknown
	}
}

// acceptSpec is a single parsed Accept header media range.
type acceptSpec struct {
	typ  string
	sub  string
	q    float64
	spec int // 3 = exact, 2 = type/*, 1 = */*
}

// parseAccept parses an Accept header value into media ranges. Ranges with a
// malformed media type or an invalid q value are dropped.
func parseAccept(header string) []acceptSpec {
	var specs []acceptSpec

	for _, part := range strings.Split(header, ",") {
		segs := strings.Split(part, ";")

		typ, sub, ok := strings.Cut(strings.TrimSpace(segs[0]), "/")
		if !ok {
			continue
		}

		typ = strings.ToLower(strings.TrimSpace(typ))
		sub = strings.ToLower(strings.TrimSpace(sub))

		if typ == "" || sub == "" || (typ == "*" && sub != "*") {
			continue
		}

		q := 1.0
		valid := true

		for _, p := range segs[1:] {
			k, v, ok := strings.Cut(strings.TrimSpace(p), "=")
			if !ok || !strings.EqualFold(strings.TrimSpace(k), "q") {
				continue
			}

			f, err := strconv.ParseFloat(strings.TrimSpace(v), 64)
			if err != nil || f < 0 || f > 1 {
				valid = false

				break
			}

			q = f
		}

		if !valid {
			continue
		}

		spec := 3
		if sub == "*" {
			spec = 2
			if typ == "*" {
				spec = 1
			}
		}

		specs = append(specs, acceptSpec{typ: typ, sub: sub, q: q, spec: spec})
	}

	return specs
}

// qualityFor returns the q value the client assigned to the given media type.
// Per RFC 7231 the most specific matching media range wins, so an exact
// "text/html;q=0" excludes the type even when "text/*" allows it.
func qualityFor(typ, sub string, specs []acceptSpec) float64 {
	q := 0.0
	bestSpec := 0

	for _, s := range specs {
		if s.typ != "*" && s.typ != typ {
			continue
		}

		if s.sub != "*" && s.sub != sub {
			continue
		}

		if s.spec > bestSpec {
			bestSpec = s.spec
			q = s.q
		}
	}

	return q
}

// selectRepresentation picks the index of the offered representation that best
// matches the Accept header, or -1 when nothing is acceptable. An empty Accept
// header selects the first (default) representation. Ties are broken by the
// application's declared preference order.
func selectRepresentation(accept string, reps []Representation) int {
	if len(reps) == 0 {
		return -1
	}

	if strings.TrimSpace(accept) == "" {
		return 0
	}

	specs := parseAccept(accept)

	best := -1
	bestQ := 0.0

	for i := range reps {
		typ, sub, ok := strings.Cut(mediaTypeOf(reps[i].ContentType), "/")
		if !ok {
			continue
		}

		if q := qualityFor(typ, sub, specs); q > bestQ {
			best = i
			bestQ = q
		}
	}

	return best
}

// addVaryAccept merges "Accept" into the Vary header without disturbing values
// set by other middleware. A Vary of "*" already covers every header.
func addVaryAccept(h http.Header) {
	for _, v := range h.Values("Vary") {
		for _, part := range strings.Split(v, ",") {
			p := strings.TrimSpace(part)
			if p == "*" || strings.EqualFold(p, "Accept") {
				return
			}
		}
	}

	h.Add("Vary", "Accept")
}

// negotiatedContentType computes the Content-Type the chosen representation
// would send, so HEAD responses can carry the same headers as GET.
func (r *Render) negotiatedContentType(rep Representation) string {
	switch formatForMediaType(mediaTypeOf(rep.ContentType)) {
	case formatHTML:
		if rep.HTMLOptions.ContentType != "" {
			return rep.HTMLOptions.ContentType
		}

		return r.opt.HTMLContentType + r.compiledCharset
	case formatJSON:
		if rep.CallOptions.ContentType != "" {
			return rep.CallOptions.ContentType
		}

		return r.opt.JSONContentType + r.compiledCharset
	case formatXML:
		if rep.CallOptions.ContentType != "" {
			return rep.CallOptions.ContentType
		}

		return r.opt.XMLContentType + r.compiledCharset
	default:
		return ""
	}
}

// Negotiate selects one of the offered representations based on the request's
// Accept header and renders it with the existing HTML, JSON or XML engine.
// Only the selected representation is rendered. If the Accept header is empty
// the first representation is used as the default. If nothing matches, a 406
// response is written and ErrNotAcceptable is returned. A render failure of
// the selected representation is returned as-is; Negotiate never falls back to
// another format. HEAD requests select the same representation and Content-Type
// as an equivalent GET but send no entity body.
func (r *Render) Negotiate(w http.ResponseWriter, req *http.Request, status int, reps ...Representation) error {
	addVaryAccept(w.Header())

	idx := selectRepresentation(req.Header.Get("Accept"), reps)
	if idx < 0 {
		http.Error(w, http.StatusText(http.StatusNotAcceptable), http.StatusNotAcceptable)

		return ErrNotAcceptable
	}

	rep := reps[idx]

	if formatForMediaType(mediaTypeOf(rep.ContentType)) == formatUnknown {
		return fmt.Errorf("render: cannot negotiate unsupported content type %q", rep.ContentType)
	}

	if req.Method == http.MethodHead {
		w.Header().Set(ContentType, r.negotiatedContentType(rep))
		w.WriteHeader(status)

		return nil
	}

	switch formatForMediaType(mediaTypeOf(rep.ContentType)) {
	case formatHTML:
		return r.HTML(w, status, rep.Template, rep.Data, rep.HTMLOptions)
	case formatJSON:
		return r.JSON(w, status, rep.Data, rep.CallOptions)
	case formatXML:
		return r.XML(w, status, rep.Data, rep.CallOptions)
	}

	return nil // unreachable: formatUnknown returned above
}
