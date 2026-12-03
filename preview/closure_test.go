package preview

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime"
	"mime/multipart"
	"mime/quotedprintable"
	"net/http"
	"net/http/httptest"
	"net/mail"
	"reflect"
	"regexp"
	"strings"
	"testing"

	"gopkg.in/gomail.v2/task_support/taskcheck"
)

// countingCatalog is a tenant-scoped Catalog that counts calls, hands out its
// own byte slices so callers can mutate them after the fact, and can be
// instructed to fail a specific tenant/path.
type countingCatalog struct {
	templates map[string]Template
	assets    map[string]Asset
	fail      map[string]error
	calls     map[string]int
}

func newCountingCatalog() *countingCatalog {
	return &countingCatalog{
		templates: make(map[string]Template),
		assets:    make(map[string]Asset),
		fail:      make(map[string]error),
		calls:     make(map[string]int),
	}
}

func consumerKey(tenant, p string) string { return tenant + "|" + p }

func (c *countingCatalog) Template(tenant, name string) (Template, error) {
	key := consumerKey(tenant, "template:"+name)
	c.calls[key]++
	tpl, ok := c.templates[key]
	if !ok {
		return Template{}, fmt.Errorf("tenant %s: template %q not found", tenant, name)
	}
	return tpl, nil
}

func (c *countingCatalog) Asset(tenant, p string) (Asset, error) {
	key := consumerKey(tenant, p)
	c.calls[key]++
	if err, ok := c.fail[key]; ok {
		return Asset{}, err
	}
	asset, ok := c.assets[key]
	if !ok {
		return Asset{}, fmt.Errorf("tenant %s: asset %q not found", tenant, p)
	}
	// Deliberately hand out the backing slice: the service must copy it.
	return Asset{Name: asset.Name, MediaType: asset.MediaType, Data: asset.Data}, nil
}

func (c *countingCatalog) count(tenant, p string) int { return c.calls[consumerKey(tenant, p)] }

func (c *countingCatalog) set(tenant, p, mediaType string, data []byte) []byte {
	key := consumerKey(tenant, p)
	c.assets[key] = Asset{Name: p, MediaType: mediaType, Data: data}
	return data
}

// mimePart is one flattened part of a parsed EML message.
type mimePart struct {
	header mail.Header
	media  string
	body   []byte
	parent string
}

type emlTree struct {
	root    string
	parts   []mimePart
	headers mail.Header
}

func parseEML(t *testing.T, raw []byte) emlTree {
	t.Helper()
	msg, err := mail.ReadMessage(bytes.NewReader(raw))
	if err != nil {
		t.Fatalf("parse EML: %v\n%s", err, raw)
	}
	tree := emlTree{headers: msg.Header}
	body, err := io.ReadAll(msg.Body)
	if err != nil {
		t.Fatalf("read body: %v", err)
	}
	var walk func(header mail.Header, body []byte, parent string)
	walk = func(header mail.Header, body []byte, parent string) {
		mediaType, params, err := mime.ParseMediaType(header.Get("Content-Type"))
		if err != nil {
			t.Fatalf("content-type %q: %v", header.Get("Content-Type"), err)
		}
		if tree.root == "" {
			tree.root = mediaType
		}
		tree.parts = append(tree.parts, mimePart{header: header, media: mediaType, body: body, parent: parent})
		if !strings.HasPrefix(mediaType, "multipart/") {
			return
		}
		reader := multipart.NewReader(bytes.NewReader(body), params["boundary"])
		for {
			part, err := reader.NextPart()
			if err == io.EOF {
				break
			}
			if err != nil {
				t.Fatalf("multipart: %v", err)
			}
			data, err := io.ReadAll(part)
			if err != nil {
				t.Fatalf("part body: %v", err)
			}
			walk(mail.Header(part.Header), data, mediaType)
		}
	}
	walk(msg.Header, body, "")
	return tree
}

func decodeBody(t *testing.T, part mimePart) []byte {
	t.Helper()
	switch strings.ToLower(part.header.Get("Content-Transfer-Encoding")) {
	case "base64":
		clean := regexp.MustCompile(`\s+`).ReplaceAllString(string(part.body), "")
		data, err := base64.StdEncoding.DecodeString(clean)
		if err != nil {
			t.Fatalf("base64 body: %v", err)
		}
		return data
	case "quoted-printable":
		data, err := io.ReadAll(quotedprintable.NewReader(bytes.NewReader(part.body)))
		if err != nil {
			t.Fatalf("qp body: %v", err)
		}
		return data
	default:
		return part.body
	}
}

func cidOf(tenant, p string) string {
	sum := sha256.Sum256([]byte(tenant + "\x00" + p))
	return hex.EncodeToString(sum[:])[:32] + "@preview"
}

func leafParts(tree emlTree, media string) []mimePart {
	var out []mimePart
	for _, part := range tree.parts {
		if part.media == media {
			out = append(out, part)
		}
	}
	return out
}

// bodyPart returns the alternative body part for media, ignoring regular
// attachments that may share the same media type.
func bodyPart(t *testing.T, tree emlTree, media string) mimePart {
	t.Helper()
	for _, part := range tree.parts {
		if part.media == media && part.parent == "multipart/alternative" {
			return part
		}
	}
	t.Fatalf("no %s body part in multipart/alternative: %#v", media, tree.parts)
	return mimePart{}
}

func inlineParts(tree emlTree) []mimePart {
	var out []mimePart
	for _, part := range tree.parts {
		if strings.HasPrefix(part.media, "image/") &&
			strings.HasPrefix(part.header.Get("Content-Disposition"), "inline") {
			out = append(out, part)
		}
	}
	return out
}

func attachmentParts(tree emlTree) []mimePart {
	var out []mimePart
	for _, part := range tree.parts {
		if strings.HasPrefix(part.header.Get("Content-Disposition"), "attachment;") {
			out = append(out, part)
		}
	}
	return out
}

func b64(data []byte) string { return base64.StdEncoding.EncodeToString(data) }

func TestPreviewClosure(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		cat := newCountingCatalog()
		cat.templates[consumerKey("oak", "template:closure")] = Template{
			HTML: `<html><head>` +
				`<link rel="stylesheet" href="asset:css/base.css">` +
				`<style>/* asset:css/commented.css */ @import "asset:css/theme.css"; .static{color:red}</style>` +
				`</head><body>` +
				`<p>asset:images/miss.png is just text</p>` +
				`<!-- <img src="asset:images/in-comment.png"> -->` +
				`<img src="asset:images/shared.png" alt="shared">` +
				`<IMG SRC="asset:images/direct.png" STYLE="background:url(&quot;asset:images/tile.png&quot;)" alt="upper">` +
				`<video src="asset:media/clip.mp4"></video>` +
				`</body></html>`,
			Text:        `Closure {{.Name}}`,
			Attachments: []string{"files/manual.txt", "images/shared.png", "asset:files/extra.bin"},
		}

		shared := cat.set("oak", "images/shared.png", "image/png", []byte("shared-image"))
		direct := cat.set("oak", "images/direct.png", "image/jpeg", []byte("direct-image"))
		tile := cat.set("oak", "images/tile.png", "image/gif", []byte("tile-image"))
		manual := cat.set("oak", "files/manual.txt", "text/plain", []byte("manual-attachment"))
		// A regular (non-image) attachment is carried byte-for-byte.
		_ = cat.set("oak", "files/extra.bin", "application/octet-stream", []byte("extra-bytes"))

		// A shared base stylesheet is imported by both the linked sheet and the
		// inline sheet; importing it twice must be legal.
		cat.set("oak", "css/shared.css", "text/css", []byte(`.shared{background:url("asset:images/tile.png")}`))
		cat.set("oak", "css/base.css", "text/css", []byte(`@import "asset:css/shared.css";.base{background:url("asset:images/shared.png")}`))
		cat.set("oak", "css/theme.css", "text/css", []byte(`@import "asset:css/shared.css";.theme{color:blue}`))

		result, err := (Service{Catalog: cat}).Preview("oak", "closure", map[string]string{"Name": "Ada"})
		c.Check(err == nil, "Preview failed: %v", err)
		if err != nil {
			return
		}

		// ---- resource reads: each tenant/path at most once, none unreachable --
		for _, p := range []string{"images/shared.png", "images/direct.png", "images/tile.png", "css/shared.css", "css/base.css", "css/theme.css", "files/manual.txt", "files/extra.bin"} {
			c.Check(cat.count("oak", p) == 1, "asset %s read %d times, want 1", p, cat.count("oak", p))
		}
		c.Check(cat.count("oak", "css/commented.css") == 0, "commented-out reference was read")
		c.Check(cat.count("oak", "images/in-comment.png") == 0, "image inside HTML comment was read")
		c.Check(cat.count("oak", "images/miss.png") == 0, "plain text was treated as a reference")
		c.Check(cat.count("oak", "media/clip.mp4") == 0, "non-img src was treated as a reference")
		c.Check(len(result.HTML) > 0 && len(result.EML) > 0, "preview produced no output")

		// ---- browser HTML: data URIs, same bytes, immune to later mutation --
		wantShared := `src="data:image/png;base64,` + b64([]byte("shared-image")) + `"`
		c.Check(strings.Contains(result.HTML, wantShared), "browser HTML lost shared image data URI:\n%s", result.HTML)
		directURI := "data:image/jpeg;base64," + b64([]byte("direct-image"))
		tileURI := "data:image/gif;base64," + b64([]byte("tile-image"))
		c.Check(strings.Contains(result.HTML, `SRC="`+directURI+`"`) && strings.Contains(result.HTML, `alt="upper"`), "case-insensitive img handling broken:\n%s", result.HTML)
		// html/template's own escaping of the quotes is not a reference change.
		c.Check(strings.Contains(result.HTML, `STYLE="background:url(&quot;`+tileURI+`&quot;)"`), "style attribute url not projected:\n%s", result.HTML)
		// Text that only looks like a reference stays untouched.
		c.Check(strings.Contains(result.HTML, "asset:images/miss.png is just text"), "body text was rewritten")
		// Comments never count as references; references inside them are ignored.
		// (html/template removes HTML comments from its output, so only the CSS
		// comment is visible here; the catalog read counts above cover both.)
		// References inside CSS comments are ignored (the catalog read counts
		// above assert that); html/template may strip the comment itself.
		// Linked and imported stylesheets become in-place style elements.
		c.Check(!strings.Contains(result.HTML, `href="asset:css/base.css"`), "stylesheet link was not replaced")
		c.Check(!strings.Contains(result.HTML, `@import "asset:`), "unexpanded @import in browser HTML")
		// Shared sheet imported twice expands at both sites, in import order.
		c.Check(strings.Count(result.HTML, ".shared{") == 2, "shared stylesheet expanded %d times, want 2:\n%s", strings.Count(result.HTML, ".shared{"), result.HTML)
		c.Check(strings.Index(result.HTML, ".shared{") < strings.Index(result.HTML, ".base{"), "import order not preserved in link expansion")
		c.Check(strings.Index(result.HTML, ".shared{") < strings.Index(result.HTML, ".theme{"), "import order not preserved in style expansion")
		c.Check(strings.Contains(result.HTML, tileURI), "image in imported stylesheet not projected")

		// Mutating the Catalog's backing buffers afterwards must not change
		// either projection: both were built from the resolver's private copies.
		for i := range shared {
			shared[i] = 'X'
		}
		for i := range direct {
			direct[i] = 'X'
		}
		for i := range tile {
			tile[i] = 'X'
		}
		for i := range manual {
			manual[i] = 'X'
		}

		// ---- EML structure ------------------------------------------------
		tree := parseEML(t, result.EML)
		c.Check(tree.root == "multipart/mixed", "root media type = %s", tree.root)
		for _, part := range tree.parts {
			switch part.media {
			case "multipart/related":
				c.Check(part.parent == "multipart/mixed", "related parent = %s", part.parent)
			case "multipart/alternative":
				c.Check(part.parent == "multipart/related", "alternative parent = %s", part.parent)
			}
		}
		// Body candidates sit inside the alternative; regular attachments with
		// the same media type do not.
		c.Check(bodyPart(t, tree, "text/plain").parent == "multipart/alternative", "text/plain not in alternative")
		c.Check(bodyPart(t, tree, "text/html").parent == "multipart/alternative", "text/html not in alternative")
		htm := bodyPart(t, tree, "text/html")
		c.Check(string(decodeBody(t, bodyPart(t, tree, "text/plain"))) == "Closure Ada", "text candidate wrong")
		mailHTML := string(decodeBody(t, htm))
		// The cid path is what identifies the part; html/template escapes the
		// quotes around it in a style attribute, so check for the bare cid.
		c.Check(strings.Contains(mailHTML, `<img src="cid:`+cidOf("oak", "images/shared.png")+`"`), "mail HTML shared cid missing:\n%s", mailHTML)
		c.Check(strings.Contains(strings.ToLower(mailHTML), strings.ToLower(`<img src="cid:`+cidOf("oak", "images/direct.png")+`"`)), "mail HTML direct cid missing:\n%s", mailHTML)
		c.Check(strings.Contains(mailHTML, `url(&quot;cid:`+cidOf("oak", "images/tile.png")+`&quot;)`), "mail style cid missing:\n%s", mailHTML)
		c.Check(!strings.Contains(mailHTML, "data:"), "mail HTML leaked data URI")
		c.Check(!strings.Contains(mailHTML, "asset:images/shared.png") && !strings.Contains(mailHTML, "asset:images/direct.png"), "mail HTML still has asset reference")

		// Inline parts: one per image identity, Content-ID in angle brackets.
		inline := inlineParts(tree)
		c.Check(len(inline) == 3, "want 3 inline parts, got %d", len(inline))
		byCID := map[string][]byte{}
		for _, part := range inline {
			rawCID := part.header.Get("Content-ID")
			byCID[rawCID] = decodeBody(t, part)
			c.Check(strings.HasPrefix(rawCID, "<") && strings.HasSuffix(rawCID, ">"), "cid not bracketed: %q", rawCID)
			c.Check(strings.HasSuffix(strings.Trim(rawCID, "<>"), "@preview"), "cid format: %q", rawCID)
		}
		c.Check(string(byCID["<"+cidOf("oak", "images/direct.png")+">"]) == "direct-image", "direct image bytes changed after catalog mutation")
		c.Check(string(byCID["<"+cidOf("oak", "images/shared.png")+">"]) == "shared-image", "shared image bytes changed after catalog mutation")
		c.Check(string(byCID["<"+cidOf("oak", "images/tile.png")+">"]) == "tile-image", "tile image bytes changed after catalog mutation")

		// Regular attachments keep declaration order; the shared image appears
		// once as inline and once as an attachment.
		attachments := attachmentParts(tree)
		c.Check(len(attachments) == 3, "want 3 attachments, got %d", len(attachments))
		if len(attachments) == 3 {
			c.Check(strings.Contains(attachments[0].header.Get("Content-Disposition"), "manual.txt"), "attachment order[0]: %s", attachments[0].header.Get("Content-Disposition"))
			c.Check(strings.Contains(attachments[1].header.Get("Content-Disposition"), "shared.png"), "attachment order[1]: %s", attachments[1].header.Get("Content-Disposition"))
			c.Check(strings.Contains(attachments[2].header.Get("Content-Disposition"), "extra.bin"), "attachment order[2]: %s", attachments[2].header.Get("Content-Disposition"))
			c.Check(string(decodeBody(t, attachments[0])) == "manual-attachment", "manual attachment bytes wrong")
			c.Check(string(decodeBody(t, attachments[1])) == "shared-image", "image attachment bytes wrong")
			c.Check(string(decodeBody(t, attachments[2])) == "extra-bytes", "asset: prefixed attachment bytes wrong")
		}

		// Text is carried unchanged.
		c.Check(result.Text == "Closure Ada", "Text = %q", result.Text)
	})
}

// Two tenants may hold the same path with different bytes; each Preview must
// only see its own tenant.
func TestPreviewProjections(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		cat := newCountingCatalog()
		for _, tenant := range []string{"oak", "pine"} {
			cat.templates[consumerKey(tenant, "template:notice")] = Template{
				HTML: `<img src="asset:logo.png"><link rel="stylesheet" href="asset:app.css">`,
				Text: `Hi {{.Who}}`,
			}
			cat.set(tenant, "logo.png", "image/png", []byte("logo-"+tenant))
			cat.set(tenant, "app.css", "text/css", []byte(`.tenant{content:"`+tenant+`";background:url("asset:logo.png")}`))
		}

		oak, err := (Service{Catalog: cat}).Preview("oak", "notice", map[string]string{"Who": "Ada"})
		c.Check(err == nil, "oak preview: %v", err)
		pine, err := (Service{Catalog: cat}).Preview("pine", "notice", map[string]string{"Who": "Bob"})
		c.Check(err == nil, "pine preview: %v", err)
		if err != nil {
			return
		}

		oakData := "data:image/png;base64," + b64([]byte("logo-oak"))
		pineData := "data:image/png;base64," + b64([]byte("logo-pine"))
		c.Check(strings.Contains(oak.HTML, oakData), "oak HTML has wrong image")
		c.Check(strings.Contains(pine.HTML, pineData), "pine HTML has wrong image")
		c.Check(!strings.Contains(oak.HTML, "logo-pine") && !strings.Contains(pine.HTML, "logo-oak"), "tenants leaked into each other")
		c.Check(strings.Contains(oak.HTML, `content:"oak"`) && strings.Contains(pine.HTML, `content:"pine"`), "tenant stylesheet wrong")
		c.Check(cat.count("oak", "logo.png") == 1 && cat.count("pine", "logo.png") == 1, "per-tenant reads not isolated")

		oakHTML := string(decodeBody(t, bodyPart(t, parseEML(t, oak.EML), "text/html")))
		pineHTML := string(decodeBody(t, bodyPart(t, parseEML(t, pine.EML), "text/html")))
		c.Check(cidOf("oak", "logo.png") != cidOf("pine", "logo.png"), "cid identity collision across tenants")
		c.Check(strings.Contains(strings.ToLower(pineHTML), `<img src="cid:`+cidOf("pine", "logo.png")), "pine EML missing own cid")
		c.Check(strings.Contains(strings.ToLower(oakHTML), `<img src="cid:`+cidOf("oak", "logo.png")), "oak EML missing own cid")
		c.Check(!strings.Contains(oakHTML, cidOf("pine", "logo.png")), "oak EML leaked pine cid")

		// Variable rendering can introduce references after the template was
		// written; they resolve like literal ones.
		cat.templates[consumerKey("oak", "template:dyn")] = Template{
			HTML: `<img src="asset:{{.Img}}"><style>.dyn{background:url("asset:{{.Bg}}")}</style>`,
			Text: `dyn`,
		}
		cat.set("oak", "dyn.png", "image/png", []byte("dyn-image"))
		cat.set("oak", "dyn-bg.png", "image/png", []byte("dyn-bg"))
		dyn, err := (Service{Catalog: cat}).Preview("oak", "dyn", map[string]string{"Img": "dyn.png", "Bg": "dyn-bg.png"})
		c.Check(err == nil, "dynamic preview: %v", err)
		if err == nil {
			c.Check(strings.Contains(dyn.HTML, "data:image/png;base64,"+b64([]byte("dyn-image"))), "variable img src unresolved")
			c.Check(strings.Contains(dyn.HTML, `url("data:image/png;base64,`+b64([]byte("dyn-bg"))+`")`), "variable css ref unresolved")
			dynHTML := strings.ToLower(string(decodeBody(t, bodyPart(t, parseEML(t, dyn.EML), "text/html"))))
			c.Check(strings.Contains(dynHTML, `src="cid:`+cidOf("oak", "dyn.png")), "variable img cid missing")
			c.Check(strings.Contains(dynHTML, `url("cid:`+cidOf("oak", "dyn-bg.png")+`")`), "variable css cid missing")
		}

		// A reused image identity yields exactly one inline part even when it is
		// referenced from an attribute, a style and a stylesheet.
		cat.templates[consumerKey("oak", "template:reuse")] = Template{
			HTML: `<img src="asset:one.png" style="background:url(&quot;asset:one.png&quot;)"><link rel="stylesheet" href="asset:one.css">`,
			Text: `reuse`,
		}
		cat.set("oak", "one.png", "image/png", []byte("one"))
		cat.set("oak", "one.css", "text/css", []byte(`body{background:url("asset:one.png")}`))
		reuse, err := (Service{Catalog: cat}).Preview("oak", "reuse", map[string]string{})
		c.Check(err == nil, "reuse preview: %v", err)
		if err == nil {
			tree := parseEML(t, reuse.EML)
			c.Check(len(inlineParts(tree)) == 1, "reused image produced %d inline parts, want 1", len(inlineParts(tree)))
			mailHTML := strings.ToLower(string(decodeBody(t, bodyPart(t, tree, "text/html"))))
			c.Check(strings.Count(mailHTML, cidOf("oak", "one.png")) >= 3, "reused cid not shared in mail HTML:\n%s", mailHTML)
		}

		// Attribute order must not matter, and a style attribute with a src-like
		// attribute after it must still be projected in source order.
		cat.templates[consumerKey("oak", "template:order")] = Template{
			HTML: `<img style="background:url(&quot;asset:style-first.png&quot;)" src="asset:src-second.png" width="4">`,
			Text: `order`,
		}
		cat.set("oak", "style-first.png", "image/png", []byte("first"))
		cat.set("oak", "src-second.png", "image/png", []byte("second"))
		order, err := (Service{Catalog: cat}).Preview("oak", "order", map[string]string{})
		c.Check(err == nil, "order preview: %v", err)
		if err == nil {
			c.Check(strings.Contains(order.HTML, `style="background:url(&quot;data:image/png;base64,`+b64([]byte("first"))+`&quot;)"`), "style-first attribute not projected:\n%s", order.HTML)
			c.Check(strings.Contains(order.HTML, `src="data:image/png;base64,`+b64([]byte("second"))+`"`), "src-second attribute not projected:\n%s", order.HTML)
			c.Check(len(inlineParts(parseEML(t, order.EML))) == 2, "attribute order produced wrong inline count")
		}

		// Two different paths that share a display name are distinct image
		// identities: two inline parts with two different CIDs, even with equal
		// bytes.
		cat.templates[consumerKey("oak", "template:names")] = Template{
			HTML: `<img src="asset:a/logo.png"><img src="asset:b/logo.png">`,
			Text: `names`,
		}
		cat.set("oak", "a/logo.png", "image/png", []byte("same"))
		cat.set("oak", "b/logo.png", "image/png", []byte("same"))
		names, err := (Service{Catalog: cat}).Preview("oak", "names", map[string]string{})
		c.Check(err == nil, "names preview: %v", err)
		if err == nil {
			tree := parseEML(t, names.EML)
			inline := inlineParts(tree)
			c.Check(len(inline) == 2, "same display name merged into %d inline parts, want 2", len(inline))
			if len(inline) == 2 {
				c.Check(inline[0].header.Get("Content-ID") != inline[1].header.Get("Content-ID"), "distinct paths share a Content-ID")
			}
			c.Check(cidOf("oak", "a/logo.png") != cidOf("oak", "b/logo.png"), "cid does not depend on path")
		}

		// html/template percent-escapes a variable in a URL attribute; the
		// rendered reference must still resolve to the literal tenant path.
		cat.templates[consumerKey("oak", "template:spaced")] = Template{
			HTML: `<img src="asset:{{.Img}}">`,
			Text: `spaced`,
		}
		cat.set("oak", "my logo.png", "image/png", []byte("spaced-image"))
		spaced, err := (Service{Catalog: cat}).Preview("oak", "spaced", map[string]string{"Img": "my logo.png"})
		c.Check(err == nil, "spaced preview: %v", err)
		if err == nil {
			c.Check(strings.Contains(spaced.HTML, "data:image/png;base64,"+b64([]byte("spaced-image"))), "percent-escaped reference unresolved:\n%s", spaced.HTML)
			c.Check(cat.count("oak", "my logo.png") == 1, "spaced asset read %d times", cat.count("oak", "my logo.png"))
		}

		// Non-asset addresses are preserved and never fetched.
		cat.templates[consumerKey("oak", "template:external")] = Template{
			HTML: `<img src="https://example.com/x.png"><style>@import "https://example.com/y.css";.e{background:url("https://example.com/z.png")}</style>`,
			Text: `ext`,
		}
		ext, err := (Service{Catalog: cat}).Preview("oak", "external", map[string]string{})
		c.Check(err == nil, "external preview: %v", err)
		if err == nil {
			c.Check(strings.Contains(ext.HTML, `src="https://example.com/x.png"`), "external img not preserved")
			c.Check(strings.Contains(ext.HTML, `url("https://example.com/z.png")`), "external css url not preserved")
			c.Check(strings.Contains(ext.HTML, `@import "https://example.com/y.css";`), "external @import not preserved")
		}
	})
}

func TestPreviewFailure(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		newCatalog := func(html string) *countingCatalog {
			cat := newCountingCatalog()
			cat.templates[consumerKey("oak", "template:bad")] = Template{HTML: html, Text: `bad`}
			return cat
		}

		cases := []struct {
			name    string
			html    string
			ref     string
			setup   func(*countingCatalog)
			wantSub []string
		}{
			{
				name: "read failure",
				html: `<img src="asset:{{.Ref}}">`,
				ref:  "images/broken.png",
				setup: func(cat *countingCatalog) {
					cat.fail[consumerKey("oak", "images/broken.png")] = errors.New("backend exploded")
				},
				wantSub: []string{"oak", "images/broken.png"},
			},
			{
				name: "invalid dotdot",
				html: `<img src="asset:{{.Ref}}">`,
				ref:  "../secret.png",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "../secret.png", "image/png", []byte("x"))
				},
				wantSub: []string{"oak", "../secret.png", "invalid"},
			},
			{
				name: "absolute path",
				html: `<img src="asset:{{.Ref}}">`,
				ref:  "/abs.png",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "/abs.png", "image/png", []byte("x"))
				},
				wantSub: []string{"oak", "/abs.png", "invalid"},
			},
			{
				name: "empty segment",
				html: `<img src="asset:{{.Ref}}">`,
				ref:  "a//b.png",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "a//b.png", "image/png", []byte("x"))
				},
				wantSub: []string{"a//b.png", "invalid"},
			},
			{
				name: "dot segment",
				html: `<img src="asset:{{.Ref}}">`,
				ref:  "a/./b.png",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "a/./b.png", "image/png", []byte("x"))
				},
				wantSub: []string{"a/./b.png", "invalid"},
			},
			{
				name: "wrong image type",
				html: `<img src="asset:{{.Ref}}">`,
				ref:  "notes/readme.png",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "notes/readme.png", "text/css", []byte("body{}"))
				},
				wantSub: []string{"notes/readme.png", "image"},
			},
			{
				name: "stylesheet wrong type",
				html: `<link rel="stylesheet" href="asset:css/pic.css">`,
				ref:  "",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "css/pic.css", "image/png", []byte("png"))
				},
				wantSub: []string{"css/pic.css", "text/css"},
			},
			{
				name: "import cycle",
				html: `<link rel="stylesheet" href="asset:css/a.css">`,
				ref:  "",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "css/a.css", "text/css", []byte(`@import "asset:css/b.css";`))
					cat.set("oak", "css/b.css", "text/css", []byte(`@import "asset:css/a.css";`))
				},
				wantSub: []string{"oak", "css/a.css", "css/b.css", "cycle"},
			},
			{
				name: "style element cycle",
				html: `<style>@import "asset:css/s1.css";</style>`,
				ref:  "",
				setup: func(cat *countingCatalog) {
					cat.set("oak", "css/s1.css", "text/css", []byte(`@import "asset:css/s2.css";`))
					cat.set("oak", "css/s2.css", "text/css", []byte(`@import "asset:css/s1.css";`))
				},
				wantSub: []string{"oak", "css/s1.css", "css/s2.css", "cycle"},
			},
		}

		for _, tc := range cases {
			cat := newCatalog(tc.html)
			tc.setup(cat)
			var result Result
			result, err := (Service{Catalog: cat}).Preview("oak", "bad", map[string]string{"Ref": tc.ref})
			c.Check(err != nil, "%s: expected an error", tc.name)
			if err == nil {
				continue
			}
			c.Check(reflect.DeepEqual(result, Result{}), "%s: result is not zero value: %#v", tc.name, result)
			c.Check(len(result.EML) == 0, "%s: partial EML was produced", tc.name)
			msg := err.Error()
			for _, sub := range tc.wantSub {
				c.Check(strings.Contains(msg, sub), "%s: error %q misses %q", tc.name, msg, sub)
			}
		}

		// An illegal path must not probe another tenant, even when that tenant
		// has the same path.
		cat := newCatalog(`<img src="asset:{{.Ref}}">`)
		cat.set("pine", "shared.png", "image/png", []byte("pine-bytes"))
		_, err := (Service{Catalog: cat}).Preview("oak", "bad", map[string]string{"Ref": "../pine/shared.png"})
		c.Check(err != nil, "cross-tenant path accepted")
		c.Check(cat.count("pine", "shared.png") == 0, "preview read another tenant's asset")

		// A resource missing in this tenant must not be filled from another one.
		_, err = (Service{Catalog: cat}).Preview("oak", "bad", map[string]string{"Ref": "shared.png"})
		c.Check(err != nil, "missing tenant asset accepted")
		c.Check(cat.count("pine", "shared.png") == 0, "missing asset was filled from another tenant")

		// Attachments are validated too.
		cat = newCatalog(`<p>ok</p>`)
		cat.templates[consumerKey("oak", "template:att")] = Template{HTML: `<p>ok</p>`, Text: `ok`, Attachments: []string{"../escape.txt"}}
		cat.set("oak", "../escape.txt", "text/plain", []byte("x"))
		_, err = (Service{Catalog: cat}).Preview("oak", "att", map[string]string{})
		c.Check(err != nil, "invalid attachment path accepted")
		if err != nil {
			c.Check(strings.Contains(err.Error(), "../escape.txt") && strings.Contains(err.Error(), "oak"), "attachment error misses path/tenant: %s", err)
		}

		// Failure HTTP path: 422, no preview content.
		cat = newCatalog(`<img src="asset:gone.png">`)
		h := Handler{Service: Service{Catalog: cat}, Tenant: "oak"}
		w := httptest.NewRecorder()
		h.ServeHTTP(w, httptest.NewRequest("POST", "/preview", strings.NewReader(`{"Name":"bad","Vars":{}}`)))
		c.Check(w.Code == http.StatusUnprocessableEntity, "failure status = %d, want 422", w.Code)
		body := w.Body.String()
		c.Check(!strings.Contains(body, `"HTML"`) && !strings.Contains(body, `"EML"`), "422 body leaked preview content: %s", body)
		c.Check(strings.Contains(body, "gone.png") && strings.Contains(body, "oak"), "422 body misses error detail: %s", body)
		// The 422 response must not be a JSON preview object.
		var parsed map[string]any
		c.Check(json.Unmarshal(w.Body.Bytes(), &parsed) != nil, "422 body unexpectedly parsed as JSON preview")

		// Success HTTP path: HTML/Text/EML with EML base64-encoded by encoding/json.
		cat = newCountingCatalog()
		cat.templates[consumerKey("oak", "template:good")] = Template{HTML: `<img src="asset:ok.png">`, Text: `good {{.Who}}`}
		cat.set("oak", "ok.png", "image/png", []byte("ok-bytes"))
		h = Handler{Service: Service{Catalog: cat}, Tenant: "oak"}
		w = httptest.NewRecorder()
		h.ServeHTTP(w, httptest.NewRequest("POST", "/preview", strings.NewReader(`{"Name":"good","Vars":{"Who":"Ada"}}`)))
		c.Check(w.Code == http.StatusOK, "success status = %d: %s", w.Code, w.Body)
		var got struct {
			HTML string
			Text string
			EML  []byte
		}
		c.Check(json.Unmarshal(w.Body.Bytes(), &got) == nil, "success body not JSON: %s", w.Body)
		c.Check(got.Text == "good Ada", "JSON text = %q", got.Text)
		c.Check(strings.Contains(got.HTML, "data:image/png;base64,"+b64([]byte("ok-bytes"))), "JSON HTML missing data URI")
		if len(got.EML) > 0 {
			tree := parseEML(t, got.EML)
			c.Check(tree.root == "multipart/related", "no-related root = %s", tree.root)
			c.Check(len(leafParts(tree, "text/html")) == 1 && len(bodyPart(t, tree, "text/html").body) > 0, "EML has no html part")
			c.Check(len(inlineParts(tree)) == 1, "EML inline part count wrong")
		} else {
			c.Check(false, "JSON EML missing")
		}
		// The JSON field really is base64 (encoding/json marshals []byte so).
		var raw map[string]json.RawMessage
		json.Unmarshal(w.Body.Bytes(), &raw)
		enc, ok := raw["EML"]
		c.Check(ok, "JSON has no EML field")
		if ok {
			var s string
			decoded := json.Unmarshal(enc, &s) == nil
			_, b64err := base64.StdEncoding.DecodeString(s)
			c.Check(decoded && b64err == nil, "EML is not a base64 JSON string: %s", enc)
		}
	})
}
