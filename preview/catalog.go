package preview

// Catalog represents an application's tenant-scoped template and asset storage.
// Implementations may reuse their returned byte buffers. Callers own no buffer.
type Catalog interface {
	Template(tenant, name string) (Template, error)
	Asset(tenant, path string) (Asset, error)
}

// Template is a stored tenant template. Attachments lists tenant asset paths
// that must be carried as regular attachments of the preview message.
type Template struct {
	HTML        string
	Text        string
	Attachments []string
}

// Asset is a tenant-scoped file returned by a Catalog.
type Asset struct {
	Name      string
	MediaType string
	Data      []byte
}

// Result is the outcome of a Preview. HTML and Text are the rendered template
// projections for a browser. EML is a complete RFC 5322 message that can be
// opened by a mail client; it is not encoded as JSON by hand, so encoding/json
// represents it as a base64 string.
type Result struct {
	HTML string
	Text string
	EML  []byte
}

// Service renders stored templates without delivering any message.
type Service struct {
	Catalog Catalog
}
