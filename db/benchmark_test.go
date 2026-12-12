package db

import (
	"math/rand"
	"testing"
)

func Benchmark_RandomRowid(b *testing.B) {
	db, err := OpenFile("../testdata/words.sqlite")
	if err != nil {
		b.Fatal(err)
	}
	defer db.Close()

	r := rand.New(rand.NewSource(42))

	table, err := db.Table("words")
	if err != nil {
		b.Fatal(err)
	}

	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		n := int64(r.Intn(1000) + 1)
		row, err := table.Rowid(n)
		if err != nil {
			b.Fatal(err)
		}
		if len(row) != 2 {
			b.Fatal("invalid row")
		}
	}
}

func Benchmark_RandomIndex(b *testing.B) {
	db, err := OpenFile("../testdata/words.sqlite")
	if err != nil {
		b.Fatal(err)
	}
	defer db.Close()

	words := wordList(b)
	rand.New(rand.NewSource(42)).Shuffle(len(words), func(i, j int) { words[i], words[j] = words[j], words[i] })

	index, err := db.Index("words_index_1")
	if err != nil {
		b.Fatal(err)
	}
	b.ResetTimer()

	for i := 0; i < b.N; i++ {
		for _, w := range words {
			index.ScanEq(
				Key{KeyCol{V: w}},
				func(r Record) bool {
					if have, want := r[0].(string), w; have != want {
						b.Errorf("have %v, want %v", have, want)
					}
					return true
				},
			)
		}
	}
}

// Benchmark_MixedCold drives mixed primary-key and index point lookups while
// the working set is larger than the page cache: the btree cache is cleared
// before every query, so every lookup re-reads its root-to-leaf pages from the
// file. This is the allocation-heavy path an online service sees; page buffers
// are pooled rather than freshly allocated on every miss.
func Benchmark_MixedCold(b *testing.B) {
	db, err := OpenFile("../testdata/words.sqlite")
	if err != nil {
		b.Fatal(err)
	}
	defer db.Close()

	table, err := db.Table("words")
	if err != nil {
		b.Fatal(err)
	}
	index, err := db.Index("words_index_1")
	if err != nil {
		b.Fatal(err)
	}
	words := wordList(b)

	r := rand.New(rand.NewSource(1))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		db.btreeCache.clear()
		if i%2 == 0 {
			if _, err := table.Rowid(int64(r.Intn(1000) + 1)); err != nil {
				b.Fatal(err)
			}
		} else {
			w := words[r.Intn(len(words))]
			if err := index.ScanEq(Key{KeyCol{V: w}}, func(rec Record) bool {
				return true
			}); err != nil {
				b.Fatal(err)
			}
		}
	}
}
