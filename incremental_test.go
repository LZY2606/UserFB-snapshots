package graphql_test

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	gql "github.com/graphql-go/graphql"
	"github.com/graphql-go/graphql/language/ast"
	"github.com/graphql-go/graphql/language/parser"
	"github.com/graphql-go/graphql/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Test-local helpers: an event recorder that applies set patches exactly the
// way a consumer starting from an empty value would, plus channel handshakes.
// No sleeps are used to order timing; waits block on channels/event signals
// with a generous deadline that only turns into a recorded assertion failure.
// ---------------------------------------------------------------------------

type incRecorder struct {
	mu     sync.Mutex
	events []gql.IncrementalEvent
	data   interface{}
	notify chan struct{}
	closed chan struct{}
}

func incStartRecorder(ch <-chan gql.IncrementalEvent) *incRecorder {
	r := &incRecorder{
		notify: make(chan struct{}, 1),
		closed: make(chan struct{}),
	}
	go func() {
		defer close(r.closed)
		for ev := range ch {
			r.mu.Lock()
			r.events = append(r.events, ev)
			if ev.Kind == gql.IncrementalEventSet {
				// Apply a deep copy so the executor-owned event payloads stay
				// pristine (the applier mutates its own accumulated tree).
				r.data = incApplySet(r.data, ev.Path, incDeepCopy(ev.Data))
			}
			r.mu.Unlock()
			select {
			case r.notify <- struct{}{}:
			default:
			}
		}
	}()
	return r
}

func (r *incRecorder) snapshot() []gql.IncrementalEvent {
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]gql.IncrementalEvent, len(r.events))
	copy(out, r.events)
	return out
}

func (r *incRecorder) applied() interface{} {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.data
}

// waitUntil blocks until fn reports true for the event stream or the
// deadline elapses; a deadline is recorded as a real c.Check failure.
func (r *incRecorder) waitUntil(c *taskcheck.C, timeout time.Duration, fn func(evs []gql.IncrementalEvent) bool, msg string) bool {
	deadline := time.Now().Add(timeout)
	for {
		r.mu.Lock()
		ok := fn(r.events)
		n := len(r.events)
		r.mu.Unlock()
		if ok {
			return true
		}
		if time.Now().After(deadline) {
			c.Check(false, "incremental wait timeout: %s (events=%d)", msg, n)
			return false
		}
		select {
		case <-r.notify:
		case <-time.After(25 * time.Millisecond):
		}
	}
}

func (r *incRecorder) waitClosed(c *taskcheck.C, timeout time.Duration, msg string) bool {
	select {
	case <-r.closed:
		return true
	case <-time.After(timeout):
		c.Check(false, "event channel was not closed: %s", msg)
		return false
	}
}

func incWaitSignal(c *taskcheck.C, ch <-chan struct{}, msg string) bool {
	select {
	case <-ch:
		return true
	case <-time.After(10 * time.Second):
		c.Check(false, "channel handshake timeout: %s", msg)
		return false
	}
}

func incFindEvent(evs []gql.IncrementalEvent, kind string, path []interface{}) *gql.IncrementalEvent {
	for i := range evs {
		ev := &evs[i]
		if ev.Kind == kind && reflect.DeepEqual(ev.Path, path) {
			return ev
		}
	}
	return nil
}

// incFindLastEvent returns the most recent event at a path. Paths can carry
// several set patches (e.g. object placeholder {} followed by a null
// replacement after error propagation).
func incFindLastEvent(evs []gql.IncrementalEvent, kind string, path []interface{}) *gql.IncrementalEvent {
	var found *gql.IncrementalEvent
	for i := range evs {
		ev := &evs[i]
		if ev.Kind == kind && reflect.DeepEqual(ev.Path, path) {
			found = ev
		}
	}
	return found
}

func incFindDone(evs []gql.IncrementalEvent) *gql.IncrementalEvent {
	for i := range evs {
		if evs[i].Kind == gql.IncrementalEventDone {
			return &evs[i]
		}
	}
	return nil
}

// incPathHasPrefix reports whether path has every segment of prefix as its
// leading segments (a strict descendant; the path equal to prefix is false).
func incPathHasPrefix(path, prefix []interface{}) bool {
	if len(path) <= len(prefix) {
		return false
	}
	for i := range prefix {
		if !reflect.DeepEqual(path[i], prefix[i]) {
			return false
		}
	}
	return true
}

// incAssertWithdrawalClosed asserts that after the null replacement at
// withdrawPath (the withdrawal commit), the stream contains no further set
// event for any strict descendant of that path.
func incAssertWithdrawalClosed(c *taskcheck.C, evs []gql.IncrementalEvent, withdrawPath []interface{}) {
	withdrawIdx := -1
	for i, ev := range evs {
		if ev.Kind == gql.IncrementalEventSet &&
			reflect.DeepEqual(ev.Path, withdrawPath) && ev.Data == nil {
			withdrawIdx = i
		}
	}
	c.Check(withdrawIdx >= 0, "withdrawal null event at %v present", withdrawPath)
	if withdrawIdx < 0 {
		return
	}
	for _, ev := range evs[withdrawIdx+1:] {
		if ev.Kind != gql.IncrementalEventSet {
			continue
		}
		c.Check(!incPathHasPrefix(ev.Path, withdrawPath),
			"no value under withdrawn path %v may be published after withdrawal; got %v",
			withdrawPath, ev.Path)
	}
}

func incDeepCopy(v interface{}) interface{} {
	switch t := v.(type) {
	case map[string]interface{}:
		m := make(map[string]interface{}, len(t))
		for k, val := range t {
			m[k] = incDeepCopy(val)
		}
		return m
	case []interface{}:
		s := make([]interface{}, len(t))
		for i, val := range t {
			s[i] = incDeepCopy(val)
		}
		return s
	default:
		return v
	}
}

// incApplySet applies one set patch to the accumulated response value.
// String segments address aliases (maps), integer segments address list
// indices; placeholder events guarantee containers already exist.
func incApplySet(root interface{}, path []interface{}, value interface{}) interface{} {
	if len(path) == 0 {
		return value
	}
	cur := root
	for i, seg := range path {
		last := i == len(path)-1
		switch key := seg.(type) {
		case string:
			m, _ := cur.(map[string]interface{})
			if m == nil {
				m = map[string]interface{}{}
				cur = m
				if i == 0 {
					root = m
				}
			}
			if last {
				m[key] = value
				return root
			}
			next := m[key]
			if next == nil {
				if _, isInt := path[i+1].(int); isInt {
					next = []interface{}{}
				} else {
					next = map[string]interface{}{}
				}
				m[key] = next
			}
			cur = next
		case int:
			s, _ := cur.([]interface{})
			if s == nil {
				s = []interface{}{}
				cur = s
			}
			for len(s) <= key {
				s = append(s, nil)
			}
			if last {
				s[key] = value
				return root
			}
			next := s[key]
			if next == nil {
				if _, isInt := path[i+1].(int); isInt {
					next = []interface{}{}
				} else {
					next = map[string]interface{}{}
				}
				s[key] = next
			}
			cur = next
		default:
			// Path segments are always strings or ints.
			return root
		}
	}
	return root
}

func incParseQuery(c *taskcheck.C, query string) *ast.Document {
	doc, err := parser.Parse(parser.ParseParams{Source: query})
	c.Check(err == nil, "parse query: %v", err)
	return doc
}

func incStart(c *taskcheck.C, schema gql.Schema, doc *ast.Document, vars map[string]interface{}, ctx context.Context) (*gql.IncrementalExecution, *incRecorder) {
	ep := gql.ExecuteParams{Schema: schema, AST: doc, Args: vars, Context: ctx}
	ex, err := gql.StartIncremental(ep)
	c.Check(err == nil, "StartIncremental returned error: %v", err)
	if err != nil {
		return nil, nil
	}
	return ex, incStartRecorder(ex.Events())
}

func incJSON(v interface{}) string {
	b, err := json.Marshal(v)
	if err != nil {
		return fmt.Sprintf("MARSHAL_ERR:%v", err)
	}
	return string(b)
}

// incAssertSequence checks Seq numbering from 1 with no gaps and only the
// two allowed kinds.
func incAssertSequence(c *taskcheck.C, evs []gql.IncrementalEvent) {
	c.Check(len(evs) > 0, "expected at least one event")
	for i, ev := range evs {
		c.Check(ev.Seq == uint64(i+1), "Seq must be consecutive from 1: index=%d seq=%d", i, ev.Seq)
		c.Check(ev.Kind == gql.IncrementalEventSet || ev.Kind == gql.IncrementalEventDone, "unexpected Kind %q", ev.Kind)
	}
	doneCount := 0
	for _, ev := range evs {
		if ev.Kind == gql.IncrementalEventDone {
			doneCount++
		}
	}
	c.Check(doneCount == 1, "exactly one done event, got %d", doneCount)
}

// incAssertParentBeforeChild verifies every non-root set has an earlier set
// establishing its immediate parent path.
func incAssertParentBeforeChild(c *taskcheck.C, evs []gql.IncrementalEvent) {
	established := map[string]bool{"": true}
	for _, ev := range evs {
		if ev.Kind != gql.IncrementalEventSet {
			continue
		}
		key := incPathKeyForTest(ev.Path)
		if len(ev.Path) > 0 {
			parent := incPathKeyForTest(ev.Path[:len(ev.Path)-1])
			c.Check(established[parent], "parent path %v not established before %v", ev.Path[:len(ev.Path)-1], ev.Path)
		}
		established[key] = true
	}
}

func incPathKeyForTest(path []interface{}) string {
	parts := make([]string, len(path))
	for i, seg := range path {
		switch v := seg.(type) {
		case string:
			parts[i] = "s:" + v
		case int:
			parts[i] = fmt.Sprintf("i:%d", v)
		default:
			parts[i] = fmt.Sprintf("%T:%v", seg, seg)
		}
	}
	return stringsJoin(parts, "/")
}

func stringsJoin(parts []string, sep string) string {
	out := ""
	for i, p := range parts {
		if i > 0 {
			out += sep
		}
		out += p
	}
	return out
}

// ---------------------------------------------------------------------------
// TestIncrementalDelivery: aliases, merged fragments, variable directives,
// excluded fields, list placeholder patches, thunk returns and equivalence
// with a normal Execute result.
// ---------------------------------------------------------------------------

func TestIncrementalDelivery(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		var titleCalls, detailCalls, secretCalls atomic.Int32

		card := gql.NewObject(gql.ObjectConfig{
			Name: "DeliveryCard",
			Fields: gql.Fields{
				"title": &gql.Field{
					Type: gql.NewNonNull(gql.String),
					Resolve: func(p gql.ResolveParams) (interface{}, error) {
						titleCalls.Add(1)
						return p.Source.(map[string]interface{})["title"], nil
					},
				},
				"detail": &gql.Field{
					Type: gql.String,
					Resolve: func(p gql.ResolveParams) (interface{}, error) {
						detailCalls.Add(1)
						return p.Source.(map[string]interface{})["detail"], nil
					},
				},
				"lazy": &gql.Field{
					Type: gql.String,
					Resolve: func(p gql.ResolveParams) (interface{}, error) {
						// Existing thunk return form: resolver returns func() (interface{}, error).
						return func() (interface{}, error) { return "thunk-value", nil }, nil
					},
				},
				"computed": &gql.Field{
					Type: gql.String,
					// No Resolve: DefaultResolveFn reads the source map property,
					// which is itself the existing func() interface{} thunk form.
				},
				"labels": &gql.Field{
					Type: gql.NewList(gql.String),
					Resolve: func(p gql.ResolveParams) (interface{}, error) {
						// List containing the existing func() (interface{}, error) thunk form.
						return []interface{}{
							func() (interface{}, error) { return "a", nil },
							"b",
						}, nil
					},
				},
				"secret": &gql.Field{
					Type: gql.String,
					Resolve: func(p gql.ResolveParams) (interface{}, error) {
						secretCalls.Add(1)
						return "shh", nil
					},
				},
			},
		})
		root := gql.NewObject(gql.ObjectConfig{
			Name: "DeliveryQuery",
			Fields: gql.Fields{
				"cardList": &gql.Field{
					Type: gql.NewList(gql.NewNonNull(card)),
					Resolve: func(p gql.ResolveParams) (interface{}, error) {
						return []interface{}{
							map[string]interface{}{
								"title":    "T0",
								"detail":   "D0",
								"computed": func() interface{} { return "C0" },
							},
							map[string]interface{}{
								"title":    "T1",
								"detail":   "D1",
								"computed": func() interface{} { return "C1" },
							},
						}, nil
					},
				},
				"health": &gql.Field{
					Type:    gql.String,
					Resolve: func(p gql.ResolveParams) (interface{}, error) { return "ok", nil },
				},
			},
		})
		schema, err := gql.NewSchema(gql.SchemaConfig{Query: root})
		c.Check(err == nil, "schema: %v", err)

		query := `query Delivery($withDetail: Boolean!) {
			cards: cardList {
				title
				lazy
				computed
				labels
				secret @skip(if: true)
				...CardDetail
				... on DeliveryCard { title }
			}
			health
		}
		fragment CardDetail on DeliveryCard {
			detail @include(if: $withDetail)
		}`
		doc := incParseQuery(c, query)
		vars := map[string]interface{}{"withDetail": true}

		ex, rec := incStart(c, schema, doc, vars, context.Background())
		if ex == nil {
			return
		}
		c.Check(rec.waitClosed(c, 10*time.Second, "delivery run 1"), "run1 stream closed")
		evs := rec.snapshot()

		incAssertSequence(c, evs)
		incAssertParentBeforeChild(c, evs)

		first := evs[0]
		c.Check(first.Seq == 1 && first.Kind == gql.IncrementalEventSet, "first event is seq1 set")
		c.Check(reflect.DeepEqual(first.Path, []interface{}{}), "first path is []")
		firstData, _ := first.Data.(map[string]interface{})
		c.Check(firstData != nil && len(firstData) == 0, "first data is empty object")

		done := incFindDone(evs)
		c.Check(done != nil, "done event present")
		c.Check(done != nil && len(done.Errors) == 0, "run1 done has no errors, got %+v", done.Errors)

		// List placeholder: fixed length, all null, published before slots.
		cardsPlaceholder := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards"})
		c.Check(cardsPlaceholder != nil, "cards placeholder event")
		if cardsPlaceholder != nil {
			ph, ok := cardsPlaceholder.Data.([]interface{})
			c.Check(ok && len(ph) == 2 && ph[0] == nil && ph[1] == nil, "cards placeholder is [null,null], got %#v", cardsPlaceholder.Data)
			// Published payload must remain unchanged after patches applied.
			c.Check(reflect.DeepEqual(cardsPlaceholder.Data, []interface{}{nil, nil}), "placeholder slice not mutated after publish")
			c.Check(len(cardsPlaceholder.Errors) == 0, "placeholder carries empty errors")
		}
		for i, title := range []string{"T0", "T1"} {
			idx := i
			obj := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", idx})
			c.Check(obj != nil, "card %d object placeholder", idx)
			if obj != nil {
				m, ok := obj.Data.(map[string]interface{})
				c.Check(ok && len(m) == 0, "card %d placeholder is {}", idx)
			}
			tEv := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", idx, "title"})
			c.Check(tEv != nil && tEv.Data == title, "card %d title=%s", idx, title)
			dEv := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", idx, "detail"})
			c.Check(dEv != nil && dEv.Data == fmt.Sprintf("D%d", idx), "card %d detail from fragment directive", idx)
			lazyEv := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", idx, "lazy"})
			c.Check(lazyEv != nil && lazyEv.Data == "thunk-value", "card %d direct thunk resolver result", idx)
			computedEv := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", idx, "computed"})
			c.Check(computedEv != nil && computedEv.Data == fmt.Sprintf("C%d", idx),
				"card %d DefaultResolveFn map func() interface{} thunk", idx)
			for j, want := range []string{"a", "b"} {
				lab := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", idx, "labels", j})
				c.Check(lab != nil && lab.Data == want, "card %d labels[%d]=%s (list thunk)", idx, j, want)
			}
		}
		healthEv := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"health"})
		c.Check(healthEv != nil && healthEv.Data == "ok", "health delivered")

		// @skip(if:true) excluded field creates no work and no event.
		for _, ev := range evs {
			for _, seg := range ev.Path {
				c.Check(seg != "secret", "excluded secret field must not appear in events, path=%v", ev.Path)
			}
		}
		c.Check(secretCalls.Load() == 0, "skipped secret resolver never called")
		// Explicit title + inline-fragment title merge into one field execution per card.
		c.Check(titleCalls.Load() == 2, "merged same-response-field title executes once per card, calls=%d", titleCalls.Load())
		c.Check(detailCalls.Load() == 2, "fragment detail executes once per card, calls=%d", detailCalls.Load())

		// Consumer-applied data must match a normal Execute of the same request.
		appliedJSON := incJSON(rec.applied())
		normal := gql.Execute(gql.ExecuteParams{Schema: schema, AST: doc, Args: vars, Context: context.Background()})
		c.Check(len(normal.Errors) == 0, "baseline Execute has no errors: %+v", normal.Errors)
		c.Check(appliedJSON == incJSON(normal.Data), "applied incremental data matches Execute data\ninc=%s\nexec=%s", appliedJSON, incJSON(normal.Data))
		c.Check(appliedJSON == `{"cards":[{"computed":"C0","detail":"D0","labels":["a","b"],"lazy":"thunk-value","title":"T0"},{"computed":"C1","detail":"D1","labels":["a","b"],"lazy":"thunk-value","title":"T1"}],"health":"ok"}`,
			"exact delivered JSON, got %s", appliedJSON)

		// Second independent run with the directive variable false: the
		// fragment-gated detail is excluded and the reusable AST/schema still work.
		varsFalse := map[string]interface{}{"withDetail": false}
		ex2, rec2 := incStart(c, schema, doc, varsFalse, context.Background())
		if ex2 != nil {
			c.Check(rec2.waitClosed(c, 10*time.Second, "delivery run 2"), "run2 stream closed")
			evs2 := rec2.snapshot()
			incAssertSequence(c, evs2)
			c.Check(incFindDone(evs2) != nil && len(incFindDone(evs2).Errors) == 0, "run2 done clean")
			for i := 0; i < 2; i++ {
				c.Check(incFindEvent(evs2, gql.IncrementalEventSet, []interface{}{"cards", i, "detail"}) == nil,
					"detail excluded when $withDetail=false (card %d)", i)
			}
			applied2 := incJSON(rec2.applied())
			normal2 := gql.Execute(gql.ExecuteParams{Schema: schema, AST: doc, Args: varsFalse})
			c.Check(applied2 == incJSON(normal2.Data), "run2 applied data matches Execute(false)\ninc=%s\nexec=%s", applied2, incJSON(normal2.Data))
			c.Check(applied2 == `{"cards":[{"computed":"C0","labels":["a","b"],"lazy":"thunk-value","title":"T0"},{"computed":"C1","labels":["a","b"],"lazy":"thunk-value","title":"T1"}],"health":"ok"}`,
				"run2 exact JSON without detail, got %s", applied2)
			before := detailCalls.Load()
			_ = before
		}

		// StartIncremental must reject non-query operations and planning failures
		// before returning an execution object.
		mutSchema := gql.NewObject(gql.ObjectConfig{Name: "M", Fields: gql.Fields{"set": &gql.Field{Type: gql.String}}})
		qRoot := gql.NewObject(gql.ObjectConfig{Name: "Q", Fields: gql.Fields{"ok": &gql.Field{Type: gql.String}}})
		mutSchemaObj, err := gql.NewSchema(gql.SchemaConfig{Query: qRoot, Mutation: mutSchema})
		c.Check(err == nil, "mutation schema: %v", err)
		mutDoc := incParseQuery(c, `mutation { set }`)
		exBad, errBad := gql.StartIncremental(gql.ExecuteParams{Schema: mutSchemaObj, AST: mutDoc})
		c.Check(errBad != nil && exBad == nil, "mutation rejected before execution object: err=%v ex=%v", errBad, exBad)

		badDoc, perr := parser.Parse(parser.ParseParams{Source: `{ ok } { ok }`})
		c.Check(perr == nil, "two-operation document parses")
		if perr == nil {
			exBad2, errBad2 := gql.StartIncremental(gql.ExecuteParams{Schema: schema, AST: badDoc})
			c.Check(errBad2 != nil && exBad2 == nil, "ambiguous operation planning failure returned as error: %v", errBad2)
		}

		// A query with no runnable root fields (the only field is literally
		// @skip'ed) still emits root {} followed by a unique done and closes.
		skipOnlyDoc := incParseQuery(c, `{ ghost @skip(if: true) }`)
		exSkip, recSkip := incStart(c, schema, skipOnlyDoc, nil, context.Background())
		if exSkip != nil {
			c.Check(recSkip.waitClosed(c, 10*time.Second, "skip-only stream"), "skip-only stream closed")
			evsSkip := recSkip.snapshot()
			incAssertSequence(c, evsSkip)
			c.Check(len(evsSkip) == 2 &&
				evsSkip[0].Kind == gql.IncrementalEventSet &&
				reflect.DeepEqual(evsSkip[0].Path, []interface{}{}) &&
				evsSkip[1].Kind == gql.IncrementalEventDone,
				"skip-only query yields root set then done, got %d events", len(evsSkip))
			c.Check(reflect.DeepEqual(recSkip.applied(), map[string]interface{}{}),
				"skip-only applied data is the empty root object, got %s", incJSON(recSkip.applied()))
		}
	})
}

// ---------------------------------------------------------------------------
// TestIncrementalCancelBubble: the two list nullability shapes from the spec,
// granular leaf cancellation, whole-subtree withdrawal, cascade context
// notification, preserved leaf error paths and late resolver returns.
// ---------------------------------------------------------------------------

func TestIncrementalCancelBubble(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// ---- Scenario A: cards: [Card!] (nullable outer list, non-null items) ----
		// Cancelling nullable detail[0] nulls only that leaf; cancelling pending
		// non-null title[1] bubbles the whole cards field to null and withdraws
		// the rest of the cards subtree while top-level health keeps completing.
		enteredDetail0 := make(chan struct{})
		detail0CtxDone := make(chan struct{})
		detail0Returned := make(chan struct{})
		enteredTitle1 := make(chan struct{})
		title1CtxDone := make(chan struct{})
		title1Returned := make(chan struct{})
		enteredDetail1 := make(chan struct{})
		detail1CtxDone := make(chan struct{})
		releaseDetail1 := make(chan struct{})
		detail1Returned := make(chan struct{})
		enteredHealth := make(chan struct{})
		releaseHealth := make(chan struct{})

		cardA := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleCardA",
			Fields: gql.Fields{
				"title": &gql.Field{Type: gql.NewNonNull(gql.String), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					path := p.Info.Path.AsArray()
					if path[1] == 0 {
						return "T0", nil // already delivered before the cancels
					}
					closeOnce(enteredTitle1)
					<-p.Context.Done()
					closeOnce(title1CtxDone)
					closeOnce(title1Returned)
					return nil, p.Context.Err()
				}},
				"detail": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					path := p.Info.Path.AsArray()
					switch path[1] {
					case 0:
						closeOnce(enteredDetail0)
						<-p.Context.Done()
						closeOnce(detail0CtxDone)
						closeOnce(detail0Returned)
						return nil, p.Context.Err()
					default:
						closeOnce(enteredDetail1)
						<-p.Context.Done()
						closeOnce(detail1CtxDone)
						<-releaseDetail1 // deliberately ignores cancellation for a while
						closeOnce(detail1Returned)
						return "LATE_DETAIL", nil
					}
				}},
			},
		})
		rootA := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleQueryA",
			Fields: gql.Fields{
				"items": &gql.Field{Type: gql.NewList(gql.NewNonNull(cardA)), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return []interface{}{map[string]interface{}{}, map[string]interface{}{}}, nil
				}},
				"health": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					closeOnce(enteredHealth)
					<-releaseHealth
					return "ok", nil
				}},
			},
		})
		schemaA, err := gql.NewSchema(gql.SchemaConfig{Query: rootA})
		c.Check(err == nil, "schemaA: %v", err)
		docA := incParseQuery(c, `{ cards: items { title detail } health }`)

		exA, recA := incStart(c, schemaA, docA, nil, context.Background())
		if exA == nil {
			return
		}

		// Handshake: every gated field has established its run before we cancel.
		incWaitSignal(c, enteredDetail0, "detail0 resolver entered")
		incWaitSignal(c, enteredTitle1, "title1 resolver entered")
		incWaitSignal(c, enteredDetail1, "detail1 resolver entered")
		incWaitSignal(c, enteredHealth, "health resolver entered")

		// The cards array, both object placeholders and card0 title are out.
		ok := recA.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			return incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards"}) != nil &&
				incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", 0}) != nil &&
				incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", 1}) != nil &&
				incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", 0, "title"}) != nil
		}, "cards placeholder + card objects + title0 delivered")
		c.Check(ok, "initial cards delivery observed")

		// Cancel the nullable leaf detail[0]: only that path becomes null.
		c.Check(exA.Cancel([]interface{}{"cards", 0, "detail"}), "Cancel(detail0) first call true")
		ok = recA.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			ev := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", 0, "detail"})
			return ev != nil && ev.Data == nil && len(ev.Errors) == 1
		}, "detail0 null cancel event")
		c.Check(ok, "detail0 cancel patch observed")
		if ev := incFindEvent(recA.snapshot(), gql.IncrementalEventSet, []interface{}{"cards", 0, "detail"}); ev != nil {
			c.Check(ev.Errors[0].Message == "field cancelled", "cancel message, got %q", ev.Errors[0].Message)
			c.Check(reflect.DeepEqual(ev.Errors[0].Path, []interface{}{"cards", 0, "detail"}),
				"cancel error path is requested leaf, got %v", ev.Errors[0].Path)
		}
		c.Check(exA.Cancel([]interface{}{"cards", 0, "detail"}) == false, "repeat Cancel(detail0) false")
		c.Check(exA.Cancel([]interface{}{"cards", 0, "missing"}) == false, "Cancel excluded/unknown leaf false")
		c.Check(exA.Cancel([]interface{}{"cards", 9, "title"}) == false, "Cancel out-of-range index false")
		c.Check(exA.Cancel([]interface{}{"nope"}) == false, "Cancel unknown top path false")

		// Cancel the pending non-null title[1]: [Card!] chain bubbles to cards.
		c.Check(exA.Cancel([]interface{}{"cards", 1, "title"}), "Cancel(title1) first call true")
		ok = recA.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			ev := incFindLastEvent(evs, gql.IncrementalEventSet, []interface{}{"cards"})
			return ev != nil && ev.Data == nil && len(ev.Errors) == 1
		}, "cards null bubble event")
		c.Check(ok, "cards-wide null bubble observed")
		if ev := incFindLastEvent(recA.snapshot(), gql.IncrementalEventSet, []interface{}{"cards"}); ev != nil {
			c.Check(ev.Errors[0].Message == "field cancelled", "bubble cancel message")
			// The error keeps the real cancelled leaf path, not the withdrawn ancestor.
			c.Check(reflect.DeepEqual(ev.Errors[0].Path, []interface{}{"cards", 1, "title"}),
				"bubble error preserves leaf path, got %v", ev.Errors[0].Path)
		}
		c.Check(exA.Cancel([]interface{}{"cards", 1, "title"}) == false, "repeat Cancel(title1) false")
		c.Check(exA.Cancel([]interface{}{"cards"}) == false, "Cancel withdrawn cards container false")

		// Cascade notified the still-waiting detail[1] context (and detail0/title1).
		incWaitSignal(c, detail1CtxDone, "detail1 context cancelled by ancestor withdrawal")
		incWaitSignal(c, detail0CtxDone, "detail0 resolver context released")
		incWaitSignal(c, title1CtxDone, "title1 resolver context released")

		// Health is a separate top-level subtree: release its gate after the
		// cards withdrawal and watch it complete.
		close(releaseHealth)
		ok = recA.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			ev := incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"health"})
			return ev != nil && ev.Data == "ok"
		}, "health completes after cards withdrawal")
		c.Check(ok, "top-level health still completes")

		// The ignoring-cancellation late resolver returns after withdrawal;
		// its value must be discarded and must not resurrect cards.
		close(releaseDetail1)
		incWaitSignal(c, detail1Returned, "late detail1 resolver returned")
		incWaitSignal(c, detail0Returned, "detail0 resolver returned")
		incWaitSignal(c, title1Returned, "title1 resolver returned")

		c.Check(recA.waitClosed(c, 10*time.Second, "scenario A done"), "scenario A stream closed")
		evsA := recA.snapshot()
		incAssertSequence(c, evsA)
		incAssertWithdrawalClosed(c, evsA, []interface{}{"cards"})
		doneA := incFindDone(evsA)
		c.Check(doneA != nil, "done A present")
		if doneA != nil {
			c.Check(len(doneA.Errors) == 2, "done A carries exactly the two accepted cancels, got %d: %+v", len(doneA.Errors), doneA.Errors)
			paths := map[string]bool{}
			for _, fe := range doneA.Errors {
				paths[incPathKeyForTest(fe.Path)] = true
				c.Check(fe.Message == "field cancelled", "done error message: %q", fe.Message)
			}
			c.Check(paths[incPathKeyForTest([]interface{}{"cards", 0, "detail"})], "done keeps detail0 leaf path")
			c.Check(paths[incPathKeyForTest([]interface{}{"cards", 1, "title"})], "done keeps title1 leaf path")
			// No cascade-manufactured cancel error for detail1.
			c.Check(!paths[incPathKeyForTest([]interface{}{"cards", 1, "detail"})], "no extra cascade cancel error for detail1")
		}
		appliedA := recA.applied()
		c.Check(reflect.DeepEqual(appliedA, map[string]interface{}{"cards": nil, "health": "ok"}),
			"applied A final data is cards=null + health=ok, got %s", incJSON(appliedA))
		c.Check(incFindEvent(evsA, gql.IncrementalEventSet, []interface{}{"cards", 1, "detail"}) == nil,
			"late detail1 value never published")
		// Nothing may be published after done.
		last := evsA[len(evsA)-1]
		c.Check(last.Kind == gql.IncrementalEventDone, "done is the final event")

		// ---- Scenario B1: cards: [Card]! (NonNull outer list, nullable Card items) ----
		// Cancelling pending non-null title[1] stops at the nullable Card slot:
		// only cards[1] becomes null; the cards array and card0 survive.
		enteredTitleB1 := make(chan struct{})
		titleB1CtxDone := make(chan struct{})
		titleB1Returned := make(chan struct{})
		cardB := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleCardB",
			Fields: gql.Fields{
				"title": &gql.Field{Type: gql.NewNonNull(gql.String), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					if p.Info.Path.AsArray()[1] == 0 {
						return "B0", nil
					}
					closeOnce(enteredTitleB1)
					<-p.Context.Done()
					closeOnce(titleB1CtxDone)
					closeOnce(titleB1Returned)
					return nil, p.Context.Err()
				}},
				"detail": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return fmt.Sprintf("D%d", p.Info.Path.AsArray()[1]), nil
				}},
			},
		})
		rootB := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleQueryB",
			Fields: gql.Fields{
				"items": &gql.Field{Type: gql.NewNonNull(gql.NewList(cardB)), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return []interface{}{map[string]interface{}{}, map[string]interface{}{}}, nil
				}},
				"health": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) { return "ok", nil }},
			},
		})
		schemaB, err := gql.NewSchema(gql.SchemaConfig{Query: rootB})
		c.Check(err == nil, "schemaB: %v", err)
		docB := incParseQuery(c, `{ cards: items { title detail } health }`)

		exB, recB := incStart(c, schemaB, docB, nil, context.Background())
		if exB == nil {
			return
		}
		incWaitSignal(c, enteredTitleB1, "titleB1 entered")
		recB.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			return incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", 0, "title"}) != nil
		}, "cardB0 title delivered")

		c.Check(exB.Cancel([]interface{}{"cards", 1, "title"}), "B1 Cancel title1 true")
		ok = recB.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			ev := incFindLastEvent(evs, gql.IncrementalEventSet, []interface{}{"cards", 1})
			return ev != nil && ev.Data == nil && len(ev.Errors) == 1
		}, "B1 nullable Card slot null")
		c.Check(ok, "only cards[1] null patch observed")
		incWaitSignal(c, titleB1CtxDone, "titleB1 context cancelled")
		incWaitSignal(c, titleB1Returned, "titleB1 resolver returned")
		c.Check(recB.waitClosed(c, 10*time.Second, "scenario B1 done"), "B1 closed")

		evsB := recB.snapshot()
		incAssertSequence(c, evsB)
		incAssertWithdrawalClosed(c, evsB, []interface{}{"cards", 1})
		if ev := incFindLastEvent(evsB, gql.IncrementalEventSet, []interface{}{"cards", 1}); ev != nil {
			c.Check(reflect.DeepEqual(ev.Errors[0].Path, []interface{}{"cards", 1, "title"}), "B1 error leaf path preserved")
			c.Check(ev.Errors[0].Message == "field cancelled", "B1 cancel message")
		}
		c.Check(incFindEvent(evsB, gql.IncrementalEventSet, []interface{}{"cards"}) != nil, "cards placeholder still published")
		cardsRootEv := incFindLastEvent(evsB, gql.IncrementalEventSet, []interface{}{"cards"})
		// The cards path must never receive a null replacement in this shape.
		c.Check(cardsRootEv != nil && cardsRootEv.Data != nil, "cards array itself not nulled for [Card]!")
		appliedB := recB.applied()
		c.Check(reflect.DeepEqual(appliedB, map[string]interface{}{
			"cards": []interface{}{
				map[string]interface{}{"title": "B0", "detail": "D0"},
				nil,
			},
			"health": "ok",
		}), "applied B1 data keeps card0 and nulls only card1, got %s", incJSON(appliedB))
		doneB := incFindDone(evsB)
		c.Check(doneB != nil && len(doneB.Errors) == 1 && reflect.DeepEqual(doneB.Errors[0].Path, []interface{}{"cards", 1, "title"}),
			"B1 done carries one leaf-path cancel error: %+v", doneB)

		// ---- Scenario B2: ordinary resolver error under [Card]! follows the same rules ----
		cardE := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleCardE",
			Fields: gql.Fields{
				"title": &gql.Field{Type: gql.NewNonNull(gql.String), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					if p.Info.Path.AsArray()[1] == 1 {
						return nil, errors.New("title boom")
					}
					return "E0", nil
				}},
				"detail": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return fmt.Sprintf("D%d", p.Info.Path.AsArray()[1]), nil
				}},
			},
		})
		rootE := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleQueryE",
			Fields: gql.Fields{
				"items": &gql.Field{Type: gql.NewNonNull(gql.NewList(cardE)), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return []interface{}{map[string]interface{}{}, map[string]interface{}{}}, nil
				}},
				"health": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) { return "ok", nil }},
			},
		})
		schemaE, err := gql.NewSchema(gql.SchemaConfig{Query: rootE})
		c.Check(err == nil, "schemaE: %v", err)
		docE := incParseQuery(c, `{ cards: items { title detail } health }`)
		exE, recE := incStart(c, schemaE, docE, nil, context.Background())
		if exE == nil {
			return
		}
		c.Check(recE.waitClosed(c, 10*time.Second, "scenario B2 done"), "B2 closed")
		evsE := recE.snapshot()
		incAssertSequence(c, evsE)
		slotEv := incFindLastEvent(evsE, gql.IncrementalEventSet, []interface{}{"cards", 1})
		c.Check(slotEv != nil && slotEv.Data == nil && len(slotEv.Errors) == 1, "B2 error nulls nullable Card slot")
		if slotEv != nil {
			c.Check(slotEv.Errors[0].Message == "title boom", "resolver error message preserved: %q", slotEv.Errors[0].Message)
			c.Check(reflect.DeepEqual(slotEv.Errors[0].Path, []interface{}{"cards", 1, "title"}), "B2 error leaf path preserved")
		}
		appliedE := recE.applied()
		c.Check(reflect.DeepEqual(appliedE, map[string]interface{}{
			"cards": []interface{}{
				map[string]interface{}{"title": "E0", "detail": "D0"},
				nil,
			},
			"health": "ok",
		}), "applied B2 data, got %s", incJSON(appliedE))
		doneE := incFindDone(evsE)
		c.Check(doneE != nil && len(doneE.Errors) == 1 && doneE.Errors[0].Message == "title boom",
			"B2 done carries the resolver error: %+v", doneE)

		// ---- Scenario C: a NonNull field resolving to null (non-null value error)
		// obeys the same chain: title: String! -> Card! item -> nullable cards.
		cardC := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleCardC",
			Fields: gql.Fields{
				"title": &gql.Field{Type: gql.NewNonNull(gql.String), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					if p.Info.Path.AsArray()[1] == 1 {
						return nil, nil // null for a NonNull String!
					}
					return "C0", nil
				}},
				"detail": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return fmt.Sprintf("D%d", p.Info.Path.AsArray()[1]), nil
				}},
			},
		})
		rootC := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleQueryC",
			Fields: gql.Fields{
				"items": &gql.Field{Type: gql.NewList(gql.NewNonNull(cardC)), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return []interface{}{map[string]interface{}{}, map[string]interface{}{}}, nil
				}},
				"health": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) { return "ok", nil }},
			},
		})
		schemaC, err := gql.NewSchema(gql.SchemaConfig{Query: rootC})
		c.Check(err == nil, "schemaC: %v", err)
		docC := incParseQuery(c, `{ cards: items { title detail } health }`)
		exC, recC := incStart(c, schemaC, docC, nil, context.Background())
		if exC != nil {
			c.Check(recC.waitClosed(c, 10*time.Second, "scenario C done"), "C closed")
			evsC := recC.snapshot()
			incAssertSequence(c, evsC)
			bubC := incFindLastEvent(evsC, gql.IncrementalEventSet, []interface{}{"cards"})
			c.Check(bubC != nil && bubC.Data == nil && len(bubC.Errors) == 1, "C non-null violation bubbles cards to null")
			if bubC != nil && len(bubC.Errors) == 1 {
				c.Check(strings.Contains(bubC.Errors[0].Message, "Cannot return null for non-nullable field"),
					"C message is the non-null violation, got %q", bubC.Errors[0].Message)
				c.Check(reflect.DeepEqual(bubC.Errors[0].Path, []interface{}{"cards", 1, "title"}),
					"C error keeps leaf path, got %v", bubC.Errors[0].Path)
			}
			c.Check(reflect.DeepEqual(recC.applied(), map[string]interface{}{"cards": nil, "health": "ok"}),
				"C applied data, got %s", incJSON(recC.applied()))
			doneC := incFindDone(evsC)
			c.Check(doneC != nil && len(doneC.Errors) == 1 && reflect.DeepEqual(doneC.Errors[0].Path, []interface{}{"cards", 1, "title"}),
				"C done carries one leaf error: %+v", doneC)
		}

		// ---- Scenario D: a cancelled top-level NonNull field reaches the root,
		// publishing set Path=[] Data=null and withdrawing the whole response.
		enteredVital := make(chan struct{})
		vitalCtxDone := make(chan struct{})
		rootD := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleQueryD",
			Fields: gql.Fields{
				"vital": &gql.Field{Type: gql.NewNonNull(gql.String), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					closeOnce(enteredVital)
					<-p.Context.Done()
					closeOnce(vitalCtxDone)
					return nil, p.Context.Err()
				}},
				"health": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return "ok", nil
				}},
			},
		})
		schemaD, err := gql.NewSchema(gql.SchemaConfig{Query: rootD})
		c.Check(err == nil, "schemaD: %v", err)
		docD := incParseQuery(c, `{ vital health }`)
		exD, recD := incStart(c, schemaD, docD, nil, context.Background())
		if exD != nil {
			incWaitSignal(c, enteredVital, "vital resolver entered")
			c.Check(exD.Cancel([]interface{}{"vital"}), "D Cancel(vital) true")
			okD := recD.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
				ev := incFindLastEvent(evs, gql.IncrementalEventSet, []interface{}{})
				return ev != nil && ev.Data == nil && len(ev.Errors) == 1
			}, "root null propagation event")
			c.Check(okD, "root Path=[] Data=null observed")
			incWaitSignal(c, vitalCtxDone, "vital context cancelled")
			c.Check(recD.waitClosed(c, 10*time.Second, "scenario D done"), "D closed")
			evsD := recD.snapshot()
			incAssertSequence(c, evsD)
			rootNull := incFindLastEvent(evsD, gql.IncrementalEventSet, []interface{}{})
			if rootNull != nil && len(rootNull.Errors) == 1 {
				c.Check(rootNull.Errors[0].Message == "field cancelled", "D root cancel message")
				c.Check(reflect.DeepEqual(rootNull.Errors[0].Path, []interface{}{"vital"}),
					"D root null error path stays at requested leaf, got %v", rootNull.Errors[0].Path)
			}
			c.Check(recD.applied() == nil, "D applied data is null root, got %s", incJSON(recD.applied()))
			doneD := incFindDone(evsD)
			c.Check(doneD != nil && len(doneD.Errors) == 1 && reflect.DeepEqual(doneD.Errors[0].Path, []interface{}{"vital"}),
				"D done carries vital cancel error: %+v", doneD)
			c.Check(exD.Cancel([]interface{}{"vital"}) == false, "D repeat cancel false")
		}

		// ---- Scenario E: Cancel the container path itself withdraws all descendants ----
		eEntered0 := make(chan struct{})
		eCtxDone0 := make(chan struct{})
		eEntered1 := make(chan struct{})
		eCtxDone1 := make(chan struct{})
		cardE2 := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleCardE2",
			Fields: gql.Fields{
				"title": &gql.Field{Type: gql.NewNonNull(gql.String), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					if p.Info.Path.AsArray()[1] == 0 {
						closeOnce(eEntered0)
						<-p.Context.Done()
						closeOnce(eCtxDone0)
						return nil, p.Context.Err()
					}
					closeOnce(eEntered1)
					<-p.Context.Done()
					closeOnce(eCtxDone1)
					return nil, p.Context.Err()
				}},
				"detail": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return fmt.Sprintf("D%d", p.Info.Path.AsArray()[1]), nil
				}},
			},
		})
		rootE2 := gql.NewObject(gql.ObjectConfig{
			Name: "BubbleQueryE2",
			Fields: gql.Fields{
				"items": &gql.Field{Type: gql.NewList(gql.NewNonNull(cardE2)), Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return []interface{}{map[string]interface{}{}, map[string]interface{}{}}, nil
				}},
				"health": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) { return "ok", nil }},
			},
		})
		schemaE2, err := gql.NewSchema(gql.SchemaConfig{Query: rootE2})
		c.Check(err == nil, "schemaE2: %v", err)
		docE2 := incParseQuery(c, `{ cards: items { title detail } health }`)
		exE2, recE2 := incStart(c, schemaE2, docE2, nil, context.Background())
		if exE2 != nil {
			incWaitSignal(c, eEntered0, "E title0 entered")
			incWaitSignal(c, eEntered1, "E title1 entered")
			recE2.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
				return incFindEvent(evs, gql.IncrementalEventSet, []interface{}{"cards"}) != nil
			}, "E cards placeholder")

			c.Check(exE2.Cancel([]interface{}{"cards"}) == true, "E Cancel(cards) accepted")
			okE := recE2.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
				ev := incFindLastEvent(evs, gql.IncrementalEventSet, []interface{}{"cards"})
				return ev != nil && ev.Data == nil && len(ev.Errors) == 1
			}, "E cards container null")
			c.Check(okE, "E container null patch observed")
			if ev := incFindLastEvent(recE2.snapshot(), gql.IncrementalEventSet, []interface{}{"cards"}); ev != nil && len(ev.Errors) == 1 {
				c.Check(ev.Errors[0].Message == "field cancelled", "E cancel message")
				c.Check(reflect.DeepEqual(ev.Errors[0].Path, []interface{}{"cards"}),
					"E container cancel error path is the requested container, got %v", ev.Errors[0].Path)
			}
			incWaitSignal(c, eCtxDone0, "E title0 context cascaded")
			incWaitSignal(c, eCtxDone1, "E title1 context cascaded")
			c.Check(recE2.waitClosed(c, 10*time.Second, "scenario E done"), "E closed")
			evsE2 := recE2.snapshot()
			incAssertSequence(c, evsE2)
			incAssertWithdrawalClosed(c, evsE2, []interface{}{"cards"})
			c.Check(reflect.DeepEqual(recE2.applied(), map[string]interface{}{"cards": nil, "health": "ok"}),
				"E applied data, got %s", incJSON(recE2.applied()))
			doneE2 := incFindDone(evsE2)
			c.Check(doneE2 != nil && len(doneE2.Errors) == 1 && reflect.DeepEqual(doneE2.Errors[0].Path, []interface{}{"cards"}),
				"E done carries the container cancel error: %+v", doneE2)
			c.Check(exE2.Cancel([]interface{}{"cards"}) == false, "E repeat container cancel false")
		}
	})
}

// closeOnceHelper is a tiny wrapper so test goroutines can close handshake
// channels exactly once even if a resolver is entered twice.
func closeOnce(ch chan struct{}) {
	select {
	case <-ch:
	default:
		close(ch)
	}
}

// ---------------------------------------------------------------------------
// TestIncrementalIsolation: independent executions on one schema, concurrent
// blocked + healthy runs, Close release of blocked resolvers, and a reusable
// Plan/ExecutePlan unaffected by incremental runs.
// ---------------------------------------------------------------------------

func TestIncrementalIsolation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		blockEntered := make(chan struct{})
		blockCtxDone := make(chan struct{})
		blockReturned := make(chan struct{})

		isoQuery := gql.NewObject(gql.ObjectConfig{
			Name: "IsoQuery",
			Fields: gql.Fields{
				"wait": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					closeOnce(blockEntered)
					defer closeOnce(blockReturned)
					<-p.Context.Done()
					closeOnce(blockCtxDone)
					return "should-not-be-used", p.Context.Err()
				}},
				"ok": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return "fine", nil
				}},
			},
		})
		schema, err := gql.NewSchema(gql.SchemaConfig{Query: isoQuery})
		c.Check(err == nil, "iso schema: %v", err)

		docWait := incParseQuery(c, `{ wait }`)
		docOK := incParseQuery(c, `{ ok }`)

		// Execution A: a blocked field. Start it and prove the resolver is
		// running with a cancellable context.
		exA, recA := incStart(c, schema, docWait, nil, context.Background())
		if exA == nil {
			return
		}
		incWaitSignal(c, blockEntered, "iso block resolver entered")
		recA.waitUntil(c, 10*time.Second, func(evs []gql.IncrementalEvent) bool {
			return len(evs) >= 1 && evs[0].Seq == 1 && evs[0].Kind == gql.IncrementalEventSet &&
				reflect.DeepEqual(evs[0].Path, []interface{}{})
		}, "A root set event")

		// Execution B: an independent healthy run on the same schema while A
		// is still blocked. It must complete on its own state.
		exB, recB := incStart(c, schema, docOK, nil, context.Background())
		if exB == nil {
			return
		}
		c.Check(recB.waitClosed(c, 10*time.Second, "iso B done while A blocked"), "B closed independently")
		evsB := recB.snapshot()
		incAssertSequence(c, evsB)
		c.Check(reflect.DeepEqual(recB.applied(), map[string]interface{}{"ok": "fine"}),
			"independent B data, got %s", incJSON(recB.applied()))
		doneB := incFindDone(evsB)
		c.Check(doneB != nil && len(doneB.Errors) == 0, "B done clean")

		// Close A: idempotent, not dependent on the reader (recA keeps
		// draining in its own goroutine regardless).
		exA.Close()
		exA.Close()
		incWaitSignal(c, blockCtxDone, "Close notified blocked resolver context")
		incWaitSignal(c, blockReturned, "Close released blocked resolver goroutine")
		c.Check(recA.waitClosed(c, 10*time.Second, "iso A closed after Close"), "A stream closed after Close")
		evsA := recA.snapshot()
		incAssertSequence(c, evsA)
		doneA := incFindDone(evsA)
		c.Check(doneA != nil, "A emitted unique done")
		c.Check(len(incFindDone(evsA).Errors) == 0, "Close teardown emits no synthetic field errors, got %+v", doneA.Errors)
		// Cancel after close is false and does not panic.
		c.Check(exA.Cancel([]interface{}{"wait"}) == false, "Cancel after Close false")

		// Execution C after A's teardown: fresh independent state, healthy.
		exC, recC := incStart(c, schema, docOK, nil, context.Background())
		if exC == nil {
			return
		}
		c.Check(recC.waitClosed(c, 10*time.Second, "iso C done after A close"), "C closed")
		c.Check(reflect.DeepEqual(recC.applied(), map[string]interface{}{"ok": "fine"}),
			"C data unaffected by A, got %s", incJSON(recC.applied()))

		// A reusable Plan + ExecutePlan path keeps working around incremental
		// runs; cancellation state never leaks into the Plan.
		plan, perr := gql.PlanQuery(&schema, docOK, "")
		c.Check(perr == nil && plan != nil, "PlanQuery reusable plan: %v", perr)
		ep := gql.ExecuteParams{Schema: schema, AST: docOK}
		r1 := gql.ExecutePlan(plan, ep)
		c.Check(len(r1.Errors) == 0 && incJSON(r1.Data) == `{"ok":"fine"}`, "ExecutePlan before incremental: %s errs=%+v", incJSON(r1.Data), r1.Errors)

		exD, recD := incStart(c, schema, docOK, nil, context.Background())
		if exD != nil {
			c.Check(recD.waitClosed(c, 10*time.Second, "iso D"), "D closed")
			c.Check(incJSON(recD.applied()) == `{"ok":"fine"}`, "D data")
		}
		r2 := gql.ExecutePlan(plan, ep)
		c.Check(len(r2.Errors) == 0 && incJSON(r2.Data) == `{"ok":"fine"}`, "ExecutePlan after incremental still correct: %s errs=%+v", incJSON(r2.Data), r2.Errors)

		// Request-context cancellation also tears the execution down and closes
		// the stream with a unique done.
		reqCtx, cancelReq := context.WithCancel(context.Background())
		defer cancelReq()
		blockEntered2 := make(chan struct{})
		blockCtxDone2 := make(chan struct{})
		blockReturned2 := make(chan struct{})
		waitSchema := gql.NewObject(gql.ObjectConfig{Name: "WaitQ", Fields: gql.Fields{
			"wait": &gql.Field{Type: gql.String, Resolve: func(p gql.ResolveParams) (interface{}, error) {
				closeOnce(blockEntered2)
				defer closeOnce(blockReturned2)
				<-p.Context.Done()
				closeOnce(blockCtxDone2)
				return nil, p.Context.Err()
			}},
		}})
		waitS, werr := gql.NewSchema(gql.SchemaConfig{Query: waitSchema})
		c.Check(werr == nil, "wait schema: %v", werr)
		docWait2 := incParseQuery(c, `{ wait }`)
		exE, recE := incStart(c, waitS, docWait2, nil, reqCtx)
		if exE != nil {
			incWaitSignal(c, blockEntered2, "second block entered")
			cancelReq()
			incWaitSignal(c, blockCtxDone2, "request ctx cancel reaches resolver")
			incWaitSignal(c, blockReturned2, "blocked resolver returned after request cancel")
			c.Check(recE.waitClosed(c, 10*time.Second, "request-ctx-cancelled stream"), "E closed on request context end")
			evsE := recE.snapshot()
			c.Check(incFindDone(evsE) != nil, "E unique done")
		}
	})
}
