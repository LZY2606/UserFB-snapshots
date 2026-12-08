package openaiclient

import (
	"encoding/json"
	"sort"
)

// sseReadBufSize is the scratch buffer passed to Response.Body.Read. The
// framer itself accumulates partial lines without any length cap, so very
// large single-line payloads (tens of KiB of tool arguments) are supported.
const sseReadBufSize = 16 << 10

// streamChunk is the decoded JSON object of one SSE "data" event.
//
// It mirrors StreamedChatResponsePayload but keeps the per-tool-call "index"
// carried on the wire: the exported ToolCall type intentionally has no
// Index field and its JSON shape is fixed. Only the fields the streaming
// aggregation needs are decoded, which keeps the hot path allocation-light.
type streamChunk struct {
	Choices []streamChoice `json:"choices,omitempty"`
	Usage   *Usage         `json:"usage,omitempty"`
}

type streamChoice struct {
	Delta        streamDelta  `json:"delta,omitempty"`
	FinishReason FinishReason `json:"finish_reason,omitempty"`
}

type streamDelta struct {
	Content          string            `json:"content,omitempty"`
	ReasoningContent string            `json:"reasoning_content,omitempty"`
	FunctionCall     *FunctionCall     `json:"function_call,omitempty"`
	ToolCalls        []*streamToolCall `json:"tool_calls,omitempty"`
}

// streamToolCall is one delta tool call. The embedded ToolCall keeps the
// exported JSON shape (id/type/function); Index is the stream's routing key.
type streamToolCall struct {
	Index int `json:"index"`
	ToolCall
}

// streamEvent is the item transported from the reader goroutine to the
// response combiner. Exactly one of chunk/err is set.
type streamEvent struct {
	chunk *streamChunk
	err   error
}

// sseLineSpan is the range of one data line's value inside the framer's
// joined-data buffer. Offsets (rather than byte slices) are used so that the
// per-line values stay valid even though the line-reading buffer is reused
// across reads while a block is still open.
type sseLineSpan struct {
	start int
	end   int
}

// sseBlockEmitter consumes one complete SSE event block. joined is the
// spec-mandated join of the block's data: values with '\n', and spans locates
// each individual data value within joined (used by the legacy one-JSON-per-
// line fallback). The buffers are owned by the framer and must not be retained
// after the emitter returns. Returning false asks the framer to stop.
type sseBlockEmitter func(joined []byte, spans []sseLineSpan) bool

// sseFramer is an incremental, allocation-conscious SSE framer.
//
// It is fed arbitrary-sized byte chunks (one byte at a time, large reads,
// random sizes all produce the same event sequence) and splits the stream
// into event blocks terminated by blank lines. Line endings LF, CRLF and CR
// are all accepted and may be mixed; a CR that arrives as the last buffered
// byte is held back so a CRLF split across reads is never read as two line
// breaks.
type sseFramer struct {
	// buf holds the unconsumed tail (a partial line) between feeds.
	buf []byte

	// joined is the reusable '\n'-joined data of the block currently being
	// built; every data line is copied into it as it is parsed.
	joined []byte

	// spans locates each data line's value inside joined.
	spans []sseLineSpan

	// hasData reports whether the current block saw at least one data line.
	hasData bool
}

func newSSEFramer() *sseFramer {
	return &sseFramer{}
}

// feed appends p and emits every complete block found. It returns false if
// the emitter asked to stop.
//
// The terminator search is incremental: at entry f.buf holds only the
// unconsumed partial line from the previous feed (compacted to the front), so
// the search resumes in the newly appended region with one byte of lookback
// for a CRLF split across reads. This stays linear in the total byte count
// even when a single line is tens of KiB and arrives one byte at a time.
func (f *sseFramer) feed(p []byte, emit sseBlockEmitter) bool {
	oldLen := len(f.buf)
	f.buf = append(f.buf, p...)

	lineStart := 0
	searchFrom := 0
	if oldLen > 0 {
		// Re-check the last buffered byte: it may be a CR held back as the
		// first half of a split CRLF.
		searchFrom = oldLen - 1
	}

	for {
		eolIdx, eolLen, complete := findLineEnd(f.buf, searchFrom)
		if !complete {
			break
		}
		line := f.buf[lineStart:eolIdx]
		if n := len(line); n > 0 && line[n-1] == '\r' {
			line = line[:n-1]
		}
		lineStart = eolIdx + eolLen
		searchFrom = lineStart

		if len(line) == 0 {
			// Blank line: the event block ends here.
			if f.hasData && !emit(f.joined, f.spans) {
				return false
			}
			f.resetBlock()
			continue
		}
		f.acceptDataLine(line)
	}

	// Compact the unconsumed partial line to the front so the backing array
	// and its capacity are reused across reads. When nothing was consumed in
	// this feed the whole buffer is already that partial line.
	if lineStart > 0 {
		tail := f.buf[lineStart:]
		copy(f.buf, tail)
		f.buf = f.buf[:len(tail)]
	}
	return true
}

// finish flushes a final line that had no trailing line break (or a trailing
// CR that was waiting for a possible LF) and emits the pending block. It must
// be called once when the reader reaches EOF.
func (f *sseFramer) finish(emit sseBlockEmitter) bool {
	if len(f.buf) > 0 {
		line := f.buf
		if line[len(line)-1] == '\r' {
			line = line[:len(line)-1]
		}
		if len(line) > 0 {
			f.acceptDataLine(line)
		}
		f.buf = nil
	}
	if f.hasData {
		return emit(f.joined, f.spans)
	}
	return true
}

func (f *sseFramer) resetBlock() {
	f.joined = f.joined[:0]
	f.spans = f.spans[:0]
	f.hasData = false
}

// acceptDataLine records one complete line that carries SSE data.
func (f *sseFramer) acceptDataLine(line []byte) {
	// SSE field lines are "data:value"; the field name is case-sensitive.
	if len(line) < 5 || line[0] != 'd' || line[1] != 'a' || line[2] != 't' || line[3] != 'a' || line[4] != ':' {
		return
	}
	value := line[5:]
	// Exactly one optional space after the colon is part of the framing.
	if len(value) > 0 && value[0] == ' ' {
		value = value[1:]
	}
	if f.hasData {
		f.joined = append(f.joined, '\n')
	}
	start := len(f.joined)
	f.joined = append(f.joined, value...)
	f.spans = append(f.spans, sseLineSpan{start: start, end: len(f.joined)})
	f.hasData = true
}

// findLineEnd locates the first line terminator at or after from in b.
//
// It returns the index of the terminator's first byte and its length (1 for
// LF or a bare CR, 2 for CRLF). complete is false when another byte is needed
// (no terminator yet, or a CR at the very end that might be the first half
// of a CRLF split across reads).
func findLineEnd(b []byte, from int) (eolIdx, eolLen int, complete bool) {
	for i := from; i < len(b); i++ {
		switch b[i] {
		case '\n':
			return i, 1, true
		case '\r':
			if i == len(b)-1 {
				return 0, 0, false
			}
			if b[i+1] == '\n' {
				return i, 2, true
			}
			return i, 1, true
		}
	}
	return 0, 0, false
}

// toolCallAccumulator merges streamed tool-call deltas by their wire index.
type toolCallAccumulator struct {
	calls map[int]*ToolCall
	// order records first-seen indices so iteration stays deterministic.
	order []int
}

func newToolCallAccumulator() *toolCallAccumulator {
	return &toolCallAccumulator{calls: make(map[int]*ToolCall)}
}

// apply merges one event's delta batch and returns the callback payload: the
// batch serialized as a JSON array in the exported ToolCall shape (without
// the wire-only index), preserving the historical StreamingFunc contract.
func (a *toolCallAccumulator) apply(delta []*streamToolCall) []byte {
	batch := make([]*ToolCall, 0, len(delta))
	for _, t := range delta {
		idx := t.Index
		tc := a.calls[idx]
		if tc == nil {
			tc = &ToolCall{}
			a.calls[idx] = tc
			a.order = append(a.order, idx)
		}
		// Fragments for the same index may repeat id/type/name (the gateway
		// re-sends the declaration together with argument pieces); these only
		// fill the fields and never start a new call.
		if t.ID != "" {
			tc.ID = t.ID
		}
		if t.Type != "" {
			tc.Type = t.Type
		}
		if t.Function.Name != "" {
			tc.Function.Name = t.Function.Name
		}
		if t.Function.Arguments != "" {
			tc.Function.Arguments += t.Function.Arguments
		}
		batch = append(batch, &t.ToolCall)
	}
	chunk, err := json.Marshal(batch)
	if err != nil {
		// ToolCall fields are all JSON-safe; this cannot fail in practice.
		return []byte("[]")
	}
	return chunk
}

// ordered returns the merged calls sorted by index ascending.
func (a *toolCallAccumulator) ordered() []ToolCall {
	if len(a.order) == 0 {
		return nil
	}
	indices := make([]int, len(a.order))
	copy(indices, a.order)
	sort.Ints(indices)
	out := make([]ToolCall, 0, len(indices))
	for _, idx := range indices {
		out = append(out, *a.calls[idx])
	}
	return out
}
