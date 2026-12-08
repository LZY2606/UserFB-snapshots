package rpl

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math"
	"path"
	"sync"
	"time"

	"github.com/siddontang/go/log"
	"github.com/siddontang/go/sync2"
)

var (
	magic             = []byte("\x1c\x1d\xb8\x88\xff\x9e\x45\x55\x40\xf0\x4c\xda\xe0\xce\x47\xde\x65\x48\x71\x17")
	errTableNeedFlush = errors.New("write table need flush")
	errNilHandler     = errors.New("nil write handler")
)

const tableReaderKeepaliveInterval int64 = 30

// scanChunk is how much data is read for one buffered scan step.
const scanChunk = int64(128 * 1024)

func fmtTableDataName(base string, index int64) string {
	return path.Join(base, fmt.Sprintf("%08d.data", index))
}

func fmtTableMetaName(base string, index int64) string {
	return path.Join(base, fmt.Sprintf("%08d.meta", index))
}

type logEntry struct {
	id   uint64
	pos  uint32
	time uint32
}

// scanData walks the data file sequentially and collects every complete,
// self consistent record before limit. It stops at the first record that is
// truncated, zero filled, out of order or otherwise not a valid log; such
// bytes are never treated as a log. The returned end offset is the position
// right after the last valid record.
func scanData(r io.ReaderAt, limit int64) (entries []logEntry, end int64, stopped bool) {
	if limit < 0 {
		limit = 0
	}

	var buf []byte
	var bufBase int64

	var lastID uint64

	pos := int64(0)
	for pos < limit {
		// Refill only when the head would fall outside the current chunk.
		if buf == nil || pos+LogHeadSize > bufBase+int64(len(buf)) {
			n := scanChunk
			if rem := limit - pos; rem < n {
				n = rem
			}
			buf = make([]byte, n)
			if _, err := r.ReadAt(buf, pos); err != nil && err != io.EOF {
				return entries, pos, true
			}
			bufBase = pos
		}

		off := pos - bufBase
		if off < 0 || off+LogHeadSize > int64(len(buf)) {
			return entries, pos, true
		}

		id := binary.BigEndian.Uint64(buf[off:])
		ct := binary.BigEndian.Uint32(buf[off+8:])
		length := binary.BigEndian.Uint32(buf[off+13:])

		// id 0 means either zero padding or a head that was only partly
		// written and then padded by the file system.
		if id == 0 {
			return entries, pos, true
		}

		// ids are strictly monotonic inside a table. Old data appended to
		// the tail, garbage or a replayed record will violate this.
		if lastID != 0 && id != lastID+1 {
			return entries, pos, true
		}

		// The whole record must live before limit. This rejects random
		// bytes that decode into a huge length.
		if int64(length) > limit-pos-LogHeadSize {
			return entries, pos, true
		}

		// The head of the next record must be readable from the chunk we
		// already hold; otherwise refill starting right after this record.
		entries = append(entries, logEntry{id: id, pos: uint32(pos), time: ct})
		lastID = id

		pos += LogHeadSize + int64(length)

		if pos < limit && pos+LogHeadSize > bufBase+int64(len(buf)) {
			buf = nil
		}
	}

	return entries, pos, false
}

func hasMagic(r io.ReaderAt, size int64) bool {
	if size < int64(len(magic)) {
		return false
	}

	buf := make([]byte, len(magic))
	if _, err := r.ReadAt(buf, size-int64(len(magic))); err != nil && err != io.EOF {
		return false
	}

	return string(buf) == string(magic)
}

type tableReader struct {
	sync.Mutex

	base  string
	index int64

	data readFile
	meta readFile

	first uint64
	last  uint64

	lastTime uint32

	lastReadTime sync2.AtomicInt64

	useMmap bool
}

func newTableReader(base string, index int64, useMmap bool) (*tableReader, error) {
	if index <= 0 {
		return nil, fmt.Errorf("invalid index %d", index)
	}
	t := new(tableReader)
	t.base = base
	t.index = index

	t.useMmap = useMmap

	if err := t.check(); err != nil {
		log.Errorf("check %d error: %s, try to repair", t.index, err.Error())

		if err = t.repair(); err != nil {
			log.Errorf("repair %d error: %s", t.index, err.Error())
			return nil, err
		}
	}

	t.close()

	return t, nil
}

func (t *tableReader) String() string {
	return fmt.Sprintf("%d", t.index)
}

func (t *tableReader) Close() {
	t.Lock()

	t.close()

	t.Unlock()
}

func (t *tableReader) close() {
	if t.data != nil {
		t.data.Close()
		t.data = nil
	}

	if t.meta != nil {
		t.meta.Close()
		t.meta = nil
	}
}

func (t *tableReader) Keepalived() bool {
	l := t.lastReadTime.Get()
	if l > 0 && time.Now().Unix()-l > tableReaderKeepaliveInterval {
		return false
	}

	return true
}

func (t *tableReader) getLogPos(index int) (uint32, error) {
	var buf [4]byte
	if _, err := t.meta.ReadAt(buf[0:4], int64(index)*4); err != nil {
		return 0, err
	}

	return binary.BigEndian.Uint32(buf[0:4]), nil
}

func (t *tableReader) checkData() error {
	var err error
	//check will use raw file mode
	if t.data, err = newReadFile(false, fmtTableDataName(t.base, t.index)); err != nil {
		return err
	}

	if t.data.Size() < len(magic) {
		return fmt.Errorf("data file %s size %d too short", t.data.Name(), t.data.Size())
	}

	if !hasMagic(t.data, int64(t.data.Size())) {
		return fmt.Errorf("data file %s invalid magic data", t.data.Name())
	}

	return nil
}

func (t *tableReader) checkMeta() error {
	var err error
	//check will use raw file mode
	if t.meta, err = newReadFile(false, fmtTableMetaName(t.base, t.index)); err != nil {
		return err
	}

	if t.meta.Size() == 0 || t.meta.Size()%4 != 0 {
		return fmt.Errorf("meta file %s invalid offset len %d, must 4 multiple and not 0", t.meta.Name(), t.meta.Size())
	}

	return nil
}

func (t *tableReader) check() error {
	if err := t.checkMeta(); err != nil {
		return err
	}

	if err := t.checkData(); err != nil {
		return err
	}

	num := t.meta.Size() / 4

	firstLogPos, err := t.getLogPos(0)
	if err != nil {
		return err
	} else if firstLogPos != 0 {
		return fmt.Errorf("invalid first log pos %d, must 0", firstLogPos)
	}

	var l Log
	if _, err = t.decodeLogHead(&l, t.data, int64(firstLogPos)); err != nil {
		return fmt.Errorf("decode first log err %s", err.Error())
	}
	if l.ID == 0 {
		return fmt.Errorf("invalid log id 0 in table %s", t)
	}
	if uint64(num) > math.MaxUint64-l.ID+1 {
		return fmt.Errorf("invalid log num %d in table %s", num, t)
	}
	expectedLast := l.ID + uint64(num) - 1

	lastLogPos, err := t.getLogPos(num - 1)
	if err != nil {
		return err
	}

	var ll Log
	n, err := t.decodeLogHead(&ll, t.data, int64(lastLogPos))
	if err != nil {
		return fmt.Errorf("decode last log err %s", err.Error())
	}
	if ll.ID != expectedLast {
		return fmt.Errorf("invalid last log id %d, expect %d", ll.ID, expectedLast)
	}

	// The last record must be immediately followed by the magic. A longer
	// meta file or a misaligned offset shows up here.
	if n+int64(len(magic)) != int64(t.data.Size()) {
		return fmt.Errorf("extra log data at offset %d in table %s", n, t)
	}

	t.first = l.ID
	t.last = expectedLast
	t.lastTime = ll.CreateTime

	return nil
}

func (t *tableReader) repair() error {
	t.close()

	//alias repair to t, so we can use t.decodeLogHead
	dataName := fmtTableDataName(t.base, t.index)
	metaName := fmtTableMetaName(t.base, t.index)

	data, err := newWriteFile(false, dataName, 0)
	if err != nil {
		return err
	}

	meta, err := newWriteFile(false, metaName, 0)
	if err != nil {
		data.Close()
		return err
	}

	dataSize := int64(data.Size())

	limit := dataSize
	if hasMagic(data, dataSize) {
		limit = dataSize - int64(len(magic))
	}
	if limit < 0 {
		limit = 0
	}

	entries, end, stopped := scanData(data, limit)
	if stopped {
		log.Errorf("%s has invalid log data at %d, keep %d logs", dataName, end, len(entries))
	}

	var first, last uint64
	var lastTime uint32
	if len(entries) > 0 {
		first = entries[0].id
		last = entries[len(entries)-1].id
		lastTime = entries[len(entries)-1].time
	}

	// Rewrite the offset index from the records that survived. One bulk write
	// keeps repair cheap even for millions of records.
	offsets := make([]byte, len(entries)*4)
	for i, e := range entries {
		binary.BigEndian.PutUint32(offsets[i*4:], e.pos)
	}

	if err := meta.Truncate(int64(len(offsets))); err != nil {
		log.Errorf("truncate meta %s error %s", metaName, err.Error())
	}
	meta.SetOffset(0)
	if len(offsets) > 0 {
		if _, err := meta.Write(offsets); err != nil {
			log.Errorf("write meta %s error %s", metaName, err.Error())
		}
	}

	var e error
	if err := meta.Close(); err != nil {
		e = err
	}

	if len(entries) == 0 {
		// Nothing recoverable: leave an empty, valid-empty table behind.
		data.SetOffset(0)
		if err := data.Close(); err != nil && e == nil {
			e = err
		}
	} else {
		data.SetOffset(end)
		if _, err := data.Write(magic); err != nil {
			log.Errorf("write magic error %s", err.Error())
			if e == nil {
				e = err
			}
		}
		if err := data.Close(); err != nil && e == nil {
			e = err
		}
	}

	t.first = first
	t.last = last
	t.lastTime = lastTime

	return e
}

func (t *tableReader) decodeLogHead(l *Log, r io.ReaderAt, pos int64) (int64, error) {
	dataLen, err := l.DecodeHeadAt(r, pos)
	if err != nil {
		return 0, err
	}

	return pos + int64(l.HeadSize()) + int64(dataLen), nil
}

func (t *tableReader) GetLog(id uint64, l *Log) error {
	if id < t.first || id > t.last {
		return ErrLogNotFound
	}

	t.lastReadTime.Set(time.Now().Unix())

	t.Lock()

	if err := t.openTable(); err != nil {
		t.close()
		t.Unlock()
		return err
	}
	t.Unlock()

	pos, err := t.getLogPos(int(id - t.first))
	if err != nil {
		return err
	}

	if err := l.DecodeAt(t.data, int64(pos)); err != nil {
		return err
	} else if l.ID != id {
		return fmt.Errorf("invalid log id %d != %d", l.ID, id)
	}

	return nil
}

func (t *tableReader) openTable() error {
	var err error
	if t.data == nil {
		if t.data, err = newReadFile(t.useMmap, fmtTableDataName(t.base, t.index)); err != nil {
			return err
		}
	}

	if t.meta == nil {
		if t.meta, err = newReadFile(t.useMmap, fmtTableMetaName(t.base, t.index)); err != nil {
			return err
		}

	}

	return nil
}

type tableWriter struct {
	sync.Mutex

	data writeFile
	meta writeFile

	base  string
	index int64

	first    uint64
	last     uint64
	lastTime uint32

	maxLogSize int64

	closed bool

	syncType int

	posBuf []byte

	useMmap bool
}

func newTableWriter(base string, index int64, maxLogSize int64, useMmap bool) *tableWriter {
	if index <= 0 {
		panic(fmt.Errorf("invalid index %d", index))
	}

	t := new(tableWriter)

	t.base = base
	t.index = index

	t.maxLogSize = maxLogSize

	t.closed = false

	t.posBuf = make([]byte, 4)

	t.useMmap = useMmap

	return t
}

func (t *tableWriter) String() string {
	return fmt.Sprintf("%d", t.index)
}

func (t *tableWriter) SetMaxLogSize(s int64) {
	t.maxLogSize = s
}

func (t *tableWriter) SetSyncType(tp int) {
	t.syncType = tp
}

// closeFiles finalizes the current table. The magic is written after all
// records and the file is truncated to exactly what was written, so an
// interrupted table can always be recognized and recovered on reopen.
func (t *tableWriter) closeFiles() error {
	var err error

	if t.meta != nil {
		if e := t.meta.Close(); e != nil {
			log.Errorf("close log meta error %s", e.Error())
			err = e
		}
		t.meta = nil
	}

	if t.data != nil {
		if t.data.Offset() > 0 {
			if _, e := t.data.Write(magic); e != nil {
				log.Errorf("write magic error %s", e.Error())
				err = e
			}
		}

		if e := t.data.Close(); e != nil {
			log.Errorf("close log data error %s", e.Error())
			err = e
		}
		t.data = nil
	}

	return err
}

func (t *tableWriter) Close() {
	t.Lock()
	t.closed = true

	t.closeFiles()
	t.Unlock()
}

func (t *tableWriter) First() uint64 {
	t.Lock()
	id := t.first
	t.Unlock()
	return id
}

func (t *tableWriter) Last() uint64 {
	t.Lock()
	id := t.last
	t.Unlock()
	return id
}

// Flush is called by FileStore while it holds both the write lock and the
// readers lock, so the old table becomes a reader atomically with the writer
// moving to the next file. Readers therefore never observe a table that has
// been closed but not yet published, nor an empty writer hiding the logs that
// were just written.
func (t *tableWriter) Flush() (*tableReader, error) {
	t.Lock()
	defer t.Unlock()

	if t.data == nil || t.meta == nil || t.first == 0 {
		return nil, errNilHandler
	}

	tr := new(tableReader)
	tr.base = t.base
	tr.index = t.index

	tr.first = t.first
	tr.last = t.last
	tr.lastTime = t.lastTime
	tr.useMmap = t.useMmap

	if err := t.closeFiles(); err != nil {
		// The records are on disk; a close error must not prevent publishing
		// the table, or those ids would disappear from LastID.
		log.Errorf("flush table %d error %s", tr.index, err.Error())
	}

	t.first = 0
	t.last = 0
	t.lastTime = 0
	t.index = t.index + 1

	return tr, nil
}

// resume positions an existing data file as the active table. The offset
// index is rebuilt from the intact records and the data is cut right after
// the last one, so torn or zero filled bytes at the end can never be read as
// a log, while the records that survived stay readable through the writer.
func (t *tableWriter) resume(dataEnd int64, entries []logEntry) error {
	if err := t.openFile(); err != nil {
		return err
	}

	offsets := make([]byte, len(entries)*4)
	for i, e := range entries {
		binary.BigEndian.PutUint32(offsets[i*4:], e.pos)
	}

	if len(offsets) > 0 {
		if _, err := t.meta.Write(offsets); err != nil {
			return err
		}
	}

	if err := t.data.Truncate(dataEnd); err != nil {
		return err
	}

	// Continue right after the last intact record.
	t.data.SetOffset(dataEnd)

	return nil
}

func (t *tableWriter) StoreLog(l *Log) error {
	t.Lock()
	err := t.storeLog(l)
	t.Unlock()

	return err
}

func (t *tableWriter) openFile() error {
	var err error
	if t.data == nil {
		if t.data, err = newWriteFile(t.useMmap, fmtTableDataName(t.base, t.index), t.maxLogSize+t.maxLogSize/10+int64(len(magic))); err != nil {
			return err
		}
	}

	if t.meta == nil {
		if t.meta, err = newWriteFile(t.useMmap, fmtTableMetaName(t.base, t.index), int64(defaultLogNumInFile*4)); err != nil {
			return err
		}
	}
	return err
}

func (t *tableWriter) storeLog(l *Log) error {
	if l.ID == 0 {
		return ErrStoreLogID
	}

	if t.closed {
		return fmt.Errorf("table writer is closed")
	}

	if t.last > 0 && l.ID != t.last+1 {
		return ErrStoreLogID
	}

	if t.data != nil && t.data.Offset() > t.maxLogSize {
		return errTableNeedFlush
	}

	var err error
	if err = t.openFile(); err != nil {
		return err
	}

	offsetPos := t.data.Offset()
	if err = l.Encode(t.data); err != nil {
		return err
	}

	binary.BigEndian.PutUint32(t.posBuf, uint32(offsetPos))
	if _, err = t.meta.Write(t.posBuf); err != nil {
		return err
	}

	if t.first == 0 {
		t.first = l.ID
	}

	t.last = l.ID
	t.lastTime = l.CreateTime

	if t.syncType == 2 {
		if err := t.data.Sync(); err != nil {
			log.Errorf("sync table error %s", err.Error())
		}
	}

	return nil
}

func (t *tableWriter) GetLog(id uint64, l *Log) error {
	t.Lock()
	defer t.Unlock()

	if id < t.first || id > t.last {
		return ErrLogNotFound
	}

	var buf [4]byte
	if _, err := t.meta.ReadAt(buf[0:4], int64((id-t.first)*4)); err != nil {
		return err
	}

	offset := binary.BigEndian.Uint32(buf[0:4])

	if err := l.DecodeAt(t.data, int64(offset)); err != nil {
		return err
	} else if l.ID != id {
		return fmt.Errorf("invalid log id %d != %d", id, l.ID)
	}

	return nil
}

func (t *tableWriter) Sync() error {
	t.Lock()
	defer t.Unlock()

	var err error
	if t.data != nil {
		err = t.data.Sync()
	}

	if t.meta != nil {
		if e := t.meta.Sync(); e != nil && err == nil {
			err = e
		}
	}

	return err
}
