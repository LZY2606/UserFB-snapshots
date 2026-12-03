package preview

import (
 "bytes"
 "fmt"
 htmltemplate "html/template"
 texttemplate "text/template"
)

// Preview renders the stored tenant template, without sending any message.
func (s Service) Preview(tenant, name string, vars map[string]string) (Result, error) {
 tpl, err := s.Catalog.Template(tenant,name)
 if err != nil { return Result{}, fmt.Errorf("template %s/%s: %w",tenant,name,err) }
 ht,err := htmltemplate.New(name).Option("missingkey=error").Parse(tpl.HTML)
 if err != nil { return Result{},err }
 tt,err := texttemplate.New(name).Option("missingkey=error").Parse(tpl.Text)
 if err != nil { return Result{},err }
 var html, text bytes.Buffer
 if err := ht.Execute(&html,vars); err != nil { return Result{},err }
 if err := tt.Execute(&text,vars); err != nil { return Result{},err }
 return Result{HTML:html.String(),Text:text.String()},nil
}
