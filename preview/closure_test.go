package preview

import (
	"bytes"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"mime"
	"mime/multipart"
	"mime/quotedprintable"
	"net/http/httptest"
	"net/mail"
	"net/textproto"
	"strings"
	"sync"
	"testing"

	"gopkg.in/gomail.v2/task_support/taskcheck"
)

// testCatalog is a tenant-scoped, call-counting catalog. It returns its stored
// byte slices directly so tests can mutate them after a read; the preview
// service must snapshot them.
type testCatalog struct {
	mu        sync.Mutex
	templates map[string]map[string]Template
	assets    map[string]map[string]Asset
	calls     map[string]int
	after     func(c *testCatalog, tenant, path string)
}

func newTestCatalog() *testCatalog {
	return &testCatalog{
		templates: make(map[string]map[string]Template),
		assets:    make(map[string]map[string]Asset),
		calls:     make(map[string]int),
	}
}

func catalogKey(tenant, path string) string { return tenant + "\x00" + path }

func (c *testCatalog) setTemplate(tenant, name string, t Template) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.templates[tenant] == nil {
		c.templates[tenant] = make(map[string]Template)
	}
	c.templates[tenant][name] = t
}

func (c *testCatalog) setAsset(tenant, path, mediaType string, data []byte) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.assets[tenant] == nil {
		c.assets[tenant] = make(map[string]Asset)
	}
	c.assets[tenant][path] = Asset{Name: path, MediaType: mediaType, Data: data}
}

func (c *testCatalog) Template(tenant, name string) (Template, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if t, ok := c.templates[tenant][name]; ok {
		return t, nil
	}
	return Template{}, fmt.Errorf("missing template %s/%s", tenant, name)
}

func (c *testCatalog) Asset(tenant, path string) (Asset, error) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.calls[catalogKey(tenant, path)]++
	a, ok := c.assets[tenant][path]
	if c.after != nil {
		// Mutate the stored buffer without taking the lock again; this
		// simulates a catalog reusing its returned byte buffer.
		c.after(c, tenant, path)
		a, ok = c.assets[tenant][path]
	}
	if ok {
		return a, nil
	}
	return Asset{}, fmt.Errorf("missing asset %s/%s", tenant, path)
}

func (c *testCatalog) callsFor(tenant, path string) int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.calls[catalogKey(tenant, path)]
}

func (c *testCatalog) resetCalls() {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.calls = make(map[string]int)
}

func (c *testCatalog) mutate(tenant, path string, f func([]byte)) {
	c.mu.Lock()
	defer c.mu.Unlock()
	a := c.assets[tenant][path]
	f(a.Data)
	c.assets[tenant][path] = a
}

func testCID(tenant, path string) string {
	sum := sha256.Sum256([]byte(tenant + "\x00" + path))
	return hex.EncodeToString(sum[:])[:32] + "@preview"
}

func dataURI(mediaType string, data []byte) string {
	return "data:" + mediaType + ";base64," + base64.StdEncoding.EncodeToString(data)
}

type emlPart struct {
	header textproto.MIMEHeader
	media  string
	params map[string]string
	body   []byte
	kids   []*emlPart
}

func (p *emlPart) get(key string) string { return p.header.Get(key) }

func parseEML(t *testing.T, raw []byte) *emlPart {
	t.Helper()
	msg, err := mail.ReadMessage(bytes.NewReader(raw))
	if err != nil {
		t.Fatalf("parse EML: %v", err)
	}
	root := buildEMLPart(textproto.MIMEHeader(msg.Header), msg.Body)
	return root
}

func buildEMLPart(h textproto.MIMEHeader, body io.Reader) *emlPart {
	p := &emlPart{header: h}
	p.media, p.params, _ = mime.ParseMediaType(h.Get("Content-Type"))
	raw, _ := io.ReadAll(body)
	if strings.HasPrefix(p.media, "multipart/") {
		r := multipart.NewReader(bytes.NewReader(raw), p.params["boundary"])
		for {
			next, err := r.NextPart()
			if err != nil {
				break
			}
			p.kids = append(p.kids, buildEMLPart(next.Header, next))
		}
		return p
	}
	enc := strings.ToLower(h.Get("Content-Transfer-Encoding"))
	switch enc {
	case "base64":
		p.body, _ = base64.StdEncoding.DecodeString(strings.ReplaceAll(string(raw), "\r\n", ""))
	case "quoted-printable":
		p.body, _ = io.ReadAll(quotedprintable.NewReader(bytes.NewReader(raw)))
	default:
		p.body = raw
	}
	return p
}

func (p *emlPart) kidByMedia(media string) *emlPart {
	for _, k := range p.kids {
		if k.media == media {
			return k
		}
	}
	return nil
}

func findInline(emlRoot *emlPart, contentID string) *emlPart {
	var walk func(p *emlPart) *emlPart
	walk = func(p *emlPart) *emlPart {
		for _, k := range p.kids {
			if strings.TrimSpace(k.header.Get("Content-ID")) == contentID {
				return k
			}
			if found := walk(k); found != nil {
				return found
			}
		}
		return nil
	}
	return walk(emlRoot)
}

func findAttachment(emlRoot *emlPart, filename string) *emlPart {
	var walk func(p *emlPart) *emlPart
	walk = func(p *emlPart) *emlPart {
		for _, k := range p.kids {
			if strings.HasPrefix(k.header.Get("Content-Disposition"), "attachment;") &&
				strings.Contains(k.header.Get("Content-Disposition"), `filename="`+filename+`"`) {
				return k
			}
			if found := walk(k); found != nil {
				return found
			}
		}
		return nil
	}
	return walk(emlRoot)
}

func mustPreview(c *taskcheck.C, s Service, tenant, name string, vars map[string]string) (Result, bool) {
	res, err := s.Preview(tenant, name, vars)
	if err != nil {
		c.Check(false, "Preview(%s/%s) failed: %v", tenant, name, err)
		return Result{}, false
	}
	return res, true
}

func TestPreviewClosure(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		cat := newTestCatalog()
		cat.setAsset("oak", "css/shared.css", "text/css", []byte(`.shared{background:url("asset:img/logo.png")}`))
		cat.setAsset("oak", "css/a.css", "text/css", []byte("@import \"asset:css/shared.css\";\n.a{color:red}"))
		cat.setAsset("oak", "css/b.css", "text/css", []byte("@import \"asset:css/shared.css\";\n.b{color:blue}"))
		cat.setAsset("oak", "img/logo.png", "image/png", []byte{0x01, 0x02})
		cat.setTemplate("oak", "notice", Template{
			HTML: `<link rel="stylesheet" href="asset:css/a.css"><link rel="stylesheet" href="asset:css/b.css"><img src="asset:img/logo.png">`,
			Text: `notice`,
		})
		svc := Service{Catalog: cat}
		res, ok := mustPreview(c, svc, "oak", "notice", nil)
		if !ok {
			return
		}
		shared := `.shared{background:url("` + dataURI("image/png", []byte{1, 2}) + `")}`
		first := strings.Index(res.HTML, shared+"\n.a{color:red}")
		second := strings.Index(res.HTML, shared+"\n.b{color:blue}")
		c.Check(first >= 0 && second > first, "shared stylesheet imported twice must expand in import order: %q", res.HTML)
		c.Check(strings.Count(res.HTML, shared) == 2, "shared stylesheet must be expanded once per import: %q", res.HTML)
		c.Check(!strings.Contains(res.HTML, "asset:"), "all reachable asset references must be projected")
		c.Check(!strings.Contains(res.HTML, "<link"), "stylesheet link must become an in-place style element")
		c.Check(cat.callsFor("oak", "css/shared.css") == 1, "shared stylesheet must be read once per preview, got %d", cat.callsFor("oak", "css/shared.css"))
		for _, path := range []string{"css/a.css", "css/b.css", "img/logo.png"} {
			c.Check(cat.callsFor("oak", path) == 1, "asset %s must be read exactly once, got %d", path, cat.callsFor("oak", path))
		}

		// A cycle on the current recursion chain fails, even though the same
		// stylesheet would be harmless when imported twice independently.
		cat.setAsset("oak", "css/x.css", "text/css", []byte("@import \"asset:css/y.css\";"))
		cat.setAsset("oak", "css/y.css", "text/css", []byte("@import \"asset:css/x.css\";"))
		cat.setTemplate("oak", "cycle", Template{HTML: `<style>@import "asset:css/x.css";</style>`})
		got, err := svc.Preview("oak", "cycle", nil)
		c.Check(err != nil, "stylesheet cycle must fail")
		if err != nil {
			c.Check(strings.Contains(err.Error(), `tenant "oak"`), "cycle error must carry tenant: %v", err)
			c.Check(strings.Contains(err.Error(), "css/x.css") && strings.Contains(err.Error(), "css/y.css"), "cycle error must carry the reference chain: %v", err)
		}
		c.Check(got.HTML == "" && got.Text == "" && len(got.EML) == 0, "failed preview must return a zero Result")

		// Same path in two tenants resolves to each tenant's own bytes.
		cat.setAsset("pine", "img/logo.png", "image/png", []byte{0xAA, 0xBB})
		cat.setTemplate("oak", "img", Template{HTML: `<img src="asset:img/logo.png">`})
		cat.setTemplate("pine", "img", Template{HTML: `<img src="asset:img/logo.png">`})
		oakRes, ok := mustPreview(c, svc, "oak", "img", nil)
		if !ok {
			return
		}
		pineRes, _ := mustPreview(c, svc, "pine", "img", nil)
		c.Check(oakRes.HTML == `<img src="`+dataURI("image/png", []byte{1, 2})+`">`, "oak must use oak bytes: %q", oakRes.HTML)
		c.Check(pineRes.HTML == `<img src="`+dataURI("image/png", []byte{0xAA, 0xBB})+`">`, "pine must use pine bytes: %q", pineRes.HTML)
		c.Check(strings.Contains(string(pineRes.EML), "cid:"+testCID("pine", "img/logo.png")), "pine EML must use pine CID")
		c.Check(strings.Contains(string(pineRes.EML), testCID("oak", "img/logo.png")) == false, "pine EML must not mention oak CID")

		// A missing asset in one tenant must not be filled from another.
		cat.setTemplate("ash", "img", Template{HTML: `<img src="asset:img/logo.png">`})
		_, err = svc.Preview("ash", "img", nil)
		c.Check(err != nil && strings.Contains(err.Error(), `tenant "ash"`) && strings.Contains(err.Error(), `asset "img/logo.png"`),
			"missing tenant asset must fail with tenant and reference, got %v", err)

		// References introduced by rendered variables still resolve.
		cat.setAsset("oak", "img/hero.png", "image/png", []byte{0x10, 0x20})
		cat.setAsset("oak", "css/v.css", "text/css", []byte(`.v{background:url("asset:img/hero.png")}`))
		cat.setTemplate("oak", "vars", Template{
			HTML: `<img src="asset:{{.Image}}"><link rel="stylesheet" href="asset:{{.Sheet}}">`,
			Text: `{{.Image}}`,
		})
		varsRes, ok := mustPreview(c, svc, "oak", "vars", map[string]string{"Image": "img/hero.png", "Sheet": "css/v.css"})
		if !ok {
			return
		}
		c.Check(strings.Contains(varsRes.HTML, dataURI("image/png", []byte{0x10, 0x20})), "rendered-variable img must resolve: %q", varsRes.HTML)
		c.Check(strings.Contains(varsRes.HTML, dataURI("image/png", []byte{0x10, 0x20})) && strings.Contains(varsRes.HTML, ".v{background:url(\""), "rendered-variable stylesheet must expand")
		c.Check(varsRes.Text == "img/hero.png", "text template must render independently")

		// An image referenced by HTML and also declared as an attachment keeps
		// both roles; attachments retain declaration order.
		cat.resetCalls()
		cat.setAsset("oak", "docs/manual.txt", "text/plain", []byte("manual"))
		cat.setAsset("oak", "docs/terms.txt", "text/plain", []byte("terms"))
		cat.setTemplate("oak", "attach", Template{
			HTML:        `<img src="asset:img/logo.png">`,
			Text:        `attach`,
			Attachments: []string{"img/logo.png", "docs/manual.txt", "docs/terms.txt"},
		})
		attRes, ok := mustPreview(c, svc, "oak", "attach", nil)
		if !ok {
			return
		}
		attRoot := parseEML(t, attRes.EML)
		c.Check(attRoot.media == "multipart/mixed", "attachments require mixed root, got %q", attRoot.media)
		c.Check(findInline(attRoot, "<"+testCID("oak", "img/logo.png")+">") != nil, "referenced image must have an inline part")
		manual := findAttachment(attRoot, "manual.txt")
		terms := findAttachment(attRoot, "terms.txt")
		logoAtt := findAttachment(attRoot, "logo.png")
		c.Check(manual != nil && terms != nil && string(manual.body) == "manual" && string(terms.body) == "terms", "attachments must decode")
		c.Check(logoAtt != nil && string(logoAtt.body) == string([]byte{1, 2}), "image declared as attachment must also be an attachment")
		var names []string
		for _, k := range attRoot.kids {
			if strings.HasPrefix(k.get("Content-Disposition"), "attachment;") {
				names = append(names, k.get("Content-Disposition"))
			}
		}
		c.Check(len(names) == 3 && strings.Contains(names[0], "logo.png") && strings.Contains(names[1], "manual.txt") && strings.Contains(names[2], "terms.txt"),
			"attachments must keep declaration order: %v", names)
		c.Check(cat.callsFor("oak", "img/logo.png") == 1, "image used as image and attachment must be read once, got %d", cat.callsFor("oak", "img/logo.png"))
		c.Check(cat.callsFor("oak", "docs/manual.txt") == 1 && cat.callsFor("oak", "docs/terms.txt") == 1, "attachments must be read once")

		// A template without resources still produces a complete preview.
		cat.setTemplate("oak", "plain", Template{HTML: `<p>Plain {{.Name}}</p>`, Text: `Plain {{.Name}}`})
		plain, ok := mustPreview(c, svc, "oak", "plain", map[string]string{"Name": "Ada"})
		if !ok {
			return
		}
		c.Check(plain.HTML == "<p>Plain Ada</p>" && plain.Text == "Plain Ada", "resource-free template must render unchanged")
		plainRoot := parseEML(t, plain.EML)
		c.Check(plainRoot.media == "multipart/alternative", "resource-free EML is a single alternative part, got %q", plainRoot.media)
		c.Check(string(plainRoot.kidByMedia("text/plain").body) == "Plain Ada", "resource-free EML must carry the rendered text")
		c.Check(strings.Contains(string(plainRoot.kidByMedia("text/html").body), "Plain Ada"), "resource-free EML must carry the rendered html")
	})
}

func TestPreviewProjections(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		cat := newTestCatalog()
		cat.setAsset("oak", "img/logo.png", "image/png", []byte{0xDE, 0xAD})
		cat.setAsset("oak", "img/photo.jpg", "image/jpeg", []byte{0xFF, 0x00})
		cat.setAsset("oak", "css/main.css", "text/css", []byte(`@import "asset:css/base.css";
body{background:url("asset:img/photo.jpg")}`))
		cat.setAsset("oak", "css/base.css", "text/css", []byte(`@import "asset:css/theme.css";
.base{background:url("asset:img/logo.png")}`))
		cat.setAsset("oak", "css/theme.css", "text/css", []byte(`.theme{color:green}`))
		cat.setTemplate("oak", "mail", Template{
			HTML: `<LINK REL="stylesheet" HREF="asset:css/main.css">` +
				`<IMG SRC="asset:img/logo.png" style="background-image:url(&quot;asset:img/photo.jpg&quot;)">` +
				`<DIV STYLE="background:url('asset:not-a-link')">x</DIV>`,
			Text: `text body`,
		})
		svc := Service{Catalog: cat}
		res, ok := mustPreview(c, svc, "oak", "mail", nil)
		if !ok {
			return
		}
		c.Check(!strings.Contains(res.HTML, `src="asset:`) && !strings.Contains(res.HTML, `url("asset:`) && !strings.Contains(res.HTML, `href="asset:`),
			"reachable asset references must be projected out of browser HTML: %q", res.HTML)
		c.Check(strings.Contains(res.HTML, dataURI("image/png", []byte{0xDE, 0xAD})), "img src must become a data URI in browser HTML")
		c.Check(strings.Contains(res.HTML, dataURI("image/jpeg", []byte{0xFF, 0x00})), "style url must become a data URI in browser HTML")
		c.Check(strings.Contains(res.HTML, ".theme{color:green}") && strings.Contains(res.HTML, ".base{background:url("), "nested imports must expand in browser HTML")
		c.Check(strings.Count(res.HTML, dataURI("image/png", []byte{0xDE, 0xAD})) == 2, "logo used in css and img must project both occurrences")

		root := parseEML(t, res.EML)
		c.Check(root.media == "multipart/related", "email with inline images but no attachments uses related root, got %q", root.media)
		alt := root.kidByMedia("multipart/alternative")
		c.Check(alt != nil, "related root must contain alternatives")
		c.Check(string(alt.kidByMedia("text/plain").body) == "text body", "text alternative must be the rendered Text")
		emailHTML := string(alt.kidByMedia("text/html").body)
		c.Check(!strings.Contains(emailHTML, `src="asset:`) && !strings.Contains(emailHTML, `url("asset:`), "email HTML must not leave reachable asset references")
		c.Check(!strings.Contains(emailHTML, "data:"), "email HTML must not contain data URIs")
		c.Check(strings.Contains(emailHTML, "cid:"+testCID("oak", "img/logo.png")), "img src must project to cid")
		c.Check(strings.Contains(emailHTML, "cid:"+testCID("oak", "img/photo.jpg")), "style url must project to cid")
		c.Check(strings.Count(emailHTML, "cid:"+testCID("oak", "img/logo.png")) == 2, "same image identity must reuse one cid")

		logoInline := findInline(root, "<"+testCID("oak", "img/logo.png")+">")
		photoInline := findInline(root, "<"+testCID("oak", "img/photo.jpg")+">")
		c.Check(logoInline != nil && string(logoInline.body) == string([]byte{0xDE, 0xAD}), "logo inline part must carry decoded bytes")
		c.Check(photoInline != nil && string(photoInline.body) == string([]byte{0xFF, 0x00}), "photo inline part must carry decoded bytes")
		c.Check(logoInline != nil && strings.HasPrefix(logoInline.get("Content-Type"), "image/png"), "logo inline part must keep its MIME type")
		c.Check(photoInline != nil && strings.HasPrefix(photoInline.get("Content-Type"), "image/jpeg"), "photo inline part must keep its MIME type")
		var inlineCount int
		var countCIDs func(p *emlPart)
		countCIDs = func(p *emlPart) {
			for _, k := range p.kids {
				if strings.Contains(k.get("Content-ID"), "@preview") {
					inlineCount++
				}
				countCIDs(k)
			}
		}
		countCIDs(root)
		c.Check(inlineCount == 2, "one inline part per image identity, got %d", inlineCount)
		c.Check(findInline(root, "<"+testCID("oak", "img/logo.png")+">") != nil &&
			strings.HasPrefix(findInline(root, "<"+testCID("oak", "img/logo.png")+">").get("Content-Disposition"), "inline;"),
			"inline parts must be declared inline")
		c.Check(strings.HasPrefix(res.HTML, "<link") == false, "stylesheet link must be replaced by a style element")
		c.Check(strings.Contains(res.HTML, "<style>") && strings.Contains(res.HTML, ".theme{color:green}"), "expanded css must live in a style element")
		c.Check(strings.Contains(res.HTML, `url('asset:not-a-link')`), "single-quoted CSS references are ordinary text and must be preserved: %q", res.HTML)
		c.Check(strings.Contains(emailHTML, `url('asset:not-a-link')`), "single-quoted CSS references are ordinary text in email HTML too")
		c.Check(cat.callsFor("oak", "img/logo.png") == 1, "logo must be read once despite two references, got %d", cat.callsFor("oak", "img/logo.png"))
		c.Check(cat.callsFor("oak", "css/theme.css") == 1, "nested stylesheet must be read once, got %d", cat.callsFor("oak", "css/theme.css"))
		c.Check(strings.Contains(res.Text, "text body") && res.Text == "text body", "Text must remain the plain-text candidate")

		// Both HTML projections must be derived from the same snapshot even if
		// the catalog reuses and mutates a previously returned buffer.
		cat2 := newTestCatalog()
		original := []byte{0x11, 0x22}
		expectedSnapshot := append([]byte(nil), original...)
		cat2.setAsset("oak", "img/logo.png", "image/png", original)
		cat2.setAsset("oak", "img/other.png", "image/png", []byte{0x33})
		cat2.after = func(cat *testCatalog, tenant, path string) {
			if path == "img/other.png" {
				a := cat.assets[tenant]["img/logo.png"]
				a.Data[0] = 0x99
				cat.assets[tenant]["img/logo.png"] = a
			}
		}
		cat2.setTemplate("oak", "snap", Template{HTML: `<img src="asset:img/logo.png"><img src="asset:img/other.png">`})
		snapRes, ok := mustPreview(c, Service{Catalog: cat2}, "oak", "snap", nil)
		if !ok {
			return
		}
		c.Check(strings.Contains(snapRes.HTML, dataURI("image/png", expectedSnapshot)), "browser HTML must use the snapshot read from the catalog: %q", snapRes.HTML)
		c.Check(!strings.Contains(snapRes.HTML, dataURI("image/png", []byte{0x99, 0x22})), "later catalog mutations must not leak into HTML")
		snapRoot := parseEML(t, snapRes.EML)
		snapInline := findInline(snapRoot, "<"+testCID("oak", "img/logo.png")+">")
		c.Check(snapInline != nil && string(snapInline.body) == string(expectedSnapshot), "EML must use the same snapshot bytes as browser HTML: %v", snapInline)

		// A bad resource that is not reachable must not affect the request.
		cat.setAsset("oak", "img/broken.css", "text/css", []byte(`.x{}`))
		cat.setTemplate("oak", "unreachable", Template{HTML: `<p>ok</p><style>.y{color:red}</style>`, Text: `ok`})
		badRes, ok := mustPreview(c, svc, "oak", "unreachable", nil)
		if !ok {
			return
		}
		c.Check(badRes.HTML == `<p>ok</p><style>.y{color:red}</style>`, "unreachable bad resources must be ignored")
		c.Check(strings.Contains(string(badRes.EML), "ok"), "unreachable bad resources must not block EML")
		_ = badRes
	})
}

func TestPreviewFailure(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		cat := newTestCatalog()
		cat.setAsset("oak", "img/logo.png", "image/png", []byte{0xAB})
		cat.setAsset("oak", "css/bad.css", "text/css", []byte(`.b{}`))
		cat.setAsset("oak", "docs/readme.txt", "text/plain", []byte("readme"))
		cat.setAsset("oak", "img/notimage.css", "text/css", []byte(`.x{}`))
		cat.setAsset("oak", "css/x.css", "text/css", []byte(`@import "asset:css/y.css";`))
		cat.setAsset("oak", "css/y.css", "text/css", []byte(`@import "asset:css/x.css";`))
		svc := Service{Catalog: cat}

		failures := []struct {
			name   string
			html   string
			attach []string
			ref    string
		}{
			{"missing", `<img src="asset:img/missing.png">`, nil, "img/missing.png"},
			{"absolute", `<img src="asset:/absolute.png">`, nil, "/absolute.png"},
			{"dotdot", `<img src="asset:../escape.png">`, nil, "../escape.png"},
			{"dot", `<img src="asset:./dot.png">`, nil, "./dot.png"},
			{"empty", `<img src="asset:img//double.png">`, nil, "img//double.png"},
			{"notimage", `<img src="asset:img/notimage.css">`, nil, "img/notimage.css"},
			{"styletext", `<link rel="stylesheet" href="asset:docs/readme.txt">`, nil, "docs/readme.txt"},
			{"stylemissing", `<style>@import "asset:css/missing.css";</style>`, nil, "css/missing.css"},
			{"cycle", `<style>@import "asset:css/x.css";</style>`, nil, "css/x.css"},
			{"attachmissing", `<p>ok</p>`, []string{"docs/nope.bin"}, "docs/nope.bin"},
			{"styleimgnotimage", `<style>.a{background:url("asset:docs/readme.txt")}</style>`, nil, "docs/readme.txt"},
		}
		for _, f := range failures {
			cat.setTemplate("oak", f.name, Template{HTML: f.html, Text: "t", Attachments: f.attach})
			res, err := svc.Preview("oak", f.name, nil)
			c.Check(err != nil, "%s: expected an error", f.name)
			if err != nil {
				c.Check(strings.Contains(err.Error(), `tenant "oak"`), "%s: error must name the tenant: %v", f.name, err)
				c.Check(strings.Contains(err.Error(), f.ref) || strings.Contains(err.Error(), strings.TrimPrefix(f.ref, "asset:")),
					"%s: error must carry the reference %q: %v", f.name, f.ref, err)
			}
			c.Check(res.HTML == "" && res.Text == "" && len(res.EML) == 0, "%s: failure must return a zero Result: %#v", f.name, res)
		}
		// Errors must expose the reference chain for nested failures.
		cat.setTemplate("oak", "nested", Template{HTML: `<link rel="stylesheet" href="asset:css/bad.css"><img src="asset:img/logo.png">`})
		cat.setAsset("oak", "css/deep.css", "text/css", []byte(`@import "asset:css/missing-deep.css";`))
		cat.setAsset("oak", "css/top.css", "text/css", []byte(`@import "asset:css/deep.css";`))
		cat.setTemplate("oak", "deep", Template{HTML: `<style>@import "asset:css/top.css";</style>`})
		_, err := svc.Preview("oak", "deep", nil)
		c.Check(err != nil && strings.Contains(err.Error(), "css/top.css") && strings.Contains(err.Error(), "css/deep.css") &&
			strings.Contains(err.Error(), "css/missing-deep.css"), "nested failure must carry the full chain: %v", err)

		// Any failure must leave HTTP at 422 with no preview content.
		badHandler := Handler{Service: svc, Tenant: "oak"}
		cat.setTemplate("oak", "broken", Template{HTML: `<img src="asset:img/missing.png">`, Text: `secret text`})
		body := `{"Name":"broken","Vars":{}}`
		w := httptest.NewRecorder()
		badHandler.ServeHTTP(w, httptest.NewRequest("POST", "/preview", strings.NewReader(body)))
		c.Check(w.Code == 422, "failure must return HTTP 422, got %d", w.Code)
		c.Check(!strings.Contains(w.Body.String(), "secret text"), "422 must not contain preview text")
		c.Check(!strings.Contains(w.Body.String(), "data:"), "422 must not contain browser preview content")
		c.Check(!strings.Contains(w.Body.String(), "Content-Type: multipart"), "422 must not contain a partial EML")
		c.Check(strings.Contains(w.Body.String(), `tenant "oak"`), "422 body must carry the tenant: %q", w.Body.String())

		// Success still returns JSON with base64 EML, HTML and Text.
		cat.setTemplate("oak", "good", Template{
			HTML:        `<img src="asset:img/logo.png">`,
			Text:        `good text`,
			Attachments: []string{"docs/readme.txt"},
		})
		okHandler := Handler{Service: svc, Tenant: "oak"}
		okW := httptest.NewRecorder()
		okHandler.ServeHTTP(okW, httptest.NewRequest("POST", "/preview", strings.NewReader(`{"Name":"good","Vars":{}}`)))
		c.Check(okW.Code == 200, "successful preview must return HTTP 200, got %d", okW.Code)
		c.Check(okW.Header().Get("Content-Type") == "application/json", "success must be JSON, got %q", okW.Header().Get("Content-Type"))
		var payload struct {
			HTML string
			Text string
			EML  []byte
		}
		if err := json.Unmarshal(okW.Body.Bytes(), &payload); err != nil {
			c.Check(false, "success body must be JSON: %v", err)
			return
		}
		c.Check(payload.Text == "good text", "JSON Text must be the rendered text")
		c.Check(strings.Contains(payload.HTML, dataURI("image/png", []byte{0xAB})), "JSON HTML must be the browser projection")
		c.Check(len(payload.EML) > 0, "JSON EML must be populated")
		root := parseEML(t, payload.EML)
		c.Check(root.media == "multipart/mixed", "EML with attachments must be mixed, got %q", root.media)
		c.Check(findAttachment(root, "readme.txt") != nil, "EML must carry the declared attachment")
		c.Check(findInline(root, "<"+testCID("oak", "img/logo.png")+">") != nil, "EML must carry the referenced image inline")
		c.Check(!strings.Contains(payload.HTML, "cid:"), "browser HTML must not use cid references")
		c.Check(!strings.Contains(payload.HTML, "multipart"), "browser HTML must not be MIME content")
	})
}

func TestPreviewTextAndComments(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		cat := newTestCatalog()
		cat.setAsset("oak", "img/logo.png", "image/png", []byte{0x01})
		cat.setTemplate("oak", "comments", Template{
			HTML: `<!-- <img src="asset:img/comment.png"> <style>@import "asset:css/comment.css";</style> -->` +
				`<style>/* url("asset:img/comment.png") @import "asset:css/comment.css"; */ .ok{color:blue}</style>` +
				`<p>plain asset:img/comment.png text</p>` +
				`<img src="https://example.com/x.png" alt="remote">` +
				`<a href="asset:docs/manual.txt">link text</a>` +
				`<img src="asset:img/logo.png">`,
			Text: `plain text`,
		})
		res, err := Service{Catalog: cat}.Preview("oak", "comments", nil)
		c.Check(err == nil, "comments and plain text must not be treated as references: %v", err)
		if err != nil {
			return
		}
		c.Check(strings.Contains(res.HTML, dataURI("image/png", []byte{0x01})), "only the real img reference must resolve: %q", res.HTML)
		c.Check(strings.Count(res.HTML, "data:image/png") == 1, "commented references must not be projected: %q", res.HTML)
		c.Check(strings.Contains(res.HTML, ".ok{color:blue}"), "non-comment CSS must survive")
		c.Check(strings.Contains(res.HTML, "plain asset:img/comment.png text"), "plain text must be preserved")
		c.Check(strings.Contains(res.HTML, `src="https://example.com/x.png"`), "non-asset image URLs must be preserved")
		c.Check(strings.Contains(res.HTML, `href="asset:docs/manual.txt"`), "non-stylesheet asset links are not resource references and stay untouched")
		c.Check(cat.callsFor("oak", "img/comment.png") == 0 && cat.callsFor("oak", "css/comment.css") == 0, "commented references must never be read")
		c.Check(cat.callsFor("oak", "img/logo.png") == 1, "real reference must be read once")
	})
}

func TestPreviewDirectUnit(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A resource-free stylesheet-only template is constant and needs no
		// catalog image lookups, but still produces both projections.
		cat := newTestCatalog()
		cat.setAsset("oak", "css/plain.css", "text/css", []byte(`.p{color:red}`))
		cat.setTemplate("oak", "cssonly", Template{HTML: `<style>@import "asset:css/plain.css";</style>`, Text: `css`})
		res, err := Service{Catalog: cat}.Preview("oak", "cssonly", nil)
		c.Check(err == nil, "css-only template must succeed: %v", err)
		if err != nil {
			return
		}
		c.Check(strings.Contains(res.HTML, ".p{color:red}"), "imported stylesheet text must enter browser HTML")
		c.Check(!strings.Contains(res.HTML, "asset:"), "no asset references may remain")
		root := parseEML(t, res.EML)
		c.Check(root.media == "multipart/alternative", "stylesheet-only email has no inline parts, got %q", root.media)
		htmlPart := root.kidByMedia("text/html")
		c.Check(htmlPart != nil && strings.Contains(string(htmlPart.body), ".p{color:red}"), "expanded css must be inline in the email HTML, not an attachment")
		c.Check(findAttachment(root, "plain.css") == nil, "expanded stylesheet must not be an attachment")
		c.Check(cat.callsFor("oak", "css/plain.css") == 1, "stylesheet must be read once")
	})
}
