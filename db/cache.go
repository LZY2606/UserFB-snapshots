// table and index page cache

package db

import (
	"sync"
)

// btreeCache keeps recently used b-tree pages. Entries are *pageData values;
// their byte buffers are pooled and recycled once no traversal is using them.
type btreeCache struct {
	limit int
	elem  map[int]*pageData
	mu    sync.RWMutex
}

func newBtreeCache(limit int) *btreeCache {
	return &btreeCache{
		limit: limit,
		elem:  make(map[int]*pageData, limit),
	}
}

// getPinned returns a page with its pin already raised, atomically with
// respect to eviction: eviction needs the write lock, which cannot run while
// this read lock is held, so the returned page's buffer stays valid.
func (t *btreeCache) getPinned(p int) *pageData {
	t.mu.RLock()
	defer t.mu.RUnlock()
	if page := t.elem[p]; page != nil {
		page.pins++
		return page
	}
	return nil
}

// set stores a page. When the cache is full the entries which no traversal is
// using are evicted; pages still pinned are kept so their buffers cannot be
// recycled out from under a running walk.
func (t *btreeCache) set(p int, page *pageData) {
	t.mu.Lock()
	defer t.mu.Unlock()
	if old, ok := t.elem[p]; ok && old != page && old.pins == 0 {
		old.releaseBuffer()
	}
	if len(t.elem) >= t.limit {
		for id, old := range t.elem {
			if old.pins == 0 {
				old.releaseBuffer()
				delete(t.elem, id)
			}
		}
	}
	t.elem[p] = page
}

func (t *btreeCache) clear() {
	t.mu.Lock()
	defer t.mu.Unlock()
	for id, old := range t.elem {
		if old.pins == 0 {
			old.releaseBuffer()
			delete(t.elem, id)
		}
	}
}
