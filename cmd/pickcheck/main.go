// Command pickcheck draws from a few choosers and prints how often each item
// came out next to its share of the total weight, plus the average cost of a
// single Pick as the number of choices grows.
package main

import (
	"flag"
	"fmt"
	"math/rand/v2"
	"time"

	"github.com/mroth/weightedrand/v3"
)

func main() {
	draws := flag.Int("n", 1_000_000, "draws per chooser")
	flag.Parse()

	fruit := []weightedrand.Choice[string, int]{
		weightedrand.NewChoice("cherry", 0),
		weightedrand.NewChoice("lemon", 1),
		weightedrand.NewChoice("orange", 1),
		weightedrand.NewChoice("melon", 3),
		weightedrand.NewChoice("avocado", 5),
	}
	report("fruit", fruit, *draws)

	tiers := []weightedrand.Choice[string, int]{
		weightedrand.NewChoice("bronze", 7),
		weightedrand.NewChoice("silver", 2),
		weightedrand.NewChoice("gold", 1),
	}
	report("tiers", tiers, *draws)

	fmt.Println("\nPick cost by number of choices:")
	for _, n := range []int{1_000, 10_000, 100_000, 1_000_000, 4_000_000} {
		cs := make([]weightedrand.Choice[int, int], n)
		for i := range cs {
			cs[i] = weightedrand.NewChoice(i, 1+rand.IntN(1000))
		}
		c, err := weightedrand.NewChooser(cs...)
		if err != nil {
			panic(err)
		}
		iters := 200_000
		start := time.Now()
		sink := 0
		for range iters {
			sink += c.Pick()
		}
		el := time.Since(start)
		fmt.Printf("  %9d choices: %8.1f ns/pick (%d)\n", n, float64(el.Nanoseconds())/float64(iters), sink%2)
	}
}

func report(name string, choices []weightedrand.Choice[string, int], draws int) {
	want := map[string]float64{}
	var total float64
	order := []string{}
	for _, c := range choices {
		want[c.Item] = float64(c.Weight)
		total += float64(c.Weight)
		order = append(order, c.Item)
	}
	c, err := weightedrand.NewChooser(choices...)
	if err != nil {
		panic(err)
	}
	got := map[string]int{}
	for range draws {
		got[c.Pick()]++
	}
	fmt.Printf("%s (%d draws)\n", name, draws)
	for _, it := range order {
		fmt.Printf("  %-8s weight share %6.3f  observed %6.3f\n", it, want[it]/total, float64(got[it])/float64(draws))
	}
}
