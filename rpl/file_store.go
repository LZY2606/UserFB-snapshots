package rpl

import (
	"fmt"
	"io/ioutil"
	"os"
	"sort"
	"sync"
	"time"

	"github.com/ledisdb/ledisdb/config"
	"github.com/siddontang/go/log"
	"github.com/siddontang/go/num"
)

const (
	defaultMaxLogFileSize = int64(256 * 1024 * 1024)

	maxLogFileSize = int64(1024 * 1024 * 1024)

	defaultLogNumInFile = int64(1024 * 1024)
)

/*
	File Store:
	00000001.data
	00000001.meta
	00000002.data
	00000002.meta

	data: log1 data | log2 data | magic data

	if data has no magic data, it means that we don't close replication gracefully.
	so we must repair the log data
	log data: id (bigendian uint64), create time (bigendian uint32), compression (byte), data len(bigendian uint32), data
	split data = log0 data + [padding 0] -> file % pagesize() == 0

	meta: log1 offset | log2 offset
	log offset: bigendian uint32 | bigendian uint32

	//sha1 of github.com/ledisdb/ledisdb 20 bytes
	magic data = "\x1c\x1d\xb8\x88\xff\x9e\x45\x55\x40\xf0\x4c\xda\xe0\xce\x47\xde\x65\x48\x71\x17"

	we must guarantee that the log id is monotonic increment strictly.
	if log1's id is 1, log2 must be 2
*/

type FileStore struct {
	LogStore

	cfg *config.Config

	base string

	rm sync.RWMutex
	wm sync.Mutex

	rs tableReaders
	w  *tableWriter

	loaded loadedTable

	quit chan struct{}
}

// loadedTable describes the table that was still being written when the
// process stopped. On reopen it becomes the active writer again instead of a
// read only table, so an interrupted table keeps its records and continues.
type loadedTable struct {
	index    int64
	first    uint64
	last     uint64
	lastTime uint32
	dataEnd  int64
	entries  []logEntry
	cont     bool
	next     int64 // index the active writer must use when there is no cont
}

func NewFileStore(base string, cfg *config.Config) (*FileStore, error) {
	s := new(FileStore)

	s.quit = make(chan struct{})

	var err error

	if err = os.MkdirAll(base, 0755); err != nil {
		return nil, err
	}

	s.base = base

	if cfg.Replication.MaxLogFileSize == 0 {
		cfg.Replication.MaxLogFileSize = defaultMaxLogFileSize
	}

	cfg.Replication.MaxLogFileSize = num.MinInt64(cfg.Replication.MaxLogFileSize, maxLogFileSize)

	s.cfg = cfg

	if err = s.load(); err != nil {
		return nil, err
	}

	index := s.loaded.index
	if index <= 0 {
		index = s.loaded.next
	}
	if index <= 0 {
		index = 1
	}

	s.w = newTableWriter(s.base, index, cfg.Replication.MaxLogFileSize, cfg.Replication.UseMmap)
	s.w.SetSyncType(cfg.Replication.SyncLog)
	s.w.first = s.loaded.first
	s.w.last = s.loaded.last
	s.w.lastTime = s.loaded.lastTime

	if s.loaded.cont && s.loaded.last > 0 {
		// Continue appending to the interrupted table: rebuild its offset
		// index, cut the torn tail and position the writer right after the
		// last intact record.
		if err := s.w.resume(s.loaded.dataEnd, s.loaded.entries); err != nil {
			return nil, err
		}
	}

	go s.checkTableReaders()

	return s, nil
}

// GetLog keeps the readers lock for the whole lookup. Rotation republishes
// the active writer into rs under that same lock, so a log that was stored
// and acknowledged can never be missed just because the writer moved on.
func (s *FileStore) GetLog(id uint64, l *Log) error {
	s.rm.RLock()
	defer s.rm.RUnlock()

	if t := s.rs.Search(id); t != nil {
		return t.GetLog(id, l)
	}

	// The active writer is always the newest table. Rotation cannot move it
	// into rs while rm is read locked, so a miss here means the log has not
	// been stored yet.
	return s.w.GetLog(id, l)
}

func (s *FileStore) FirstID() (uint64, error) {
	var id uint64

	s.rm.RLock()
	if len(s.rs) > 0 {
		id = s.rs[0].first
	} else {
		id = 0
	}
	s.rm.RUnlock()

	if id > 0 {
		return id, nil
	}

	//if id = 0, the active writer may hold the only logs

	return s.w.First(), nil
}

// LastID reports the newest acknowledged log. While a rotation is in
// progress the previous table already holds every stored log, so taking the
// readers lock gives a value that never goes backwards.
func (s *FileStore) LastID() (uint64, error) {
	s.rm.RLock()
	defer s.rm.RUnlock()

	id := s.w.Last()
	if len(s.rs) > 0 && s.rs[len(s.rs)-1].last > id {
		id = s.rs[len(s.rs)-1].last
	}

	return id, nil
}

func (s *FileStore) StoreLog(l *Log) error {
	s.wm.Lock()
	err := s.storeLog(l)
	s.wm.Unlock()
	return err
}

func (s *FileStore) storeLog(l *Log) error {
	err := s.w.StoreLog(l)
	if err == nil {
		return nil
	} else if err != errTableNeedFlush {
		return err
	}

	// Holding rm.Lock across flush+publish makes the change of the active
	// table atomic for readers; wm.Lock keeps concurrent storeLog apart.
	s.rm.Lock()
	var r *tableReader
	r, err = s.w.Flush()
	if err == nil && r != nil {
		s.rs = append(s.rs, r)
	}
	s.rm.Unlock()

	if err != nil {
		return err
	}

	return s.w.StoreLog(l)
}

func (s *FileStore) PurgeExpired(n int64) error {
	s.rm.Lock()

	now := time.Now().Unix()
	var t uint32
	if n <= 0 || n >= now {
		// Everything is older than the cutoff (or the cutoff is epoch 0).
		t = 0
	} else {
		t = uint32(now - n)
	}

	var purges []*tableReader

	for i, r := range s.rs {
		if r.lastTime > t {
			// r and everything before it is expired.
			purges = append(purges, s.rs[:i]...)
			s.rs = append(tableReaders(nil), s.rs[i:]...)
			break
		}
		if i == len(s.rs)-1 {
			// Every table expired. Readers only hold closed tables; the
			// active writer is separate, so all of them can go.
			purges = append(purges, s.rs...)
			s.rs = tableReaders{}
		}
	}

	s.rm.Unlock()

	s.purgeTableReaders(purges)

	return nil
}

func (s *FileStore) Sync() error {
	return s.w.Sync()
}

func (s *FileStore) Clear() error {
	s.wm.Lock()
	s.rm.Lock()

	defer func() {
		s.rm.Unlock()
		s.wm.Unlock()
	}()

	s.w.Close()

	for i := range s.rs {
		s.rs[i].Close()
	}

	s.rs = tableReaders{}

	if err := os.RemoveAll(s.base); err != nil {
		return err
	}

	if err := os.MkdirAll(s.base, 0755); err != nil {
		return err
	}

	s.w = newTableWriter(s.base, 1, s.cfg.Replication.MaxLogFileSize, s.cfg.Replication.UseMmap)

	return nil
}

func (s *FileStore) Close() error {
	close(s.quit)

	s.wm.Lock()
	s.rm.Lock()

	if r, err := s.w.Flush(); err != nil {
		if err != errNilHandler {
			log.Errorf("close err: %s", err.Error())
		}
	} else {
		r.Close()
	}
	s.w.Close()

	for i := range s.rs {
		s.rs[i].Close()
	}

	s.rs = tableReaders{}

	s.rm.Unlock()
	s.wm.Unlock()

	return nil
}

func (s *FileStore) checkTableReaders() {
	t := time.NewTicker(60 * time.Second)
	defer t.Stop()
	for {
		select {
		case <-t.C:
			s.rm.Lock()

			for _, r := range s.rs {
				if !r.Keepalived() {
					r.Close()
				}
			}

			purges := []*tableReader{}
			maxNum := s.cfg.Replication.MaxLogFileNum
			num := len(s.rs)
			if num > maxNum {
				purges = s.rs[:num-maxNum]
				s.rs = s.rs[num-maxNum:]
			}

			s.rm.Unlock()

			s.purgeTableReaders(purges)

		case <-s.quit:
			return
		}
	}
}

func (s *FileStore) purgeTableReaders(purges []*tableReader) {
	for _, r := range purges {
		dataName := fmtTableDataName(r.base, r.index)
		metaName := fmtTableMetaName(r.base, r.index)
		r.Close()
		if err := os.Remove(dataName); err != nil {
			log.Errorf("purge table data %s err: %s", dataName, err.Error())
		}
		if err := os.Remove(metaName); err != nil {
			log.Errorf("purge table meta %s err: %s", metaName, err.Error())
		}

	}
}

func (s *FileStore) load() error {
	fs, err := ioutil.ReadDir(s.base)
	if err != nil {
		return err
	}

	s.rs = make(tableReaders, 0, len(fs))

	var maxIndex int64

	for _, f := range fs {
		var index int64
		if _, err := fmt.Sscanf(f.Name(), "%08d.data", &index); err != nil {
			continue
		}
		if index > maxIndex {
			maxIndex = index
		}

		p := probeTable(s.base, index)

		if p.cont {
			// This table was being written when the process stopped. Keep it
			// as the active writer so its records survive and appending can
			// continue from where it left off.
			s.loaded = loadedTable{
				index:    index,
				first:    p.first,
				last:     p.last,
				lastTime: p.lastTime,
				dataEnd:  p.end,
				entries:  p.entries,
				cont:     true,
			}
			// The offset index and the data tail are rebuilt when the writer
			// resumes this table; the stale meta must not be reused.
			dropTableFile(fmtTableMetaName(s.base, index))
			continue
		}

		r, err := newTableReader(s.base, index, s.cfg.Replication.UseMmap)
		if err != nil {
			log.Errorf("load table %s err: %s, table dropped", f.Name(), err.Error())
			dropTable(s.base, index)
			continue
		}

		if r.first == 0 {
			// Empty table: nothing to read from it.
			r.Close()
			dropTable(s.base, index)
			continue
		}

		s.rs = append(s.rs, r)
	}

	if err := s.rs.check(); err != nil {
		return err
	}

	if !s.loaded.cont {
		s.loaded.next = maxIndex + 1
	}

	return nil
}

// probe is what a sequential scan found in a table before validation.
type probe struct {
	first    uint64
	last     uint64
	lastTime uint32
	end      int64
	entries  []logEntry
	cont     bool
}

// probeTable reports whether a data file is still open (no magic at the
// tail), and scans the records that are intact if it is. A closed table is
// validated by newTableReader instead; probing it costs one magic read.
func probeTable(base string, index int64) probe {
	var p probe

	data, err := newReadFile(false, fmtTableDataName(base, index))
	if err != nil {
		return p
	}
	defer data.Close()

	size := int64(data.Size())

	if size >= int64(len(magic)) && hasMagic(data, size) {
		return p
	}

	p.cont = true

	entries, end, _ := scanData(data, size)
	p.end = end
	p.entries = entries
	if len(entries) > 0 {
		p.first = entries[0].id
		p.last = entries[len(entries)-1].id
		p.lastTime = entries[len(entries)-1].time
	}
	return p
}

func dropTableFile(name string) {
	if err := os.Remove(name); err != nil && !os.IsNotExist(err) {
		log.Errorf("remove %s error %s", name, err.Error())
	}
}

// dropTable deletes the files of a table that holds no usable log.
func dropTable(base string, index int64) {
	dropTableFile(fmtTableDataName(base, index))
	dropTableFile(fmtTableMetaName(base, index))
}

type tableReaders []*tableReader

func (ts tableReaders) Len() int {
	return len(ts)
}

func (ts tableReaders) Swap(i, j int) {
	ts[i], ts[j] = ts[j], ts[i]
}

func (ts tableReaders) Less(i, j int) bool {
	return ts[i].first < ts[j].first
}

func (ts tableReaders) Search(id uint64) *tableReader {
	i, j := 0, len(ts)-1

	for i <= j {
		h := i + (j-i)/2

		if ts[h].first <= id && id <= ts[h].last {
			return ts[h]
		} else if ts[h].last < id {
			i = h + 1
		} else {
			j = h - 1
		}
	}

	return nil
}

func (ts tableReaders) check() error {
	if len(ts) == 0 {
		return nil
	}

	sort.Sort(ts)

	first := ts[0].first
	last := ts[0].last
	index := ts[0].index

	if first == 0 || first > last {
		return fmt.Errorf("invalid log in table %s", ts[0])
	}

	for i := 1; i < len(ts); i++ {
		if ts[i].first <= last {
			return fmt.Errorf("invalid first log id %d in table %s", ts[i].first, ts[i])
		}

		if ts[i].index <= index {
			return fmt.Errorf("invalid index %d in table %s", ts[i].index, ts[i])
		}

		last = ts[i].last
		index = ts[i].index
	}
	return nil
}
