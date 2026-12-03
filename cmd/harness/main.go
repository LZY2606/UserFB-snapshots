// Command harness exposes the real Go chain implementation over a JSON-lines
// protocol on stdin/stdout so the Node test suite (test/checks.mjs) drives the
// actual production code rather than a reimplementation.
//
// One JSON request per stdin line, one JSON response per stdout line.
package main

import (
	"bufio"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"

	"keychaindemo/internal/app"
	"keychaindemo/internal/chain"
	"keychaindemo/internal/store"
)

type channelMaterial struct {
	ChannelIDHex string `json:"channelIDHex"`
	RootKeyHex   string `json:"rootKeyHex"`
}

type request struct {
	Op            string `json:"op"`
	ID            string `json:"id"`
	PlaintextUTF8 string `json:"plaintext_utf8"`
	PlaintextHex  string `json:"plaintext_hex"`
	FrameHex      string `json:"frame_hex"`
	Index         uint64 `json:"index"`
	N             int    `json:"n"`
}

type response map[string]any

type harness struct {
	channelID []byte
	rootKey   []byte
	store     *store.Store
	receiver  *app.Receiver
	sender    *chain.Sender
}

func main() {
	statePath := flag.String("state", "", "path to the receiver state JSON file (required)")
	channelPath := flag.String("channel", "materials/channel.json", "sample channel material JSON")
	flag.Parse()
	if *statePath == "" {
		fmt.Fprintln(os.Stderr, "harness: -state is required")
		os.Exit(2)
	}

	matRaw, err := os.ReadFile(*channelPath)
	if err != nil {
		fatal(err)
	}
	var mat channelMaterial
	if err := json.Unmarshal(matRaw, &mat); err != nil {
		fatal(err)
	}
	channelID, err := hex.DecodeString(mat.ChannelIDHex)
	if err != nil {
		fatal(err)
	}
	rootKey, err := hex.DecodeString(mat.RootKeyHex)
	if err != nil {
		fatal(err)
	}

	h := &harness{
		channelID: channelID,
		rootKey:   rootKey,
		store:     store.New(*statePath),
	}
	if err := h.bootstrap(); err != nil {
		fatal(err)
	}

	in := bufio.NewReaderSize(os.Stdin, 1<<20)
	out := bufio.NewWriterSize(os.Stdout, 1<<20)
	defer out.Flush()
	enc := json.NewEncoder(out)
	scanner := bufio.NewScanner(in)
	scanner.Buffer(make([]byte, 1<<20), 4<<20)
	for scanner.Scan() {
		line := scanner.Bytes()
		if len(line) == 0 {
			continue
		}
		var req request
		if err := json.Unmarshal(line, &req); err != nil {
			_ = enc.Encode(response{"ok": false, "error": err.Error()})
			out.Flush()
			continue
		}
		resp := h.dispatch(req)
		if err := enc.Encode(resp); err != nil {
			fatal(err)
		}
		out.Flush()
	}
	if err := scanner.Err(); err != nil {
		fatal(err)
	}
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "harness: "+err.Error())
	os.Exit(1)
}

// bootstrap builds both sides, restoring persisted receiver state when the
// state file exists. It never deletes the file, so a restarted process keeps
// the committed chain.
func (h *harness) bootstrap() error {
	recv, err := app.NewReceiver(h.channelID, h.rootKey, h.store)
	if err != nil {
		return err
	}
	h.receiver = recv
	sender, err := chain.NewSender(h.channelID, h.rootKey)
	if err != nil {
		return err
	}
	h.sender = sender
	return nil
}

// reset rebuilds both sides from the sample root key and clears any persisted
// state, giving every check group a clean experiment.
func (h *harness) reset() error {
	if err := os.Remove(h.store.Path()); err != nil && !errors.Is(err, os.ErrNotExist) {
		return err
	}
	h.store = store.New(h.store.Path())
	return h.bootstrap()
}

func (h *harness) dispatch(req request) response {
	switch req.Op {
	case "reset":
		if err := h.reset(); err != nil {
			return response{"ok": false, "error": err.Error()}
		}
		return h.statusResponse(response{"ok": true, "reset": true})
	case "status":
		return h.statusResponse(response{"ok": true})
	case "send":
		return h.send(req)
	case "retry":
		return h.retry(req)
	case "forge":
		return h.forge(req)
	case "tamper":
		return h.tamper(req)
	case "receive":
		return h.receive(req)
	case "arm_fail":
		h.receiver.Store().ArmFailures(req.N)
		return response{"ok": true, "failures_armed": h.receiver.Store().FailuresArmed()}
	default:
		return response{"ok": false, "error": "unknown op: " + req.Op}
	}
}

func (h *harness) statusResponse(base response) response {
	st := h.receiver.Status()
	base["next_index"] = st.NextIndex
	base["skipped_count"] = st.SkippedCount
	base["skipped_indices"] = st.SkippedIndices
	base["capacity"] = st.Capacity
	base["summary"] = st.Summary
	base["sender_next_index"] = h.sender.NextIndex()
	base["sender_saved_count"] = h.sender.SavedCount()
	base["failures_armed"] = h.receiver.Store().FailuresArmed()
	return base
}

func decodePlaintext(req request) ([]byte, error) {
	if req.PlaintextHex != "" {
		return hex.DecodeString(req.PlaintextHex)
	}
	return []byte(req.PlaintextUTF8), nil
}

func frameEnvelope(raw []byte) response {
	sum := sha256.Sum256(raw)
	_, index, _, err := chain.ParseFrame(raw)
	resp := response{
		"frame_hex":    hex.EncodeToString(raw),
		"frame_sha256": hex.EncodeToString(sum[:]),
	}
	if err == nil {
		resp["index"] = index
	}
	return resp
}

func (h *harness) send(req request) response {
	pt, err := decodePlaintext(req)
	if err != nil {
		return response{"ok": false, "error": err.Error()}
	}
	raw, index, err := h.sender.Seal(req.ID, pt)
	if err != nil {
		var mismatch *chain.RetryMismatchError
		if errors.As(err, &mismatch) {
			return response{
				"ok": false, "code": "index_reuse_forbidden",
				"error":              err.Error(),
				"saved_frame_sha256": sha256Hex(mismatch.Saved),
			}
		}
		return response{"ok": false, "error": err.Error()}
	}
	resp := frameEnvelope(raw)
	resp["ok"] = true
	resp["saved"] = true
	resp["index"] = index
	return resp
}

func (h *harness) retry(req request) response {
	raw, err := h.sender.Retry(req.ID)
	if err != nil {
		return response{"ok": false, "code": "unknown_message", "error": err.Error()}
	}
	index, _ := h.sender.IndexOf(req.ID)
	resp := frameEnvelope(raw)
	resp["ok"] = true
	resp["retry"] = true
	resp["index"] = index
	return resp
}

// forge builds a syntactically valid frame at any index without walking the
// chain: its body is random-looking garbage that can never authenticate. It
// lets tests prove a far-future index is bounded-rejected before derivation.
func (h *harness) forge(req request) response {
	body := make([]byte, chain.GCMTagSize)
	if req.PlaintextHex != "" {
		decoded, err := hex.DecodeString(req.PlaintextHex)
		if err != nil {
			return response{"ok": false, "error": err.Error()}
		}
		if len(decoded) < chain.GCMTagSize {
			return response{"ok": false, "error": "forged body must be at least 16 bytes"}
		}
		body = decoded
	} else {
		sum := sha256.Sum256([]byte(fmt.Sprintf("forged-%d", req.Index)))
		body = sum[:]
	}
	raw := chain.MarshalFrame(h.channelID, req.Index, body)
	resp := frameEnvelope(raw)
	resp["ok"] = true
	resp["forged"] = true
	return resp
}

// tamper flips the final byte (a GCM tag byte) of a frame so authentication
// must fail while the header and index stay intact.
func (h *harness) tamper(req request) response {
	raw, err := hex.DecodeString(req.FrameHex)
	if err != nil {
		return response{"ok": false, "error": err.Error()}
	}
	if len(raw) == 0 {
		return response{"ok": false, "error": "empty frame"}
	}
	raw[len(raw)-1] ^= 0x01
	resp := frameEnvelope(raw)
	resp["ok"] = true
	resp["tampered"] = true
	return resp
}

func (h *harness) receive(req request) response {
	raw, err := hex.DecodeString(req.FrameHex)
	if err != nil {
		return response{"ok": false, "error": err.Error()}
	}
	out := h.receiver.Receive(raw)
	resp := response{
		"ok":               out.OK,
		"index":            out.Index,
		"code":             out.Code,
		"error":            out.Error,
		"frame_sha256":     out.FrameSHA256,
		"plaintext_utf8":   out.PlaintextUTF8,
		"plaintext_sha256": out.PlaintextSHA256,
		"consumed_skipped": out.ConsumedSkipped,
		"advanced":         out.Advanced,
		"next_index":       out.NextIndex,
		"skipped_count":    out.SkippedCount,
		"skipped_indices":  out.SkippedIndices,
		"state_summary":    out.StateSummary,
		"persisted":        out.Persisted,
	}
	if out.OK {
		resp["status"] = h.statusResponse(response{})
	}
	return resp
}

func sha256Hex(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}
