// Command incremental demonstrates the incremental query execution API of
// github.com/graphql-go/graphql: a page can deliver a container and its
// fields patch by patch, a Cancel on one response path withdraws exactly
// that subtree (with GraphQL null-propagation), and unrelated top-level
// fields keep completing.
//
// Resolver readiness is orchestrated with channels (no sleeps): the main
// goroutine releases card 0's title only after its resolver has entered,
// cancels the still-waiting card 0 detail (a nullable leaf -> only that
// field becomes null), then cancels the still-waiting non-null card 1
// title (in `cards: [Card!]` the whole cards field bubbles to null,
// withdrawing the already-delivered card 0), and finally releases the
// independent health field.
//
// Run:
//
//	go run ./examples/incremental
package main

import (
	"encoding/json"
	"fmt"
	"os"
	"reflect"
	"time"

	gql "github.com/graphql-go/graphql"
	"github.com/graphql-go/graphql/language/parser"
)

func main() {
	// Handshake channels for the gated resolvers.
	title0Entered := make(chan struct{})
	releaseTitle0 := make(chan struct{})
	detail0Entered := make(chan struct{})
	title1Entered := make(chan struct{})
	healthEntered := make(chan struct{})
	releaseHealth := make(chan struct{})

	card := gql.NewObject(gql.ObjectConfig{
		Name: "Card",
		Fields: gql.Fields{
			"title": &gql.Field{
				Type: gql.NewNonNull(gql.String),
				Resolve: func(p gql.ResolveParams) (interface{}, error) {
					switch p.Info.Path.AsArray()[1] {
					case 0:
						close(title0Entered)
						<-releaseTitle0 // test/demo controls when title 0 is ready
						return "Ada Lovelace", nil
					default:
						close(title1Entered)
						// Card 1 title stays pending until it is cancelled; the
						// per-field context is cancelled by Cancel.
						<-p.Context.Done()
						return nil, p.Context.Err()
					}
				},
			},
			"detail": &gql.Field{
				Type: gql.String,
				Resolve: func(p gql.ResolveParams) (interface{}, error) {
					if p.Info.Path.AsArray()[1] == 0 {
						close(detail0Entered)
						// Waits for either the demo's cancel or its own release.
						select {
						case <-p.Context.Done():
							return nil, p.Context.Err()
						}
					}
					return "card one detail", nil
				},
			},
		},
	})

	queryRoot := gql.NewObject(gql.ObjectConfig{
		Name: "Query",
		Fields: gql.Fields{
			"items": &gql.Field{
				// [Card!]: nullable outer list, non-null Card items.
				Type: gql.NewList(gql.NewNonNull(card)),
				Resolve: func(p gql.ResolveParams) (interface{}, error) {
					return []interface{}{map[string]interface{}{}, map[string]interface{}{}}, nil
				},
			},
			"health": &gql.Field{
				Type: gql.String,
				Resolve: func(p gql.ResolveParams) (interface{}, error) {
					close(healthEntered)
					<-releaseHealth // released only after the cards withdrawal
					return "all systems go", nil
				},
			},
		},
	})

	schema, err := gql.NewSchema(gql.SchemaConfig{Query: queryRoot})
	if err != nil {
		fmt.Fprintf(os.Stderr, "schema error: %v\n", err)
		os.Exit(1)
	}

	doc, err := parser.Parse(parser.ParseParams{Source: `query { cards: items { title detail } health }`})
	if err != nil {
		fmt.Fprintf(os.Stderr, "parse error: %v\n", err)
		os.Exit(1)
	}

	execution, err := gql.StartIncremental(gql.ExecuteParams{Schema: schema, AST: doc})
	if err != nil {
		fmt.Fprintf(os.Stderr, "StartIncremental error: %v\n", err)
		os.Exit(1)
	}

	// Milestone signals emitted by the event consumer.
	card0TitleDelivered := make(chan struct{}, 1)
	detail0Nulled := make(chan struct{}, 1)
	cardsWithdrawn := make(chan struct{}, 1)

	var applied interface{}
	consumerDone := make(chan struct{})
	go func() {
		defer close(consumerDone)
		for ev := range execution.Events() {
			printEvent(ev)
			if ev.Kind != gql.IncrementalEventSet {
				continue
			}
			applied = applySet(applied, ev.Path, ev.Data)
			switch {
			case reflect.DeepEqual(ev.Path, []interface{}{"cards", 0, "title"}):
				signal(card0TitleDelivered)
			case reflect.DeepEqual(ev.Path, []interface{}{"cards", 0, "detail"}) && ev.Data == nil:
				signal(detail0Nulled)
			case reflect.DeepEqual(ev.Path, []interface{}{"cards"}) && ev.Data == nil:
				signal(cardsWithdrawn)
			}
		}
		fmt.Printf("final applied data: %s\n", mustJSON(applied))
	}()

	// --- Scripted readiness order with channel handshakes ---------------

	// Let card 0's title resolver enter, then release it so its patch lands.
	waitSignal(title0Entered, "title0 resolver entered")
	close(releaseTitle0)
	waitSignal(card0TitleDelivered, "card0 title delivered")
	fmt.Println("--> card 0 title is now visible; card 0 detail is still pending")

	// Cancel the nullable leaf detail[0]: only that detail becomes null.
	waitSignal(detail0Entered, "detail0 resolver entered")
	if !execution.Cancel([]interface{}{"cards", 0, "detail"}) {
		fatal("Cancel(cards/0/detail) returned false")
	}
	fmt.Println("--> Cancel(cards/0/detail) accepted")
	waitSignal(detail0Nulled, "detail0 null patch")
	if execution.Cancel([]interface{}{"cards", 0, "detail"}) {
		fatal("repeat Cancel(cards/0/detail) must return false")
	}

	// Cancel the pending non-null title[1]. In [Card!] every ancestor up to
	// the nullable cards field is non-null, so the whole cards subtree is
	// withdrawn (including the already-delivered card 0) and cards=null.
	waitSignal(title1Entered, "title1 resolver entered")
	if !execution.Cancel([]interface{}{"cards", 1, "title"}) {
		fatal("Cancel(cards/1/title) returned false")
	}
	fmt.Println("--> Cancel(cards/1/title) accepted; the [Card!] chain bubbles to cards")
	waitSignal(cardsWithdrawn, "cards null patch")

	// The independent top-level health field was never cancelled; release
	// its resolver and let it finish.
	waitSignal(healthEntered, "health resolver entered")
	close(releaseHealth)

	<-consumerDone
	fmt.Println("--> stream finished")
}

func printEvent(ev gql.IncrementalEvent) {
	errs := ""
	if len(ev.Errors) > 0 {
		parts := make([]string, 0, len(ev.Errors))
		for _, fe := range ev.Errors {
			parts = append(parts, fmt.Sprintf("%q@%v", fe.Message, fe.Path))
		}
		errs = " errors=[" + joinStrings(parts, "; ") + "]"
	}
	fmt.Printf("event seq=%d kind=%s path=%v data=%s%s\n",
		ev.Seq, ev.Kind, ev.Path, mustJSON(ev.Data), errs)
}

func applySet(root interface{}, path []interface{}, value interface{}) interface{} {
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
			if m[key] == nil {
				if _, ok := path[i+1].(int); ok {
					m[key] = []interface{}{}
				} else {
					m[key] = map[string]interface{}{}
				}
			}
			cur = m[key]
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
			if s[key] == nil {
				if _, ok := path[i+1].(int); ok {
					s[key] = []interface{}{}
				} else {
					s[key] = map[string]interface{}{}
				}
			}
			cur = s[key]
		}
	}
	return root
}

func signal(ch chan struct{}) {
	select {
	case ch <- struct{}{}:
	default:
	}
}

func waitSignal(ch <-chan struct{}, what string) {
	select {
	case <-ch:
	case <-time.After(20 * time.Second):
		fatal("timeout waiting for " + what)
	}
}

func fatal(msg string) {
	fmt.Fprintln(os.Stderr, "example error:", msg)
	os.Exit(1)
}

func mustJSON(v interface{}) string {
	b, err := json.Marshal(v)
	if err != nil {
		return fmt.Sprintf("<marshal error: %v>", err)
	}
	return string(b)
}

func joinStrings(parts []string, sep string) string {
	out := ""
	for i, p := range parts {
		if i > 0 {
			out += sep
		}
		out += p
	}
	return out
}
