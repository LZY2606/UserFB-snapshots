package aof

import (
	"io"
	"os"
	"path/filepath"
	"strconv"

	"github.com/hdt3213/godis/config"
	"github.com/hdt3213/godis/lib/logger"
	"github.com/hdt3213/godis/lib/utils"
	"github.com/hdt3213/godis/redis/protocol"
)

func (persister *Persister) newRewriteHandler() *Persister {
	h := &Persister{}
	h.aofFilename = persister.aofFilename
	h.db = persister.tmpDBMaker()
	return h
}

// RewriteCtx holds context of an AOF rewriting procedure
type RewriteCtx struct {
	tmpFile  *os.File // tmpFile is the file handler of aof tmpFile
	fileSize int64
	dbIdx    int // selected db index when startRewrite
}

// Rewrite carries out AOF rewrite. Triggers are serialized: a rewrite arriving
// while another one is in progress waits and runs its own rewrite afterwards,
// so BGREWRITEAOF/REWRITEAOF can be fired at any time, repeatedly and
// concurrently, without ever corrupting the on-disk file.
func (persister *Persister) Rewrite() error {
	persister.rewriteMu.Lock()
	defer persister.rewriteMu.Unlock()

	ctx, err := persister.StartRewrite()
	if err != nil {
		return err
	}
	if err = persister.DoRewrite(ctx); err != nil {
		_ = ctx.tmpFile.Close()
		_ = os.Remove(ctx.tmpFile.Name())
		return err
	}
	persister.FinishRewrite(ctx)
	return nil
}

// DoRewrite actually rewrite aof file
// makes DoRewrite public for testing only, please use Rewrite instead
func (persister *Persister) DoRewrite(ctx *RewriteCtx) (err error) {
	// start rewrite
	if !config.Properties.AofUseRdbPreamble {
		logger.Info("generate aof preamble")
		err = persister.generateAof(ctx)
	} else {
		logger.Info("generate rdb preamble")
		err = persister.generateRDB(ctx)
	}
	return err
}

// StartRewrite prepares rewrite procedure
func (persister *Persister) StartRewrite() (*RewriteCtx, error) {
	// take a consistent snapshot of the live file
	persister.mu.Lock()
	defer persister.mu.Unlock()

	err := persister.aofFile.Sync()
	if err != nil {
		logger.Warn("fsync failed")
		return nil, err
	}

	// get current aof file size
	fileInfo, _ := os.Stat(persister.aofFilename)
	filesize := fileInfo.Size()

	// create tmp file
	file, err := os.CreateTemp(config.GetTmpDir(), "*.aof")
	if err != nil {
		logger.Warn("tmp file create failed")
		return nil, err
	}
	return &RewriteCtx{
		tmpFile:  file,
		fileSize: filesize,
		dbIdx:    persister.currentDB,
	}, nil
}

// FinishRewrite finish rewrite procedure
func (persister *Persister) FinishRewrite(ctx *RewriteCtx) {
	// block new fsync rounds from starting and wait for the running round to
	// finish, so nobody can touch the file descriptor while we swap it
	persister.syncMu.Lock()
	defer persister.syncMu.Unlock()
	persister.mu.Lock()
	defer persister.mu.Unlock()

	tmpFile := ctx.tmpFile

	// copy commands executed during rewriting to tmpFile. No command can be
	// appended concurrently (mu is held) and the live file never shrinks, so
	// the tail starting at ctx.fileSize is exactly the missing delta.
	if err := persister.appendRewriteDelta(ctx); err != nil {
		logger.Error("aof rewrite failed: " + err.Error())
		_ = tmpFile.Close()
		_ = os.Remove(tmpFile.Name())
		return
	}

	// make the tmp file durable before it becomes the live file
	if err := tmpFile.Sync(); err != nil {
		logger.Error("tmp file fsync failed: " + err.Error())
		_ = tmpFile.Close()
		_ = os.Remove(tmpFile.Name())
		return
	}
	if err := tmpFile.Close(); err != nil {
		logger.Error("tmp file close failed: " + err.Error())
		_ = os.Remove(tmpFile.Name())
		return
	}

	oldFile := persister.aofFile
	// replace current aof file by tmp file atomically
	if err := os.Rename(tmpFile.Name(), persister.aofFilename); err != nil {
		logger.Warn(err)
		// the live file is untouched, only drop the abandoned tmp file
		_ = os.Remove(tmpFile.Name())
		return
	}
	// reopen aof file for further write
	aofFile, err := os.OpenFile(persister.aofFilename, os.O_APPEND|os.O_CREATE|os.O_RDWR, 0600)
	if err != nil {
		panic(err)
	}
	if oldFile != nil {
		_ = oldFile.Close()
	}
	persister.aofFile = aofFile

	// write select command again to resume aof file selected db
	// it should have the same db index with persister.currentDB
	data := protocol.MakeMultiBulkReply(utils.ToCmdLine("SELECT", strconv.Itoa(persister.currentDB))).ToBytes()
	if _, err := persister.aofFile.Write(data); err != nil {
		panic(err)
	}
	if err := persister.aofFile.Sync(); err != nil {
		logger.Warn(err)
	}
	// ensure the rename itself survives a power loss, otherwise a crash could
	// leave the directory entry pointing at the old, already-rewritten file
	if dir, err := os.Open(filepath.Dir(persister.aofFilename)); err == nil {
		_ = dir.Sync()
		_ = dir.Close()
	}
}

// appendRewriteDelta appends every live-AOF byte written after the rewrite
// snapshot to the tmp file, prefixing a SELECT matching the db at snapshot
// time. Caller holds persister.mu.
func (persister *Persister) appendRewriteDelta(ctx *RewriteCtx) error {
	src, err := os.Open(persister.aofFilename)
	if err != nil {
		return err
	}
	defer src.Close()

	if _, err := src.Seek(ctx.fileSize, io.SeekStart); err != nil {
		return err
	}
	// sync tmpFile's db index with online aofFile
	data := protocol.MakeMultiBulkReply(utils.ToCmdLine("SELECT", strconv.Itoa(ctx.dbIdx))).ToBytes()
	if _, err := ctx.tmpFile.Write(data); err != nil {
		return err
	}
	// copy data
	if _, err := io.Copy(ctx.tmpFile, src); err != nil {
		return err
	}
	return nil
}
