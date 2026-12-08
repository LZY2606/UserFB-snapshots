package aof

import (
	"context"
	"io"
	"os"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	rdb "github.com/hdt3213/rdb/core"

	"github.com/hdt3213/godis/config"

	"github.com/hdt3213/godis/interface/database"
	"github.com/hdt3213/godis/lib/logger"
	"github.com/hdt3213/godis/lib/utils"
	"github.com/hdt3213/godis/redis/connection"
	"github.com/hdt3213/godis/redis/parser"
	"github.com/hdt3213/godis/redis/protocol"
)

// CmdLine is alias for [][]byte, represents a command line
type CmdLine = [][]byte

const (
	aofQueueSize = 1 << 20
)

const (
	// FsyncAlways do fsync for every command
	FsyncAlways = "always"
	// FsyncEverySec do fsync every second
	FsyncEverySec = "everysec"
	// FsyncNo lets operating system decides when to do fsync
	FsyncNo = "no"
)

type payload struct {
	cmdLine CmdLine
	dbIndex int
}

// Listener will be called-back after receiving a aof payload
// with a listener we can forward the updates to slave nodes etc.
type Listener interface {
	// Callback will be called-back after receiving a aof payload
	Callback([]CmdLine)
}

// Persister receive msgs from channel and write to AOF file
type Persister struct {
	ctx    context.Context
	cancel context.CancelFunc
	db     database.DBEngine
	// tmpDBMaker builds an auxiliary engine used to replay the AOF during rewrite
	tmpDBMaker func() database.DBEngine
	// aofChan is the channel to receive aof payload(listenCmd will send payload to this channel)
	// it is nil in FsyncAlways mode, where SaveCmdLine writes the file inline
	aofChan chan *payload
	// aofFile is the file handler of aof file
	aofFile *os.File
	// aofFilename is the path of aof file
	aofFilename string
	// aofFsync is the strategy of fsync
	aofFsync string
	// aof goroutine will send msg to main goroutine through this channel when aof tasks finished and ready to shut down
	aofFinished chan struct{}
	closeOnce   sync.Once
	// closeMu guards the shutdown flag and aofChan closing; readers (writers)
	// take it shared so it never blocks the drain goroutine
	closeMu sync.RWMutex
	// closed is set by Close so late SaveCmdLine calls become no-ops
	closed bool

	// mu serializes every mutation of the live AOF file: command writes,
	// fsyncs, the current-db pointer as well as the file swap done by rewrite.
	// There is always exactly one file image being appended to.
	mu        sync.Mutex
	currentDB int
	listeners map[Listener]struct{}
	// reuse cmdLine buffer
	buffer []CmdLine

	// In FsyncAlways mode every acknowledged command must be covered by an
	// fsync that started after the command was written. dirtySeq stamps each
	// write, fsyncedSeq records up to which stamp the finished fsync rounds
	// have reached. Concurrent writers therefore coalesce onto the fsync
	// round already in flight instead of issuing one fsync per command.
	dirtySeq    atomic.Uint64
	fsyncedSeq  atomic.Uint64
	syncMu      sync.Mutex
	syncCond    *sync.Cond
	syncRunning bool
	lastSyncErr error

	// rewriteMu makes sure only one rewrite/save snapshot swaps the live file
	// at a time. Triggers arriving while another rewrite is running wait for
	// their turn and then run their own rewrite, so BGREWRITEAOF can be fired
	// repeatedly and concurrently without corrupting the file.
	rewriteMu sync.Mutex
}

// NewPersister creates a new aof.Persister
func NewPersister(db database.DBEngine, filename string, load bool, fsync string, tmpDBMaker func() database.DBEngine) (*Persister, error) {
	persister := &Persister{}
	persister.aofFilename = filename
	persister.aofFsync = strings.ToLower(fsync)
	persister.db = db
	persister.tmpDBMaker = tmpDBMaker
	persister.currentDB = 0
	persister.syncCond = sync.NewCond(&persister.syncMu)
	// load aof file if needed
	if load {
		persister.LoadAof(0)
	}
	aofFile, err := os.OpenFile(persister.aofFilename, os.O_APPEND|os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		return nil, err
	}
	persister.aofFile = aofFile
	persister.aofChan = make(chan *payload, aofQueueSize)
	persister.aofFinished = make(chan struct{})
	persister.listeners = make(map[Listener]struct{})
	// start aof goroutine to write aof file in background and fsync periodically if needed (see fsyncEverySecond)
	go func() {
		persister.listenCmd()
	}()
	ctx, cancel := context.WithCancel(context.Background())
	persister.ctx = ctx
	persister.cancel = cancel
	// fsync every second if needed
	if persister.aofFsync == FsyncEverySec {
		persister.fsyncEverySecond()
	}
	return persister, nil
}

// RemoveListener removes a listener from aof handler, so we can close the listener
func (persister *Persister) RemoveListener(listener Listener) {
	persister.mu.Lock()
	defer persister.mu.Unlock()
	delete(persister.listeners, listener)
}

// SaveCmdLine send command to aof goroutine through channel
func (persister *Persister) SaveCmdLine(dbIndex int, cmdLine CmdLine) {
	// aofChan will be set as nil temporarily during load aof see Persister.LoadAof
	if persister.aofChan == nil {
		return
	}
	persister.closeMu.RLock()
	if persister.closed {
		// the persister is shutting down, late writes are dropped instead of
		// panicking on a closed file or a closed channel
		persister.closeMu.RUnlock()
		return
	}

	if persister.aofFsync == FsyncAlways {
		persister.closeMu.RUnlock()
		persister.writeAofAlways(dbIndex, cmdLine)
		return
	}

	// the shared lock is released by the drain goroutine's channel receive
	// path only after Close has finished closing the channel, so this send can
	// never race a closed channel
	persister.aofChan <- &payload{
		cmdLine: cmdLine,
		dbIndex: dbIndex,
	}
	persister.closeMu.RUnlock()
}

// listenCmd listen aof channel and write into file
func (persister *Persister) listenCmd() {
	for p := range persister.aofChan {
		persister.writeAof(p)
	}
	persister.aofFinished <- struct{}{}
}

func (persister *Persister) writeAof(p *payload) {
	persister.mu.Lock()
	defer persister.mu.Unlock()
	if err := persister.appendLocked(p.dbIndex, p.cmdLine); err != nil {
		logger.Warn(err)
	}
}

// writeAofAlways writes one command and only returns once an fsync covering
// this write has finished. Concurrent invocations share a single in-flight
// fsync round, so the per-command durability contract is kept without
// serializing all writers behind a fsync syscall.
func (persister *Persister) writeAofAlways(dbIndex int, cmdLine CmdLine) {
	persister.mu.Lock()
	if persister.aofFile == nil {
		// Close won the lock and shut the file down, drop this late write
		persister.mu.Unlock()
		return
	}
	if err := persister.appendLocked(dbIndex, cmdLine); err != nil {
		persister.mu.Unlock()
		logger.Warn(err)
		return
	}
	seq := persister.dirtySeq.Add(1)
	persister.mu.Unlock()

	if err := persister.fsyncBarrier(seq); err != nil {
		logger.Warn(err)
	}
}

// appendLocked appends a SELECT (when the database changed) and the command
// itself, then notifies listeners. Caller must hold persister.mu.
func (persister *Persister) appendLocked(dbIndex int, cmdLine CmdLine) error {
	persister.buffer = persister.buffer[:0] // reuse underlying array
	// ensure aof is in the right database
	if dbIndex != persister.currentDB {
		// select db
		selectCmd := utils.ToCmdLine("SELECT", strconv.Itoa(dbIndex))
		persister.buffer = append(persister.buffer, selectCmd)
		data := protocol.MakeMultiBulkReply(selectCmd).ToBytes()
		if _, err := persister.aofFile.Write(data); err != nil {
			return err
		}
		persister.currentDB = dbIndex
	}
	// save command
	data := protocol.MakeMultiBulkReply(cmdLine).ToBytes()
	persister.buffer = append(persister.buffer, cmdLine)
	if _, err := persister.aofFile.Write(data); err != nil {
		return err
	}
	for listener := range persister.listeners {
		listener.Callback(persister.buffer)
	}
	return nil
}

// fsyncBarrier blocks until an fsync round covering the write stamped seq
// (inclusive) has finished. At most one fsync is in flight at a time.
// A round only covers writes whose append completed before the round's fsync
// started; a writer joining later waits for the following round.
func (persister *Persister) fsyncBarrier(seq uint64) error {
	persister.syncMu.Lock()
	for persister.fsyncedSeq.Load() < seq {
		if persister.syncRunning {
			// another goroutine is driving a round, wait for its result
			persister.syncCond.Wait()
			continue
		}
		persister.syncRunning = true
		persister.syncMu.Unlock()

		// snapshot under mu: every write with seq <= cutoff has already been
		// appended when this fsync starts, hence it is covered by the round
		persister.mu.Lock()
		file := persister.aofFile
		cutoff := persister.dirtySeq.Load()
		persister.mu.Unlock()

		var err error
		if file != nil {
			err = file.Sync()
		}

		persister.syncMu.Lock()
		persister.lastSyncErr = err
		// an fsync error is logged by the caller, like the old implementation,
		// but unblock waiters instead of stalling every writer forever
		if cutoff > persister.fsyncedSeq.Load() {
			persister.fsyncedSeq.Store(cutoff)
		}
		persister.syncRunning = false
		persister.syncCond.Broadcast()
	}
	err := persister.lastSyncErr
	persister.syncMu.Unlock()
	return err
}

// LoadAof read aof file, can only be used before Persister.listenCmd started
func (persister *Persister) LoadAof(maxBytes int) {
	// persister.db.Exec may call persister.AddAof
	// delete aofChan to prevent loaded commands back into aofChan
	aofChan := persister.aofChan
	persister.aofChan = nil
	defer func(aofChan chan *payload) {
		persister.aofChan = aofChan
	}(aofChan)

	file, err := os.Open(persister.aofFilename)
	if err != nil {
		if _, ok := err.(*os.PathError); ok {
			return
		}
		logger.Warn(err)
		return
	}
	defer file.Close()

	// load rdb preamble if needed
	decoder := rdb.NewDecoder(file)
	err = persister.db.LoadRDB(decoder)
	if err != nil {
		// no rdb preamble
		_, _ = file.Seek(0, io.SeekStart)
	} else {
		// has rdb preamble
		_, _ = file.Seek(int64(decoder.GetReadCount())+1, io.SeekStart)
		maxBytes = maxBytes - decoder.GetReadCount()
	}
	var reader io.Reader
	if maxBytes > 0 {
		reader = io.LimitReader(file, int64(maxBytes))
	} else {
		reader = file
	}
	ch := parser.ParseStream(reader)
	fakeConn := connection.NewFakeConn() // only used for save dbIndex
	for p := range ch {
		if p.Err != nil {
			// A kill -9 may leave a half-written command at the tail of the
			// file. Everything before it is already complete, so stop loading
			// here instead of failing the whole startup.
			if p.Err != io.EOF {
				logger.Warn("aof load stopped at: " + p.Err.Error())
			}
			break
		}
		if p.Data == nil {
			logger.Error("empty payload")
			continue
		}
		r, ok := p.Data.(*protocol.MultiBulkReply)
		if !ok {
			logger.Error("require multi bulk protocol")
			continue
		}
		// a truncated trailing command may parse into a malformed line,
		// never let it crash the loading procedure
		if len(r.Args) == 0 {
			logger.Warn("aof load skipped empty command")
			continue
		}
		func() {
			defer func() {
				if e := recover(); e != nil {
					logger.Error("aof load skipped a bad command: ", e)
				}
			}()
			ret := persister.db.Exec(fakeConn, r.Args)
			if protocol.IsErrorReply(ret) {
				logger.Error("exec err", string(ret.ToBytes()))
			}
		}()
		if strings.ToLower(string(r.Args[0])) == "select" && len(r.Args) >= 2 {
			// execSelect success, here must be no error
			dbIndex, err := strconv.Atoi(string(r.Args[1]))
			if err == nil {
				persister.currentDB = dbIndex
			}
		}
	}
}

// Fsync flushes aof file to disk
func (persister *Persister) Fsync() {
	persister.mu.Lock()
	defer persister.mu.Unlock()
	if persister.aofFile == nil {
		return
	}
	if err := persister.aofFile.Sync(); err != nil {
		logger.Errorf("fsync failed: %v", err)
	}
}

// Close gracefully stops aof persistence procedure
func (persister *Persister) Close() {
	if persister == nil {
		return
	}
	persister.closeOnce.Do(func() {
		// block new writers and wait for in-flight channel sends to finish
		persister.closeMu.Lock()
		persister.closed = true
		if persister.aofChan != nil {
			close(persister.aofChan)
		}
		persister.closeMu.Unlock()
		if persister.aofChan != nil {
			<-persister.aofFinished // wait for aof finished
		}
		persister.mu.Lock()
		if persister.aofFile != nil {
			// flush everything still sitting in the page cache so a graceful
			// shutdown never loses acknowledged writes
			if err := persister.aofFile.Sync(); err != nil {
				logger.Warn(err)
			}
			if err := persister.aofFile.Close(); err != nil {
				logger.Warn(err)
			}
			persister.aofFile = nil
		}
		persister.mu.Unlock()
		persister.cancel()
	})
}

// fsyncEverySecond fsync aof file every second
func (persister *Persister) fsyncEverySecond() {
	ticker := time.NewTicker(time.Second)
	go func() {
		for {
			select {
			case <-ticker.C:
				persister.Fsync()
			case <-persister.ctx.Done():
				return
			}
		}
	}()
}

func (persister *Persister) generateAof(ctx *RewriteCtx) error {
	// rewrite aof tmpFile
	tmpFile := ctx.tmpFile
	// load aof tmpFile
	tmpAof := persister.newRewriteHandler()
	tmpAof.LoadAof(int(ctx.fileSize))
	for i := 0; i < config.Properties.Databases; i++ {
		// select db
		data := protocol.MakeMultiBulkReply(utils.ToCmdLine("SELECT", strconv.Itoa(i))).ToBytes()
		_, err := tmpFile.Write(data)
		if err != nil {
			return err
		}
		// dump db
		tmpAof.db.ForEach(i, func(key string, entity *database.DataEntity, expiration *time.Time) bool {
			cmd := EntityToCmd(key, entity)
			if cmd != nil {
				_, _ = tmpFile.Write(cmd.ToBytes())
			}
			if expiration != nil {
				cmd := MakeExpireCmd(key, *expiration)
				if cmd != nil {
					_, _ = tmpFile.Write(cmd.ToBytes())
				}
			}
			return true
		})
	}
	return nil
}
