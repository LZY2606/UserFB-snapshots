package graphql

import (
	"context"
	"errors"
	"fmt"
	"reflect"
	"strconv"
	"strings"
	"sync"

	"github.com/graphql-go/graphql/gqlerrors"
	"github.com/graphql-go/graphql/language/ast"
)

// Incremental event kinds. The stream only ever contains "set" patches
// followed by exactly one terminal "done" event.
const (
	IncrementalEventSet  = "set"
	IncrementalEventDone = "done"

	// incrementalCancelledMessage is the synthetic error message produced by
	// Cancel for an accepted response path.
	incrementalCancelledMessage = "field cancelled"
)

// IncrementalEvent is one streamed patch produced by StartIncremental.
//
// A "set" event replaces the value at Path in the consumer's accumulated
// response: string segments are response aliases, integer segments are list
// indices. The first event is always {Seq:1, Kind:"set", Path:[], Data:{}}.
// Container events publish empty objects ({}) or fixed-length null-filled
// arrays before their descendants; leaf events carry the completed value.
// A set whose replacement is null caused by an error/cancellation carries
// exactly the error(s) responsible in Errors; ordinary value sets carry an
// empty (non-nil) Errors slice.
//
// The terminal "done" event does not modify data and carries every error
// accumulated by the execution; the Events channel is closed afterwards.
//
// All slices/maps handed out in an event are owned by the event and are
// never mutated by the executor after publication.
type IncrementalEvent struct {
	Seq    uint64
	Kind   string
	Path   []interface{}
	Data   interface{}
	Errors []gqlerrors.FormattedError
}

// IncrementalExecution is an independently mutable, cancellable query
// execution driven by IncrementalEvent patches. A Plan (when reached through
// PlanQuery/ExecutePlan) is never modified with per-execution cancellation
// state: every execution owns its node tree, contexts, sequence and error
// list.
type IncrementalExecution struct {
	plan   *Plan
	schema Schema
	params ExecuteParams
	vars   map[string]interface{}

	rootCtx    context.Context
	rootCancel context.CancelFunc

	// out is the consumer-facing event channel. The pump goroutine is the
	// only sender and closes it after the done event.
	out  chan IncrementalEvent
	wake chan struct{}

	mu        sync.Mutex
	seq       uint64
	queue     []IncrementalEvent
	nodes     map[string]*incNode
	live      map[*incNode]struct{}
	root      *incNode
	allErrors []gqlerrors.FormattedError
	running   int
	finalized bool
	finishCh  chan struct{}

	closeOnce sync.Once
}

// Events returns the channel of incremental events. The channel is closed
// after the unique terminal done event.
func (e *IncrementalExecution) Events() <-chan IncrementalEvent {
	return e.out
}

// Cancel withdraws the exact response path. It reports true the first time
// an established path that still has unfinished work is accepted; false for
// unknown, excluded, already finished, already null-committed or withdrawn
// paths (including a repeated cancel).
//
// Cancelling a container path cancels every descendant through the derived
// contexts and withdraws the whole subtree; sibling aliases and sibling list
// items are untouched. The cancellation is recorded as a "field cancelled"
// error located at the requested path and propagates through the GraphQL
// non-null type chain exactly like a resolver error.
func (e *IncrementalExecution) Cancel(path []interface{}) bool {
	return e.cancelPath(path)
}

// Close ends every still-running field, cancels all per-field contexts and
// forces the unique done event (with the errors collected so far) and closes
// the event stream. It does not wait for resolvers that ignore their context.
// Close is idempotent and never blocks on a consumer reading events.
func (e *IncrementalExecution) Close() {
	e.shutdown()
}

// StartIncremental plans and starts a query executed as a stream of
// incremental set/done events. Only query operations are accepted; planning
// failures and non-query operations return an error before the execution
// object is handed to the caller.
//
// The returned execution owns all mutable state for this run; the reusable
// Plan machinery (PlanQuery) is used for field collection, argument
// conversion, fragments, directives and type completion rules, but no
// cancellation state is ever written into a Plan.
func StartIncremental(p ExecuteParams) (*IncrementalExecution, error) {
	if p.AST == nil {
		return nil, errors.New("graphql: StartIncremental: AST is nil")
	}
	plan, err := PlanQuery(&p.Schema, p.AST, p.OperationName)
	if err != nil {
		return nil, err
	}
	if plan.operation.GetOperation() != ast.OperationTypeQuery {
		return nil, fmt.Errorf("graphql: StartIncremental supports only query operations, got %q", plan.operation.GetOperation())
	}

	schema := *plan.schema
	vars, err := getVariableValues(schema, plan.operation.GetVariableDefinitions(), p.Args)
	if err != nil {
		return nil, err
	}

	reqCtx := p.Context
	if reqCtx == nil {
		reqCtx = context.Background()
	}
	rootCtx, rootCancel := context.WithCancel(reqCtx)

	e := &IncrementalExecution{
		plan:       plan,
		schema:     schema,
		params:     p,
		vars:       vars,
		rootCtx:    rootCtx,
		rootCancel: rootCancel,
		out:        make(chan IncrementalEvent),
		wake:       make(chan struct{}, 1),
		nodes:      map[string]*incNode{},
		live:       map[*incNode]struct{}{},
		finishCh:   make(chan struct{}),
	}
	e.root = e.addNode(nil, nil, plan.rootType)

	go e.pump()

	// Seq 1: the empty root object.
	e.mu.Lock()
	e.appendSetLocked(nil, map[string]interface{}{}, []gqlerrors.FormattedError{})
	e.mu.Unlock()

	// Schedule every included root field. Skipped/excluded fields never get
	// a node or a resolver run, mirroring collectFields/planDirectives.
	if plan.root != nil {
		for _, fp := range plan.root.fields {
			if fp.skipPredicate != nil && !fp.skipPredicate(vars) {
				continue
			}
			if fp.fieldDef == nil {
				continue
			}
			e.spawnField(e.root, fp, plan.rootType, p.Root)
		}
	}

	// A request with no runnable root fields (every field excluded by
	// directives or unresolvable) still terminates with a done event; no
	// worker will otherwise drive finalization.
	e.mu.Lock()
	if e.running == 0 && !e.finalized {
		e.finalizeLocked()
	}
	e.mu.Unlock()

	go e.watchRequestContext(reqCtx)
	return e, nil
}

// incNodeState is the lifecycle state of one response-path node.
type incNodeState int

const (
	incNodeActive    incNodeState = iota // work for this node is in flight
	incNodeOpen                          // container placeholder published; descendants may run
	incNodeComplete                      // this path's value has been fully delivered
	incNodeNull                          // terminal: a null replacement was committed at this path
	incNodeWithdrawn                     // terminal: killed by an ancestor withdrawal or shutdown
)

// incNode is one location in the response tree. Field nodes own a planned
// field and run a resolver; item nodes represent list indices (and carry the
// list item type, including NonNull wrappers) so cancellation and error
// propagation can walk the exact type chain.
type incNode struct {
	path     []interface{}
	key      string
	parent   *incNode
	children map[string]*incNode

	// typ is the full GraphQL type of the value at this path (for a field
	// node it is fieldPlan.returnType; for an item node the List.OfType).
	typ Output

	// field metadata, set only for field nodes.
	fp         *fieldPlan
	parentType *Object
	source     interface{}

	ctx    context.Context
	cancel context.CancelFunc

	state incNodeState
}

// compCtx carries the field-level information threaded through type
// completion, mirroring the ResolveInfo/fieldPlan the synchronous executor
// threads through completePlannedValue.
type compCtx struct {
	fp   *fieldPlan
	info ResolveInfo
}

// compFailure is a completion rule failure attributed to a node. aborted is
// set when the node was superseded by a competing cancel/withdraw commit;
// the worker must not report it.
type compFailure struct {
	node    *incNode
	err     gqlerrors.FormattedError
	aborted bool
}

// ---------------------------------------------------------------------------
// Event pump
// ---------------------------------------------------------------------------

// pump is the single sender on e.out. Engine goroutines only append events
// to the ordered queue under e.mu and signal wake, so Seq order is exactly
// publication order and no engine goroutine can block on a slow consumer.
func (e *IncrementalExecution) pump() {
	for {
		select {
		case <-e.wake:
		case <-e.finishCh:
		}
		for {
			e.mu.Lock()
			batch := e.queue
			e.queue = nil
			e.mu.Unlock()
			if len(batch) == 0 {
				break
			}
			for _, ev := range batch {
				e.out <- ev
				if ev.Kind == IncrementalEventDone {
					close(e.out)
					return
				}
			}
		}
	}
}

func (e *IncrementalExecution) watchRequestContext(reqCtx context.Context) {
	select {
	case <-reqCtx.Done():
		e.shutdown()
	case <-e.finishCh:
	}
}

// ---------------------------------------------------------------------------
// Event construction (callers hold e.mu)
// ---------------------------------------------------------------------------

func incrementalEmptyErrors() []gqlerrors.FormattedError {
	return []gqlerrors.FormattedError{}
}

func (e *IncrementalExecution) appendEventLocked(ev IncrementalEvent) {
	e.seq++
	ev.Seq = e.seq
	if ev.Errors == nil {
		ev.Errors = incrementalEmptyErrors()
	}
	e.queue = append(e.queue, ev)
	select {
	case e.wake <- struct{}{}:
	default:
	}
}

func (e *IncrementalExecution) appendSetLocked(path []interface{}, data interface{}, errs []gqlerrors.FormattedError) {
	e.appendEventLocked(IncrementalEvent{
		Kind:   IncrementalEventSet,
		Path:   cloneIncrementalPath(path),
		Data:   data,
		Errors: errs,
	})
}

func cloneIncrementalPath(path []interface{}) []interface{} {
	// Always return a non-nil slice so an empty path serializes/compares as
	// [] rather than null.
	out := make([]interface{}, len(path))
	copy(out, path)
	return out
}

// incrementalSegmentKey canonically encodes a path segment for registry
// lookup. String segments are response aliases; integer segments are list
// indices. Numeric variants (and integral float64 values as produced by
// JSON decoding) match the int indices the engine builds.
func incrementalSegmentKey(seg interface{}) string {
	switch v := seg.(type) {
	case string:
		return "s:" + v
	case int:
		return "i:" + strconv.Itoa(v)
	case int8:
		return "i:" + strconv.FormatInt(int64(v), 10)
	case int16:
		return "i:" + strconv.FormatInt(int64(v), 10)
	case int32:
		return "i:" + strconv.FormatInt(int64(v), 10)
	case int64:
		return "i:" + strconv.FormatInt(v, 10)
	case uint:
		return "i:" + strconv.FormatUint(uint64(v), 10)
	case uint8:
		return "i:" + strconv.FormatUint(uint64(v), 10)
	case uint16:
		return "i:" + strconv.FormatUint(uint64(v), 10)
	case uint32:
		return "i:" + strconv.FormatUint(uint64(v), 10)
	case uint64:
		return "i:" + strconv.FormatUint(v, 10)
	case float64:
		if v == float64(int64(v)) && !strings.Contains(strconv.FormatFloat(v, 'f', -1, 64), ".") {
			return "i:" + strconv.FormatInt(int64(v), 10)
		}
		return "f:" + strconv.FormatFloat(v, 'g', -1, 64)
	case float32:
		f := float64(v)
		if f == float64(int64(f)) {
			return "i:" + strconv.FormatInt(int64(f), 10)
		}
		return "f:" + strconv.FormatFloat(f, 'g', -1, 32)
	default:
		return fmt.Sprintf("v:%T:%v", seg, seg)
	}
}

func incrementalPathKey(path []interface{}) string {
	parts := make([]string, len(path))
	for i, seg := range path {
		parts[i] = incrementalSegmentKey(seg)
	}
	return strings.Join(parts, "/")
}

func responsePathFromArray(path []interface{}) *ResponsePath {
	var rp *ResponsePath
	for _, seg := range path {
		rp = rp.WithKey(seg)
	}
	return rp
}

// ---------------------------------------------------------------------------
// Node tree
// ---------------------------------------------------------------------------

// addNode creates and registers a node. The node's context is derived from
// its parent node's context (or the execution root context), so cancelling a
// node cancels every descendant resolver context.
func (e *IncrementalExecution) addNode(parent *incNode, seg interface{}, typ Output) *incNode {
	e.mu.Lock()
	defer e.mu.Unlock()

	path := []interface{}{}
	if parent != nil {
		path = append(cloneIncrementalPath(parent.path), seg)
	}
	parentCtx := e.rootCtx
	if parent != nil {
		parentCtx = parent.ctx
	}
	ctx, cancel := context.WithCancel(parentCtx)
	// A node created under an already terminal/withdrawn parent (or after
	// shutdown) belongs to a dead subtree: it is born withdrawn so no patch
	// can ever be published under a path whose withdrawal was already
	// committed. This closes the race where a container worker is still
	// materializing children when Cancel commits the withdrawal.
	initialState := incNodeActive
	if e.finalized || (parent != nil && (parent.state == incNodeNull || parent.state == incNodeWithdrawn)) {
		initialState = incNodeWithdrawn
	}
	n := &incNode{
		path:     path,
		key:      incrementalPathKey(path),
		parent:   parent,
		children: map[string]*incNode{},
		typ:      typ,
		ctx:      ctx,
		cancel:   cancel,
		state:    initialState,
	}
	e.nodes[n.key] = n
	if parent != nil {
		parent.children[incrementalSegmentKey(seg)] = n
	}
	return n
}

func (e *IncrementalExecution) spawnField(parent *incNode, fp *fieldPlan, parentType *Object, source interface{}) {
	n := e.addNode(parent, fp.responseKey, fp.returnType)
	n.fp = fp
	n.parentType = parentType
	n.source = source

	// The parent subtree was withdrawn while completion was dispatching
	// children: register the node but never run its resolver.
	if n.state == incNodeWithdrawn {
		return
	}

	e.mu.Lock()
	e.running++
	e.mu.Unlock()
	go e.runField(n)
}

// subtreeHasLiveRunLocked reports whether any field run in n's subtree is
// still executing (resolver or completion). Caller holds e.mu.
func (e *IncrementalExecution) subtreeHasLiveRunLocked(n *incNode) bool {
	if _, ok := e.live[n]; ok {
		return true
	}
	for _, child := range n.children {
		if e.subtreeHasLiveRunLocked(child) {
			return true
		}
	}
	return false
}

// withdrawSubtreeLocked marks every non-terminal descendant withdrawn. The
// target itself is expected to already be in a terminal null state.
// Descendant contexts are cancelled via the target's cancel func (context
// derivation), so no per-descendant cancel calls are needed.
func (e *IncrementalExecution) withdrawSubtreeLocked(target *incNode) {
	for _, child := range target.children {
		e.withdrawNodeLocked(child)
	}
}

func (e *IncrementalExecution) withdrawNodeLocked(n *incNode) {
	if n.state != incNodeNull && n.state != incNodeWithdrawn {
		n.state = incNodeWithdrawn
	}
	for _, child := range n.children {
		e.withdrawNodeLocked(child)
	}
}

// ---------------------------------------------------------------------------
// Cancel / Close
// ---------------------------------------------------------------------------

func (e *IncrementalExecution) cancelPath(path []interface{}) bool {
	e.mu.Lock()
	n, ok := e.nodes[incrementalPathKey(path)]
	if !ok {
		e.mu.Unlock()
		return false
	}
	if e.finalized || n.state == incNodeNull || n.state == incNodeWithdrawn || n.state == incNodeComplete {
		// Unknown paths are absent from the registry; excluded fields never
		// create nodes; complete paths have their final value committed;
		// null/withdrawn paths were already claimed by a competing commit.
		e.mu.Unlock()
		return false
	}
	if !e.subtreeHasLiveRunLocked(n) {
		e.mu.Unlock()
		return false
	}

	// The synthetic error is located at the exact requested path (using the
	// caller's segment values), while the null replacement is committed at
	// the type-chain propagation target.
	requestedPath := cloneIncrementalPath(path)
	cancelErr := gqlerrors.FormatError(gqlerrors.NewErrorWithPath(
		incrementalCancelledMessage, nil, incrementalCancelledMessage,
		nil, nil, requestedPath, nil,
	))
	e.commitFailureLocked(n, cancelErr)
	e.mu.Unlock()
	return true
}

func (e *IncrementalExecution) shutdown() {
	e.closeOnce.Do(func() {
		// Notify every resolver context immediately. Node contexts derive
		// from rootCtx, so this reaches the whole tree.
		e.rootCancel()

		e.mu.Lock()
		defer e.mu.Unlock()
		if e.finalized {
			return
		}
		// Force-withdraw all still-open work. No extra "field cancelled"
		// errors are manufactured for cascade-stopped nodes; the done
		// event carries only errors already committed.
		for _, n := range e.nodes {
			if n.state != incNodeNull {
				n.state = incNodeWithdrawn
			}
		}
		e.finalizeLocked()
	})
}

// finalizeLocked enqueues the unique done event and signals the pump.
// Caller holds e.mu.
func (e *IncrementalExecution) finalizeLocked() {
	if e.finalized {
		return
	}
	e.finalized = true
	// Release derived context resources on the normal completion path too.
	e.rootCancel()

	errs := make([]gqlerrors.FormattedError, len(e.allErrors))
	copy(errs, e.allErrors)
	e.appendEventLocked(IncrementalEvent{
		Kind:   IncrementalEventDone,
		Path:   nil,
		Data:   nil,
		Errors: errs,
	})
	close(e.finishCh)
}

// commitFailureLocked applies error propagation from origin along the node
// type chain, commits the null replacement at the nearest nullable ancestor
// (root for a chain that reaches the root), records the error for done and
// withdraws the target subtree. Caller holds e.mu.
func (e *IncrementalExecution) commitFailureLocked(origin *incNode, ferr gqlerrors.FormattedError) {
	target := origin
	t := origin.typ
	for {
		if _, nonNull := t.(*NonNull); nonNull {
			if target.parent == nil {
				target = e.root
				t = e.root.typ
				break
			}
			target = target.parent
			t = target.typ
			continue
		}
		break
	}

	if target.state == incNodeNull || target.state == incNodeWithdrawn {
		// A competing commit already claimed this response location.
		return
	}

	target.state = incNodeNull
	e.allErrors = append(e.allErrors, ferr)
	e.appendSetLocked(target.path, nil, []gqlerrors.FormattedError{ferr})

	e.withdrawSubtreeLocked(target)
	// Cancelling the target context cancels every descendant context.
	target.cancel()
}

// failAt is the worker-side entry for a resolver/completion error.
func (e *IncrementalExecution) failAt(origin *incNode, ferr gqlerrors.FormattedError) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.finalized || origin.state == incNodeWithdrawn {
		return
	}
	e.commitFailureLocked(origin, ferr)
}

// ---------------------------------------------------------------------------
// Field execution
// ---------------------------------------------------------------------------

func (e *IncrementalExecution) runField(n *incNode) {
	e.mu.Lock()
	e.live[n] = struct{}{}
	e.mu.Unlock()

	defer func() {
		e.mu.Lock()
		delete(e.live, n)
		e.running--
		if e.running == 0 && !e.finalized {
			e.finalizeLocked()
		}
		e.mu.Unlock()
	}()

	fp := n.fp
	fieldDef := fp.fieldDef
	resolveFn := fieldDef.Resolve
	if resolveFn == nil {
		resolveFn = DefaultResolveFn
	}

	// Argument conversion reuses the plan's argPlan (static literal args
	// pre-coerced at plan time; variable-bearing args go through the same
	// getArgumentValues path as ExecutePlan).
	var args map[string]interface{}
	switch {
	case fp.args.hasVariables:
		args = getArgumentValues(fp.args.fieldDefArgs, fp.args.argASTs, e.vars)
	case fp.args.static != nil:
		args = make(map[string]interface{}, len(fp.args.static))
		for k, v := range fp.args.static {
			args[k] = v
		}
	default:
		args = map[string]interface{}{}
	}

	info := ResolveInfo{
		FieldName:      fp.fieldName,
		FieldASTs:      fp.fieldASTs,
		Path:           responsePathFromArray(n.path),
		ReturnType:     fp.returnType,
		ParentType:     n.parentType,
		Schema:         e.schema,
		Fragments:      e.plan.fragments,
		RootValue:      e.params.Root,
		Operation:      e.plan.operation,
		VariableValues: e.vars,
	}

	var (
		result    interface{}
		resolveEr error
	)
	func() {
		defer func() {
			if r := recover(); r != nil {
				resolveEr = incrementalPanicError(r)
			}
		}()
		result, resolveEr = resolveFn(ResolveParams{
			Source:  n.source,
			Args:    args,
			Info:    info,
			Context: n.ctx,
		})
	}()

	// A cancel/withdraw/close may have won the race while the resolver was
	// in flight; any late return (even from a resolver that ignored its
	// context) must not repopulate the withdrawn path.
	e.mu.Lock()
	dead := e.finalized || n.state == incNodeWithdrawn || n.state == incNodeNull
	e.mu.Unlock()
	if dead {
		return
	}

	if resolveEr != nil {
		ferr := e.locatedError(n, fp, resolveEr)
		e.failAt(n, ferr)
		return
	}

	cc := &compCtx{fp: fp, info: info}
	if f := e.completeValue(n, n.typ, result, cc); f != nil {
		if f.aborted {
			return
		}
		e.failAt(f.node, f.err)
	}
}

func incrementalPanicError(r interface{}) error {
	if err, ok := r.(error); ok {
		return err
	}
	return fmt.Errorf("%v", r)
}

// locatedError builds the same located formatted error the synchronous
// executor attaches to a field failure, preserving any path the error
// already carries.
func (e *IncrementalExecution) locatedError(n *incNode, fp *fieldPlan, err error) gqlerrors.FormattedError {
	var nodes []ast.Node
	if fp != nil {
		nodes = FieldASTsToNodeASTs(fp.fieldASTs)
	}
	return gqlerrors.FormatError(NewLocatedErrorWithPath(err, nodes, n.path))
}

// ---------------------------------------------------------------------------
// Type-completion rules (incremental mirror of completePlannedValue and
// friends; same type switch, Null/List/Object/abstract rules and leaf
// serialization)
// ---------------------------------------------------------------------------

// completeValue completes v against t at response node n, emitting the
// incremental patches for this value and spawning runs for object fields.
// It returns nil on success (all commits for this level were published or
// child runs scheduled) or a compFailure describing the first rule failure.
func (e *IncrementalExecution) completeValue(n *incNode, t Output, v interface{}, cc *compCtx) *compFailure {
	// Existing thunk return forms: func() (interface{}, error) thunks (as
	// returned directly by resolvers or found inside lists) are invoked; a
	// bare func() interface{} reaching completion is the invalid-signature
	// case the plan executor reports.
	if tv, ok := v.(func() (interface{}, error)); ok {
		ev, err := e.callThunk(tv)
		if err != nil {
			return e.compFailure(n, cc, err)
		}
		v = ev
	} else if _, ok := v.(func() interface{}); ok {
		return e.compFailure(n, cc, gqlerrors.NewFormattedError(
			"Error resolving func. Expected `func() (interface{}, error)` signature"))
	}

	// Null at a NonNull location is the non-null violation that propagates
	// along the type chain. Null at a nullable location is a normal null
	// value patch with no error.
	if isNullish(v) {
		if _, nonNull := t.(*NonNull); nonNull {
			return e.nonNullViolation(n, cc)
		}
		e.publishTerminalValue(n, nil)
		return nil
	}

	if nn, ok := t.(*NonNull); ok {
		return e.completeValue(n, nn.OfType.(Output), v, cc)
	}

	switch rt := t.(type) {
	case *List:
		return e.completeList(n, rt, v, cc)
	case *Scalar, *Enum:
		serialized := completeLeafValue(rt.(Leaf), v)
		e.publishTerminalValue(n, serialized)
		return nil
	case *Union:
		return e.completeAbstract(n, rt, v, cc)
	case *Interface:
		return e.completeAbstract(n, rt, v, cc)
	case *Object:
		return e.completeObject(n, rt, v, cc)
	default:
		return e.compFailure(n, cc, invariantf(false, `Cannot complete value of unexpected type "%v."`, t))
	}
}

func (e *IncrementalExecution) callThunk(fn func() (interface{}, error)) (out interface{}, err error) {
	defer func() {
		if r := recover(); r != nil {
			err = incrementalPanicError(r)
		}
	}()
	return fn()
}

func (e *IncrementalExecution) compFailure(n *incNode, cc *compCtx, err error) *compFailure {
	var fp *fieldPlan
	if cc != nil {
		fp = cc.fp
	}
	return &compFailure{node: n, err: e.locatedError(n, fp, err)}
}

func (e *IncrementalExecution) nonNullViolation(n *incNode, cc *compCtx) *compFailure {
	msg := fmt.Sprintf("Cannot return null for non-nullable field %v.%v.", cc.info.ParentType, cc.info.FieldName)
	return e.compFailure(n, cc, errors.New(msg))
}

// publishTerminalValue publishes a leaf/null value at n and marks the node
// complete. Returns false (and emits nothing) if the node was superseded.
func (e *IncrementalExecution) publishTerminalValue(n *incNode, value interface{}) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.finalized || n.state == incNodeNull || n.state == incNodeWithdrawn {
		return false
	}
	n.state = incNodeComplete
	e.appendSetLocked(n.path, value, incrementalEmptyErrors())
	return true
}

// publishContainerPlaceholder publishes the establishing placeholder for an
// object ({}) or list (fixed-length null array) at n and marks it open.
// The placeholder payload is fresh and never mutated afterwards.
func (e *IncrementalExecution) publishContainerPlaceholder(n *incNode, data interface{}) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	if e.finalized || n.state == incNodeNull || n.state == incNodeWithdrawn {
		return false
	}
	n.state = incNodeOpen
	e.appendSetLocked(n.path, data, incrementalEmptyErrors())
	return true
}

func (e *IncrementalExecution) completeList(n *incNode, lt *List, v interface{}, cc *compCtx) *compFailure {
	resultVal := reflect.ValueOf(v)
	if resultVal.Kind() == reflect.Ptr {
		resultVal = resultVal.Elem()
	}
	parentTypeName := ""
	if cc.info.ParentType != nil {
		parentTypeName = cc.info.ParentType.Name()
	}
	if err := invariantf(
		resultVal.IsValid() && isIterable(v),
		"User Error: expected iterable, but did not find one for field %v.%v.",
		parentTypeName, cc.info.FieldName,
	); err != nil {
		return e.compFailure(n, cc, err)
	}

	length := resultVal.Len()
	// Fixed-length array with every slot null; slots are filled by later
	// patches at the corresponding integer paths. This slice is published
	// and never mutated.
	placeholder := make([]interface{}, length)
	if !e.publishContainerPlaceholder(n, placeholder) {
		return &compFailure{aborted: true}
	}

	itemType := lt.OfType
	for i := 0; i < length; i++ {
		itemVal := resultVal.Index(i).Interface()
		itemNode := e.addNode(n, i, itemType)
		if f := e.completeValue(itemNode, itemType, itemVal, cc); f != nil {
			return f
		}
	}
	return nil
}

func (e *IncrementalExecution) completeObject(n *incNode, obj *Object, v interface{}, cc *compCtx) *compFailure {
	if obj.IsTypeOf != nil {
		p := IsTypeOfParams{Value: v, Info: cc.info, Context: n.ctx}
		if !obj.IsTypeOf(p) {
			return e.compFailure(n, cc, gqlerrors.NewFormattedError(
				fmt.Sprintf(`Expected value of type "%v" but got: %T.`, obj, v)))
		}
	}

	var sp *selectionPlan
	if cc.fp != nil {
		sp = cc.fp.sub
	}
	if sp == nil {
		// Defensive fallback matching completePlannedObjectValue: no
		// precomputed sub-plan means no selectable fields were planned.
		if !e.publishContainerPlaceholder(n, map[string]interface{}{}) {
			return &compFailure{aborted: true}
		}
		return nil
	}
	return e.completeObjectPlan(n, obj, sp, v, cc)
}

func (e *IncrementalExecution) completeObjectPlan(n *incNode, obj *Object, sp *selectionPlan, source interface{}, cc *compCtx) *compFailure {
	if !e.publishContainerPlaceholder(n, map[string]interface{}{}) {
		return &compFailure{aborted: true}
	}
	// Each merged response field is one fieldPlan and runs exactly once;
	// @skip/@include predicates (including variable-driven ones) are the
	// plan's predicates and exclude fields before a node/run is created.
	for _, fp := range sp.fields {
		if fp.skipPredicate != nil && !fp.skipPredicate(e.vars) {
			continue
		}
		if fp.fieldDef == nil {
			continue
		}
		e.spawnField(n, fp, obj, source)
	}
	return nil
}

func (e *IncrementalExecution) completeAbstract(n *incNode, at Abstract, v interface{}, cc *compCtx) *compFailure {
	rtParams := ResolveTypeParams{Value: v, Info: cc.info, Context: n.ctx}
	var runtimeType *Object
	switch a := at.(type) {
	case *Union:
		if a.ResolveType != nil {
			runtimeType = a.ResolveType(rtParams)
		} else {
			runtimeType = defaultResolveTypeFn(rtParams, at)
		}
	case *Interface:
		if a.ResolveType != nil {
			runtimeType = a.ResolveType(rtParams)
		} else {
			runtimeType = defaultResolveTypeFn(rtParams, at)
		}
	default:
		runtimeType = defaultResolveTypeFn(rtParams, at)
	}
	if err := invariantf(runtimeType != nil,
		`Abstract type %v must resolve to an Object type at runtime for field %v.%v with value "%v", received "%v".`,
		at, cc.info.ParentType, cc.info.FieldName, v, runtimeType,
	); err != nil {
		return e.compFailure(n, cc, err)
	}
	if !e.schema.IsPossibleType(at, runtimeType) {
		return e.compFailure(n, cc, gqlerrors.NewFormattedError(
			fmt.Sprintf(`Runtime Object type "%v" is not a possible type for "%v".`, runtimeType, at)))
	}

	var sp *selectionPlan
	if cc.fp != nil && e.plan != nil {
		sp = e.plan.abstractAlternative(cc.fp, runtimeType)
	}
	if sp == nil {
		if !e.publishContainerPlaceholder(n, map[string]interface{}{}) {
			return &compFailure{aborted: true}
		}
		return nil
	}
	return e.completeObjectPlan(n, runtimeType, sp, v, cc)
}
