package i18n

import (
	"fmt"
	"reflect"
	"regexp"
	"strings"
	"text/template/parse"

	"github.com/nicksnyder/go-i18n/v2/internal/plural"
	"golang.org/x/text/language"
)

// ParamType is the type of a message parameter declared in a MessageContract.
type ParamType string

const (
	// ParamString is a string parameter.
	ParamString ParamType = "string"
	// ParamBool is a boolean parameter.
	ParamBool ParamType = "bool"
	// ParamNumber is a numeric parameter (integer or floating point).
	ParamNumber ParamType = "number"
	// ParamObject is a structured parameter whose fields are declared in Param.Fields.
	ParamObject ParamType = "object"
	// ParamList is a list parameter whose elements are declared in Param.Elem.
	ParamList ParamType = "list"
)

// Param is a single parameter declaration in a MessageContract.
type Param struct {
	// Name is the parameter name as referenced by templates, e.g. "Name" in {{.Name}}.
	Name string

	// Type is the parameter type.
	Type ParamType

	// Optional marks a parameter that callers are allowed to omit. Required
	// parameters (Optional == false) must be present in TemplateData; an
	// explicit nil value still counts as present.
	Optional bool

	// Fields declares the fields of an object parameter.
	// It is only used when Type is ParamObject.
	Fields []*Param

	// Elem declares the element type of a list parameter.
	// It is only used when Type is ParamList.
	Elem *Param

	fields   map[string]*Param
	fullName string
}

// MessageContract declares the parameter contract of a message.
// The same contract applies to every translation and every plural form
// of the message identified by ID, across all languages.
//
// Messages without a contract are processed exactly as they were before
// contracts existed.
type MessageContract struct {
	// ID is the id of the message this contract applies to.
	ID string

	// Params declares the top-level parameters of the message.
	Params []*Param

	fields map[string]*Param
}

// rootParam is the synthetic object that represents the template data root
// (".", "$") during static analysis. Its fields are the contract's top-level params.
func (c *MessageContract) rootParam() *Param {
	return &Param{
		Name:     "$",
		Type:     ParamObject,
		fields:   c.fields,
		fullName: "$",
	}
}

func (c *MessageContract) validateDefinition() error {
	if c.ID == "" {
		return fmt.Errorf("message contract has an empty id")
	}
	seen := map[string]struct{}{}
	for _, p := range c.Params {
		if err := p.validateDefinition(p.Name, seen); err != nil {
			return fmt.Errorf("invalid contract for message %q: %s", c.ID, err)
		}
	}
	return nil
}

func (p *Param) validateDefinition(path string, seen map[string]struct{}) error {
	if p.Name == "" {
		return fmt.Errorf("parameter %q has an empty name", path)
	}
	if _, dup := seen[p.Name]; dup {
		return fmt.Errorf("parameter %q is declared more than once", path)
	}
	seen[p.Name] = struct{}{}
	switch p.Type {
	case ParamString, ParamBool, ParamNumber:
		if len(p.Fields) != 0 || p.Elem != nil {
			return fmt.Errorf("parameter %q of type %q cannot have nested parameters", path, p.Type)
		}
	case ParamObject:
		if p.Elem != nil {
			return fmt.Errorf("object parameter %q cannot declare an element type", path)
		}
		childSeen := map[string]struct{}{}
		for _, f := range p.Fields {
			if err := f.validateDefinition(path+"."+f.Name, childSeen); err != nil {
				return err
			}
		}
	case ParamList:
		if len(p.Fields) != 0 {
			return fmt.Errorf("list parameter %q cannot declare fields; use Elem", path)
		}
		if p.Elem == nil {
			return fmt.Errorf("list parameter %q must declare an element type", path)
		}
		if err := p.Elem.validateElem(path+"[]", map[string]struct{}{}); err != nil {
			return err
		}
	default:
		return fmt.Errorf("parameter %q has unknown type %q", path, p.Type)
	}
	return nil
}

// validateElem validates an anonymous list element and its nested parameters.
func (p *Param) validateElem(path string, seen map[string]struct{}) error {
	switch p.Type {
	case ParamString, ParamBool, ParamNumber:
		if len(p.Fields) != 0 || p.Elem != nil {
			return fmt.Errorf("list element %q of type %q cannot have nested parameters", path, p.Type)
		}
	case ParamObject:
		if p.Elem != nil {
			return fmt.Errorf("object list element %q cannot declare an element type", path)
		}
		for _, f := range p.Fields {
			if err := f.validateDefinition(path+"."+f.Name, seen); err != nil {
				return err
			}
		}
	case ParamList:
		if len(p.Fields) != 0 {
			return fmt.Errorf("list element %q cannot declare fields; use Elem", path)
		}
		if p.Elem == nil {
			return fmt.Errorf("list element %q must declare an element type", path)
		}
		if err := p.Elem.validateElem(path+"[]", map[string]struct{}{}); err != nil {
			return err
		}
	default:
		return fmt.Errorf("list element %q has unknown type %q", path, p.Type)
	}
	return nil
}

// index builds the lookup maps used by the analyzer and runtime checker.
func (c *MessageContract) index() {
	c.fields = map[string]*Param{}
	for _, p := range c.Params {
		c.fields[p.Name] = p
		p.index(p.Name)
	}
}

func (p *Param) index(fullName string) {
	p.fullName = fullName
	p.fields = map[string]*Param{}
	for _, f := range p.Fields {
		p.fields[f.Name] = f
		f.index(fullName + "." + f.Name)
	}
	if p.Elem != nil {
		p.Elem.index(fullName + "[]")
	}
}

// contractTemplateError describes a static contract violation found while
// loading a message template. It pinpoints the language, message, plural
// branch and template position.
type contractTemplateError struct {
	tag        language.Tag
	messageID  string
	pluralForm plural.Form
	line       int
	col        int
	path       string
	problem    string
}

func (e *contractTemplateError) Error() string {
	location := fmt.Sprintf(
		"contract violation in language %q, message %q, plural form %q, template line %d col %d",
		e.tag.String(), e.messageID, e.pluralForm, e.line, e.col)
	if e.path != "" {
		return fmt.Sprintf("%s (parameter %q): %s", location, e.path, e.problem)
	}
	return location + ": " + e.problem
}

// checkTemplate statically analyzes src against the contract.
// It parses src with text/template's own parser and walks the resulting
// parse tree, so it understands the root object ("$"), nested field
// accesses, range/with scopes and list elements instead of grepping text.
func (c *MessageContract) checkTemplate(tag language.Tag, form plural.Form, src, leftDelim, rightDelim string) error {
	if src == "" {
		return nil
	}
	if leftDelim == "" {
		leftDelim = "{{"
	}
	if rightDelim == "" {
		rightDelim = "}}"
	}
	if !strings.Contains(src, leftDelim) {
		// No actions: nothing that can reference a parameter.
		return nil
	}
	tree, err := parseContractTree(c.ID, src, leftDelim, rightDelim)
	if err != nil {
		// The text/template parser reports syntax problems with line info already.
		return fmt.Errorf("failed to parse template for language %q, message %q, plural form %q: %w",
			tag.String(), c.ID, form, err)
	}
	if tree == nil {
		return nil
	}
	a := &contractAnalyzer{
		contract: c,
		tag:      tag,
		form:     form,
		src:      src,
		scopes: []contractScope{{
			vars: map[string]*Param{"$": c.rootParam()},
			dot:  c.rootParam(),
		}},
	}
	a.walkList(tree.Root)
	return a.err
}

// undefinedFuncPattern matches text/template's "function %q not defined"
// error. It is used only to discover which function names to stub while
// parsing for static analysis — never to inspect template content, which is
// done exclusively through the parse tree.
var undefinedFuncPattern = regexp.MustCompile(`function "([^"]+)" not defined`)

// parseContractTree parses src for contract analysis.
//
// Templates can use functions that are supplied later through
// TextParser.Funcs, which the parser cannot know about at load time. When the
// parser reports an undefined function, a no-op stub is registered under that
// name and parsing is retried, so all real syntax problems and the full parse
// tree (including every field access) remain available to the analyzer.
func parseContractTree(name, src, leftDelim, rightDelim string) (*parse.Tree, error) {
	funcs := map[string]any{}
	for attempt := 0; ; attempt++ {
		trees, err := parse.Parse(name, src, leftDelim, rightDelim, funcs)
		if err == nil {
			return trees[name], nil
		}
		if attempt >= 100 {
			return nil, err
		}
		matches := undefinedFuncPattern.FindStringSubmatch(err.Error())
		if matches == nil {
			return nil, err
		}
		// The stub's signature is irrelevant to the parse tree; it only has
		// to exist so the parser stops rejecting the identifier.
		funcs[matches[1]] = func(...any) any { return nil }
	}
}

type contractScope struct {
	vars map[string]*Param
	dot  *Param
}

type contractAnalyzer struct {
	contract *MessageContract
	tag      language.Tag
	form     plural.Form
	src      string
	scopes   []contractScope
	err      error
}

func (a *contractAnalyzer) fail(n parse.Node, path, problem string) {
	if a.err != nil {
		return
	}
	line, col := lineCol(a.src, int(n.Position()))
	a.err = &contractTemplateError{
		tag:        a.tag,
		messageID:  a.contract.ID,
		pluralForm: a.form,
		line:       line,
		col:        col,
		path:       path,
		problem:    problem,
	}
}

func lineCol(src string, offset int) (line, col int) {
	line = 1
	lineStart := 0
	for i := 0; i < offset && i < len(src); i++ {
		if src[i] == '\n' {
			line++
			lineStart = i + 1
		}
	}
	return line, offset - lineStart + 1
}

func (a *contractAnalyzer) scope() *contractScope {
	return &a.scopes[len(a.scopes)-1]
}

func (a *contractAnalyzer) lookupVar(name string) *Param {
	for i := len(a.scopes) - 1; i >= 0; i-- {
		if p, ok := a.scopes[i].vars[name]; ok {
			return p
		}
	}
	return nil
}

func (a *contractAnalyzer) walkList(list *parse.ListNode) {
	if list == nil || a.err != nil {
		return
	}
	for _, n := range list.Nodes {
		if a.err != nil {
			return
		}
		a.walkNode(n)
	}
}

func (a *contractAnalyzer) walkNode(n parse.Node) {
	switch node := n.(type) {
	case *parse.ListNode:
		a.walkList(node)
	case *parse.ActionNode:
		a.walkPipe(node.Pipe)
	case *parse.IfNode:
		a.walkBranch(&node.BranchNode, scopeIf)
	case *parse.RangeNode:
		a.walkBranch(&node.BranchNode, scopeRange)
	case *parse.WithNode:
		a.walkBranch(&node.BranchNode, scopeWith)
	case *parse.TemplateNode:
		if node.Pipe != nil {
			a.walkPipe(node.Pipe)
		}
	}
}

type scopeKind int

const (
	scopeIf scopeKind = iota
	scopeWith
	scopeRange
)

// walkBranch validates an if/range/with node.
//   - range requires the piped value to be a list and rebinds "." to its element;
//   - with rebinds "." to the piped value;
//   - if binds declared variables but leaves "." untouched.
func (a *contractAnalyzer) walkBranch(node *parse.BranchNode, kind scopeKind) {
	if node.Pipe != nil {
		a.walkPipe(node.Pipe)
	}
	if a.err != nil {
		return
	}

	parent := a.scope()
	piped := a.pipeParam(node.Pipe)

	if kind == scopeRange && piped != nil && piped.Type != ParamList {
		a.fail(node, piped.displayPath(), fmt.Sprintf(
			"range requires a list parameter but %q is declared as %q",
			piped.displayPath(), piped.Type))
		return
	}

	child := contractScope{
		vars: map[string]*Param{},
		dot:  parent.dot,
	}
	for name, p := range parent.vars {
		child.vars[name] = p
	}

	var rebound *Param
	switch kind {
	case scopeRange:
		if piped != nil {
			rebound = piped.Elem
		}
	case scopeWith:
		rebound = piped
	}
	if rebound != nil {
		child.dot = rebound
	}

	// Declared variables: {{range $i, $el := .Items}}, {{with $v := .X}},
	// {{if $v := .X}}.
	if node.Pipe != nil && len(node.Pipe.Decl) > 0 {
		decls := node.Pipe.Decl
		switch {
		case kind == scopeRange && len(decls) >= 2:
			child.vars[decls[0].Ident[0]] = nil // index: not a contract parameter
			if rebound != nil {
				child.vars[decls[1].Ident[0]] = rebound
			}
		default:
			if rebound != nil {
				child.vars[decls[0].Ident[0]] = rebound
			} else if kind == scopeIf {
				// {{if $v := .X}} binds $v without rebinding dot.
				if p := a.pipeParam(node.Pipe); p != nil {
					child.vars[decls[0].Ident[0]] = p
				}
			}
		}
	}

	a.scopes = append(a.scopes, child)
	a.walkList(node.List)
	a.scopes = a.scopes[:len(a.scopes)-1]
	if a.err != nil {
		return
	}
	if node.ElseList == nil {
		return
	}
	if kind == scopeIf && len(node.Pipe.Decl) > 0 {
		// An if-declared variable stays in scope in the else branch.
		elseScope := contractScope{vars: map[string]*Param{}, dot: parent.dot}
		for name, p := range parent.vars {
			elseScope.vars[name] = p
		}
		if p := a.pipeParam(node.Pipe); p != nil {
			elseScope.vars[node.Pipe.Decl[0].Ident[0]] = p
		}
		a.scopes = append(a.scopes, elseScope)
		a.walkList(node.ElseList)
		a.scopes = a.scopes[:len(a.scopes)-1]
		return
	}
	// The else list of an empty range/with runs in the parent scope:
	// the outer dot is kept and the loop variables are not bound.
	a.walkList(node.ElseList)
}

// walkPipe validates every data reference in a pipeline and registers
// variables declared by the pipeline ($x := .Field).
func (a *contractAnalyzer) walkPipe(pipe *parse.PipeNode) {
	if pipe == nil {
		return
	}
	for _, cmd := range pipe.Cmds {
		for _, arg := range cmd.Args {
			a.walkExpr(arg)
			if a.err != nil {
				return
			}
		}
	}
	if pipe.IsAssign || len(pipe.Decl) > 0 {
		if inferred := a.pipeParam(pipe); inferred != nil {
			for _, decl := range pipe.Decl {
				if len(decl.Ident) > 0 {
					a.scope().vars[decl.Ident[0]] = inferred
				}
			}
		}
	}
}

func (a *contractAnalyzer) walkExpr(n parse.Node) {
	switch node := n.(type) {
	case *parse.DotNode:
		// The current dot always has a declared type (root object or a
		// bound parameter), so a bare "." is always valid.
	case *parse.FieldNode:
		a.resolveField(a.scope().dot, node.Ident, node)
	case *parse.ChainNode:
		// A chain on a function result has no declared type, so only chains
		// rooted in contract data (".", ".Field", "$var") are checked.
		switch node.Node.(type) {
		case *parse.DotNode, *parse.FieldNode, *parse.VariableNode:
			base := a.exprParam(node.Node)
			if base != nil {
				a.resolveField(base, node.Field, node)
			}
		}
	case *parse.VariableNode:
		a.resolveVariable(node)
	case *parse.CommandNode:
		for _, arg := range node.Args {
			a.walkExpr(arg)
			if a.err != nil {
				return
			}
		}
	case *parse.PipeNode:
		a.walkPipe(node)
	}
}

// resolveVariable resolves a $variable reference, optionally with chained
// fields ($.Title, $el.Name).
func (a *contractAnalyzer) resolveVariable(node *parse.VariableNode) {
	name := node.Ident[0]
	p := a.lookupVar(name)
	if p == nil {
		// A variable bound to something the contract cannot describe
		// (e.g. a function result): leave its uses unconstrained.
		return
	}
	if len(node.Ident) == 1 {
		return
	}
	a.resolveField(p, node.Ident[1:], node)
}

// resolveField walks a field chain against the declared type of the
// parameter currently bound to dot or a variable.
func (a *contractAnalyzer) resolveField(base *Param, ident []string, n parse.Node) {
	if base == nil {
		return
	}
	path := base.displayPath()
	current := base
	for _, name := range ident {
		if current.Type != ParamObject {
			a.fail(n, path+"."+name, fmt.Sprintf(
				"cannot access field %q on %q parameter %q; only object parameters have fields",
				name, current.Type, path))
			return
		}
		path = path + "." + name
		next, ok := current.fields[name]
		if !ok {
			a.fail(n, path, fmt.Sprintf(
				"field %q is not declared in the parameter contract of message %q",
				path, a.contract.ID))
			return
		}
		current = next
	}
}

// displayPath returns the fully qualified parameter path for error messages.
func (p *Param) displayPath() string {
	if p.fullName != "" {
		return p.fullName
	}
	return p.Name
}

// pipeParam infers the contract parameter produced by a pipeline, if it
// references contract data directly. Function calls and constants yield nil,
// meaning the value is unconstrained rather than invalid.
func (a *contractAnalyzer) pipeParam(pipe *parse.PipeNode) *Param {
	if pipe == nil || len(pipe.Cmds) == 0 {
		return nil
	}
	cmd := pipe.Cmds[len(pipe.Cmds)-1]
	for _, arg := range cmd.Args {
		if p := a.exprParam(arg); p != nil {
			return p
		}
	}
	return nil
}

func (a *contractAnalyzer) exprParam(n parse.Node) *Param {
	switch node := n.(type) {
	case *parse.DotNode:
		return a.scope().dot
	case *parse.FieldNode:
		return a.fieldParam(a.scope().dot, node.Ident)
	case *parse.VariableNode:
		p := a.lookupVar(node.Ident[0])
		if p == nil || len(node.Ident) == 1 {
			return p
		}
		return a.fieldParam(p, node.Ident[1:])
	case *parse.ChainNode:
		base := a.exprParam(node.Node)
		if base == nil {
			return nil
		}
		return a.fieldParam(base, node.Field)
	case *parse.CommandNode:
		for _, arg := range node.Args {
			if p := a.exprParam(arg); p != nil {
				return p
			}
		}
	}
	return nil
}

func (a *contractAnalyzer) fieldParam(base *Param, ident []string) *Param {
	if base == nil {
		return nil
	}
	current := base
	for _, name := range ident {
		if current.Type != ParamObject {
			return nil
		}
		next, ok := current.fields[name]
		if !ok {
			return nil
		}
		current = next
	}
	return current
}

// contractDataError describes a runtime parameter violation detected before
// the selected template is executed.
type contractDataError struct {
	messageID string
	path      string
	problem   string
}

func (e *contractDataError) Error() string {
	return fmt.Sprintf("invalid template data for message %q at parameter %q: %s",
		e.messageID, e.path, e.problem)
}

// validateTemplateData checks the runtime data against the contract before
// the template runs. Missing keys, explicit nil values and legal zero values
// are treated as three distinct cases:
//   - a missing key fails when the parameter is required;
//   - an explicit nil is always accepted;
//   - zero values (0, false, "", empty lists/objects) are accepted as long
//     as the type matches.
func (c *MessageContract) validateTemplateData(data any) error {
	root := c.rootParam()
	if data == nil {
		if p := firstRequired(root.fields); p != nil {
			return &contractDataError{
				messageID: c.ID,
				path:      p.displayPath(),
				problem:   "required parameter is missing (no template data was provided)",
			}
		}
		return nil
	}
	v := reflect.ValueOf(data)
	for v.Kind() == reflect.Interface || v.Kind() == reflect.Pointer {
		if v.IsNil() {
			// An explicit nil root is treated like nil for every parameter.
			return nil
		}
		v = v.Elem()
	}
	return c.validateObject(root, v, "")
}

func firstRequired(fields map[string]*Param) *Param {
	for _, p := range fields {
		if !p.Optional {
			return p
		}
	}
	return nil
}

// validateObject checks v against the declared object fields. prefix is the
// runtime path of the object, including concrete list indices, e.g. "Items[0]".
func (c *MessageContract) validateObject(obj *Param, v reflect.Value, prefix string) error {
	pathOf := func(p *Param) string {
		if prefix == "" {
			return p.Name
		}
		return prefix + "." + p.Name
	}
	switch v.Kind() {
	case reflect.Map:
		if v.IsZero() {
			// A typed nil map is an explicit nil value, distinct from an
			// empty (non-nil) map whose required keys are genuinely missing.
			return nil
		}
		for _, p := range obj.fields {
			elem, ok := mapField(v, p.Name)
			if !ok {
				if !p.Optional {
					return &contractDataError{messageID: c.ID, path: pathOf(p),
						problem: "required parameter is missing"}
				}
				continue
			}
			if err := c.validateValue(p, elem, pathOf(p)); err != nil {
				return err
			}
		}
	case reflect.Struct:
		for _, p := range obj.fields {
			field := v.FieldByName(p.Name)
			if !field.IsValid() || !field.CanInterface() {
				if !p.Optional {
					return &contractDataError{messageID: c.ID, path: pathOf(p),
						problem: "required parameter is missing"}
				}
				continue
			}
			if err := c.validateValue(p, field, pathOf(p)); err != nil {
				return err
			}
		}
	default:
		if p := firstRequired(obj.fields); p != nil {
			return &contractDataError{messageID: c.ID, path: pathOf(p),
				problem: fmt.Sprintf("expected an object with declared fields but got %s", v.Kind())}
		}
	}
	return nil
}

func mapField(v reflect.Value, name string) (reflect.Value, bool) {
	for _, key := range v.MapKeys() {
		if key.Kind() == reflect.String && key.String() == name {
			return v.MapIndex(key), true
		}
	}
	return reflect.Value{}, false
}

func (c *MessageContract) validateValue(p *Param, v reflect.Value, path string) error {
	if v.Kind() == reflect.Interface {
		if v.IsNil() {
			// Explicit nil is a deliberate value, distinct from a missing key.
			return nil
		}
		v = v.Elem()
	}
	if v.Kind() == reflect.Pointer {
		if v.IsNil() {
			return nil
		}
		v = v.Elem()
	}
	// Zero values are legal; only the kind is checked below.
	switch p.Type {
	case ParamString:
		if v.Kind() != reflect.String {
			return c.typeError(p, path, v)
		}
	case ParamBool:
		if v.Kind() != reflect.Bool {
			return c.typeError(p, path, v)
		}
	case ParamNumber:
		switch v.Kind() {
		case reflect.Int, reflect.Int8, reflect.Int16, reflect.Int32, reflect.Int64,
			reflect.Uint, reflect.Uint8, reflect.Uint16, reflect.Uint32, reflect.Uint64, reflect.Uintptr,
			reflect.Float32, reflect.Float64:
		default:
			return c.typeError(p, path, v)
		}
	case ParamObject:
		if v.Kind() != reflect.Map && v.Kind() != reflect.Struct {
			return c.typeError(p, path, v)
		}
		return c.validateObject(p, v, path)
	case ParamList:
		if v.Kind() != reflect.Slice && v.Kind() != reflect.Array {
			return c.typeError(p, path, v)
		}
		if p.Elem == nil {
			return nil
		}
		for i := 0; i < v.Len(); i++ {
			elemPath := fmt.Sprintf("%s[%d]", path, i)
			if err := c.validateValue(p.Elem, v.Index(i), elemPath); err != nil {
				return err
			}
		}
	}
	return nil
}

func (c *MessageContract) typeError(p *Param, path string, v reflect.Value) error {
	return &contractDataError{
		messageID: c.ID,
		path:      path,
		problem:   fmt.Sprintf("expected %s but got %s", p.Type, v.Kind()),
	}
}
