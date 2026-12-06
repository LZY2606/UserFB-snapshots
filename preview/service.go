package preview

import (
	"bytes"
	"fmt"
	htmltemplate "html/template"
	texttemplate "text/template"
)

// Preview renders the stored tenant template, without sending any message.
// Template resources are resolved from the same tenant only and are never
// fetched from the network. The returned HTML is directly displayable in a
// browser; the returned EML is a complete MIME message with the same HTML
// projected to cid: image references and the images as inline parts.
func (s Service) Preview(tenant, name string, vars map[string]string) (Result, error) {
	tpl, err := s.Catalog.Template(tenant, name)
	if err != nil {
		return Result{}, fmt.Errorf("template %s/%s: %w", tenant, name, err)
	}
	ht, err := htmltemplate.New(name).Option("missingkey=error").Parse(tpl.HTML)
	if err != nil {
		return Result{}, fmt.Errorf("preview: tenant %q: template %q: %w", tenant, name, err)
	}
	tt, err := texttemplate.New(name).Option("missingkey=error").Parse(tpl.Text)
	if err != nil {
		return Result{}, fmt.Errorf("preview: tenant %q: template %q: %w", tenant, name, err)
	}
	var html, text bytes.Buffer
	if err := ht.Execute(&html, vars); err != nil {
		return Result{}, fmt.Errorf("preview: tenant %q: template %q: %w", tenant, name, err)
	}
	if err := tt.Execute(&text, vars); err != nil {
		return Result{}, fmt.Errorf("preview: tenant %q: template %q: %w", tenant, name, err)
	}

	a := newAnalysis(tenant, name, s.Catalog)
	chain := a.baseChain()
	shared, err := a.processDocument(html.String(), appendChain(chain, "html"))
	if err != nil {
		return Result{}, err
	}
	if err := a.planAttachments(tpl.Attachments, appendChain(chain, "attachments")); err != nil {
		return Result{}, err
	}

	eml, err := a.buildEML(text.String(), a.project(shared, false), tpl.Attachments)
	if err != nil {
		return Result{}, err
	}
	return Result{
		HTML: a.project(shared, true),
		Text: text.String(),
		EML:  eml,
	}, nil
}
