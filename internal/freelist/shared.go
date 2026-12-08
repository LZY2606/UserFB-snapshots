package freelist

import (
	"fmt"
	"sort"
	"unsafe"

	"go.etcd.io/bbolt/internal/common"
)

type txPending struct {
	ids     []common.Pgid
	alloctx []common.Txid // txids allocating the ids
}

type shared struct {
	Interface

	readonlyTXIDs []common.Txid               // all readonly transaction IDs.
	allocs        map[common.Pgid]common.Txid // mapping of Txid that allocated a pgid.
	cache         map[common.Pgid]struct{}    // fast lookup of all free and pending page ids.
	pending       map[common.Txid]*txPending  // mapping of soon-to-be free page ids by tx.
}

func newShared() *shared {
	return &shared{
		pending: make(map[common.Txid]*txPending),
		allocs:  make(map[common.Pgid]common.Txid),
		cache:   make(map[common.Pgid]struct{}),
	}
}

func (t *shared) pendingPageIds() map[common.Txid]*txPending {
	return t.pending
}

func (t *shared) PendingCount() int {
	var count int
	for _, txp := range t.pending {
		count += len(txp.ids)
	}
	return count
}

func (t *shared) Count() int {
	return t.FreeCount() + t.PendingCount()
}

func (t *shared) Freed(pgId common.Pgid) bool {
	_, ok := t.cache[pgId]
	return ok
}

// RecordAllocation records the transaction that allocated a block handed out
// by the high water mark. High water mark ids are always fresh (they start at
// the previous high water mark), so they can never already be free; only the
// starting page id is tracked, matching Allocate.
func (t *shared) RecordAllocation(txid common.Txid, startPgid common.Pgid, numPages int) {
	if numPages <= 0 {
		return
	}
	common.Verify(func() {
		if _, ok := t.cache[startPgid]; ok {
			panic(fmt.Sprintf("record allocation: page %d is already free/pending", startPgid))
		}
	})
	t.allocs[startPgid] = txid
}

func (t *shared) Free(txid common.Txid, p *common.Page) {
	if p.Id() <= 1 {
		panic(fmt.Sprintf("cannot free page 0 or 1: %d", p.Id()))
	}

	// Free page and all its overflow pages.
	txp := t.pending[txid]
	if txp == nil {
		txp = &txPending{}
		t.pending[txid] = txp
	}
	allocTxid, ok := t.allocs[p.Id()]
	common.Verify(func() {
		if allocTxid == txid {
			panic(fmt.Sprintf("free: freed page (%d) was allocated by the same transaction (%d)", p.Id(), txid))
		}
	})
	if ok {
		delete(t.allocs, p.Id())
	}

	for id := p.Id(); id <= p.Id()+common.Pgid(p.Overflow()); id++ {
		// Verify that page is not already free.
		if _, ok := t.cache[id]; ok {
			panic(fmt.Sprintf("page %d already freed", id))
		}
		// Add to the freelist and cache.
		txp.ids = append(txp.ids, id)
		txp.alloctx = append(txp.alloctx, allocTxid)
		t.cache[id] = struct{}{}
	}
}

func (t *shared) Rollback(txid common.Txid) {
	// Remove page ids from cache.
	txp := t.pending[txid]
	if txp == nil {
		return
	}
	for i, pgid := range txp.ids {
		delete(t.cache, pgid)
		tx := txp.alloctx[i]
		if tx == 0 {
			continue
		}
		if tx != txid {
			// Pending free aborted; restore page back to alloc list.
			t.allocs[pgid] = tx
		} else {
			// A writing TXN should never free a page which was allocated by itself.
			panic(fmt.Sprintf("rollback: freed page (%d) was allocated by the same transaction (%d)", pgid, txid))
		}
	}
	// Remove pages from pending list and mark as free if allocated by txid.
	delete(t.pending, txid)

	// Remove pgids which are allocated by this txid
	for pgid, tid := range t.allocs {
		if tid == txid {
			delete(t.allocs, pgid)
		}
	}
}

// AddReadonlyTXID records a read-only transaction id. The slice is kept
// sorted but duplicates are intentionally preserved: several readers may
// share the same id when no write commits between them, and each open
// reader counts as one pin (see RemoveReadonlyTXID).
func (t *shared) AddReadonlyTXID(tid common.Txid) {
	// Readers start from a committed meta, so new ids normally arrive in
	// ascending order; handle the general (insertion) case as well.
	n := len(t.readonlyTXIDs)
	if n == 0 || tid >= t.readonlyTXIDs[n-1] {
		t.readonlyTXIDs = append(t.readonlyTXIDs, tid)
		return
	}
	i := sort.Search(n, func(i int) bool { return t.readonlyTXIDs[i] >= tid })
	t.readonlyTXIDs = append(t.readonlyTXIDs, 0)
	copy(t.readonlyTXIDs[i+1:], t.readonlyTXIDs[i:])
	t.readonlyTXIDs[i] = tid
}

// RemoveReadonlyTXID releases a single read-only transaction id. When
// several readers share the same id, only one occurrence is removed so the
// remaining readers keep pinning their snapshot.
func (t *shared) RemoveReadonlyTXID(tid common.Txid) {
	i := sort.Search(len(t.readonlyTXIDs), func(i int) bool { return t.readonlyTXIDs[i] >= tid })
	if i == len(t.readonlyTXIDs) || t.readonlyTXIDs[i] != tid {
		return
	}
	t.readonlyTXIDs = append(t.readonlyTXIDs[:i], t.readonlyTXIDs[i+1:]...)
}

// ReleasePendingPages moves pending pages which no open read-only
// transaction can still reference onto the available free list.
//
// A page whose current on-disk incarnation was allocated by transaction
// allocTid and is freed (overwritten) by transaction freeTid belongs to the
// snapshot of a reader r exactly when allocTid <= r < freeTid: at r the
// incarnation already existed (it was allocated at or before r) and had not
// yet been overwritten (the free happens at freeTid, later than r). A page
// reused after release is first written by a transaction newer than every
// remaining reader, so no remaining reader's snapshot contains that page id
// and the reuse cannot change anything they can read.
//
// Consequently a pending page is reclaimable while an older long-lived
// reader (for example an online backup transaction) stays open, as long as
// the reader's id is below allocTid: its snapshot predates this incarnation
// and never references it.
func (t *shared) ReleasePendingPages() {
	if len(t.pending) == 0 {
		return
	}

	releasable := make(common.Pgids, 0)
	for freeTid, txp := range t.pending {
		kept := txp.ids[:0]
		keptAlloc := txp.alloctx[:0]
		for i, id := range txp.ids {
			allocTid := txp.alloctx[i]
			if t.isPinned(allocTid, freeTid) {
				kept = append(kept, id)
				keptAlloc = append(keptAlloc, allocTid)
				continue
			}
			releasable = append(releasable, id)
		}
		if len(kept) == 0 {
			delete(t.pending, freeTid)
		} else {
			txp.ids = kept
			txp.alloctx = keptAlloc
		}
	}
	t.mergeSpans(releasable)
}

// isPinned reports whether an open read-only transaction may reference a
// page allocated by allocTid and freed (overwritten) by freeTid.
func (t *shared) isPinned(allocTid, freeTid common.Txid) bool {
	// With readonlyTXIDs sorted, the first open reader whose id is >=
	// allocTid pins the page if that reader is also strictly older than the
	// freeing transaction. Any later reader has an even larger id and cannot
	// change the result.
	i := sort.Search(len(t.readonlyTXIDs), func(i int) bool { return t.readonlyTXIDs[i] >= allocTid })
	return i < len(t.readonlyTXIDs) && t.readonlyTXIDs[i] < freeTid
}

// Copyall copies a list of all free ids and all pending ids in one sorted list.
// f.count returns the minimum length required for dst.
func (t *shared) Copyall(dst []common.Pgid) {
	m := make(common.Pgids, 0, t.PendingCount())
	for _, txp := range t.pendingPageIds() {
		m = append(m, txp.ids...)
	}
	sort.Sort(m)
	common.Mergepgids(dst, t.freePageIds(), m)
}

func (t *shared) Reload(p *common.Page) {
	t.Read(p)
	t.NoSyncReload(t.freePageIds())
}

func (t *shared) NoSyncReload(pgIds common.Pgids) {
	// Build a cache of only pending pages.
	pcache := make(map[common.Pgid]struct{})
	for _, txp := range t.pending {
		for _, pendingID := range txp.ids {
			pcache[pendingID] = struct{}{}
		}
	}

	// Check each page in the freelist and build a new available freelist
	// with any pages not in the pending lists.
	a := []common.Pgid{}
	for _, id := range pgIds {
		if _, ok := pcache[id]; !ok {
			a = append(a, id)
		}
	}

	t.Init(a)
}

// reindex rebuilds the free cache based on available and pending free lists.
func (t *shared) reindex() {
	free := t.freePageIds()
	pending := t.pendingPageIds()
	t.cache = make(map[common.Pgid]struct{}, len(free))
	for _, id := range free {
		t.cache[id] = struct{}{}
	}
	for _, txp := range pending {
		for _, pendingID := range txp.ids {
			t.cache[pendingID] = struct{}{}
		}
	}
}

func (t *shared) Read(p *common.Page) {
	if !p.IsFreelistPage() {
		panic(fmt.Sprintf("invalid freelist page: %d, page type is %s", p.Id(), p.Typ()))
	}

	ids := p.FreelistPageIds()

	// Copy the list of page ids from the freelist.
	if len(ids) == 0 {
		t.Init([]common.Pgid{})
	} else {
		// copy the ids, so we don't modify on the freelist page directly
		idsCopy := make([]common.Pgid, len(ids))
		copy(idsCopy, ids)
		// Make sure they're sorted.
		sort.Sort(common.Pgids(idsCopy))

		t.Init(idsCopy)
	}
}

func (t *shared) EstimatedWritePageSize() int {
	n := t.Count()
	if n >= 0xFFFF {
		// The first element will be used to store the count. See freelist.write.
		n++
	}
	return int(common.PageHeaderSize) + (int(unsafe.Sizeof(common.Pgid(0))) * n)
}

func (t *shared) Write(p *common.Page) {
	// Combine the old free pgids and pgids waiting on an open transaction.

	// Update the header flag.
	p.SetFlags(common.FreelistPageFlag)

	// The page.count can only hold up to 64k elements so if we overflow that
	// number then we handle it by putting the size in the first element.
	l := t.Count()
	if l == 0 {
		p.SetCount(uint16(l))
	} else if l < 0xFFFF {
		p.SetCount(uint16(l))
		data := common.UnsafeAdd(unsafe.Pointer(p), unsafe.Sizeof(*p))
		ids := unsafe.Slice((*common.Pgid)(data), l)
		t.Copyall(ids)
	} else {
		p.SetCount(0xFFFF)
		data := common.UnsafeAdd(unsafe.Pointer(p), unsafe.Sizeof(*p))
		ids := unsafe.Slice((*common.Pgid)(data), l+1)
		ids[0] = common.Pgid(l)
		t.Copyall(ids[1:])
	}
}
