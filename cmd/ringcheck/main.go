// Command ringcheck replays membership churn against a partition table and
// prints how the table looks afterwards.
//
//	go run ./cmd/ringcheck
//	go run ./cmd/ringcheck -members 200 -partitions 32749 -replicas 40 -rounds 2
package main

import (
	"flag"
	"fmt"
	"time"

	"github.com/buraksezer/consistent"
)

type node string

func (n node) String() string { return string(n) }

// fnvMix is FNV-1a 64 followed by a 64-bit finalizer.
type fnvMix struct{}

func (fnvMix) Sum64(b []byte) uint64 {
	h := uint64(14695981039346656037)
	for _, c := range b {
		h ^= uint64(c)
		h *= 1099511628211
	}
	h ^= h >> 33
	h *= 0xff51afd7ed558ccd
	h ^= h >> 33
	h *= 0xc4ceb9fe1a85ec53
	h ^= h >> 33
	return h
}

func table(c *consistent.Consistent, p int) []string {
	t := make([]string, p)
	for i := range t {
		if m := c.GetPartitionOwner(i); m != nil {
			t[i] = m.String()
		}
	}
	return t
}

func diff(a, b []string) int {
	n := 0
	for i := range a {
		if a[i] != b[i] {
			n++
		}
	}
	return n
}

func maxLoad(c *consistent.Consistent) (float64, int) {
	avg := c.AverageLoad()
	mx, over := 0.0, 0
	for _, l := range c.LoadDistribution() {
		if l > mx {
			mx = l
		}
		if l > avg {
			over++
		}
	}
	return mx, over
}

func main() {
	members := flag.Int("members", 60, "cluster size after scale-out")
	initial := flag.Int("initial", 24, "cluster size before scale-out")
	parts := flag.Int("partitions", 4099, "partition count")
	replicas := flag.Int("replicas", 20, "replication factor")
	load := flag.Float64("load", 1.25, "load factor")
	rounds := flag.Int("rounds", 2, "rolling restart rounds")
	flag.Parse()

	cfg := consistent.Config{PartitionCount: *parts, ReplicationFactor: *replicas, Load: *load, Hasher: fnvMix{}}
	var ms []consistent.Member
	for i := 0; i < *members; i++ {
		ms = append(ms, node(fmt.Sprintf("10.0.%d.%d:3320", i/250, i%250+1)))
	}
	fmt.Printf("partitions %d, replicas %d, load %.2f\n", *parts, *replicas, *load)

	report := func(what string, c *consistent.Consistent) {
		mx, over := maxLoad(c)
		fresh := table(consistent.New(c.GetMembers(), cfg), *parts)
		fmt.Printf("%-28s members %3d  max load %4.0f  AverageLoad %4.0f  members above it %3d  owners differing from New(same members) %5d\n",
			what, len(c.GetMembers()), mx, c.AverageLoad(), over, diff(table(c, *parts), fresh))
	}

	var ops int
	var cpu time.Duration
	timed := func(f func()) {
		t0 := time.Now()
		f()
		cpu += time.Since(t0)
		ops++
	}

	// Scale out one join at a time.
	c := consistent.New(ms[:*initial], cfg)
	report("start", c)
	for _, m := range ms[*initial:] {
		m := m
		timed(func() { c.Add(m) })
	}
	report("after scale-out", c)

	// Rolling restart: every member leaves and comes back.
	for r := 1; r <= *rounds; r++ {
		for _, m := range ms {
			m := m
			timed(func() { c.Remove(m.String()) })
			timed(func() { c.Add(m) })
		}
		report(fmt.Sprintf("after restart round %d", r), c)
	}

	// Two routers see the same joins in a different order.
	a := consistent.New(ms[:*initial], cfg)
	b := consistent.New(ms[:*initial], cfg)
	for i := *initial; i < *members; i++ {
		a.Add(ms[i])
		b.Add(ms[*members-1-(i-*initial)])
	}
	fmt.Printf("two routers, same joins in a different order: %d of %d partitions disagree\n", diff(table(a, *parts), table(b, *parts)), *parts)
	fmt.Printf("membership changes: %d, %.1f us each\n", ops, float64(cpu.Microseconds())/float64(ops))
}
