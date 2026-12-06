package layout

// Frame is one unfinished prefix level.
//
// Output is the candidate text contributed by this level while the prefix is
// pending. Fallback is the literal text this level prints when an unmatched
// ordinary key forces the whole pending prefix to be abandoned. Neither is part
// of Body until a transition commits.
type Frame struct {
	State    string `json:"state"`
	Output   string `json:"output"`
	Fallback string `json:"fallback"`
}

// Session is the cursor of the input machine. It is plain data so the browser
// can round-trip it through the local Go service on every key.
type Session struct {
	Stack []Frame `json:"stack"`
	Body  string  `json:"body"`
	Layer string  `json:"layer"`
}

// NewSession returns a session at the root state on the base layer.
func NewSession() Session {
	return Session{Stack: nil, Body: "", Layer: LayerBase}
}

// CurrentState returns the active state id: the top of the prefix stack, or the
// root state when no prefix is pending.
func (s Session) CurrentState(l *Layout) string {
	if n := len(s.Stack); n > 0 {
		return s.Stack[n-1].State
	}
	return l.RootState
}

// Pending returns the uncommitted candidate preview built up by the prefix
// levels. It is never part of Body until a transition commits.
func (s Session) Pending() string {
	out := ""
	for _, f := range s.Stack {
		out += f.Output
	}
	return out
}

// PendingFallback returns the literal text for the whole pending prefix: the
// concatenation of the fallback text of every open prefix level. It is what an
// unmatched ordinary key prints before the key is replayed at the root.
func (s Session) PendingFallback() string {
	out := ""
	for _, f := range s.Stack {
		out += f.Fallback
	}
	return out
}

// Op is one abstract interaction from materials/cases.json, or the equivalent
// action in the browser editor.
type Op struct {
	Kind  string `json:"op"`
	Key   string `json:"key,omitempty"`
	Layer string `json:"layer,omitempty"`
}

// Step is the observable result of applying one Op.
type Step struct {
	State    string  `json:"state"`
	Body     string  `json:"body"`
	Pending  string  `json:"pending"`
	Output   string  `json:"output"`             // text committed by this step
	Fallback string  `json:"fallback,omitempty"` // fallback text used, if any
	Session  Session `json:"session"`
	Error    string  `json:"error,omitempty"`
}

func layerOr(defaultLayer, layer string) string {
	if layer == "" {
		return defaultLayer
	}
	return layer
}

func isPrefixState(l *Layout, id string) bool {
	s := l.State(id)
	return s != nil && s.Kind == KindPrefix
}

// markFor returns the text a dead key contributes to the pending preview: the
// prefix state's own fallback mark, falling back to the physical key text.
func markFor(l *Layout, target *State, key *Key, layer string) string {
	if target != nil && target.Fallback != "" {
		return target.Fallback
	}
	return KeyText(key, layer)
}

// enterPrefix builds a frame for an edge that enters a prefix state.
func enterPrefix(l *Layout, e *Edge, key *Key, layer string) Frame {
	mark := e.Output
	if mark == "" {
		mark = markFor(l, l.State(e.To), key, layer)
	}
	fallback := mark
	if st := l.State(e.To); st != nil && st.Fallback != "" {
		fallback = st.Fallback
	}
	return Frame{State: e.To, Output: mark, Fallback: fallback}
}

// rootPress evaluates a key while at the root state. It returns committed text
// and the prefix frame the key opens, if any. An ordinary key without an
// explicit root edge prints its literal text on the active layer.
func rootPress(l *Layout, key *Key, layer string) (string, *Frame) {
	root := l.Root()
	if root == nil {
		return KeyText(key, layer), nil
	}
	if e := root.Edge(key.ID, layer); e != nil {
		if isPrefixState(l, e.To) {
			f := enterPrefix(l, e, key, layer)
			return "", &f
		}
		return e.Output, nil
	}
	return KeyText(key, layer), nil
}

// Apply advances a session by one op. The input session is not mutated; the
// returned session is a copy safe to persist.
func Apply(l *Layout, in Session, op Op) (Session, Step, error) {
	s := in
	if s.Layer == "" {
		s.Layer = LayerBase
	}
	if s.Stack != nil {
		s.Stack = append([]Frame(nil), s.Stack...)
	}
	if op.Layer != "" && (op.Layer != LayerBase && op.Layer != LayerShift) {
		return in, Step{}, errUnknownLayer(op.Layer)
	}

	step := Step{}
	switch op.Kind {
	case "press":
		key := l.Key(op.Key)
		if key == nil {
			return in, Step{}, errUnknownKey(op.Key)
		}
		layer := layerOr(s.Layer, op.Layer)
		if len(s.Stack) == 0 {
			out, frame := rootPress(l, key, layer)
			s.Body += out
			s.Stack = nil
			if frame != nil {
				s.Stack = []Frame{*frame}
			}
			step.Output = out
		} else {
			f := s.Stack[len(s.Stack)-1]
			state := l.State(f.State)
			if state == nil {
				return in, Step{}, errUnknownState(f.State)
			}
			e := state.Edge(key.ID, layer)
			switch {
			case e == nil:
				// Unmatched ordinary key: print the fallback text of the
				// current pending prefix, then process the key from the root.
				fb := s.PendingFallback()
				s.Stack = nil
				out, frame := rootPress(l, key, layer)
				committed := fb + out
				s.Body += committed
				s.Stack = nil
				if frame != nil {
					s.Stack = []Frame{*frame}
				}
				step.Output = committed
				step.Fallback = fb
			case isPrefixState(l, e.To):
				// Target is a prefix state: continue the prefix. The edge's text
				// (or the target's own fallback mark) is this level's pending
				// candidate and is never written to the committed body.
				s.Stack = append(s.Stack, enterPrefix(l, e, key, layer))
				step.Output = ""
			default:
				// Target is the root state: commit the composed string and clear
				// the pending prefix levels.
				s.Body += e.Output
				s.Stack = nil
				step.Output = e.Output
			}
		}

	case "backspace":
		// Retreat one prefix level. Committed body is never edited here.
		if len(s.Stack) > 0 {
			s.Stack = s.Stack[:len(s.Stack)-1]
		}
		step.Output = ""

	case "escape":
		// Drop the pending prefix. No fallback text is emitted.
		s.Stack = nil
		step.Output = ""

	case "switch-layer":
		// Switching to a different layout layer cancels the prefix without
		// printing fallback. Selecting the layer already active is a no-op.
		target := layerOr(s.Layer, op.Layer)
		if target != s.Layer {
			s.Stack = nil
		}
		s.Layer = target
		step.Output = ""

	default:
		return in, Step{}, errUnknownOp(op.Kind)
	}

	step.State = s.CurrentState(l)
	step.Body = s.Body
	step.Pending = s.Pending()
	step.Session = s
	return s, step, nil
}

// RunOps applies a sequence of ops starting from a session.
func RunOps(l *Layout, s Session, ops []Op) (Session, []Step, error) {
	steps := make([]Step, 0, len(ops))
	for _, op := range ops {
		var step Step
		var err error
		s, step, err = Apply(l, s, op)
		if err != nil {
			return s, steps, err
		}
		steps = append(steps, step)
	}
	return s, steps, nil
}

type opError string

func (e opError) Error() string { return string(e) }

func errUnknownKey(key string) error  { return opError("unknown key: " + key) }
func errUnknownLayer(l string) error  { return opError("unknown layer: " + l) }
func errUnknownOp(op string) error    { return opError("unknown op: " + op) }
func errUnknownState(id string) error { return opError("unknown state: " + id) }

// Preview describes what the editor shows while a prefix is unfinished.
type Preview struct {
	Pending    string   `json:"pending"`
	Fallback   string   `json:"fallback"`
	State      string   `json:"state"`
	Candidates []string `json:"candidates"`
	Depth      int      `json:"depth"`
	StatePath  []string `json:"statePath"`
}

// BuildPreview returns the candidate preview for a session. When no prefix is
// pending it reports an empty preview.
func BuildPreview(l *Layout, s Session) Preview {
	p := Preview{State: s.CurrentState(l), Depth: len(s.Stack), StatePath: []string{}, Candidates: []string{}}
	if len(s.Stack) == 0 {
		return p
	}
	p.Pending = s.Pending()
	p.Fallback = s.PendingFallback()
	for _, f := range s.Stack {
		p.StatePath = append(p.StatePath, f.State)
	}
	cur := l.State(s.CurrentState(l))
	if cur == nil {
		return p
	}
	seen := map[string]bool{}
	for _, e := range cur.Edges {
		if isPrefixState(l, e.To) {
			// A continuing prefix is a valid next step, but not a commit.
			continue
		}
		if e.Output == "" {
			continue
		}
		if !seen[e.Output] {
			seen[e.Output] = true
			p.Candidates = append(p.Candidates, e.Output)
		}
	}
	return p
}
