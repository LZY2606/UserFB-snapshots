package main

import (
	"fmt"
	"github.com/transparency-dev/merkle/proof"
	"github.com/transparency-dev/merkle/rfc6962"
)

func must(ok bool) {
	if !ok {
		panic("baseline invariant")
	}
}
func main() {
	h := rfc6962.DefaultHasher
	a := h.HashLeaf([]byte("build-a"))
	b := h.HashLeaf([]byte("build-b"))
	root := h.HashChildren(a, b)
	must(proof.VerifyConsistency(h, 1, 2, [][]byte{b}, a, root) == nil)
	must(proof.VerifyInclusion(h, 1, 2, b, [][]byte{a}, root) == nil)
	fmt.Println("MERKLE append=1->2 included-index=1")
}
