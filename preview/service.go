package preview

import (
	"bytes"
	"fmt"
	htmltemplate "html/template"
	"io"
	texttemplate "text/template"

	gomail "gopkg.in/gomail.v2"
)

// attachmentPart is a resolved regular attachment.
type attachmentPart struct {
	name string
	data []byte
	typ  string
}

// Preview renders the stored tenant template, resolves its asset references and
// builds an EML message without sending anything. All resources are read from
// the same tenant's Catalog.
func (s Service) Preview(tenant, name string, vars map[string]string) (Result, error) {
	tpl, err := s.Catalog.Template(tenant, name)
	if err != nil {
		return Result{}, fmt.Errorf("template %s/%s: %w", tenant, name, err)
	}

	ht, err := htmltemplate.New(name).Option("missingkey=error").Parse(tpl.HTML)
	if err != nil {
		return Result{}, fmt.Errorf("template %s/%s: %w", tenant, name, err)
	}
	tt, err := texttemplate.New(name).Option("missingkey=error").Parse(tpl.Text)
	if err != nil {
		return Result{}, fmt.Errorf("template %s/%s: %w", tenant, name, err)
	}
	var htmlBuf, textBuf bytes.Buffer
	if err := ht.Execute(&htmlBuf, vars); err != nil {
		return Result{}, fmt.Errorf("template %s/%s: %w", tenant, name, err)
	}
	if err := tt.Execute(&textBuf, vars); err != nil {
		return Result{}, fmt.Errorf("template %s/%s: %w", tenant, name, err)
	}
	text := textBuf.String()

	r := newResolver(tenant, s.Catalog)
	browserHTML, mailHTML, err := r.planHTML(htmlBuf.String())
	if err != nil {
		return Result{}, err
	}

	var attachments []attachmentPart
	for _, attachmentPath := range tpl.Attachments {
		assetPath := refPath(attachmentPath)
		chain := []string{"attachment " + attachmentPath}
		key, err := r.resolveRef(assetPath, chain)
		if err != nil {
			return Result{}, err
		}
		p, err := r.asset(key)
		if err != nil {
			return Result{}, fmt.Errorf("%w (reference chain %s)", err, chainString(chain))
		}
		attachments = append(attachments, attachmentPart{name: fileName(key.path), data: p.data, typ: p.asset.MediaType})
	}
	if err := r.err(); err != nil {
		return Result{}, err
	}

	eml, err := buildEML(text, mailHTML, r, attachments)
	if err != nil {
		return Result{}, err
	}
	return Result{HTML: browserHTML, Text: text, EML: eml}, nil
}

// buildEML assembles the message with Gomail's existing mixed/related/alternative
// structure and encoding. Inline image parts and attachments are fed from the
// resolver's copied bytes, never from the network or the filesystem.
func buildEML(text, html string, r *resolver, attachments []attachmentPart) ([]byte, error) {
	m := gomail.NewMessage()
	m.SetBody("text/plain", text)
	m.AddAlternative("text/html", html)

	for _, key := range r.images {
		p := r.assets[key]
		if p == nil || p.err != nil {
			return nil, fmt.Errorf("tenant %s: asset %q: unavailable image", r.tenant, key.path)
		}
		name := fileName(key.path)
		data := p.data
		mediaType := p.asset.MediaType
		cid := cidFor(key)
		m.Embed(name,
			gomail.SetCopyFunc(func(w io.Writer) error {
				_, err := w.Write(data)
				return err
			}),
			gomail.SetHeader(map[string][]string{
				"Content-Type": {mediaType + `; name="` + name + `"`},
				"Content-ID":   {"<" + cid + ">"},
			}),
		)
	}

	for _, a := range attachments {
		header := map[string][]string{"Content-Type": {"application/octet-stream" + `; name="` + a.name + `"`}}
		if a.typ != "" {
			header["Content-Type"] = []string{a.typ + `; name="` + a.name + `"`}
		}
		m.Attach(a.name,
			gomail.SetCopyFunc(func(w io.Writer) error {
				_, err := w.Write(a.data)
				return err
			}),
			gomail.SetHeader(header),
		)
	}

	var buf bytes.Buffer
	if _, err := m.WriteTo(&buf); err != nil {
		return nil, fmt.Errorf("tenant %s: build EML: %w", r.tenant, err)
	}
	return buf.Bytes(), nil
}
