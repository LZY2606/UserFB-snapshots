package meltysynth

import (
	"container/list"
	"encoding/binary"
	"errors"
	"io"
)

// pageCache is the bounded, soundfont-wide LRU cache of 16-bit sample pages.
//
// Page numbers are absolute sample coordinates over the whole smpl payload, so
// page p holds samples [p*pageFrames, p*pageFrames+pageFrames). A page is
// loaded from the source with a single ReadAt of at most pageFrames*2 bytes;
// the last page only requests the real bytes that remain.
//
// Memory is bounded by construction: at most maxPages int16 pages, plus one
// page-sized scratch buffer for raw bytes. When the cache is full, the least
// recently used page is evicted and its buffer reused for the incoming page, so
// a load never raises the number of live sample pages above maxPages. The
// map/list metadata is bounded by maxPages as well.
type pageCache struct {
	source   io.ReaderAt
	dataOff  int64
	sf       *SoundFont
	page     int32
	maxPages int
	scratch  []byte
	entries  map[int32]*list.Element
	lru      *list.List // front = most recently used
	loads    uint64
}

type pageEntry struct {
	number int32
	data   []int16
}

func newPageCache(source io.ReaderAt, dataOff int64, sf *SoundFont, pageFrames int32, maxPages int) *pageCache {
	return &pageCache{
		source:   source,
		dataOff:  dataOff,
		sf:       sf,
		page:     pageFrames,
		maxPages: maxPages,
		scratch:  make([]byte, pageScratchBytes(pageFrames)),
		entries:  make(map[int32]*list.Element, maxPages),
		lru:      list.New(),
	}
}

// pageScratchBytes is pageFrames*2, clamped so it can never overflow int.
func pageScratchBytes(pageFrames int32) int {
	const maxInt = int(^uint(0) >> 1)
	if int64(pageFrames) > int64(maxInt/2) {
		return 0
	}
	return int(pageFrames) * 2
}

func (c *pageCache) residency() (int, int) {
	return c.lru.Len(), c.maxPages
}

func (c *pageCache) pageCount() int32 {
	return int32((c.sf.sampleCount + int64(c.page) - 1) / int64(c.page))
}

// pageSamples returns the number of samples in a page; the last page is partial.
func (c *pageCache) pageSamples(number int32) int64 {
	remaining := c.sf.sampleCount - int64(number)*int64(c.page)
	if remaining > int64(c.page) {
		return int64(c.page)
	}
	return remaining
}

// makeRoom evicts the least recently used page when the cache is full, and
// returns its data buffer for reuse when it is large enough.
func (c *pageCache) makeRoom(samples int) []int16 {
	if c.maxPages > 0 && c.lru.Len() >= c.maxPages {
		oldest := c.lru.Back()
		if oldest != nil {
			evicted := oldest.Value.(*pageEntry)
			c.lru.Remove(oldest)
			delete(c.entries, evicted.number)
			if cap(evicted.data) >= samples {
				return evicted.data[:samples]
			}
		}
	}
	return make([]int16, samples)
}

func (c *pageCache) load(number int32) (*pageEntry, error) {
	if number < 0 || number >= c.pageCount() {
		return nil, errors.New("meltysynth: sample page out of range")
	}
	samples := c.pageSamples(number)
	byteCount := samples * 2

	// Read into the shared scratch first, so that a failed read leaves the
	// cache untouched and the failing page is never inserted.
	buffer := c.scratch
	if int64(len(buffer)) < byteCount {
		// Only reachable when pageFrames*2 overflowed int in the scratch size;
		// use a one-off buffer for this load.
		buffer = make([]byte, byteCount)
	} else {
		buffer = buffer[:byteCount]
	}
	if err := readFullAt(c.source, buffer, c.dataOff+int64(number)*int64(c.page)*2); err != nil {
		return nil, err
	}

	data := c.makeRoom(int(samples))
	for i := range data {
		data[i] = int16(binary.LittleEndian.Uint16(buffer[i*2:]))
	}
	c.loads++
	return &pageEntry{number: number, data: data}, nil
}

func (c *pageCache) lookup(number int32) (*pageEntry, bool) {
	if element, ok := c.entries[number]; ok {
		c.lru.MoveToFront(element)
		return element.Value.(*pageEntry), true
	}
	return nil, false
}

func (c *pageCache) insert(entry *pageEntry) {
	if c.maxPages <= 0 {
		return
	}
	c.entries[entry.number] = c.lru.PushFront(entry)
}

// samplePage returns the value at an absolute sample coordinate. It may load
// at most one page and never touches the source on a hit.
func (c *pageCache) samplePage(position int32) (int16, error) {
	if position < 0 || int64(position) >= c.sf.sampleCount {
		return 0, errors.New("meltysynth: sample position out of range")
	}
	number := position / c.page
	entry, ok := c.lookup(number)
	if !ok {
		var err error
		entry, err = c.load(number)
		if err != nil {
			return 0, err
		}
		c.insert(entry)
	}
	return entry.data[position-number*c.page], nil
}
