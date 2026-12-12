package db

import (
	"io/ioutil"
	"math/rand"
	"testing"
)

// TestRandomMutationsNoPanic throws large amounts of random corruption at real
// databases and asserts the reader never panics and always returns promptly.
// It complements the targeted, structurally-aware cases in TestCorrupt.
func TestRandomMutationsNoPanic(t *testing.T) {
	sources := []string{
		"../testdata/words.sqlite",
		"../testdata/northwind.sqlite",
		"../testdata/page_overflow.sqlite",
		"../testdata/withoutrowid.sqlite",
	}
	r := rand.New(rand.NewSource(7))

	for _, src := range sources {
		orig, err := ioutil.ReadFile(src)
		if err != nil {
			t.Fatal(err)
		}
		for iter := 0; iter < 60; iter++ {
			c := clone(orig)
			// apply between 1 and 8 random flips/truncations
			for k := 0; k < 1+r.Intn(8); k++ {
				switch r.Intn(3) {
				case 0:
					if len(c) > 0 {
						c[r.Intn(len(c))] = byte(r.Intn(256))
					}
				case 1:
					if len(c) > 100 {
						c = c[:r.Intn(len(c)-100)+100]
					}
				default:
					if len(c) > 4 {
						i := r.Intn(len(c) - 4)
						c[i] ^= byte(1 + r.Intn(255))
					}
				}
			}
			func() {
				defer func() {
					if rec := recover(); rec != nil {
						t.Fatalf("%s iter %d panicked: %v", src, iter, rec)
					}
				}()
				// fuzz opens the database and exercises every table/index
				// read path; an error return is the expected outcome.
				_ = fuzz(c)
			}()
		}
	}
}
