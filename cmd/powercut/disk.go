package main

import (
	"bytes"
	"fmt"
	"math/rand"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"

	"github.com/syndtr/goleveldb/leveldb/storage"
)

// Medium geometry. The device programs whole pages; a page that is being
// programmed when power goes away can come back torn at sector granularity.
const (
	PageSize   = 4096
	SectorSize = 512
)

type fileImage struct {
	data   []byte       // what the running process reads back
	stable []byte       // what the medium holds as of the last Sync
	dirty  map[int]bool // pages written since the last Sync
}

func (f *fileImage) touch(off, n int) {
	if n <= 0 {
		return
	}
	for pg := off / PageSize; pg <= (off+n-1)/PageSize; pg++ {
		f.dirty[pg] = true
	}
}

// DiskStats counts device work. PageWrites counts every page handed to the
// medium: dirty pages at Sync, plus write-back of pages that were never
// synced (when the file is removed or when the run ends).
type DiskStats struct {
	WriteCalls   int64
	BytesWritten int64
	Syncs        int64
	PageWrites   int64
}

// Disk is an in-memory storage.Storage that models a medium without
// power-safe overwrite:
//
//   - Sync makes the whole file stable.
//   - Data written after the last Sync lives in dirty pages. When power is
//     lost every dirty page independently ends up with its new content, its
//     previous content, all zeroes, or torn (the first few sectors new, the
//     rest zero). Pages are not persisted in order.
//   - A dirty page keeps no guarantee for bytes that were stable before it
//     was dirtied again.
//   - The file length after the cut is either the stable length or the
//     length the process last saw.
//   - Create, Remove, Rename and SetMeta are atomic and durable on return.
type Disk struct {
	mu     sync.Mutex
	files  map[storage.FileDesc]*fileImage
	meta   storage.FileDesc
	locked bool
	dead   bool
	plan   *CutPlan
	stats  DiskStats
	logf   func(string)
	deadC  chan struct{}
}

func NewDisk(plan *CutPlan) *Disk {
	if plan == nil {
		plan = &CutPlan{Kind: "none"}
	}
	return &Disk{files: make(map[storage.FileDesc]*fileImage), plan: plan, deadC: make(chan struct{})}
}

// PowerLost is closed when the power goes away.
func (d *Disk) PowerLost() <-chan struct{} { return d.deadC }

// Cut drops power now (used when the workload ends before the plan fires).
func (d *Disk) Cut() {
	d.mu.Lock()
	d.kill()
	d.mu.Unlock()
}

func (d *Disk) kill() {
	if !d.dead {
		d.dead = true
		close(d.deadC)
	}
}

// freeze never returns: once the power is gone the process is gone too, so
// any goroutine that touches the device simply stops where it is.
func (d *Disk) freeze() {
	d.mu.Unlock()
	select {}
}

// Ops is the number of mutating storage calls issued so far.
func (d *Disk) Ops() int64 {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.plan.ops
}

func (d *Disk) Stats() DiskStats {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.stats
}

// Settle writes back every remaining dirty page (end of a run without a cut).
func (d *Disk) Settle() {
	d.mu.Lock()
	defer d.mu.Unlock()
	for _, f := range d.files {
		d.stats.PageWrites += int64(len(f.dirty))
		f.stable = append(f.stable[:0], f.data...)
		f.dirty = map[int]bool{}
	}
}

// begin locks the disk for a mutating call. If the power is (or goes) away
// the call never completes.
func (d *Disk) begin() {
	d.mu.Lock()
	if !d.dead && d.plan.step() {
		d.kill()
	}
	if d.dead {
		d.freeze()
	}
}

// look locks the disk for a read-only call.
func (d *Disk) look() {
	d.mu.Lock()
	if d.dead {
		d.freeze()
	}
}

// AfterPowerLoss returns the medium as it reads back after the cut.
func (d *Disk) AfterPowerLoss(rng *rand.Rand) *Disk {
	d.mu.Lock()
	defer d.mu.Unlock()
	nd := NewDisk(nil)
	nd.meta = d.meta
	fds := make([]storage.FileDesc, 0, len(d.files))
	for fd := range d.files {
		fds = append(fds, fd)
	}
	sort.Slice(fds, func(i, j int) bool {
		if fds[i].Type != fds[j].Type {
			return fds[i].Type < fds[j].Type
		}
		return fds[i].Num < fds[j].Num
	})
	for _, fd := range fds {
		img := persist(d.files[fd], rng)
		nd.files[fd] = &fileImage{data: img, stable: append([]byte(nil), img...), dirty: map[int]bool{}}
	}
	return nd
}

func persist(f *fileImage, rng *rand.Rand) []byte {
	if len(f.dirty) == 0 {
		return append([]byte(nil), f.stable...)
	}
	n := len(f.stable)
	if len(f.data) > n && rng.Intn(100) < 60 {
		n = len(f.data)
	}
	out := make([]byte, n)
	copy(out, f.stable)
	pages := make([]int, 0, len(f.dirty))
	for pg := range f.dirty {
		pages = append(pages, pg)
	}
	sort.Ints(pages)
	for _, pg := range pages {
		lo := pg * PageSize
		if lo >= n {
			break
		}
		hi := lo + PageSize
		if hi > n {
			hi = n
		}
		switch r := rng.Intn(100); {
		case r < 40: // new content
			copy(out[lo:hi], f.data[lo:hi])
		case r < 65: // previous content
		case r < 80: // reads back as zeroes
			for i := lo; i < hi; i++ {
				out[i] = 0
			}
		default: // torn
			sectors := (hi - lo + SectorSize - 1) / SectorSize
			k := rng.Intn(sectors)
			mid := lo + k*SectorSize
			copy(out[lo:mid], f.data[lo:mid])
			for i := mid; i < hi; i++ {
				out[i] = 0
			}
		}
	}
	return out
}

// ---------------------------------------------------------------- storage.Storage

type diskLock struct{ d *Disk }

func (l diskLock) Unlock() {
	l.d.mu.Lock()
	l.d.locked = false
	l.d.mu.Unlock()
}

func (d *Disk) Lock() (storage.Locker, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.locked {
		return nil, storage.ErrLocked
	}
	d.locked = true
	return diskLock{d}, nil
}

func (d *Disk) Log(str string) {
	if d.logf != nil {
		d.logf(str)
	}
}

func (d *Disk) SetMeta(fd storage.FileDesc) error {
	d.begin()
	defer d.mu.Unlock()
	if _, ok := d.files[fd]; !ok {
		return os.ErrNotExist
	}
	d.meta = fd
	return nil
}

func (d *Disk) GetMeta() (storage.FileDesc, error) {
	d.look()
	defer d.mu.Unlock()
	if d.meta.Zero() {
		return storage.FileDesc{}, os.ErrNotExist
	}
	if _, ok := d.files[d.meta]; !ok {
		return storage.FileDesc{}, os.ErrNotExist
	}
	return d.meta, nil
}

func (d *Disk) List(ft storage.FileType) ([]storage.FileDesc, error) {
	d.look()
	defer d.mu.Unlock()
	var fds []storage.FileDesc
	for fd := range d.files {
		if fd.Type&ft != 0 {
			fds = append(fds, fd)
		}
	}
	return fds, nil
}

type diskReader struct {
	*bytes.Reader
}

func (diskReader) Close() error { return nil }

func (d *Disk) Open(fd storage.FileDesc) (storage.Reader, error) {
	d.look()
	defer d.mu.Unlock()
	f, ok := d.files[fd]
	if !ok {
		return nil, os.ErrNotExist
	}
	return diskReader{bytes.NewReader(append([]byte(nil), f.data...))}, nil
}

type diskWriter struct {
	d      *Disk
	fd     storage.FileDesc
	closed bool
}

func (w *diskWriter) Write(p []byte) (int, error) {
	d := w.d
	d.begin()
	defer d.mu.Unlock()
	if w.closed {
		return 0, storage.ErrClosed
	}
	f, ok := d.files[w.fd]
	if !ok {
		return 0, os.ErrNotExist
	}
	off := len(f.data)
	overStable := len(p) > 0 && len(f.stable) > (off/PageSize)*PageSize
	f.data = append(f.data, p...)
	f.touch(off, len(p))
	d.stats.WriteCalls++
	d.stats.BytesWritten += int64(len(p))
	d.plan.afterWrite(w.fd.Type, overStable)
	return len(p), nil
}

func (w *diskWriter) Sync() error {
	d := w.d
	d.begin()
	defer d.mu.Unlock()
	if w.closed {
		return storage.ErrClosed
	}
	f, ok := d.files[w.fd]
	if !ok {
		return os.ErrNotExist
	}
	d.stats.Syncs++
	d.stats.PageWrites += int64(len(f.dirty))
	f.stable = append(f.stable[:0], f.data...)
	f.dirty = map[int]bool{}
	return nil
}

func (w *diskWriter) Close() error {
	w.d.mu.Lock()
	defer w.d.mu.Unlock()
	if w.closed {
		return storage.ErrClosed
	}
	w.closed = true
	return nil
}

func (d *Disk) Create(fd storage.FileDesc) (storage.Writer, error) {
	d.begin()
	defer d.mu.Unlock()
	if old, ok := d.files[fd]; ok {
		d.stats.PageWrites += int64(len(old.dirty))
	}
	d.files[fd] = &fileImage{dirty: map[int]bool{}}
	d.plan.afterCreate(fd.Type)
	return &diskWriter{d: d, fd: fd}, nil
}

func (d *Disk) Remove(fd storage.FileDesc) error {
	d.begin()
	defer d.mu.Unlock()
	f, ok := d.files[fd]
	if !ok {
		return os.ErrNotExist
	}
	d.stats.PageWrites += int64(len(f.dirty))
	delete(d.files, fd)
	return nil
}

func (d *Disk) Rename(oldfd, newfd storage.FileDesc) error {
	d.begin()
	defer d.mu.Unlock()
	f, ok := d.files[oldfd]
	if !ok {
		return os.ErrNotExist
	}
	delete(d.files, oldfd)
	d.files[newfd] = f
	return nil
}

func (d *Disk) Close() error { return nil }

// ---------------------------------------------------------------- cut plans

// CutPlan decides when power goes away. Events are counted from the moment
// the freshly created database is open. Spec strings:
//
//	none                   never (the run ends with a cut anyway)
//	op:N                   the N-th mutating storage call never happens
//	write:TYPE:N:D         after the N-th Write to a TYPE file, the D-th
//	                       following mutating call never happens
//	overwrite:TYPE:N:D     like write, counting only writes that start inside
//	                       a page that already held stable bytes
//	create:TYPE:N:D        like write, counting Create calls
//
// TYPE is one of journal, manifest, table.
type CutPlan struct {
	Kind  string
	Type  storage.FileType
	N     int64
	Delay int64

	armedAt   bool
	ops       int64
	matches   int64
	armed     bool
	countdown int64
}

func ParseCut(spec string) (*CutPlan, error) {
	parts := strings.Split(spec, ":")
	p := &CutPlan{Kind: parts[0]}
	num := func(s string) (int64, error) { return strconv.ParseInt(s, 10, 64) }
	var err error
	switch p.Kind {
	case "none":
		if len(parts) != 1 {
			return nil, fmt.Errorf("bad cut spec %q", spec)
		}
	case "op":
		if len(parts) != 2 {
			return nil, fmt.Errorf("bad cut spec %q", spec)
		}
		if p.N, err = num(parts[1]); err != nil {
			return nil, err
		}
	case "write", "overwrite", "create":
		if len(parts) != 4 {
			return nil, fmt.Errorf("bad cut spec %q", spec)
		}
		switch parts[1] {
		case "journal":
			p.Type = storage.TypeJournal
		case "manifest":
			p.Type = storage.TypeManifest
		case "table":
			p.Type = storage.TypeTable
		default:
			return nil, fmt.Errorf("bad file type in %q", spec)
		}
		if p.N, err = num(parts[2]); err != nil {
			return nil, err
		}
		if p.Delay, err = num(parts[3]); err != nil {
			return nil, err
		}
		if p.Delay < 1 {
			p.Delay = 1
		}
	default:
		return nil, fmt.Errorf("unknown cut kind in %q", spec)
	}
	return p, nil
}

// Arm starts counting events for the cut plan. Calls made before Arm (the
// initial open of a fresh database) never trigger a cut.
func (d *Disk) Arm() {
	d.mu.Lock()
	d.plan.armedAt = true
	d.mu.Unlock()
}

func (p *CutPlan) step() bool {
	if !p.armedAt {
		return false
	}
	p.ops++
	if p.Kind == "op" && p.ops >= p.N {
		return true
	}
	if p.armed {
		p.countdown--
		if p.countdown <= 0 {
			return true
		}
	}
	return false
}

func (p *CutPlan) match() {
	p.matches++
	if p.matches == p.N {
		p.armed = true
		p.countdown = p.Delay
	}
}

func (p *CutPlan) afterWrite(ft storage.FileType, overStable bool) {
	if !p.armedAt || ft != p.Type {
		return
	}
	if p.Kind == "write" || (p.Kind == "overwrite" && overStable) {
		p.match()
	}
}

func (p *CutPlan) afterCreate(ft storage.FileType) {
	if p.armedAt && p.Kind == "create" && ft == p.Type {
		p.match()
	}
}
