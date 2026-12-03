package i18n

import (
	"errors"
	"fmt"
	"regexp"
	"strings"
	texttemplate "text/template"

	"github.com/nicksnyder/go-i18n/v2/i18n/template"
	"github.com/nicksnyder/go-i18n/v2/internal/plural"
	"golang.org/x/text/language"
)

// DefaultMessageRefDepth is the default maximum number of nested
// {{msg "id" data [count]}} reference calls in a single Localize invocation.
const DefaultMessageRefDepth = 32

// ErrMessageRefsParserUnsupported is wrapped by
// *MessageRefParserUnsupportedError when message references are explicitly
// enabled with a TemplateParser that cannot host the built-in msg function.
var ErrMessageRefsParserUnsupported = errors.New("i18n: configured template.Parser does not support the built-in {{msg}} message reference")

// MessageRefFrame describes one message in a message-reference call chain.
// Frames are ordered from the root Localize message (Depth 0) to the deepest
// referenced message along the failing path.
type MessageRefFrame struct {
	// MessageID is the id of the message at this frame.
	MessageID string

	// Tag is the language actually selected for the frame's template, including
	// the bundle's default-language fallback. It is never guessed from the
	// language of the outer message.
	Tag language.Tag

	// Position is the text/template call location of the {{msg ...}} action
	// that produced this frame, in "line:column" form relative to the calling
	// template source. It is empty for the root frame.
	Position string

	// Depth is the number of reference edges from the root message; the root
	// frame has Depth 0.
	Depth int
}

// Key identifies a frame for cycle detection: the message id together with
// the language that was actually selected for it.
func (f MessageRefFrame) Key() string {
	return f.MessageID + "@" + f.Tag.String()
}

func (f MessageRefFrame) String() string {
	pos := f.Position
	if pos == "" {
		pos = "-"
	}
	return fmt.Sprintf("#%d %q (lang=%q, call@%s)", f.Depth, f.MessageID, f.Tag, pos)
}

// MessageRefChainError is returned when a {{msg}} reference chain fails.
// Chain contains every frame along the failing call path (root first).
// Cause preserves the innermost error — a *MessageNotFoundErr, an
// *invalidPluralCountErr, a text/template execution/parse error, a
// *MessageRefCycleError or a *MessageRefDepthLimitError — so callers can use
// errors.As and errors.Is to identify the root cause.
type MessageRefChainError struct {
	// Chain is the complete reference chain from the root message to the
	// frame where the failure occurred.
	Chain []MessageRefFrame

	// Cause is the error that terminated the chain. It may itself wrap
	// additional errors (for example a text/template ExecError).
	Cause error
}

func (e *MessageRefChainError) Error() string {
	var b strings.Builder
	b.WriteString("message reference chain failed:")
	for _, f := range e.Chain {
		b.WriteString("\n  ")
		b.WriteString(f.String())
	}
	if e.Cause != nil {
		b.WriteString("\ncaused by: ")
		b.WriteString(e.Cause.Error())
	}
	return b.String()
}

// Unwrap returns the innermost cause so errors.As/errors.Is traverse the chain.
func (e *MessageRefChainError) Unwrap() error {
	return e.Cause
}

// MessageRefCycleError indicates that the current reference chain revisited a
// message id in the same actually-selected language.
type MessageRefCycleError struct {
	// MessageID is the id of the repeated message.
	MessageID string

	// Tag is the actually-selected language of the repeated message.
	Tag language.Tag
}

func (e *MessageRefCycleError) Error() string {
	return fmt.Sprintf(
		"message reference cycle detected: message %q in language %q already appears in the current reference chain (cycles are detected by message id and actual language)",
		e.MessageID, e.Tag)
}

// MessageRefDepthLimitError indicates that a reference chain exceeded the
// configured maximum depth.
type MessageRefDepthLimitError struct {
	// MaxDepth is the configured maximum number of reference edges.
	MaxDepth int

	// Depth is the depth that was rejected.
	Depth int
}

func (e *MessageRefDepthLimitError) Error() string {
	return fmt.Sprintf("message reference depth %d exceeds the configured maximum depth %d", e.Depth, e.MaxDepth)
}

// MessageRefParserUnsupportedError is returned when message references are
// explicitly enabled for a Localize call whose TemplateParser is not the
// built-in template.TextParser. The template.Parser interface has no way to
// inject the per-invocation msg function, so the Localizer refuses to proceed
// rather than silently using another template engine.
type MessageRefParserUnsupportedError struct {
	// Parser is the user-configured parser that cannot host msg.
	Parser template.Parser
}

func (e *MessageRefParserUnsupportedError) Error() string {
	return fmt.Sprintf("%s: parser of type %T cannot provide the built-in msg function; use *github.com/nicksnyder/go-i18n/v2/i18n/template.TextParser or leave TemplateParser unset",
		ErrMessageRefsParserUnsupported, e.Parser)
}

// Unwrap makes errors.Is(err, ErrMessageRefsParserUnsupported) succeed.
func (e *MessageRefParserUnsupportedError) Unwrap() error {
	return ErrMessageRefsParserUnsupported
}

// messageRefSession holds the per-Localize-invocation reference state.
// A new session is created by every LocalizeWithTag call, so concurrent
// Localize calls never share a reference stack. All methods run
// synchronously on the calling goroutine because text/template executes
// actions synchronously.
type messageRefSession struct {
	l        *Localizer
	maxDepth int

	// stack is the active call chain. It always contains the root frame for
	// the duration of the root template execution and one frame per active
	// {{msg}} invocation. Frames are pushed and popped with defer, so sibling
	// branches (diamond references) do not see each other's frames.
	stack []MessageRefFrame

	// parser is the built-in text/template parser configured with the
	// session-bound msg closure and the caller's custom functions. It is used
	// to execute the root and every referenced message template.
	parser *template.TextParser
}

func newMessageRefSession(l *Localizer, maxDepth int) *messageRefSession {
	if maxDepth <= 0 {
		maxDepth = DefaultMessageRefDepth
	}
	return &messageRefSession{
		l:        l,
		maxDepth: maxDepth,
	}
}

// newTextParser builds the text/template parser used by a reference-enabled
// invocation. It merges the caller's custom functions (from Funcs or from a
// user-supplied *template.TextParser) with the session-bound built-in msg
// function. It returns nil when lc.TemplateParser is a parser other than
// *template.TextParser, in which case the caller decides whether to report
// the unsupported configuration or preserve legacy behavior.
func (s *messageRefSession) newTextParser(lc *LocalizeConfig) *template.TextParser {
	tp := &template.TextParser{}
	switch {
	case lc.TemplateParser != nil:
		userTextParser, ok := lc.TemplateParser.(*template.TextParser)
		if !ok {
			return nil
		}
		tp.LeftDelim = userTextParser.LeftDelim
		tp.RightDelim = userTextParser.RightDelim
		tp.Option = userTextParser.Option
		if userTextParser.Funcs != nil {
			tp.Funcs = make(texttemplate.FuncMap, len(userTextParser.Funcs)+1)
			for name, fn := range userTextParser.Funcs {
				tp.Funcs[name] = fn
			}
		}
	case lc.Funcs != nil:
		tp.Funcs = make(texttemplate.FuncMap, len(lc.Funcs)+1)
		for name, fn := range lc.Funcs {
			tp.Funcs[name] = fn
		}
	}
	if tp.Funcs == nil {
		tp.Funcs = texttemplate.FuncMap{}
	}
	// The built-in reference call is provided by the session closure so the
	// call chain stays scoped to this Localize invocation.
	tp.Funcs["msg"] = s.msg
	return tp
}

// msg is the built-in {{msg "id" .Data [.Count]}} template function.
// The second argument is the referenced message's own TemplateData and the
// optional third argument is its own PluralCount; neither is inherited from
// the enclosing message. A one-argument call {{msg "id"}} is equivalent to
// passing nil data and no plural count.
func (s *messageRefSession) msg(messageID string, args ...interface{}) (string, error) {
	var data interface{}
	var pluralCount interface{}
	switch {
	case len(args) == 0:
		// No TemplateData and no PluralCount.
	case len(args) == 1:
		data = args[0]
	default:
		data = args[0]
		pluralCount = args[1]
		if len(args) > 2 {
			return "", fmt.Errorf("msg %q accepts at most three arguments (message id, template data, optional plural count); got %d", messageID, len(args)+1)
		}
	}
	return s.invoke(messageID, data, pluralCount)
}

// invoke resolves and executes one referenced message within the session.
func (s *messageRefSession) invoke(messageID string, data interface{}, pluralCount interface{}) (string, error) {
	frame := MessageRefFrame{
		MessageID: messageID,
		Depth:     len(s.stack),
	}

	if frame.Depth > s.maxDepth {
		return "", s.failChain(frame, &MessageRefDepthLimitError{
			MaxDepth: s.maxDepth,
			Depth:    frame.Depth,
		})
	}

	// Resolution uses the same Localizer language preferences as the root
	// call and applies the same per-message fallback-to-default-language
	// rules as LocalizeWithTag. There is no DefaultMessage for references.
	tag, mt, lookupErr := s.l.getMessageTemplate(messageID, nil)
	frame.Tag = tag

	if mt == nil {
		cause := error(lookupErr)
		if cause == nil {
			cause = &MessageNotFoundErr{Tag: tag, MessageID: messageID}
		}
		return "", s.failChain(frame, cause)
	}

	// Build the child's plural operands from its own count. The plural form is
	// selected with the tag actually resolved above (which may be the bundle
	// default language after fallback), never with the outer message's tag.
	var operands *plural.Operands
	childData := data
	if pluralCount != nil {
		ops, err := plural.NewOperands(pluralCount)
		if err != nil {
			return "", s.failChain(frame, &invalidPluralCountErr{
				messageID:   messageID,
				pluralCount: pluralCount,
				err:         err,
			})
		}
		operands = ops
		if childData == nil {
			// Mirror LocalizeWithTag: a plural count with no explicit data
			// gets the conventional PluralCount data field.
			childData = map[string]interface{}{
				"PluralCount": pluralCount,
			}
		}
	}

	// Cycle detection is keyed by message id plus the actually selected
	// language and only considers active ancestors (the current stack).
	if s.hasCycle(frame.MessageID, frame.Tag) {
		return "", s.failChain(frame, &MessageRefCycleError{
			MessageID: messageID,
			Tag:       frame.Tag,
		})
	}

	s.stack = append(s.stack, frame)
	defer func() {
		s.stack = s.stack[:len(s.stack)-1]
	}()

	pluralForm := s.l.pluralForm(tag, operands)
	out, execErr := mt.execute(pluralForm, childData, s.parser)
	if execErr != nil && pluralForm != plural.Other {
		// Same best-effort Other-plural fallback as the top-level Localize path.
		if otherOut, otherErr := mt.execute(plural.Other, childData, s.parser); otherErr == nil {
			out = otherOut
			execErr = nil
		}
	}

	if execErr != nil {
		// A deeper reference failure already carries the full chain snapshot;
		// this boundary's ExecError location is the {{msg}} call that produced
		// the immediate child frame, so annotate that frame's position.
		if chain := messageRefChainFromError(execErr); chain != nil {
			if pos := templateCallPosition(execErr); pos != "" && frame.Depth+1 < len(chain.Chain) {
				chain.Chain[frame.Depth+1].Position = pos
			}
			return "", chain
		}
		// The current frame is already on the stack, so snapshot the active
		// stack rather than appending the frame a second time.
		return "", s.chainFromActiveStack(execErr)
	}

	return out, nil
}

func (s *messageRefSession) hasCycle(messageID string, tag language.Tag) bool {
	for _, f := range s.stack {
		if f.MessageID == messageID && f.Tag == tag {
			return true
		}
	}
	return false
}

// failChain snapshots the active stack plus a frame that has NOT been pushed
// yet (used for depth, resolution, plural-count and cycle failures) and wraps
// cause in a MessageRefChainError.
func (s *messageRefSession) failChain(frame MessageRefFrame, cause error) *MessageRefChainError {
	chain := s.chainFromActiveStack(cause)
	chain.Chain = append(chain.Chain, frame)
	return chain
}

// chainFromActiveStack copies the current call stack (which includes every
// active frame, including the frame whose execution just failed) and wraps
// cause in a MessageRefChainError.
func (s *messageRefSession) chainFromActiveStack(cause error) *MessageRefChainError {
	chain := &MessageRefChainError{Cause: cause}
	chain.Chain = append(make([]MessageRefFrame, 0, len(s.stack)), s.stack...)
	return chain
}

// messageRefChainFromError returns the MessageRefChainError nested inside err,
// or nil if err does not carry a reference chain.
func messageRefChainFromError(err error) *MessageRefChainError {
	var chain *MessageRefChainError
	if err != nil && errors.As(err, &chain) {
		return chain
	}
	return nil
}

// finalizeRootMessageRefChain makes sure the chain starts with the authoritative
// root frame and records the root template's {{msg}} call position on the
// first referenced frame.
func finalizeRootMessageRefChain(chain *MessageRefChainError, root MessageRefFrame, rootExecErr error) {
	if len(chain.Chain) == 0 {
		chain.Chain = []MessageRefFrame{root}
	} else {
		chain.Chain[0] = root
	}
	if pos := templateCallPosition(rootExecErr); pos != "" && len(chain.Chain) > 1 {
		chain.Chain[1].Position = pos
	}
}

// templateExecPositionRe extracts the "line:column" prefix that text/template
// includes in an ExecError, e.g. `template: :2:14: executing "" at ...`.
var templateExecPositionRe = regexp.MustCompile(`:(\d+):(\d+): executing `)

// templateCallPosition returns the "line:column" call location encoded in a
// text/template ExecError, or "" if err is not an ExecError or the location
// cannot be parsed.
func templateCallPosition(err error) string {
	var execErr texttemplate.ExecError
	if !errors.As(err, &execErr) {
		return ""
	}
	match := templateExecPositionRe.FindStringSubmatch(execErr.Error())
	if match == nil {
		return ""
	}
	return match[1] + ":" + match[2]
}
