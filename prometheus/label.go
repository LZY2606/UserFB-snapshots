package prometheus

import (
	"slices"
	"strconv"

	"github.com/segmentio/fasthash/jody"

	"github.com/segmentio/stats/v5"
)

type label struct {
	name  string
	value string
}

func (l label) equal(other label) bool {
	return l.name == other.name && l.value == other.value
}

func (l label) less(other label) bool {
	if l.name != other.name {
		return l.name < other.name
	}

	// Histogram bucket boundaries have to come out in increasing numeric
	// order. Comparing them as strings puts "+Inf" first ('+' is ASCII 43,
	// digits start at 48) and orders "10" ahead of "2".
	//
	// Scoped to "le" so that every other label keeps comparing as a string.
	if l.name == "le" {
		v1, err1 := strconv.ParseFloat(l.value, 64)
		v2, err2 := strconv.ParseFloat(other.value, 64)
		if err1 == nil && err2 == nil {
			return v1 < v2
		}
	}

	return l.value < other.value
}

type labels []label

func makeLabels(l ...label) labels {
	m := make(labels, len(l))
	copy(m, l)
	return m
}

func (l labels) copyAppend(m ...label) labels {
	c := make(labels, 0, len(l)+len(m))
	c = append(c, l...)
	c = append(c, m...)
	return c
}

func (l labels) copy() labels {
	return makeLabels(l...)
}

func (l labels) hash() uint64 {
	h := jody.Init64

	for i := range l {
		h = jody.AddString64(h, l[i].name)
		h = jody.AddString64(h, l[i].value)
	}

	return h
}

func (l labels) equal(other labels) bool {
	if len(l) != len(other) {
		return false
	}
	for i := range l {
		if !l[i].equal(other[i]) {
			return false
		}
	}
	return true
}

func (l labels) less(other labels) bool {
	n1 := len(l)
	n2 := len(other)

	for i := 0; i != n1 && i != n2; i++ {
		if !l[i].equal(other[i]) {
			return l[i].less(other[i])
		}
	}

	return n1 < n2
}

// appendTags converts stats tags into labels.
//
// Callers may hand the handler measures whose tags are not sorted — a component
// that bypasses the engine and calls HandleMeasures directly has no engine to
// sort them. The series key is the label set, not its ordering, so two reports
// of the same set in different orders must land on one state; sorting here makes
// labels.hash and labels.equal order-independent. Duplicate names collapse to
// their last value, matching what the engine produces after SortTags.
func (l labels) appendTags(tags ...stats.Tag) labels {
	for _, t := range tags {
		if t.Name == "" {
			// Unnamed tags are dropped by stats.SortTags too; keeping them would
			// make the hash depend on a series the text exposition cannot render.
			continue
		}
		l = append(l, label{name: t.Name, value: t.Value})
	}
	slices.SortStableFunc(l, func(a, b label) int {
		switch {
		case a.less(b):
			return -1
		case b.less(a):
			return 1
		default:
			return 0
		}
	})
	return dedupeLabels(l)
}

// dedupeLabels collapses same-named labels in place, keeping the last value.
// The input must be sorted by label.less.
func dedupeLabels(l labels) labels {
	out := l[:0]
	var prev string
	for _, lab := range l {
		if lab.name != prev {
			out = append(out, lab)
			prev = lab.name
			continue
		}
		out[len(out)-1] = lab
	}
	return out
}
