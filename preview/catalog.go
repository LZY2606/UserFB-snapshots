package preview

// Catalog represents an application's tenant-scoped template and asset storage.
// Implementations may reuse their returned byte buffers. Callers own no buffer.
type Catalog interface {
	Template(tenant, name string) (Template, error)
	Asset(tenant, path string) (Asset, error)
}
type Template struct {
	HTML        string
	Text        string
	Attachments []string
}
type Asset struct {
	Name      string
	MediaType string
	Data      []byte
}
type Result struct {
	HTML string
	Text string
	EML  []byte
}
type Service struct{ Catalog Catalog }
