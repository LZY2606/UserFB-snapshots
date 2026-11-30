package main

import (
	"bytes"
	"fmt"
	"github.com/transparency-dev/merkle/proof"
	"github.com/transparency-dev/merkle/rfc6962"
)

func must(ok bool, label string) {
	if !ok {
		panic("checkpoint ledger: " + label)
	}
}
func main() {
	h := rfc6962.DefaultHasher
	a, b, c := h.HashLeaf([]byte("alpha")), h.HashLeaf([]byte("beta")), h.HashLeaf([]byte("gamma"))
	step1 := proof.Checkpoint{Size: 1, Root: a}
	step2 := proof.Checkpoint{Size: 2, Root: h.HashChildren(a, b)}
	step3 := proof.Checkpoint{Size: 3, Root: h.HashChildren(step2.Root, c)}
	next := proof.CheckpointUpdate{LogID: "main", Expected: step1, Next: step2, Proof: [][]byte{b}}
	second := proof.CheckpointUpdate{LogID: "main", Expected: step2, Next: step3, Proof: [][]byte{c}}
	ledger, e := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{"main": step1, "audit": step1})
	must(e == nil && ledger != nil, "create trusted roots")
	e = ledger.CommitBatch([]proof.CheckpointUpdate{next, {LogID: "audit", Expected: step1, Next: step2, Proof: nil}})
	must(e != nil, "reject invalid latter evidence")
	for _, id := range []string{"main", "audit"} {
		got, ok := ledger.Get(id)
		must(ok && got.Size == 1 && bytes.Equal(got.Root, a), "invalid secondary update rolls back "+id)
	}
	must(ledger.CommitBatch([]proof.CheckpointUpdate{next, second}) == nil, "sequential updates in one log")
	final, ok := ledger.Get("main")
	must(ok && final.Size == 3 && bytes.Equal(final.Root, step3.Root), "committed root is visible")
	other, _ := ledger.Get("audit")
	must(other.Size == 1 && bytes.Equal(other.Root, a), "other log unchanged")
	fmt.Println("MERKLE_LEDGER valid sequential steps and failed batch isolation bound")
}
