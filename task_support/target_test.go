package tasksupport

import (
	"bytes"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"github.com/transparency-dev/merkle"
	"github.com/transparency-dev/merkle/proof"
	"github.com/transparency-dev/merkle/rfc6962"
	"github.com/transparency-dev/merkle/task_support/taskcheck"
)

// syntheticLog is a deterministic log of release records. Each record is an
// artifact publication, and the checkpoints are the RFC6962 roots of every
// prefix of the log. Consistency proofs are generated from the same tree so
// tests exercise real merkle evidence rather than hand-shaped bytes.
type syntheticLog struct {
	id      string
	records [][]byte
	hasher  merkle.LogHasher
}

func newSyntheticLog(h merkle.LogHasher, id string, size int) *syntheticLog {
	records := make([][]byte, size)
	for i := range records {
		records[i] = []byte(fmt.Sprintf("%s:release-record-%02d", id, i))
	}
	return &syntheticLog{id: id, records: records, hasher: h}
}

// subtree returns the RFC6962 root of records[begin:end].
func (l *syntheticLog) subtree(begin, end int) []byte {
	n := end - begin
	switch {
	case n <= 0:
		return append([]byte(nil), l.hasher.EmptyRoot()...)
	case n == 1:
		return l.hasher.HashLeaf(l.records[begin])
	}
	// k is the largest power of two strictly smaller than n.
	k := 1
	for k<<1 < n {
		k <<= 1
	}
	return l.hasher.HashChildren(l.subtree(begin, begin+k), l.subtree(begin+k, end))
}

func (l *syntheticLog) checkpoint(size int) proof.Checkpoint {
	return proof.Checkpoint{Size: uint64(size), Root: l.subtree(0, size)}
}

// consistency returns the RFC6962 consistency proof from tree size `from` to
// tree size `to`.
func (l *syntheticLog) consistency(from, to int) [][]byte {
	nodes, err := proof.Consistency(uint64(from), uint64(to))
	if err != nil {
		panic(fmt.Sprintf("consistency %d->%d: %v", from, to, err))
	}
	out := make([][]byte, len(nodes.IDs))
	for i, id := range nodes.IDs {
		begin, end := id.Coverage()
		out[i] = l.subtree(int(begin), int(end))
	}
	return out
}

func (l *syntheticLog) update(from, to int) proof.CheckpointUpdate {
	return proof.CheckpointUpdate{
		LogID:    l.id,
		Expected: l.checkpoint(from),
		Next:     l.checkpoint(to),
		Proof:    l.consistency(from, to),
	}
}

func sameCheckpoint(a, b proof.Checkpoint) bool {
	return a.Size == b.Size && bytes.Equal(a.Root, b.Root)
}

// hookHasher wraps a LogHasher and runs a callback on every hash.
type hookHasher struct {
	merkle.LogHasher
	mu   sync.Mutex
	hook func()
}

func (h *hookHasher) HashLeaf(leaf []byte) []byte {
	h.fire()
	return h.LogHasher.HashLeaf(leaf)
}

func (h *hookHasher) HashChildren(l, r []byte) []byte {
	h.fire()
	return h.LogHasher.HashChildren(l, r)
}

func (h *hookHasher) fire() {
	h.mu.Lock()
	f := h.hook
	h.mu.Unlock()
	if f != nil {
		f()
	}
}

func (h *hookHasher) setHook(f func()) {
	h.mu.Lock()
	h.hook = f
	h.mu.Unlock()
}

// checkpointWithRoot builds a checkpoint whose root is independent of the log.
func checkpointWithRoot(size uint64, root []byte) proof.Checkpoint {
	return proof.Checkpoint{Size: size, Root: append([]byte(nil), root...)}
}

func TestPolicyNormal(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		h := rfc6962.DefaultHasher
		log := newSyntheticLog(h, "release-main", 6)

		// The synthetic evidence is genuine: verify it before trusting it to
		// drive ledger transitions.
		c.Check(proof.VerifyConsistency(h, 1, 2, log.consistency(1, 2), log.subtree(0, 1), log.subtree(0, 2)) == nil, "synthetic consistency proof 1->2 verifies")
		c.Check(proof.VerifyConsistency(h, 2, 3, log.consistency(2, 3), log.subtree(0, 2), log.subtree(0, 3)) == nil, "synthetic consistency proof 2->3 verifies")
		c.Check(proof.VerifyConsistency(h, 3, 4, log.consistency(3, 4), log.subtree(0, 3), log.subtree(0, 4)) == nil, "synthetic consistency proof 3->4 verifies")

		// ---- Trusted initialization and lookup ----
		ledger, err := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{
			log.id: log.checkpoint(1),
		})
		c.Check(err == nil && ledger != nil, "ledger creation succeeds with a trusted root")

		got, ok := ledger.Get(log.id)
		c.Check(ok && got.Size == 1 && bytes.Equal(got.Root, log.subtree(0, 1)), "initial trusted checkpoint is visible")
		if _, ok := ledger.Get("release-unknown"); ok {
			c.Check(false, "unknown log has no checkpoint")
		} else {
			c.Check(true, "unknown log has no checkpoint")
		}

		// ---- A batch may contain consecutive steps of one log ----
		upd1 := log.update(1, 2)
		upd2 := log.update(2, 3)
		c.Check(ledger.CommitBatch([]proof.CheckpointUpdate{upd1, upd2}) == nil, "batch of consecutive steps commits")

		got, ok = ledger.Get(log.id)
		c.Check(ok && got.Size == 3 && bytes.Equal(got.Root, log.subtree(0, 3)), "batch advances size and root to the last step")

		// ---- Idempotent resubmission of the exact same checkpoint ----
		before := got
		c.Check(ledger.CommitBatch([]proof.CheckpointUpdate{upd2}) == nil, "replaying the already-committed checkpoint is idempotent")
		after, _ := ledger.Get(log.id)
		c.Check(sameCheckpoint(before, after), "idempotent replay leaves the checkpoint unchanged")

		// An idempotent replay is recognized even without a proof.
		replay := upd2
		replay.Proof = nil
		c.Check(ledger.CommitBatch([]proof.CheckpointUpdate{replay}) == nil, "idempotent replay needs no proof")

		// Duplicate identical updates inside one batch collapse.
		dupLedger, derr := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{log.id: log.checkpoint(1)})
		c.Check(derr == nil, "duplicate-ledger creation succeeds")
		c.Check(dupLedger.CommitBatch([]proof.CheckpointUpdate{upd1, upd1}) == nil, "duplicate identical update in one batch is idempotent")
		got, _ = dupLedger.Get(log.id)
		c.Check(got.Size == 2 && bytes.Equal(got.Root, log.subtree(0, 2)), "duplicate batch advanced exactly once")

		// ---- Byte-slice ownership ----
		initialRoot := append([]byte(nil), log.subtree(0, 1)...)
		owned, oerr := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{
			log.id: {Size: 1, Root: initialRoot},
		})
		c.Check(oerr == nil, "ownership ledger creation succeeds")
		for i := range initialRoot {
			initialRoot[i] = 0
		}
		got, _ = owned.Get(log.id)
		c.Check(bytes.Equal(got.Root, log.subtree(0, 1)), "initial checkpoint does not alias caller buffers")

		if len(got.Root) > 0 {
			got.Root[0] ^= 0xff
		}
		again, _ := owned.Get(log.id)
		c.Check(bytes.Equal(again.Root, log.subtree(0, 1)), "Get returns an independently owned root")

		nextRoot := append([]byte(nil), log.subtree(0, 2)...)
		proofCopy := make([][]byte, len(log.consistency(1, 2)))
		for i, node := range log.consistency(1, 2) {
			proofCopy[i] = append([]byte(nil), node...)
		}
		commitUpdate := proof.CheckpointUpdate{
			LogID:    log.id,
			Expected: checkpointWithRoot(1, log.subtree(0, 1)),
			Next:     checkpointWithRoot(2, nextRoot),
			Proof:    proofCopy,
		}
		c.Check(owned.CommitBatch([]proof.CheckpointUpdate{commitUpdate}) == nil, "commit with caller-owned buffers succeeds")
		for i := range nextRoot {
			nextRoot[i] = 0xff
		}
		for _, node := range proofCopy {
			for i := range node {
				node[i] = 0xff
			}
		}
		got, _ = owned.Get(log.id)
		c.Check(got.Size == 2 && bytes.Equal(got.Root, log.subtree(0, 2)), "accepted state is independent of reused caller buffers")

		// ---- A batch is staged atomically and verification runs without the lock ----
		gatedLog := newSyntheticLog(h, "release-gated", 4)
		hook := &hookHasher{LogHasher: h}
		gated, gerr := proof.NewCheckpointLedger(hook, map[string]proof.Checkpoint{gatedLog.id: gatedLog.checkpoint(1)})
		c.Check(gerr == nil, "gated ledger creation succeeds")

		entered := make(chan struct{})
		release := make(chan struct{})
		var gateOnce, releaseOnce sync.Once
		unblock := func() { releaseOnce.Do(func() { close(release) }) }
		hook.setHook(func() {
			gateOnce.Do(func() {
				close(entered)
				<-release
			})
		})

		commitDone := make(chan error, 1)
		go func() {
			commitDone <- gated.CommitBatch([]proof.CheckpointUpdate{gatedLog.update(1, 2), gatedLog.update(2, 3)})
		}()

		select {
		case <-entered:
			c.Check(true, "verification reached the hasher gate")
		case <-time.After(5 * time.Second):
			c.Check(false, "verification reached the hasher gate")
			unblock()
		}

		// The hasher callback is running right now. A read from another
		// goroutine must not block on the ledger lock, and it must see the
		// pre-batch checkpoint: the batch is not visible halfway through.
		snapshot := make(chan proof.Checkpoint, 1)
		go func() {
			cp, _ := gated.Get(gatedLog.id)
			snapshot <- cp
		}()
		select {
		case cp := <-snapshot:
			c.Check(cp.Size == 1 && bytes.Equal(cp.Root, gatedLog.subtree(0, 1)), "in-flight batch is invisible and Get is not blocked")
		case <-time.After(5 * time.Second):
			c.Check(false, "in-flight batch is invisible and Get is not blocked")
		}

		unblock()
		hook.setHook(nil)
		select {
		case err := <-commitDone:
			c.Check(err == nil, "gated batch commits after release")
		case <-time.After(5 * time.Second):
			c.Check(false, "gated batch commits after release")
		}
		final, _ := gated.Get(gatedLog.id)
		c.Check(final.Size == 3 && bytes.Equal(final.Root, gatedLog.subtree(0, 3)), "gated batch applies both steps atomically")

		// ---- Concurrent batches on one log are linearized ----
		raceLog := newSyntheticLog(h, "release-race", 5)
		race, rerr := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{raceLog.id: raceLog.checkpoint(1)})
		c.Check(rerr == nil, "race ledger creation succeeds")

		start := make(chan struct{})
		type batchResult struct {
			name string
			err  error
		}
		results := make(chan batchResult, 2)
		go func() {
			<-start
			results <- batchResult{name: "chain", err: race.CommitBatch([]proof.CheckpointUpdate{raceLog.update(1, 2), raceLog.update(2, 3)})}
		}()
		go func() {
			<-start
			results <- batchResult{name: "jump", err: race.CommitBatch([]proof.CheckpointUpdate{raceLog.update(1, 4)})}
		}()
		close(start)

		first, second := <-results, <-results
		winner, loserErr := "", error(nil)
		for _, r := range []batchResult{first, second} {
			if r.err == nil {
				winner = r.name
			} else {
				loserErr = r.err
			}
		}
		c.Check(winner != "", "exactly one concurrent batch commits")
		c.Check(loserErr != nil && errors.Is(loserErr, proof.ErrStaleExpected), "losing concurrent batch observes the earlier checkpoint")

		final, _ = race.Get(raceLog.id)
		switch winner {
		case "chain":
			c.Check(final.Size == 3 && bytes.Equal(final.Root, raceLog.subtree(0, 3)), "winner chain batch is the whole observed state")
		case "jump":
			c.Check(final.Size == 4 && bytes.Equal(final.Root, raceLog.subtree(0, 4)), "winner jump batch is the whole observed state")
		default:
			c.Check(false, "winner chain batch is the whole observed state")
		}

		// Concurrent batches on distinct logs do not conflict.
		alpha := newSyntheticLog(h, "release-alpha", 3)
		beta := newSyntheticLog(h, "release-beta", 3)
		multi, merr := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{
			alpha.id: alpha.checkpoint(1),
			beta.id:  beta.checkpoint(1),
		})
		c.Check(merr == nil, "multi-log ledger creation succeeds")
		start2 := make(chan struct{})
		errs := make(chan error, 2)
		go func() {
			<-start2
			errs <- multi.CommitBatch([]proof.CheckpointUpdate{alpha.update(1, 2)})
		}()
		go func() {
			<-start2
			errs <- multi.CommitBatch([]proof.CheckpointUpdate{beta.update(1, 2)})
		}()
		close(start2)
		errA, errB := <-errs, <-errs
		c.Check(errA == nil && errB == nil, "concurrent batches on distinct logs both commit")
		ga, _ := multi.Get(alpha.id)
		gb, _ := multi.Get(beta.id)
		c.Check(ga.Size == 2 && bytes.Equal(ga.Root, alpha.subtree(0, 2)), "alpha progressed independently")
		c.Check(gb.Size == 2 && bytes.Equal(gb.Root, beta.subtree(0, 2)), "beta progressed independently")
	})
}

func TestPolicyBoundary(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		h := rfc6962.DefaultHasher
		log := newSyntheticLog(h, "release-main", 6)
		audit := newSyntheticLog(h, "release-audit", 6)

		newLedger := func() *proof.CheckpointLedger {
			l, err := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{
				log.id:   log.checkpoint(3),
				audit.id: audit.checkpoint(1),
			})
			if err != nil {
				panic(err)
			}
			return l
		}

		// ---- Unknown log ID ----
		l := newLedger()
		ghost := log.update(1, 2)
		ghost.LogID = "release-ghost"
		err := l.CommitBatch([]proof.CheckpointUpdate{ghost})
		c.Check(errors.Is(err, proof.ErrUnknownLog), "unknown log ID is reported")
		if got, ok := l.Get(log.id); !ok || got.Size != 3 || !bytes.Equal(got.Root, log.subtree(0, 3)) {
			c.Check(false, "unknown ID does not disturb known logs")
		} else {
			c.Check(true, "unknown ID does not disturb known logs")
		}

		// ---- Stale expected checkpoint ----
		stale := log.update(1, 4)
		err = l.CommitBatch([]proof.CheckpointUpdate{stale})
		c.Check(errors.Is(err, proof.ErrStaleExpected), "stale expected checkpoint is reported separately")

		// ---- Version regression ----
		regression := proof.CheckpointUpdate{
			LogID:    log.id,
			Expected: log.checkpoint(3),
			Next:     log.checkpoint(2),
		}
		err = l.CommitBatch([]proof.CheckpointUpdate{regression})
		c.Check(errors.Is(err, proof.ErrVersionRegression), "tree size regression is reported separately")

		// ---- Same size, different root ----
		otherRoot := h.HashLeaf([]byte("conflicting-release-root"))
		conflict := proof.CheckpointUpdate{
			LogID:    log.id,
			Expected: log.checkpoint(3),
			Next:     checkpointWithRoot(3, otherRoot),
			Proof:    nil,
		}
		err = l.CommitBatch([]proof.CheckpointUpdate{conflict})
		c.Check(errors.Is(err, proof.ErrRootConflict), "same-size different-root conflict is reported separately")
		c.Check(!errors.Is(err, proof.ErrStaleExpected) && !errors.Is(err, proof.ErrVersionRegression), "conflict is distinct from stale and regression")

		if got, _ := l.Get(log.id); got.Size != 3 || !bytes.Equal(got.Root, log.subtree(0, 3)) {
			c.Check(false, "failed transitions leave the checkpoint untouched")
		} else {
			c.Check(true, "failed transitions leave the checkpoint untouched")
		}

		// ---- Invalid consistency proof ----
		badProof := log.update(3, 4)
		badProof.Proof = append([][]byte(nil), log.consistency(2, 3)...)
		err = l.CommitBatch([]proof.CheckpointUpdate{badProof})
		c.Check(errors.Is(err, proof.ErrInvalidProof), "wrong consistency proof is rejected")
		c.Check(!errors.Is(err, proof.ErrStaleExpected), "proof failure is not misreported as stale")

		truncated := log.update(3, 4)
		truncated.Proof = truncated.Proof[:len(truncated.Proof)-1]
		if len(truncated.Proof) == len(log.consistency(3, 4)) {
			// The 3->4 proof is empty; use a definitely invalid proof instead.
			truncated.Proof = [][]byte{h.HashLeaf([]byte("bogus"))}
		}
		err = l.CommitBatch([]proof.CheckpointUpdate{truncated})
		c.Check(errors.Is(err, proof.ErrInvalidProof), "malformed consistency proof is rejected")

		malformed := log.update(3, 4)
		malformed.Next.Root = malformed.Next.Root[:len(malformed.Next.Root)-1]
		err = l.CommitBatch([]proof.CheckpointUpdate{malformed})
		c.Check(errors.Is(err, proof.ErrInvalidProof), "malformed next root is rejected")

		// ---- A bad update rolls back the whole batch, for every log ----
		rollback := newLedger()
		goodMain := log.update(3, 4)
		badAudit := proof.CheckpointUpdate{
			LogID:    audit.id,
			Expected: audit.checkpoint(1),
			Next:     audit.checkpoint(2),
			Proof:    nil, // non-empty transition without evidence
		}
		err = rollback.CommitBatch([]proof.CheckpointUpdate{goodMain, badAudit})
		c.Check(errors.Is(err, proof.ErrInvalidProof), "invalid trailing update fails the batch")
		gotMain, _ := rollback.Get(log.id)
		gotAudit, _ := rollback.Get(audit.id)
		c.Check(gotMain.Size == 3 && bytes.Equal(gotMain.Root, log.subtree(0, 3)), "valid leading update is rolled back")
		c.Check(gotAudit.Size == 1 && bytes.Equal(gotAudit.Root, audit.subtree(0, 1)), "invalid update's log is unchanged")

		// The same evidence commits once the invalid member is fixed.
		goodAudit := audit.update(1, 2)
		c.Check(rollback.CommitBatch([]proof.CheckpointUpdate{goodMain, goodAudit}) == nil, "corrected batch commits")
		gotMain, _ = rollback.Get(log.id)
		gotAudit, _ = rollback.Get(audit.id)
		c.Check(gotMain.Size == 4 && bytes.Equal(gotMain.Root, log.subtree(0, 4)), "leading update commits after correction")
		c.Check(gotAudit.Size == 2 && bytes.Equal(gotAudit.Root, audit.subtree(0, 2)), "trailing update commits after correction")

		// ---- The second step of a batch uses the staged root ----
		newLedgerAtOne := func() *proof.CheckpointLedger {
			cl, err := proof.NewCheckpointLedger(h, map[string]proof.Checkpoint{
				log.id: log.checkpoint(1),
			})
			if err != nil {
				panic(err)
			}
			return cl
		}
		staged := newLedgerAtOne()
		// A proof from the original size 1 does not prove 2 -> 3 against the
		// staged size-2 checkpoint, so the batch must fail and roll back.
		wrongSecond := log.update(2, 3)
		wrongSecond.Proof = log.consistency(1, 3)
		err = staged.CommitBatch([]proof.CheckpointUpdate{log.update(1, 2), wrongSecond})
		c.Check(errors.Is(err, proof.ErrInvalidProof), "second step must verify against the staged root")
		gotMain, _ = staged.Get(log.id)
		c.Check(gotMain.Size == 1 && bytes.Equal(gotMain.Root, log.subtree(0, 1)), "failed staged batch leaves the original checkpoint")

		// The correctly chained pair commits.
		correct := newLedgerAtOne()
		c.Check(correct.CommitBatch([]proof.CheckpointUpdate{log.update(1, 2), log.update(2, 3)}) == nil, "correctly chained steps commit")
		gotMain, _ = correct.Get(log.id)
		c.Check(gotMain.Size == 3 && bytes.Equal(gotMain.Root, log.subtree(0, 3)), "chained steps reach the final checkpoint")

		// ---- Unknown ID after a valid update rolls that update back too ----
		tail := newLedger()
		err = tail.CommitBatch([]proof.CheckpointUpdate{log.update(3, 4), ghost})
		c.Check(errors.Is(err, proof.ErrUnknownLog), "unknown ID later in the batch is reported")
		gotMain, _ = tail.Get(log.id)
		c.Check(gotMain.Size == 3 && bytes.Equal(gotMain.Root, log.subtree(0, 3)), "preceding valid update is rolled back on unknown ID")

		// ---- Empty batch is a no-op ----
		empty := newLedger()
		c.Check(empty.CommitBatch(nil) == nil, "empty batch is a no-op")
		gotMain, _ = empty.Get(log.id)
		c.Check(gotMain.Size == 3 && bytes.Equal(gotMain.Root, log.subtree(0, 3)), "empty batch leaves state unchanged")

		// ---- Idempotency versus conflict at the same size ----
		same := newLedger()
		// Re-submitting the current checkpoint is idempotent.
		current := proof.CheckpointUpdate{
			LogID:    log.id,
			Expected: log.checkpoint(2), // stale on purpose
			Next:     log.checkpoint(3),
			Proof:    nil,
		}
		c.Check(same.CommitBatch([]proof.CheckpointUpdate{current}) == nil, "submission matching the current checkpoint is idempotent")
		// Same size, different root stays an explicit conflict even with a proof.
		conflict2 := proof.CheckpointUpdate{
			LogID:    log.id,
			Expected: log.checkpoint(3),
			Next:     checkpointWithRoot(3, otherRoot),
		}
		c.Check(errors.Is(same.CommitBatch([]proof.CheckpointUpdate{conflict2}), proof.ErrRootConflict), "same-size conflict survives idempotency handling")

		// ---- Initial checkpoint "audit" also rolls back correctly ----
		// A wholly invalid batch reports the first error and touches nothing.
		l2 := newLedger()
		invalidAll := []proof.CheckpointUpdate{
			{LogID: audit.id, Expected: audit.checkpoint(2), Next: audit.checkpoint(3)},
		}
		c.Check(errors.Is(l2.CommitBatch(invalidAll), proof.ErrStaleExpected), "stale-only batch fails")
		gotAudit, _ = l2.Get(audit.id)
		c.Check(gotAudit.Size == 1 && bytes.Equal(gotAudit.Root, audit.subtree(0, 1)), "stale-only batch leaves audit unchanged")
	})
}
