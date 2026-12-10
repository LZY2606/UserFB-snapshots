module github.com/hashicorp/go-metrics

go 1.26.0

require github.com/hashicorp/go-immutable-radix v1.3.1

require (
	github.com/hashicorp/go-uuid v1.0.3 // indirect
	github.com/hashicorp/golang-lru v0.5.0 // indirect
)

// Introduced undocumented breaking change to metrics sink interface
retract v0.3.11
