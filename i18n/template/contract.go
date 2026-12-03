package template

// ContractCapableParser is implemented by parsers that can be combined with
// message parameter contracts.
//
// A parser that cannot statically analyze the templates it produces must not
// implement this interface; attempting to use such a parser with a contracted
// message fails explicitly instead of silently skipping contract enforcement.
type ContractCapableParser interface {
	Parser

	// SupportsMessageContracts reports whether the parser is compatible with
	// message parameter contracts.
	SupportsMessageContracts() bool
}

// ParserSupportsMessageContracts reports whether parser can be used together
// with message parameter contracts.
//
// The default text/template based parser supports contracts; a custom parser
// only opts in by implementing ContractCapableParser and returning true from
// SupportsMessageContracts.
func ParserSupportsMessageContracts(parser Parser) bool {
	if parser == nil {
		return false
	}
	if capable, ok := parser.(ContractCapableParser); ok {
		return capable.SupportsMessageContracts()
	}
	return false
}
