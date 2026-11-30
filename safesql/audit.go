// Copyright 2020 Google LLC
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//	https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

package safesql

import (
	"fmt"
	"go/ast"
	"go/parser"
	"go/token"
	"sort"
	"strings"
	"time"
)

// ConversionWaiver suppresses the finding at the given file and line until it
// expires. A zero Expires means the waiver never expires.
type ConversionWaiver struct {
	File    string
	Line    int
	Expires time.Time
}

// ConversionFinding is one piece of evidence that a plain string is promoted
// to a TrustedSQLString. Kind is "conversion" for a real conversion call and
// "wrapper" for a call site of a local function that propagates one of its
// parameters to such a conversion.
type ConversionFinding struct {
	File string
	Line int
	Kind string
}

// ConversionAudit is the result of AuditConversions.
type ConversionAudit struct {
	Findings  []ConversionFinding
	Expired   []ConversionWaiver
	Unmatched []ConversionWaiver
}

// Conversion kinds emitted in ConversionFinding.Kind.
const (
	KindConversion = "conversion"
	KindWrapper    = "wrapper"
)

// The conversion APIs exposed by the fixed revision of this module. Rules are
// keyed by import path and selector name so that import aliases are respected.
var conversionRules = map[string]map[string]bool{
	"github.com/google/go-safeweb/safesql/legacyconversions": {
		"RiskilyAssumeTrustedSQLString": true,
	},
	"github.com/google/go-safeweb/safesql/uncheckedconversions": {
		"TrustedSQLStringFromStringKnownToSatisfyTypeContract": true,
	},
}

type bindingKind int

const (
	bImport bindingKind = iota
	bParam
	bLocal
	bFunc
	bPkgVar
)

// binding is one lexical entry. Param and local bindings remember the entity
// (function or function literal) that owns them.
type binding struct {
	kind   bindingKind
	path   string // import path for bImport
	entity string // entity key for bFunc, owner key for bParam/bLocal
	param  int    // parameter index for bParam
}

type scope struct {
	names map[string]*binding
}

// entity is a named function or a function literal whose parameter flow can be
// analyzed.
type entity struct {
	key     string
	file    string
	name    string
	tainted map[int]bool // parameter indices that reach a conversion
}

type callEdge struct {
	caller string
	callee string
	// callee parameter index -> caller parameter indices reaching it
	flow map[int]map[int]bool
}

type callSite struct {
	file   string
	pos    token.Pos
	callee string
}

type engine struct {
	fset     *token.FileSet
	files    map[string]*ast.File
	imports  map[*ast.File]map[string]string
	entities map[string]*entity
	entOrder []string

	scopeStack []*scope
	entStack   []*entity
	// parameter origins of a local binding, scoped to its owning entity.
	origins map[*binding]map[int]bool

	edges     []callEdge
	sites     []callSite
	convSites []token.Position
	seedTaint map[string]map[int]bool
}

// AuditConversions scans the supplied Go sources for calls that promote plain
// strings to TrustedSQLString, including local wrapper functions that pass
// their parameters to such conversions. It only inspects the given text: no
// source file or SQL statement is executed, and name resolution follows
// import paths and lexical scoping. If any file cannot be parsed, a diagnostic
// is returned together with a zero-valued ConversionAudit and no partial
// evidence is published.
func AuditConversions(files map[string]string, waivers []ConversionWaiver, asOf time.Time) (ConversionAudit, error) {
	fset := token.NewFileSet()
	parsed := map[string]*ast.File{}
	names := make([]string, 0, len(files))
	for name := range files {
		names = append(names, name)
	}
	sort.Strings(names)

	var pkgName string
	for _, name := range names {
		file, err := parser.ParseFile(fset, name, files[name], parser.ParseComments|parser.AllErrors)
		if err != nil {
			return ConversionAudit{}, fmt.Errorf("safesql: parsing %s: %w", name, err)
		}
		if pkgName == "" {
			pkgName = file.Name.Name
		} else if file.Name.Name != pkgName {
			return ConversionAudit{}, fmt.Errorf("safesql: %s declares package %s, want %s", name, file.Name.Name, pkgName)
		}
		parsed[name] = file
	}

	e := newEngine(fset, parsed)
	e.collectEntities(names)

	for _, name := range names {
		e.runFile(name, parsed[name])
	}
	e.propagate()

	findings := make([]ConversionFinding, 0, len(e.convSites)+len(e.sites))
	for _, pos := range e.convSites {
		findings = append(findings, ConversionFinding{File: pos.Filename, Line: pos.Line, Kind: KindConversion})
	}
	for _, site := range e.sites {
		if len(e.entities[site.callee].tainted) > 0 {
			pos := e.fset.Position(site.pos)
			findings = append(findings, ConversionFinding{File: site.file, Line: pos.Line, Kind: KindWrapper})
		}
	}
	sortFindings(findings)
	findings = dedupeFindings(findings)

	findings, expired, unmatched := applyWaivers(waivers, asOf, findings)
	return ConversionAudit{
		Findings:  findings,
		Expired:   expired,
		Unmatched: unmatched,
	}, nil
}

func newEngine(fset *token.FileSet, files map[string]*ast.File) *engine {
	imports := map[*ast.File]map[string]string{}
	for _, file := range files {
		imports[file] = resolveImports(file)
	}
	return &engine{
		fset:      fset,
		files:     files,
		imports:   imports,
		entities:  map[string]*entity{},
		origins:   map[*binding]map[int]bool{},
		seedTaint: map[string]map[int]bool{},
	}
}

func resolveImports(file *ast.File) map[string]string {
	aliases := map[string]string{}
	for _, spec := range file.Imports {
		path := strings.Trim(spec.Path.Value, `"`)
		alias := ""
		if spec.Name != nil {
			alias = spec.Name.Name
		}
		if alias == "" {
			alias = pathBase(path)
		}
		if alias == "." || alias == "_" {
			// Dot and blank imports cannot name a qualified conversion
			// selector, so they are not resolvable names here.
			continue
		}
		aliases[alias] = path
	}
	return aliases
}

func pathBase(path string) string {
	if i := strings.LastIndex(path, "/"); i >= 0 {
		return path[i+1:]
	}
	return path
}

func entityKey(pos token.Pos, fset *token.FileSet) string {
	p := fset.Position(pos)
	return fmt.Sprintf("%s:%d:%d", p.Filename, p.Line, p.Column)
}

// collectEntities creates one entity per function declaration and per function
// literal, including those nested inside other functions.
func (e *engine) collectEntities(names []string) {
	for _, name := range names {
		file := e.files[name]
		for _, decl := range file.Decls {
			fn, ok := decl.(*ast.FuncDecl)
			if !ok {
				continue
			}
			key := entityKey(fn.Pos(), e.fset)
			label := fn.Name.Name
			if fn.Recv != nil {
				label = "method " + label
			}
			e.entities[key] = &entity{key: key, file: name, name: label, tainted: map[int]bool{}}
			e.entOrder = append(e.entOrder, key)
			if fn.Body == nil {
				continue
			}
			ast.Inspect(fn.Body, func(node ast.Node) bool {
				lit, ok := node.(*ast.FuncLit)
				if !ok {
					return true
				}
				litKey := entityKey(lit.Pos(), e.fset)
				if _, ok := e.entities[litKey]; !ok {
					e.entities[litKey] = &entity{key: litKey, file: name, name: "func literal", tainted: map[int]bool{}}
					e.entOrder = append(e.entOrder, litKey)
				}
				return true
			})
		}
	}
}

func (e *engine) currentEntity() *entity {
	if len(e.entStack) == 0 {
		return nil
	}
	return e.entStack[len(e.entStack)-1]
}

func (e *engine) pushScope() *scope {
	s := &scope{names: map[string]*binding{}}
	e.scopeStack = append(e.scopeStack, s)
	return s
}

func (e *engine) popScope() {
	e.scopeStack = e.scopeStack[:len(e.scopeStack)-1]
}

func (e *engine) topScope() *scope {
	return e.scopeStack[len(e.scopeStack)-1]
}

func (e *engine) bind(s *scope, name string, b *binding) {
	if name == "_" {
		return
	}
	s.names[name] = b
}

func (e *engine) resolve(name string) *binding {
	for i := len(e.scopeStack) - 1; i >= 0; i-- {
		if b, ok := e.scopeStack[i].names[name]; ok {
			return b
		}
	}
	return nil
}

func (e *engine) isConversion(file, alias, sel string) bool {
	path, ok := e.imports[e.files[file]][alias]
	if !ok {
		return false
	}
	return conversionRules[path][sel]
}

// runFile performs one lexical walk of a file with the engine's sinks
// recording conversion sites, local call edges and wrapper call sites.
func (e *engine) runFile(file string, root ast.Node) {
	base := e.pushScope()
	defer e.popScope()

	// Package-level functions are visible from every file of the package.
	for _, key := range e.entOrder {
		ent := e.entities[key]
		if ent.name == "func literal" || strings.HasPrefix(ent.name, "method ") {
			continue
		}
		if _, taken := base.names[ent.name]; !taken {
			e.bind(base, ent.name, &binding{kind: bFunc, entity: ent.key})
		}
	}
	for alias, path := range e.imports[e.files[file]] {
		if _, taken := base.names[alias]; !taken {
			e.bind(base, alias, &binding{kind: bImport, path: path})
		}
	}

	ast.Walk(&visitor{e: e, file: file}, root)
}

type visitor struct {
	e    *engine
	file string
}

func (v *visitor) Visit(node ast.Node) ast.Visitor {
	if node == nil {
		return nil
	}
	e := v.e
	switch n := node.(type) {
	case *ast.FuncDecl:
		ent := e.entities[entityKey(n.Pos(), e.fset)]
		s := e.pushScope()
		e.bindReceiverAndParams(s, ent, n.Type.Params, n.Recv)
		e.entStack = append(e.entStack, ent)
		if n.Body != nil {
			ast.Walk(v, n.Body)
		}
		e.entStack = e.entStack[:len(e.entStack)-1]
		e.popScope()
		return nil

	case *ast.FuncLit:
		ent := e.entities[entityKey(n.Pos(), e.fset)]
		s := e.pushScope()
		e.bindReceiverAndParams(s, ent, n.Type.Params, nil)
		e.entStack = append(e.entStack, ent)
		ast.Walk(v, n.Body)
		e.entStack = e.entStack[:len(e.entStack)-1]
		e.popScope()
		return nil

	case *ast.BlockStmt:
		e.pushScope()
		for _, stmt := range n.List {
			ast.Walk(v, stmt)
		}
		e.popScope()
		return nil

	case *ast.IfStmt:
		e.pushScope()
		if n.Init != nil {
			ast.Walk(v, n.Init)
		}
		if n.Cond != nil {
			ast.Walk(v, n.Cond)
		}
		ast.Walk(v, n.Body)
		if n.Else != nil {
			ast.Walk(v, n.Else)
		}
		e.popScope()
		return nil

	case *ast.ForStmt:
		e.pushScope()
		if n.Init != nil {
			ast.Walk(v, n.Init)
		}
		if n.Cond != nil {
			ast.Walk(v, n.Cond)
		}
		if n.Post != nil {
			ast.Walk(v, n.Post)
		}
		ast.Walk(v, n.Body)
		e.popScope()
		return nil

	case *ast.RangeStmt:
		e.pushScope()
		ast.Walk(v, n.X)
		owner := entKey(e.currentEntity())
		if ident, ok := n.Key.(*ast.Ident); ok {
			e.bind(e.topScope(), ident.Name, &binding{kind: bLocal, entity: owner})
		}
		if ident, ok := n.Value.(*ast.Ident); ok {
			e.bind(e.topScope(), ident.Name, &binding{kind: bLocal, entity: owner})
		}
		ast.Walk(v, n.Body)
		e.popScope()
		return nil

	case *ast.SwitchStmt:
		e.pushScope()
		if n.Init != nil {
			ast.Walk(v, n.Init)
		}
		if n.Tag != nil {
			ast.Walk(v, n.Tag)
		}
		ast.Walk(v, n.Body)
		e.popScope()
		return nil

	case *ast.TypeSwitchStmt:
		e.pushScope()
		if n.Init != nil {
			ast.Walk(v, n.Init)
		}
		if n.Assign != nil {
			if assign, ok := n.Assign.(*ast.AssignStmt); ok {
				for _, rhs := range assign.Rhs {
					if guard, ok := rhs.(*ast.TypeAssertExpr); ok {
						ast.Walk(v, guard.X)
					} else {
						ast.Walk(v, rhs)
					}
				}
			} else {
				ast.Walk(v, n.Assign)
			}
		}
		guardName := typeSwitchGuard(n)
		for _, stmt := range n.Body.List {
			clause, ok := stmt.(*ast.CaseClause)
			if !ok {
				continue
			}
			e.pushScope()
			if guardName != "" {
				e.bind(e.topScope(), guardName, &binding{kind: bLocal, entity: entKey(e.currentEntity())})
			}
			for _, expr := range clause.List {
				ast.Walk(v, expr)
			}
			for _, body := range clause.Body {
				ast.Walk(v, body)
			}
			e.popScope()
		}
		e.popScope()
		return nil

	case *ast.CaseClause:
		// Reached for expression switches; TypeSwitchStmt manages its own
		// clause scopes above.
		e.pushScope()
		for _, expr := range n.List {
			ast.Walk(v, expr)
		}
		for _, stmt := range n.Body {
			ast.Walk(v, stmt)
		}
		e.popScope()
		return nil

	case *ast.CommClause:
		e.pushScope()
		if n.Comm != nil {
			ast.Walk(v, n.Comm)
		}
		for _, stmt := range n.Body {
			ast.Walk(v, stmt)
		}
		e.popScope()
		return nil

	case *ast.AssignStmt:
		v.handleAssign(n)
		return nil

	case *ast.GenDecl:
		v.handleGenDecl(n)
		return nil

	case *ast.CallExpr:
		// Walk the function expression and arguments first so nested literals
		// and calls are seen in the surrounding scope.
		ast.Walk(v, n.Fun)
		for _, arg := range n.Args {
			ast.Walk(v, arg)
		}
		v.classifyCall(n)
		return nil
	}
	return v
}

func entKey(ent *entity) string {
	if ent == nil {
		return ""
	}
	return ent.key
}

func typeSwitchGuard(n *ast.TypeSwitchStmt) string {
	assign, ok := n.Assign.(*ast.AssignStmt)
	if !ok || len(assign.Lhs) != 1 {
		return ""
	}
	ident, ok := assign.Lhs[0].(*ast.Ident)
	if !ok || ident.Name == "_" {
		return ""
	}
	return ident.Name
}

func (e *engine) bindReceiverAndParams(s *scope, ent *entity, params *ast.FieldList, recv *ast.FieldList) {
	if recv != nil {
		for _, field := range recv.List {
			for _, ident := range field.Names {
				e.bind(s, ident.Name, &binding{kind: bLocal, entity: ent.key})
			}
		}
	}
	if params == nil {
		return
	}
	index := 0
	for _, field := range params.List {
		for _, ident := range field.Names {
			b := &binding{kind: bParam, entity: ent.key, param: index}
			e.bind(s, ident.Name, b)
			e.origins[b] = map[int]bool{index: true}
			index++
		}
	}
}

func (v *visitor) handleAssign(n *ast.AssignStmt) {
	e := v.e
	for _, rhs := range n.Rhs {
		ast.Walk(v, rhs)
	}
	for _, lhs := range n.Lhs {
		if _, ok := lhs.(*ast.Ident); !ok {
			ast.Walk(v, lhs)
		}
	}
	ent := e.currentEntity()
	s := e.topScope()

	// A single RHS pairs positionally with each LHS; otherwise only a 1:1
	// assignment can be traced parameter-by-parameter.
	traceable := map[int]ast.Expr{}
	if len(n.Rhs) == len(n.Lhs) {
		for i, rhs := range n.Rhs {
			traceable[i] = rhs
		}
	}

	for i, lhs := range n.Lhs {
		ident, ok := lhs.(*ast.Ident)
		if !ok {
			continue
		}
		existing := e.resolve(ident.Name)
		if n.Tok == token.DEFINE {
			if existing != nil {
				// := only introduces a name when it is new in this scope;
				// an outer binding is shadowed rather than reused.
				if _, declaredHere := s.names[ident.Name]; declaredHere {
					// fall through to origin propagation on the existing
					// in-scope binding
				} else {
					b := v.bindingForRHS(ent, traceable[i])
					e.bind(s, ident.Name, b)
					existing = b
				}
			} else {
				b := v.bindingForRHS(ent, traceable[i])
				e.bind(s, ident.Name, b)
				existing = b
			}
		}
		if existing == nil || existing.kind == bImport || existing.kind == bFunc {
			continue
		}
		if rhs, ok := traceable[i]; ok {
			e.copyOrigin(existing, rhs)
		}
	}
}

// bindingForRHS gives a variable initialized with a function literal the
// function binding so calls through it resolve to the literal entity.
func (v *visitor) bindingForRHS(ent *entity, rhs ast.Expr) *binding {
	if lit, ok := rhs.(*ast.FuncLit); ok {
		return &binding{kind: bFunc, entity: entityKey(lit.Pos(), v.e.fset)}
	}
	return &binding{kind: bLocal, entity: entKey(ent)}
}

func (v *visitor) handleGenDecl(n *ast.GenDecl) {
	e := v.e
	if n.Tok != token.VAR {
		for _, spec := range n.Specs {
			ast.Walk(v, spec)
		}
		return
	}
	ent := e.currentEntity()
	s := e.topScope()
	for _, spec := range n.Specs {
		vs := spec.(*ast.ValueSpec)
		for _, value := range vs.Values {
			ast.Walk(v, value)
		}
		for i, ident := range vs.Names {
			b := &binding{kind: bLocal, entity: entKey(ent)}
			if ent == nil {
				b.kind = bPkgVar
			}
			if len(vs.Values) == 1 {
				if lit, ok := vs.Values[0].(*ast.FuncLit); ok {
					b = &binding{kind: bFunc, entity: entityKey(lit.Pos(), e.fset)}
				}
			}
			e.bind(s, ident.Name, b)
			if len(vs.Values) == len(vs.Names) {
				e.copyOrigin(b, vs.Values[i])
			}
		}
	}
}

// copyOrigin transfers the parameter origins of a bare-identifier RHS onto an
// LHS binding, implementing propagation through plain assignments.
func (e *engine) copyOrigin(lhs *binding, rhs ast.Expr) {
	ident, ok := rootIdent(rhs)
	if !ok {
		return
	}
	src := e.resolve(ident)
	if src == nil || lhs.entity != src.entity {
		return
	}
	if src.kind == bParam {
		e.origins[lhs] = map[int]bool{src.param: true}
		return
	}
	if from, ok := e.origins[src]; ok {
		cp := map[int]bool{}
		for k := range from {
			cp[k] = true
		}
		e.origins[lhs] = cp
	}
}

func (v *visitor) classifyCall(n *ast.CallExpr) {
	e := v.e
	ent := e.currentEntity()
	switch fn := n.Fun.(type) {
	case *ast.SelectorExpr:
		ident, ok := fn.X.(*ast.Ident)
		if !ok {
			return
		}
		b := e.resolve(ident.Name)
		if b == nil || b.kind != bImport {
			return // shadowed alias, or an ordinary method/selector call
		}
		if !e.isConversion(v.file, ident.Name, fn.Sel.Name) {
			return
		}
		e.convSites = append(e.convSites, e.fset.Position(n.Pos()))
		e.seedFromArgs(ent, n.Args)

	case *ast.Ident:
		b := e.resolve(fn.Name)
		if b == nil || b.kind != bFunc {
			return
		}
		e.sites = append(e.sites, callSite{file: v.file, pos: n.Pos(), callee: b.entity})
		edge := callEdge{caller: entKey(ent), callee: b.entity, flow: map[int]map[int]bool{}}
		for i, arg := range n.Args {
			name, ok := rootIdent(arg)
			if !ok {
				continue
			}
			src := e.resolve(name)
			if src == nil || ent == nil || src.entity != ent.key {
				continue
			}
			var origins map[int]bool
			if src.kind == bParam {
				origins = map[int]bool{src.param: true}
			} else {
				origins = e.origins[src]
			}
			if len(origins) == 0 {
				continue
			}
			edge.flow[i] = map[int]bool{}
			for param := range origins {
				edge.flow[i][param] = true
			}
		}
		e.edges = append(e.edges, edge)

	case *ast.FuncLit:
		// Immediately invoked wrapper literal.
		e.sites = append(e.sites, callSite{file: v.file, pos: n.Pos(), callee: entityKey(fn.Pos(), e.fset)})
	}
}

// seedFromArgs marks the entity parameters that reach a real conversion.
func (e *engine) seedFromArgs(ent *entity, args []ast.Expr) {
	if ent == nil {
		return
	}
	if e.seedTaint[ent.key] == nil {
		e.seedTaint[ent.key] = map[int]bool{}
	}
	for _, arg := range args {
		name, ok := rootIdent(arg)
		if !ok {
			continue
		}
		b := e.resolve(name)
		if b == nil || b.entity != ent.key {
			continue
		}
		if b.kind == bParam {
			e.seedTaint[ent.key][b.param] = true
			continue
		}
		for param := range e.origins[b] {
			e.seedTaint[ent.key][param] = true
		}
	}
}

// propagate computes the fixed point of parameter taint over the local call
// graph. The tainted sets only grow, so mutual recursion settles instead of
// making the walk run forever.
func (e *engine) propagate() {
	for _, key := range e.entOrder {
		e.entities[key].tainted = map[int]bool{}
	}
	for key, params := range e.seedTaint {
		for p := range params {
			e.entities[key].tainted[p] = true
		}
	}
	for changed := true; changed; {
		changed = false
		for _, edge := range e.edges {
			callee, ok := e.entities[edge.callee]
			if !ok {
				continue
			}
			caller, ok := e.entities[edge.caller]
			if !ok {
				continue
			}
			for calleeParam, callerParams := range edge.flow {
				if !callee.tainted[calleeParam] {
					continue
				}
				for p := range callerParams {
					if !caller.tainted[p] {
						caller.tainted[p] = true
						changed = true
					}
				}
			}
		}
	}
}

// rootIdent returns the identifier at the root of a bare-name expression.
func rootIdent(expr ast.Expr) (string, bool) {
	switch e := expr.(type) {
	case *ast.Ident:
		return e.Name, true
	case *ast.ParenExpr:
		return rootIdent(e.X)
	default:
		return "", false
	}
}

func sortFindings(findings []ConversionFinding) {
	sort.Slice(findings, func(i, j int) bool {
		if findings[i].File != findings[j].File {
			return findings[i].File < findings[j].File
		}
		if findings[i].Line != findings[j].Line {
			return findings[i].Line < findings[j].Line
		}
		return findings[i].Kind < findings[j].Kind
	})
}

func dedupeFindings(findings []ConversionFinding) []ConversionFinding {
	if len(findings) == 0 {
		return findings
	}
	out := findings[:1]
	for _, f := range findings[1:] {
		if f == out[len(out)-1] {
			continue
		}
		out = append(out, f)
	}
	return out
}

// applyWaivers removes the findings each waiver names. Expired waivers are
// reported separately and never suppress findings; a waiver without a finding
// at its exact position is listed as unmatched.
func applyWaivers(waivers []ConversionWaiver, asOf time.Time, findings []ConversionFinding) (kept []ConversionFinding, expired, unmatched []ConversionWaiver) {
	covered := make([]bool, len(findings))
	for _, waiver := range waivers {
		if !waiver.Expires.IsZero() && !waiver.Expires.After(asOf) {
			expired = append(expired, waiver)
			continue
		}
		matched := false
		for i, f := range findings {
			if f.File == waiver.File && f.Line == waiver.Line {
				covered[i] = true
				matched = true
			}
		}
		if !matched {
			unmatched = append(unmatched, waiver)
		}
	}
	sort.Slice(expired, func(i, j int) bool { return waiverLess(expired[i], expired[j]) })
	sort.Slice(unmatched, func(i, j int) bool { return waiverLess(unmatched[i], unmatched[j]) })

	kept = make([]ConversionFinding, 0, len(findings))
	for i, f := range findings {
		if !covered[i] {
			kept = append(kept, f)
		}
	}
	return kept, expired, unmatched
}

func waiverLess(a, b ConversionWaiver) bool {
	if a.File != b.File {
		return a.File < b.File
	}
	if a.Line != b.Line {
		return a.Line < b.Line
	}
	return a.Expires.Before(b.Expires)
}
