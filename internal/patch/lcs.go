package patch

// Pair is a 1-based line correspondence between a baseline line and a
// work-copy line in one optimal LCS alignment.
type Pair struct {
	Base int `json:"base"`
	Work int `json:"work"`
}

// Candidate is a 1-based inclusive work-copy interval where a hunk's old
// block can land under some optimal baseline->work LCS mapping.
type Candidate struct {
	Start int `json:"start"`
	End   int `json:"end"`
}

// lcsTables builds prefix and suffix LCS-length tables over raw line
// *contents* (line terminators are excluded by SplitLines).
//
//	pref[i][j] = LCS length of base[:i] and work[:j]
//	suff[i][j] = LCS length of base[i:] and work[j:]
func lcsTables(base, work []string) (pref, suff [][]int, lcs int) {
	n, m := len(base), len(work)
	pref = make([][]int, n+1)
	for i := range pref {
		pref[i] = make([]int, m+1)
	}
	for i := 1; i <= n; i++ {
		for j := 1; j <= m; j++ {
			if base[i-1] == work[j-1] {
				pref[i][j] = pref[i-1][j-1] + 1
			} else if pref[i-1][j] >= pref[i][j-1] {
				pref[i][j] = pref[i-1][j]
			} else {
				pref[i][j] = pref[i][j-1]
			}
		}
	}
	suff = make([][]int, n+1)
	for i := range suff {
		suff[i] = make([]int, m+1)
	}
	for i := n - 1; i >= 0; i-- {
		for j := m - 1; j >= 0; j-- {
			if base[i] == work[j] {
				suff[i][j] = suff[i+1][j+1] + 1
			} else if suff[i+1][j] >= suff[i][j+1] {
				suff[i][j] = suff[i+1][j]
			} else {
				suff[i][j] = suff[i][j+1]
			}
		}
	}
	return pref, suff, pref[n][m]
}

// blockCandidates returns every contiguous work interval whose contents
// equal the hunk's old lines and which can be embedded in an optimal
// global LCS alignment of baseline and work.
//
// A candidate [s,e) (0-based half-open) is viable exactly when
//
//	pref[a][s] + len(old) + suff[b][e] == LCS(base, work)
//
// with [a,b) the hunk's baseline interval. This is the "baseline ->
// work mapping" the task requires: a plain text search would ignore
// the mapping and could accept positions no optimal alignment supports.
func blockCandidates(old []string, baseIntervalStart, baseIntervalEnd int, base, work []string, pref, suff [][]int, lcs int) []Candidate {
	a := baseIntervalStart - 1
	b := baseIntervalEnd // half-open end
	if a < 0 || b > len(base) || b < a {
		return nil
	}
	want := len(old)
	var out []Candidate
	for s := 0; s+want <= len(work); s++ {
		if !equalLines(work[s:s+want], old) {
			continue
		}
		e := s + want
		if pref[a][s]+want+suff[b][e] == lcs {
			out = append(out, Candidate{Start: s + 1, End: e})
		}
	}
	return out
}

func equalLines(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// alignmentForCandidate reconstructs one optimal LCS alignment that
// contains the hunk block paired at the given candidate interval. The
// returned pairs are 1-based and ordered by baseline line.
func alignmentForCandidate(h Hunk, cand Candidate, base, work []string, pref, suff [][]int) []Pair {
	a := h.BaseStart - 1
	b := h.BaseEnd
	s := cand.Start - 1
	e := cand.End // half-open
	var pairs []Pair

	// Prefix alignment of base[:a] vs work[:s] via the prefix table.
	i, j := a, s
	var pre []Pair
	for i > 0 && j > 0 {
		if base[i-1] == work[j-1] && pref[i][j] == pref[i-1][j-1]+1 {
			pre = append(pre, Pair{Base: i, Work: j})
			i--
			j--
		} else if pref[i-1][j] >= pref[i][j-1] {
			i--
		} else {
			j--
		}
	}
	for k := len(pre) - 1; k >= 0; k-- {
		pairs = append(pairs, pre[k])
	}

	// Forced block pairs.
	for k := 0; k < len(h.Old); k++ {
		pairs = append(pairs, Pair{Base: a + k + 1, Work: s + k + 1})
	}

	// Suffix alignment of base[b:] vs work[e:] via the suffix table.
	i, j = b, e
	n, m := len(base), len(work)
	for i < n || j < m {
		if i < n && j < m && base[i] == work[j] && suff[i][j] == suff[i+1][j+1]+1 {
			pairs = append(pairs, Pair{Base: i + 1, Work: j + 1})
			i++
			j++
		} else if i < n && suff[i+1][j] == suff[i][j] {
			i++ // baseline-only line (deletion relative to work)
		} else {
			j++ // work-only inserted line
		}
	}
	return pairs
}
