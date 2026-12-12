// Btree page types.
// 'Table' are data tables. InteriorTable pages have no data, and
// points to other pages. InteriorLeaf pages have data and don't point to other
// pages.
// 'Index' tables have index keys. Both the internal and leaf pages contain
// keys.

package db

import (
	"encoding/binary"
	"sort"
)

const (
	// "Define the depth of a leaf b-tree to be 1 and the depth of any interior
	// b-tree to be one more than the maximum depth of any of its children. In
	// a well-formed database, all children of an interior b-tree have the same
	// depth."
	// and:
	// "A "pointer" in an interior b-tree page is just the 31-bit integer page
	// number of the child page."
	// Ergo, in a well-formed database where every interal page only links to a
	// single left branch (highly unlikely), we can't ever go deeper than 31
	// levels.
	maxRecursion = 31
)

// b-tree page type bytes, as stored in the first header byte.
const (
	pageTableLeaf     = 0x0d
	pageTableInterior = 0x05
	pageIndexLeaf     = 0x0a
	pageIndexInterior = 0x02
)

// Iterate callback. Gets rowid and (possibly truncated) payload. Return true when done
type iterCB func(rowid int64, pl cellPayload) (bool, error)

type tableBtree interface {
	// Iter goes over every record
	Iter(treeWalk, *Database, iterCB) (bool, error)
	// Scan starting from a rowid
	IterMin(treeWalk, *Database, int64, iterCB) (bool, error)
	// Count counts the number of records. For debugging.
	Count(*Database) (int, error)

	pin()
	unpin()
}

// indexIterCB gets the Record. It returns true when the iter should be
// stopped.
type indexIterCB func(row Record) (bool, error)

type indexBtree interface {
	// Iter goes over every record
	Iter(treeWalk, *Database, indexIterCB) (bool, error)
	// Scan starting from a key
	IterMin(treeWalk, *Database, Key, indexIterCB) (bool, error)
	// Count counts the number of records. For debugging.
	Count(*Database) (int, error)

	pin()
	unpin()
}

type tableLeafCell struct {
	left    int64 // rowID
	payload cellPayload
}

type tableInteriorCell struct {
	left int
	key  int64
}

type indexInteriorCell struct {
	left    int // pageID
	payload cellPayload
}

var (
	_ tableBtree = &tableLeaf{}
	_ tableBtree = &tableInterior{}
	_ indexBtree = &indexLeaf{}
	_ indexBtree = &indexInterior{}
)

// pageData is the lazily parsed content of one b-tree page. Cells are read
// from the underlying (pooled, cache-owned) buffer on demand instead of being
// materialized up front, which keeps a point lookup free of per-cell
// allocations.
type pageData struct {
	l  pager
	id int

	typ       byte
	pageSize  int
	cellCount int
	rightmost int

	pointers   []byte // cell pointer array region of buf
	cellRegion []byte // region of buf the cell offsets are relative to
	buf        []byte // full page, owned by the cache and pooled
	pins       int
	node       interface{} // lazily allocated node wrapper, reused on every open
}

// The four node types are thin, fixed-size wrappers over a shared pageData.
// They exist only to give table and index b-trees distinct method sets.
type tableLeaf struct{ *pageData }
type tableInterior struct{ *pageData }
type indexLeaf struct{ *pageData }
type indexInterior struct{ *pageData }

func (p *pageData) pin() { p.pins++ }
func (p *pageData) unpin() {
	if p.pins > 0 {
		p.pins--
	}
}
func (p *pageData) isTable() bool {
	return p.typ == pageTableLeaf || p.typ == pageTableInterior
}
func (p *pageData) isIndex() bool {
	return p.typ == pageIndexLeaf || p.typ == pageIndexInterior
}

func (p *pageData) releaseBuffer() {
	if p.buf != nil {
		p.l.releasePage(p.buf)
		p.buf = nil
	}
}

// newPageData parses the fixed page header. Individual cells are parsed later.
func newPageData(buf []byte, isFileHeader bool, pageSize int, id int, l pager) (*pageData, error) {
	if len(buf) < headerSize {
		return nil, ErrCorrupted
	}
	hb := buf
	if isFileHeader {
		hb = buf[headerSize:]
	}
	if len(hb) < 12 {
		return nil, ErrCorrupted
	}
	typ := hb[0]
	switch typ {
	case pageTableLeaf, pageTableInterior, pageIndexLeaf, pageIndexInterior:
	default:
		return nil, ErrCorrupted
	}

	p := &pageData{
		l:          l,
		id:         id,
		typ:        typ,
		pageSize:   pageSize,
		buf:        buf,
		cellRegion: buf,
	}

	// Cell pointer arrays start right after the fixed header: 8 bytes on leaf
	// pages, 12 on interior pages. Cell offsets are relative to the whole
	// page, except on page 1 where the 100-byte file header shifts everything.
	pointerStart := 8
	if typ == pageTableInterior || typ == pageIndexInterior {
		pointerStart = 12
		p.rightmost = int(binary.BigEndian.Uint32(hb[8:12]))
	}
	if isFileHeader {
		pointerStart += headerSize
	}
	if pointerStart > len(buf) {
		return nil, ErrCorrupted
	}
	p.pointers = buf[pointerStart:]
	p.cellCount = int(binary.BigEndian.Uint16(hb[3:5]))
	if p.cellCount < 0 || len(p.pointers) < p.cellCount*2 {
		return nil, ErrCorrupted
	}
	return p, nil
}

// newNode wraps a parsed page in the node type matching its page type byte.
// The wrapper is cached on the page and reused on every open, so a warm page
// does not allocate a new node for each traversal.
func newNode(p *pageData) interface{} {
	if p.node != nil {
		return p.node
	}
	switch p.typ {
	case pageTableLeaf:
		p.node = &tableLeaf{p}
	case pageTableInterior:
		p.node = &tableInterior{p}
	case pageIndexLeaf:
		p.node = &indexLeaf{p}
	default:
		p.node = &indexInterior{p}
	}
	return p.node
}

// cellOffset returns the start offset of cell i inside the page.
func (p *pageData) cellOffset(i int) (int, error) {
	if i < 0 || i >= p.cellCount || 2*i+2 > len(p.pointers) {
		return 0, ErrCorrupted
	}
	start := int(binary.BigEndian.Uint16(p.pointers[2*i : 2*i+2]))
	if start < 1 || start > len(p.cellRegion) {
		return 0, ErrCorrupted
	}
	return start, nil
}

func (p *pageData) tableLeafCell(i int) (tableLeafCell, error) {
	off, err := p.cellOffset(i)
	if err != nil {
		return tableLeafCell{}, err
	}
	return parseTableLeaf(p.cellRegion[off:], p.pageSize)
}

func (p *pageData) tableInteriorCell(i int) (tableInteriorCell, error) {
	off, err := p.cellOffset(i)
	if err != nil {
		return tableInteriorCell{}, err
	}
	return parseTableInterior(p.cellRegion[off:])
}

func (p *pageData) indexLeafCell(i int) (cellPayload, error) {
	off, err := p.cellOffset(i)
	if err != nil {
		return cellPayload{}, err
	}
	return parseIndexLeaf(p.cellRegion[off:], p.pageSize)
}

func (p *pageData) indexInteriorCell(i int) (indexInteriorCell, error) {
	off, err := p.cellOffset(i)
	if err != nil {
		return indexInteriorCell{}, err
	}
	return parseIndexInterior(p.cellRegion[off:], p.pageSize)
}

// ---- table b-tree -------------------------------------------------------

func (l *tableLeaf) Count(*Database) (int, error) {
	return l.cellCount, nil
}

func (l *tableLeaf) Iter(_ treeWalk, _ *Database, cb iterCB) (bool, error) {
	for i := 0; i < l.cellCount; i++ {
		cell, err := l.tableLeafCell(i)
		if err != nil {
			return false, err
		}
		if done, err := cb(cell.left, cell.payload); done || err != nil {
			return done, err
		}
	}
	return false, nil
}

func (l *tableLeaf) IterMin(_ treeWalk, _ *Database, rowid int64, cb iterCB) (bool, error) {
	n := sort.Search(l.cellCount, func(n int) bool {
		cell, err := l.tableLeafCell(n)
		if err != nil {
			return false
		}
		return cell.left >= rowid
	})
	for i := n; i < l.cellCount; i++ {
		cell, err := l.tableLeafCell(i)
		if err != nil {
			return false, err
		}
		if done, err := cb(cell.left, cell.payload); done || err != nil {
			return done, err
		}
	}
	return false, nil
}

func (l *tableInterior) Count(db *Database) (int, error) {
	w := newTreeWalk(l.id)
	defer w.release()
	return l.count(w, db)
}

func (l *tableInterior) count(w treeWalk, db *Database) (int, error) {
	total := 0
	err := l.walkChildren(w, db, func(child tableBtree, nw treeWalk) error {
		n, err := countPage(nw, child, db)
		total += n
		return err
	})
	return total, err
}

func (l *tableInterior) Iter(w treeWalk, db *Database, cb iterCB) (bool, error) {
	for i := 0; i < l.cellCount; i++ {
		cell, err := l.tableInteriorCell(i)
		if err != nil {
			return false, err
		}
		done, err := l.descend(w, db, cell.left, func(child tableBtree, nw treeWalk) (bool, error) {
			return child.Iter(nw, db, cb)
		})
		if done || err != nil {
			return done, err
		}
	}
	return l.descend(w, db, l.rightmost, func(child tableBtree, nw treeWalk) (bool, error) {
		return child.Iter(nw, db, cb)
	})
}

func (l *tableInterior) IterMin(w treeWalk, db *Database, rowid int64, cb iterCB) (bool, error) {
	n := sort.Search(l.cellCount, func(n int) bool {
		cell, err := l.tableInteriorCell(n)
		if err != nil {
			return false
		}
		return cell.key >= rowid
	})
	for i := n; i < l.cellCount; i++ {
		cell, err := l.tableInteriorCell(i)
		if err != nil {
			return false, err
		}
		done, err := l.descend(w, db, cell.left, func(child tableBtree, nw treeWalk) (bool, error) {
			return child.IterMin(nw, db, rowid, cb)
		})
		if done || err != nil {
			return done, err
		}
	}
	return l.descend(w, db, l.rightmost, func(child tableBtree, nw treeWalk) (bool, error) {
		return child.IterMin(nw, db, rowid, cb)
	})
}

func (l *tableInterior) walkChildren(
	w treeWalk,
	db *Database,
	fn func(child tableBtree, nw treeWalk) error,
) error {
	for i := 0; i < l.cellCount; i++ {
		cell, err := l.tableInteriorCell(i)
		if err != nil {
			return err
		}
		if err := l.descendErr(w, db, cell.left, fn); err != nil {
			return err
		}
	}
	return l.descendErr(w, db, l.rightmost, fn)
}

func (l *tableInterior) descendErr(
	w treeWalk,
	db *Database,
	childID int,
	fn func(child tableBtree, nw treeWalk) error,
) error {
	nw, err := w.enter(childID)
	if err != nil {
		return err
	}
	child, err := db.openTable(childID)
	if err != nil {
		return err
	}
	err = fn(child, nw)
	child.unpin()
	return err
}

func (l *tableInterior) descend(
	w treeWalk,
	db *Database,
	childID int,
	fn func(child tableBtree, nw treeWalk) (bool, error),
) (bool, error) {
	nw, err := w.enter(childID)
	if err != nil {
		return false, err
	}
	child, err := db.openTable(childID)
	if err != nil {
		return false, err
	}
	done, err := fn(child, nw)
	child.unpin()
	return done, err
}

// ---- index b-tree -------------------------------------------------------

func (l *indexLeaf) Count(*Database) (int, error) {
	return l.cellCount, nil
}

func (l *indexLeaf) Iter(_ treeWalk, db *Database, cb indexIterCB) (bool, error) {
	for i := 0; i < l.cellCount; i++ {
		pl, err := l.indexLeafCell(i)
		if err != nil {
			return false, err
		}
		if done, err := indexLeafCallback(db, cb, pl); done || err != nil {
			return done, err
		}
	}
	return false, nil
}

func (l *indexLeaf) IterMin(w treeWalk, db *Database, key Key, cb indexIterCB) (bool, error) {
	var scratch Record
	return l.iterMinScratch(w, db, key, cb, &scratch)
}

func (l *indexLeaf) iterMinScratch(_ treeWalk, db *Database, key Key, cb indexIterCB, scratch *Record) (bool, error) {
	var searchErr error
	n := sort.Search(l.cellCount, func(n int) bool {
		pl, err := l.indexLeafCell(n)
		if err != nil {
			searchErr = err
			return false
		}
		r, err := indexBinSearchScratch(db, pl, key, scratch)
		if err != nil {
			searchErr = err
		}
		return r
	})
	if searchErr != nil {
		return false, searchErr
	}
	for i := n; i < l.cellCount; i++ {
		pl, err := l.indexLeafCell(i)
		if err != nil {
			return false, err
		}
		if done, err := indexLeafCallback(db, cb, pl); done || err != nil {
			return done, err
		}
	}
	return false, nil
}

func indexLeafCallback(db *Database, cb indexIterCB, pl cellPayload) (bool, error) {
	full, err := addOverflow(db, pl)
	if err != nil {
		return false, err
	}
	rec, err := parseRecord(full)
	if err != nil {
		return false, err
	}
	return cb(rec)
}

func (l *indexInterior) Count(db *Database) (int, error) {
	w := newTreeWalk(l.id)
	defer w.release()
	return l.count(w, db)
}

func (l *indexInterior) count(w treeWalk, db *Database) (int, error) {
	total := 0
	for i := 0; i < l.cellCount; i++ {
		cell, err := l.indexInteriorCell(i)
		if err != nil {
			return 0, err
		}
		nw, err := w.enter(cell.left)
		if err != nil {
			return 0, err
		}
		child, err := db.openIndex(cell.left)
		if err != nil {
			return 0, err
		}
		n, err := countIndexPage(nw, child, db)
		child.unpin()
		if err != nil {
			return 0, err
		}
		total += n + 1 // the interior cell itself holds a record
	}
	nw, err := w.enter(l.rightmost)
	if err != nil {
		return 0, err
	}
	child, err := db.openIndex(l.rightmost)
	if err != nil {
		return 0, err
	}
	n, err := countIndexPage(nw, child, db)
	child.unpin()
	return total + n, err
}

func (l *indexInterior) Iter(w treeWalk, db *Database, cb indexIterCB) (bool, error) {
	for i := 0; i < l.cellCount; i++ {
		cell, err := l.indexInteriorCell(i)
		if err != nil {
			return false, err
		}
		nw, err := w.enter(cell.left)
		if err != nil {
			return false, err
		}
		child, err := db.openIndex(cell.left)
		if err != nil {
			return false, err
		}
		done, err := child.Iter(nw, db, cb)
		child.unpin()
		if done || err != nil {
			return done, err
		}
		// the interior cell itself holds a record
		if done, err := indexLeafCallback(db, cb, cell.payload); done || err != nil {
			return done, err
		}
	}

	nw, err := w.enter(l.rightmost)
	if err != nil {
		return false, err
	}
	child, err := db.openIndex(l.rightmost)
	if err != nil {
		return false, err
	}
	done, err := child.Iter(nw, db, cb)
	child.unpin()
	return done, err
}

func (l *indexInterior) IterMin(w treeWalk, db *Database, key Key, cb indexIterCB) (bool, error) {
	var scratch Record
	return l.iterMinScratch(w, db, key, cb, &scratch)
}

func (l *indexInterior) iterMinScratch(w treeWalk, db *Database, key Key, cb indexIterCB, scratch *Record) (bool, error) {
	var searchErr error
	n := sort.Search(l.cellCount, func(n int) bool {
		cell, err := l.indexInteriorCell(n)
		if err != nil {
			searchErr = err
			return false
		}
		r, err := indexBinSearchScratch(db, cell.payload, key, scratch)
		if err != nil {
			searchErr = err
		}
		return r
	})
	if searchErr != nil {
		return false, searchErr
	}

	useIter := false
	for i := n; i < l.cellCount; i++ {
		cell, err := l.indexInteriorCell(i)
		if err != nil {
			return false, err
		}
		nw, err := w.enter(cell.left)
		if err != nil {
			return false, err
		}
		child, err := db.openIndex(cell.left)
		if err != nil {
			return false, err
		}
		var done bool
		if useIter {
			done, err = child.Iter(nw, db, cb)
		} else {
			done, err = indexIterMinScratch(child, nw, db, key, cb, scratch)
		}
		child.unpin()
		if done || err != nil {
			return done, err
		}
		useIter = true // from now on we can simply scan

		if done, err := indexLeafCallback(db, cb, cell.payload); done || err != nil {
			return done, err
		}
	}

	nw, err := w.enter(l.rightmost)
	if err != nil {
		return false, err
	}
	child, err := db.openIndex(l.rightmost)
	if err != nil {
		return false, err
	}
	var done bool
	if useIter {
		done, err = child.Iter(nw, db, cb)
	} else {
		done, err = indexIterMinScratch(child, nw, db, key, cb, scratch)
	}
	child.unpin()
	return done, err
}

// indexIterMinScratch dispatches to the concrete node's scratch-aware search.
func indexIterMinScratch(node indexBtree, w treeWalk, db *Database, key Key, cb indexIterCB, scratch *Record) (bool, error) {
	switch n := node.(type) {
	case *indexLeaf:
		return n.iterMinScratch(w, db, key, cb, scratch)
	case *indexInterior:
		return n.iterMinScratch(w, db, key, cb, scratch)
	default:
		return node.IterMin(w, db, key, cb)
	}
}

// countPage and countIndexPage thread a shared walk through Count().
func countPage(w treeWalk, t tableBtree, db *Database) (int, error) {
	if p, ok := t.(*tableInterior); ok {
		return p.count(w, db)
	}
	return t.Count(db)
}

func countIndexPage(w treeWalk, i indexBtree, db *Database) (int, error) {
	if p, ok := i.(*indexInterior); ok {
		return p.count(w, db)
	}
	return i.Count(db)
}

// ---- cell parsing -------------------------------------------------------

func calculateCellInPageBytes(l int64, pageSize int, maxInPagePayload int) int {
	// Overflow calculation described in the file format spec. The
	// variable names and magic constants are from the spec exactly.
	u := int64(pageSize)
	p := l
	x := int64(maxInPagePayload)
	m := ((u - 12) * 32 / 255) - 23
	k := m + ((p - m) % (u - 4))

	if p <= x {
		return int(l)
	} else if k <= x {
		return int(k)
	} else {
		return int(m)
	}
}

// shared code for parsing payload from cells
func parsePayload(l int64, c []byte, pageSize int, maxInPagePayload int) (cellPayload, error) {
	if l < 0 {
		return cellPayload{}, ErrCorrupted
	}
	inPageBytes := calculateCellInPageBytes(l, pageSize, maxInPagePayload)
	if inPageBytes < 0 || inPageBytes > len(c) {
		return cellPayload{}, ErrCorrupted
	}

	if int64(inPageBytes) == l {
		if l > int64(len(c)) {
			return cellPayload{}, ErrCorrupted
		}
		return cellPayload{l, c[:inPageBytes], 0}, nil
	}

	if len(c) < inPageBytes+4 {
		return cellPayload{}, ErrCorrupted
	}

	overflow := int(binary.BigEndian.Uint32(c[inPageBytes : inPageBytes+4]))
	if overflow == 0 {
		return cellPayload{}, ErrCorrupted
	}
	return cellPayload{l, c[:inPageBytes], overflow}, nil
}

func parseTableLeaf(c []byte, pageSize int) (tableLeafCell, error) {
	l, n := readVarint(c)
	if n < 0 {
		return tableLeafCell{}, ErrCorrupted
	}
	c = c[n:]
	rowid, n := readVarint(c)
	if n < 0 {
		return tableLeafCell{}, ErrCorrupted
	}

	pl, err := parsePayload(l, c[n:], pageSize, pageSize-35)
	return tableLeafCell{
		left:    rowid,
		payload: pl,
	}, err
}

func parseTableInterior(c []byte) (tableInteriorCell, error) {
	if len(c) < 4 {
		return tableInteriorCell{}, ErrCorrupted
	}
	left := int(binary.BigEndian.Uint32(c[:4]))
	key, n := readVarint(c[4:])
	if n < 0 {
		return tableInteriorCell{}, ErrCorrupted
	}
	return tableInteriorCell{
		left: left,
		key:  key,
	}, nil
}

func parseIndexLeaf(c []byte, pageSize int) (cellPayload, error) {
	l, n := readVarint(c)
	if n < 0 {
		return cellPayload{}, ErrCorrupted
	}
	return parsePayload(l, c[n:], pageSize, ((pageSize-12)*64/255)-23)
}

func parseIndexInterior(c []byte, pageSize int) (indexInteriorCell, error) {
	if len(c) < 4 {
		return indexInteriorCell{}, ErrCorrupted
	}
	left := int(binary.BigEndian.Uint32(c[:4]))
	c = c[4:]
	l, n := readVarint(c)
	if n < 0 {
		return indexInteriorCell{}, ErrCorrupted
	}
	pl, err := parsePayload(l, c[n:], pageSize, ((pageSize-12)*64/255)-23)
	return indexInteriorCell{
		left:    int(left),
		payload: pl,
	}, err
}

func indexBinSearch(db *Database, pl cellPayload, key Key) (bool, error) {
	return indexBinSearchScratch(db, pl, key, nil)
}

// indexBinSearchScratch is indexBinSearch with a reusable scratch record for
// the comparison, so the many probes of a binary search do not each allocate.
func indexBinSearchScratch(db *Database, pl cellPayload, key Key, scratch *Record) (bool, error) {
	// Fast path: a payload without overflow already contains the complete
	// record, so it can be parsed straight from the cached page bytes without
	// allocating a full copy. Overflowing payloads fall back to the general
	// path.
	var rec Record
	var err error
	if pl.Overflow == 0 {
		if pl.Length > int64(len(pl.Payload)) {
			return true, ErrCorrupted
		}
		if scratch != nil {
			rec, err = parseRecordInto(pl.Payload[:pl.Length], *scratch)
			*scratch = rec
		} else {
			rec, err = parseRecord(pl.Payload[:pl.Length])
		}
	} else {
		var full []byte
		full, err = addOverflow(db, pl)
		if err == nil {
			if scratch != nil {
				rec, err = parseRecordInto(full, *scratch)
				*scratch = rec
			} else {
				rec, err = parseRecord(full)
			}
		}
	}
	if err != nil {
		return true, err
	}

	return Search(key, rec), nil
}
