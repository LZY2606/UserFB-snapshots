package parsers

import (
	"context"
	"log/slog"
	"strings"
	"unicode"

	"github.com/ollama/ollama/api"
	"github.com/ollama/ollama/logutil"
)

type qwen35ParserState int

const (
	qwen35ParserStateCollectingThinking qwen35ParserState = iota
	qwen35ParserStateThinkingDoneEatingWhitespace
	qwen35ParserStateCollectingContent
	// qwen35ParserStateWithholdingThinkingWhitespace accumulates a trailing
	// run of thinking whitespace that may be trimmed when the think close
	// tag arrives. The run is tracked incrementally so large blank stretches
	// stay linear across 1-6 byte chunks.
	qwen35ParserStateWithholdingThinkingWhitespace
)

const (
	qwen35ThinkingOpenTag  = "<think>"
	qwen35ThinkingCloseTag = "</think>"
	qwen35ToolCallOpenTag  = "<tool_call>"
)

// Qwen35Parser handles qwen3.5 reasoning extraction and delegates post-thinking
// content (including XML tool calls) to Qwen3CoderParser.
type Qwen35Parser struct {
	toolParser Qwen3CoderParser

	state  qwen35ParserState
	buffer strings.Builder
	// Some checkpoints may emit an explicit leading <think> even when the
	// prompt already opened thinking. Strip at most one such tag.
	allowLeadingThinkOpenTag bool
	trimLeadingThinkingSpace bool
	// closedThinkPrefill continues every final assistant turn as content: its
	// renderer closes the think block even when the turn has no content.
	closedThinkPrefill bool
	// thinkWSKnown is the number of leading bytes of buffer known to be
	// whitespace while in qwen35ParserStateWithholdingThinkingWhitespace.
	thinkWSKnown int
}

func (p *Qwen35Parser) HasToolSupport() bool {
	return true
}

func (p *Qwen35Parser) HasThinkingSupport() bool {
	return true
}

func (p *Qwen35Parser) ThinkingClose() []string {
	if p.state == qwen35ParserStateCollectingThinking ||
		p.state == qwen35ParserStateWithholdingThinkingWhitespace {
		return []string{qwen35ThinkingCloseTag}
	}
	return nil
}

func (p *Qwen35Parser) PreservedTokens() []string {
	return []string{
		qwen35ThinkingOpenTag,
		qwen35ThinkingCloseTag,
		toolOpenTag,
		toolCloseTag,
	}
}

func (p *Qwen35Parser) Init(tools []api.Tool, lastMessage *api.Message, thinkValue *api.ThinkValue) []api.Tool {
	p.buffer.Reset()
	p.thinkWSKnown = 0
	p.toolParser = Qwen3CoderParser{}
	p.toolParser.Init(tools, nil, nil)

	thinkingEnabled := thinkValue != nil && thinkValue.Bool()
	if thinkValue == nil {
		thinkingEnabled = true
	}

	assistantPrefill := lastMessage != nil && lastMessage.Role == "assistant" && (lastMessage.Content != "" || p.closedThinkPrefill)
	if thinkingEnabled && !assistantPrefill {
		p.state = qwen35ParserStateCollectingThinking
		p.allowLeadingThinkOpenTag = true
		p.trimLeadingThinkingSpace = false
	} else {
		p.state = qwen35ParserStateCollectingContent
		p.allowLeadingThinkOpenTag = false
		p.trimLeadingThinkingSpace = false
	}

	return tools
}

type qwen35Event interface {
	isQwen35Event()
}

type qwen35EventContent struct {
	content string
}

func (qwen35EventContent) isQwen35Event() {}

type qwen35EventThinkingContent struct {
	content string
}

func (qwen35EventThinkingContent) isQwen35Event() {}

func (p *Qwen35Parser) Add(s string, done bool) (content string, thinking string, calls []api.ToolCall, err error) {
	p.buffer.WriteString(s)
	events := p.parseEvents()

	var contentSb strings.Builder
	var thinkingSb strings.Builder
	for _, event := range events {
		switch event := event.(type) {
		case qwen35EventContent:
			// Feed the shared coder parser as ordinary chunks; its own Add
			// call returns a tool call in the very call where </tool_call>
			// arrives. The stream-end drain is issued once below.
			parsedContent, _, parsedCalls, err := p.toolParser.Add(event.content, false)
			if err != nil {
				slog.Warn("qwen3.5 tool call parsing failed", "error", err)
				return "", "", nil, err
			}
			contentSb.WriteString(parsedContent)
			calls = append(calls, parsedCalls...)
		case qwen35EventThinkingContent:
			thinkingSb.WriteString(event.content)
		}
	}

	if done {
		// The runner closes the stream with a final empty, done=true call.
		// Ensure the coder parser receives its drain: without it, a tool call
		// cut off before </tool_call> (or a fragment still held back) would
		// vanish from the streamed result while the one-shot parse keeps it as
		// content.
		parsedContent, _, parsedCalls, err := p.toolParser.Add("", true)
		if err != nil {
			slog.Warn("qwen3.5 tool call parsing failed", "error", err)
			return "", "", nil, err
		}
		contentSb.WriteString(parsedContent)
		calls = append(calls, parsedCalls...)
	}

	return contentSb.String(), thinkingSb.String(), calls, nil
}

func (p *Qwen35Parser) parseEvents() []qwen35Event {
	var all []qwen35Event

	keepLooping := true
	for keepLooping {
		var events []qwen35Event
		events, keepLooping = p.eat()
		if len(events) > 0 {
			all = append(all, events...)
		}
	}

	if len(all) > 0 {
		slog.Log(context.TODO(), logutil.LevelTrace, "qwen3.5 events parsed", "events", all, "state", p.state, "buffer", p.buffer.String())
	}

	return all
}

func (p *Qwen35Parser) eatLeadingWhitespaceAndTransitionTo(nextState qwen35ParserState) ([]qwen35Event, bool) {
	trimmed := strings.TrimLeftFunc(p.buffer.String(), unicode.IsSpace)
	p.buffer.Reset()
	if trimmed == "" {
		return nil, false
	}
	p.state = nextState
	p.buffer.WriteString(trimmed)
	return nil, true
}

// maybeConsumeLeadingThinkOpenTag handles a single optional leading <think> tag.
// Returns (handled, shouldContinueParsingNow).
func (p *Qwen35Parser) maybeConsumeLeadingThinkOpenTag(acc string) (bool, bool) {
	if !p.allowLeadingThinkOpenTag {
		return false, false
	}

	trimmed := strings.TrimLeftFunc(acc, unicode.IsSpace)
	if strings.HasPrefix(trimmed, qwen35ThinkingOpenTag) {
		after := strings.TrimPrefix(trimmed, qwen35ThinkingOpenTag)
		after = strings.TrimLeftFunc(after, unicode.IsSpace)
		p.buffer.Reset()
		p.buffer.WriteString(after)
		p.allowLeadingThinkOpenTag = false
		p.trimLeadingThinkingSpace = after == ""
		if after == "" {
			return true, false
		}
		return true, true
	}

	if strings.HasPrefix(qwen35ThinkingOpenTag, trimmed) {
		return true, false
	}

	p.allowLeadingThinkOpenTag = false
	return false, false
}

func (p *Qwen35Parser) eat() ([]qwen35Event, bool) {
	var events []qwen35Event

	switch p.state {
	case qwen35ParserStateCollectingThinking:
		return p.eatCollectingThinking()
	case qwen35ParserStateWithholdingThinkingWhitespace:
		return p.eatWithholdingThinkingWhitespace()
	case qwen35ParserStateThinkingDoneEatingWhitespace:
		return p.eatLeadingWhitespaceAndTransitionTo(qwen35ParserStateCollectingContent)
	case qwen35ParserStateCollectingContent:
		if p.buffer.Len() == 0 {
			return events, false
		}

		content := p.buffer.String()
		p.buffer.Reset()
		if len(content) > 0 {
			events = append(events, qwen35EventContent{content: content})
		}
		return events, false

	default:
		slog.Warn("qwen3.5 parser entered unknown state; resetting to content mode", "state", p.state)
		p.state = qwen35ParserStateCollectingContent
		return events, false
	}
}

// eatCollectingThinking advances the thinking phase. Complete marker tags are
// always acted on before suffix-overlap withholding: a partial marker at the
// end of a chunk must not cause an earlier complete tag to be emitted as
// thinking (which previously swallowed whole tool calls under 1-6 byte
// chunking).
func (p *Qwen35Parser) eatCollectingThinking() ([]qwen35Event, bool) {
	var events []qwen35Event
	acc := p.buffer.String()

	if handled, continueNow := p.maybeConsumeLeadingThinkOpenTag(acc); handled {
		return events, continueNow
	}
	if p.trimLeadingThinkingSpace {
		acc = strings.TrimLeftFunc(acc, unicode.IsSpace)
		p.buffer.Reset()
		p.buffer.WriteString(acc)
		if acc == "" {
			return events, false
		}
		p.trimLeadingThinkingSpace = false
	}

	if idx := strings.Index(acc, qwen35ThinkingCloseTag); idx >= 0 {
		thinking := strings.TrimRightFunc(acc[:idx], unicode.IsSpace)
		remaining := strings.TrimLeftFunc(acc[idx+len(qwen35ThinkingCloseTag):], unicode.IsSpace)
		p.buffer.Reset()
		p.buffer.WriteString(remaining)
		p.thinkWSKnown = 0
		if len(thinking) > 0 {
			events = append(events, qwen35EventThinkingContent{content: thinking})
		}
		if remaining == "" {
			p.state = qwen35ParserStateThinkingDoneEatingWhitespace
		} else {
			p.state = qwen35ParserStateCollectingContent
		}
		return events, true
	}

	if idx := strings.Index(acc, qwen35ToolCallOpenTag); idx >= 0 {
		// qwen3.5:9b model forgets sometimes to use </think> tag before the
		// <tool_call> block starts. End the think block implicitly and rewrite
		// the buffer into the normal tag sequence so the shared coder parser
		// handles the call.
		thinking := strings.TrimRightFunc(acc[:idx], unicode.IsSpace)
		tooling := strings.TrimLeftFunc(acc[idx+len(qwen35ToolCallOpenTag):], unicode.IsSpace)
		p.buffer.Reset()
		p.buffer.WriteString(thinking + qwen35ThinkingCloseTag + qwen35ToolCallOpenTag + tooling)
		p.thinkWSKnown = 0
		return events, true
	}

	// No complete marker: withhold a suffix that is a prefix of a marker,
	// together with the whitespace run immediately before it.
	if overlapLen := max(overlap(acc, qwen35ThinkingCloseTag), overlap(acc, qwen35ToolCallOpenTag)); overlapLen > 0 {
		beforePartialTag := acc[:len(acc)-overlapLen]
		trailingWsLen := trailingWhitespaceLen(beforePartialTag)
		ambiguousStart := len(beforePartialTag) - trailingWsLen

		unambiguous := acc[:ambiguousStart]
		ambiguous := acc[ambiguousStart:]
		p.buffer.Reset()
		p.buffer.WriteString(ambiguous)
		p.thinkWSKnown = 0
		if len(unambiguous) > 0 {
			events = append(events, qwen35EventThinkingContent{content: unambiguous})
		}
		return events, false
	}

	// Ordinary thinking text. Withhold trailing whitespace in case a marker
	// follows; a buffer that is entirely whitespace moves to the incremental
	// state so a multi-KB blank stretch is scanned only for new bytes.
	wsLen := trailingWhitespaceLen(acc)
	if wsLen == len(acc) && len(acc) > 0 {
		p.thinkWSKnown = len(acc)
		p.state = qwen35ParserStateWithholdingThinkingWhitespace
		return events, false
	}
	ambiguousStart := len(acc) - wsLen
	unambiguous := acc[:ambiguousStart]
	ambiguous := acc[ambiguousStart:]
	p.buffer.Reset()
	p.buffer.WriteString(ambiguous)
	if len(unambiguous) > 0 {
		events = append(events, qwen35EventThinkingContent{content: unambiguous})
	}
	return events, false
}

// eatWithholdingThinkingWhitespace consumes newly appended bytes of a
// whitespace-only thinking run without rescanning the run already held.
func (p *Qwen35Parser) eatWithholdingThinkingWhitespace() ([]qwen35Event, bool) {
	var events []qwen35Event
	acc := p.buffer.String()
	if len(acc) <= p.thinkWSKnown {
		return events, false
	}
	if isAllWhitespace(acc[p.thinkWSKnown:]) {
		p.thinkWSKnown = len(acc)
		return events, false
	}
	// A non-whitespace byte arrived: the held run is ordinary thinking text
	// (or sits next to a marker); reprocess the whole buffer once.
	p.thinkWSKnown = 0
	p.state = qwen35ParserStateCollectingThinking
	return events, true
}
