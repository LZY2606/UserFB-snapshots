// Command labtool is the local teaching harness used by test/checks.mjs and by
// people who want to inspect the protocol without a browser. It only moves
// synthetic teaching bytes between an in-process sender and receiver. It is not
// a messaging product and does not implement Signal.
//
// Usage:
//
//	labtool --script normal
//	labtool --script counterexample
//	labtool --script recovery
//	labtool --frames N        (emit N genuine frames as hex, one per line)
//
// Output is a single JSON document on stdout. The teaching channel and root key
// are read from materials/channel.json so the harness and browser start from
// the same public sample input.
package main

import (
	"encoding/hex"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"

	"keychainlab/internal/ratchet"
)

type channelFixture struct {
	ChannelIDHex string `json:"channelIDHex"`
	RootKeyHex   string `json:"rootKeyHex"`
}

type receiveStep struct {
	Index     uint64 `json:"index"`
	Tag       string `json:"tag,omitempty"`
	Persist   string `json:"persist,omitempty"`
	Duplicate bool   `json:"duplicate,omitempty"`
	Rejected  string `json:"rejected,omitempty"`
	Plaintext string `json:"plaintext,omitempty"`
}

type scriptResult struct {
	Script     string        `json:"script"`
	Delivered  []receiveStep `json:"delivered"`
	State      snapshotView  `json:"state"`
	StoreSaves int           `json:"storeSaves"`
	Note       string        `json:"note"`
}

type snapshotView struct {
	NextIndex    uint64 `json:"nextIndex"`
	SkippedCount int    `json:"skippedCount"`
	ChainDigest  string `json:"chainDigest"`
}

type flakyStore struct {
	fail  bool
	saves int
}

func (f *flakyStore) Save(state ratchet.State) error {
	if f.fail {
		return errors.New("simulated persistence failure")
	}
	f.saves++
	return nil
}

func loadFixture(path string) (channelFixture, [8]byte, []byte, error) {
	var fix channelFixture
	var channelID [8]byte
	raw, err := os.ReadFile(path)
	if err != nil {
		return fix, channelID, nil, err
	}
	if err := json.Unmarshal(raw, &fix); err != nil {
		return fix, channelID, nil, err
	}
	idBytes, err := hex.DecodeString(fix.ChannelIDHex)
	if err != nil || len(idBytes) != 8 {
		return fix, channelID, nil, fmt.Errorf("invalid channelIDHex %q", fix.ChannelIDHex)
	}
	copy(channelID[:], idBytes)
	root, err := hex.DecodeString(fix.RootKeyHex)
	if err != nil || len(root) != 32 {
		return fix, channelID, nil, fmt.Errorf("invalid rootKeyHex")
	}
	return fix, channelID, root, nil
}

func main() {
	script := flag.String("script", "", "normal|counterexample|recovery")
	frames := flag.Int("frames", 0, "emit N genuine frames as hex")
	fixture := flag.String("channel", "materials/channel.json", "channel fixture")
	flag.Parse()

	fix, channelID, root, err := loadFixture(*fixture)
	if err != nil {
		fatal(err)
	}
	_ = fix

	sender, err := ratchet.NewSender(channelID, root)
	if err != nil {
		fatal(err)
	}

	if *frames > 0 {
		for i := 0; i < *frames; i++ {
			frame, err := sender.Send(fmt.Sprintf("m%d", i), []byte(fmt.Sprintf("text-%d", i)))
			if err != nil {
				fatal(err)
			}
			fmt.Println(hex.EncodeToString(frame))
		}
		return
	}

	switch *script {
	case "normal":
		emit(runNormal(sender, channelID, root))
	case "counterexample":
		emit(runCounterexample(sender, channelID, root))
	case "recovery":
		emit(runRecovery(sender, channelID, root))
	case "":
		fatal(errors.New("--script or --frames is required"))
	default:
		fatal(fmt.Errorf("unknown script %q", *script))
	}
}

// runNormal delivers a future index with a corrupted tag. The expected outcome
// is that nothing is committed: no chain advance, no skipped keys, no plaintext.
func runNormal(sender *ratchet.Sender, channelID [8]byte, root []byte) scriptResult {
	var frames [4][]byte
	for i := range frames {
		frame, err := sender.Send(fmt.Sprintf("m%d", i), []byte(fmt.Sprintf("text-%d", i)))
		if err != nil {
			fatal(err)
		}
		frames[i] = frame
	}
	bad := append([]byte(nil), frames[3]...)
	bad[len(bad)-1] ^= 0x80

	store := &flakyStore{}
	r, err := ratchet.NewReceiver(channelID, root, store)
	if err != nil {
		fatal(err)
	}
	step := receiveStep{Index: 3, Tag: "bad"}
	if _, err := r.Receive(bad); err != nil {
		step.Rejected = err.Error()
	}
	return scriptResult{
		Script:     "normal",
		Delivered:  []receiveStep{step},
		State:      snapshotOf(r),
		StoreSaves: store.saves,
		Note:       "伪造的序号3坏标签被拒绝；链序号仍0，跳过缓存与明文均不变",
	}
}

// runCounterexample delivers 2, 0, 1 and then repeats 0. Each genuine index is
// delivered once; the repeat is rejected as a duplicate.
func runCounterexample(_ *ratchet.Sender, channelID [8]byte, root []byte) scriptResult {
	// A fresh sender keeps the frame indices aligned with this script.
	fresh, err := ratchet.NewSender(channelID, root)
	if err != nil {
		fatal(err)
	}
	var frames [3][]byte
	for i := 0; i < 3; i++ {
		frames[i], err = fresh.Send(fmt.Sprintf("m%d", i), []byte(fmt.Sprintf("text-%d", i)))
		if err != nil {
			fatal(err)
		}
	}

	store := &flakyStore{}
	r, err := ratchet.NewReceiver(channelID, root, store)
	if err != nil {
		fatal(err)
	}
	steps := make([]receiveStep, 0, 4)
	for _, index := range []int{2, 0, 1, 0} {
		step := receiveStep{Index: uint64(index), Duplicate: index == 0 && len(steps) == 3}
		plaintext, err := r.Receive(frames[index])
		if err != nil {
			step.Rejected = err.Error()
		} else {
			step.Plaintext = string(plaintext)
		}
		steps = append(steps, step)
	}
	return scriptResult{
		Script:     "counterexample",
		Delivered:  steps,
		State:      snapshotOf(r),
		StoreSaves: store.saves,
		Note:       "乱序2、0、1各交付一次；最后重复0以 ErrDuplicate 拒绝",
	}
}

// runRecovery forces a persistence failure on the first receive of a genuine
// frame, then retries the identical ciphertext after the store recovers.
func runRecovery(_ *ratchet.Sender, channelID [8]byte, root []byte) scriptResult {
	fresh, err := ratchet.NewSender(channelID, root)
	if err != nil {
		fatal(err)
	}
	f0, err := fresh.Send("m0", []byte("recover-me"))
	if err != nil {
		fatal(err)
	}
	f1, err := fresh.Send("m1", []byte("next"))
	if err != nil {
		fatal(err)
	}

	store := &flakyStore{fail: true}
	r, err := ratchet.NewReceiver(channelID, root, store)
	if err != nil {
		fatal(err)
	}
	var steps []receiveStep
	first := receiveStep{Index: 0, Persist: "fail", Tag: "valid"}
	if _, err := r.Receive(f0); err != nil {
		first.Rejected = err.Error()
	}
	steps = append(steps, first)
	store.fail = false
	retry := receiveStep{Index: 0, Persist: "ok-retry", Tag: "valid"}
	if plaintext, err := r.Receive(f0); err != nil {
		retry.Rejected = err.Error()
	} else {
		retry.Plaintext = string(plaintext)
	}
	steps = append(steps, retry)
	if plaintext, err := r.Receive(f1); err != nil {
		// Index 0 already advanced the chain to 1, so f1 is next.
		next := receiveStep{Index: 1, Persist: "ok", Tag: "valid", Rejected: err.Error()}
		steps = append(steps, next)
	} else {
		steps = append(steps, receiveStep{Index: 1, Persist: "ok", Tag: "valid", Plaintext: string(plaintext)})
	}
	return scriptResult{
		Script:     "recovery",
		Delivered:  steps,
		State:      snapshotOf(r),
		StoreSaves: store.saves,
		Note:       "第一次输入不推进状态也不发布明文；原密文重试成功后提交",
	}
}

func snapshotOf(r *ratchet.Receiver) snapshotView {
	s := r.Snapshot()
	return snapshotView{NextIndex: s.NextIndex, SkippedCount: s.SkippedCount, ChainDigest: s.ChainDigest}
}

func emit(result scriptResult) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	if err := enc.Encode(result); err != nil {
		fatal(err)
	}
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "labtool:", err)
	os.Exit(2)
}
