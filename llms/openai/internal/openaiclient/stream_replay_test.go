package openaiclient

import (
	"context"
	"fmt"
	"io"
	"math/rand"
	"net/http"
	"os"
	"path/filepath"
	"runtime"
	"testing"
)

// chunkedBody hands out the captured stream in pieces of the given sizes,
// the way a proxy or a slow network would.
type chunkedBody struct {
	data []byte
	next func() int
}

func (b *chunkedBody) Read(p []byte) (int, error) {
	if len(b.data) == 0 {
		return 0, io.EOF
	}
	n := min(b.next(), len(p), len(b.data))
	copy(p, b.data[:n])
	b.data = b.data[n:]
	return n, nil
}

type replayResult struct {
	calls     int
	content   int
	reasoning int
	tools     int
	finish    FinishReason
	err       error
}

func replay(data []byte, next func() int) replayResult {
	var res replayResult
	req := &ChatRequest{StreamingFunc: func(_ context.Context, _ []byte) error {
		res.calls++
		return nil
	}}
	resp, err := parseStreamingChatResponse(context.Background(),
		&http.Response{StatusCode: http.StatusOK, Body: io.NopCloser(&chunkedBody{data: data, next: next})}, req)
	res.err = err
	if resp != nil && len(resp.Choices) > 0 {
		m := resp.Choices[0].Message
		res.content, res.reasoning, res.tools = len(m.Content), len(m.ReasoningContent), len(m.ToolCalls)
		res.finish = resp.Choices[0].FinishReason
	}
	return res
}

// TestStreamReplay replays captured streams from testdata/replay with
// different read sizes and reports what the client reconstructs, plus the
// number of heap allocations per input byte.
func TestStreamReplay(t *testing.T) {
	files, _ := filepath.Glob("testdata/replay/*.sse")
	for _, f := range files {
		data, err := os.ReadFile(f)
		if err != nil {
			t.Fatal(err)
		}
		t.Logf("%s (%d bytes)", filepath.Base(f), len(data))
		sizes := []struct {
			name string
			next func() int
		}{
			{"whole", func() int { return len(data) }},
			{"4096", func() int { return 4096 }},
			{"1", func() int { return 1 }},
		}
		for seed := int64(1); seed <= 3; seed++ {
			rg := rand.New(rand.NewSource(seed))
			sizes = append(sizes, struct {
				name string
				next func() int
			}{fmt.Sprintf("rand1-16/seed%d", seed), func() int { return 1 + rg.Intn(16) }})
		}
		for _, s := range sizes {
			r := replay(data, s.next)
			t.Logf("  read=%-16s callbacks=%-5d content=%-6d reasoning=%-5d tool_calls=%-3d finish=%q err=%v",
				s.name, r.calls, r.content, r.reasoning, r.tools, r.finish, r.err)
		}

		rg := rand.New(rand.NewSource(42))
		next := func() int { return 1 + rg.Intn(16) }
		replay(data, next)
		runtime.GC()
		var a, b runtime.MemStats
		runtime.ReadMemStats(&a)
		replay(data, next)
		runtime.ReadMemStats(&b)
		t.Logf("  allocs/byte (rand1-16 reads): %.4f", float64(b.Mallocs-a.Mallocs)/float64(len(data)))
	}
}
