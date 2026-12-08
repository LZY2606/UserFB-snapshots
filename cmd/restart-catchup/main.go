// Command restart-catchup replays a common deployment pattern: litestream is
// stopped (deploy, crash, host reboot) while the application keeps writing and
// checkpointing, then litestream is started again. It reports how long the
// restarted replicator needs to catch up and restores the replica to check it
// against the live database.
package main

import (
	"context"
	"crypto/sha256"
	"database/sql"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log/slog"
	"math/rand"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/benbjohnson/litestream"
	"github.com/benbjohnson/litestream/file"
	_ "github.com/mattn/go-sqlite3"
)

type env struct {
	dir   string
	path  string
	repl  string
	app   *sql.DB
	rnd   *rand.Rand
	maxID int
	ls    *litestream.DB
	r     *litestream.Replica
}

func must(err error) {
	if err != nil {
		panic(err)
	}
}

func (e *env) openApp() {
	app, err := sql.Open("sqlite3", e.path+"?_busy_timeout=5000")
	must(err)
	app.SetMaxOpenConns(1)
	app.SetMaxIdleConns(1)
	var mode string
	must(app.QueryRow(`PRAGMA journal_mode=wal`).Scan(&mode))
	_, err = app.Exec(`PRAGMA wal_autocheckpoint=0`)
	must(err)
	_, err = app.Exec(`CREATE TABLE IF NOT EXISTS kv (id INTEGER PRIMARY KEY, v BLOB NOT NULL)`)
	must(err)
	_, err = app.Exec(`CREATE INDEX IF NOT EXISTS kv_v ON kv(substr(v,1,8))`)
	must(err)
	e.app = app
}

func (e *env) closeApp() { must(e.app.Close()); e.app = nil }

func (e *env) exec(q string) {
	_, err := e.app.Exec(q)
	must(err)
}

func (e *env) blob(n int) []byte {
	b := make([]byte, n)
	e.rnd.Read(b)
	return b
}

// txn writes one transaction of k statements.
func (e *env) txn(k, vmin, vmax int) {
	tx, err := e.app.Begin()
	must(err)
	for i := 0; i < k; i++ {
		op := e.rnd.Intn(10)
		switch {
		case op < 6 || e.maxID < 10:
			e.maxID++
			_, err = tx.Exec(`INSERT INTO kv (id, v) VALUES (?, ?)`, e.maxID, e.blob(vmin+e.rnd.Intn(vmax-vmin+1)))
		case op < 9:
			_, err = tx.Exec(`UPDATE kv SET v = ? WHERE id = ?`, e.blob(vmin+e.rnd.Intn(vmax-vmin+1)), 1+e.rnd.Intn(e.maxID))
		default:
			_, err = tx.Exec(`DELETE FROM kv WHERE id = ?`, 1+e.rnd.Intn(e.maxID))
		}
		must(err)
	}
	must(tx.Commit())
}

func (e *env) startLS(minPN int) {
	db := litestream.NewDB(e.path)
	db.MonitorInterval = 0
	db.CheckpointInterval = 0
	db.MinCheckpointPageN = minPN
	db.MaxCheckpointPageN = 0
	db.TruncatePageN = 0
	db.Logger = slog.New(slog.NewTextHandler(io.Discard, nil))
	if os.Getenv("HQDEBUG") != "" {
		db.Logger = slog.New(slog.NewTextHandler(os.Stderr, nil))
	}
	r := litestream.NewReplica(db, "file")
	r.Client = file.NewReplicaClient(e.repl)
	r.MonitorEnabled = false
	db.Replicas = []*litestream.Replica{r}
	must(db.Open())
	e.ls, e.r = db, r
}

func (e *env) sync() {
	ctx := context.Background()
	if err := e.ls.Sync(ctx); err != nil {
		panic(fmt.Errorf("db sync: %w", err))
	}
	if err := e.r.Sync(ctx); err != nil {
		panic(fmt.Errorf("replica sync: %w", err))
	}
}

func (e *env) stopLS() { must(e.ls.Close()); e.ls, e.r = nil, nil }

func (e *env) digest(db *sql.DB) (string, int) {
	rows, err := db.Query(`SELECT id, v FROM kv ORDER BY id`)
	must(err)
	defer rows.Close()
	h := sha256.New()
	n := 0
	for rows.Next() {
		var id int64
		var v []byte
		must(rows.Scan(&id, &v))
		fmt.Fprintf(h, "%d:%x;", id, v)
		n++
	}
	must(rows.Err())
	return hex.EncodeToString(h.Sum(nil)), n
}

// restoreCheck restores the latest generation and compares it with want.
func (e *env) restoreCheck(tag, want string) error {
	ctx := context.Background()
	r := litestream.NewReplica(nil, "file")
	r.Client = file.NewReplicaClient(e.repl)
	opt := litestream.NewRestoreOptions()
	gen, _, err := r.CalcRestoreTarget(ctx, opt)
	if err != nil {
		return fmt.Errorf("%s: calc target: %v", tag, err)
	} else if gen == "" {
		return fmt.Errorf("%s: no generation", tag)
	}
	opt.Generation = gen
	opt.OutputPath = filepath.Join(e.dir, "restore-"+tag+".db")
	if err := r.Restore(ctx, opt); err != nil {
		return fmt.Errorf("%s: restore: %v", tag, err)
	}
	rdb, err := sql.Open("sqlite3", opt.OutputPath)
	if err != nil {
		return err
	}
	defer rdb.Close()
	var ic string
	if err := rdb.QueryRow(`PRAGMA integrity_check`).Scan(&ic); err != nil {
		return fmt.Errorf("%s: integrity: %v", tag, err)
	} else if ic != "ok" {
		return fmt.Errorf("%s: integrity_check=%q", tag, ic)
	}
	var got string
	var n int
	func() {
		defer func() {
			if p := recover(); p != nil {
				err = fmt.Errorf("%v", p)
			}
		}()
		got, n = e.digest(rdb)
	}()
	if err != nil {
		return fmt.Errorf("%s: read restored: %v", tag, err)
	}
	if got != want {
		return fmt.Errorf("%s: restored content differs (rows=%d)", tag, n)
	}
	return nil
}

type result struct {
	Scenario string  `json:"checkpoint"`
	OK       bool    `json:"ok"`
	Err      string  `json:"err,omitempty"`
	CatchMS  float64 `json:"catch_ms"`
	NewGen   bool    `json:"new_gen"`
}

func run(name, dir string, seed int64, bulkMB, writesBefore, writesAfter int, restore bool) (res result) {
	res.Scenario = name
	defer func() {
		if p := recover(); p != nil {
			res.OK = false
			res.Err = fmt.Sprint(p)
		}
	}()
	e := &env{dir: dir, path: filepath.Join(dir, "app.db"), repl: filepath.Join(dir, "replica"), rnd: rand.New(rand.NewSource(seed))}
	e.openApp()

	// Optional bulk history loaded before replication starts.
	if bulkMB > 0 {
		for written := 0; written < bulkMB<<20; {
			tx, err := e.app.Begin()
			must(err)
			for i := 0; i < 2000; i++ {
				e.maxID++
				b := e.blob(900 + e.rnd.Intn(400))
				written += len(b)
				_, err = tx.Exec(`INSERT INTO kv (id, v) VALUES (?, ?)`, e.maxID, b)
				must(err)
			}
			must(tx.Commit())
		}
		e.exec(`PRAGMA wal_checkpoint(TRUNCATE)`)
	}

	// Phase 1: build a WAL high-water mark with litestream running, then a
	// mid-sized current cycle so the shadow WAL end sits inside the file.
	minPN := 400
	e.startLS(minPN)
	for i := 0; i < 60; i++ {
		e.txn(40, 400, 1600)
		if i%3 == 0 {
			e.sync()
		}
	}
	e.sync()
	must(e.ls.Checkpoint(context.Background(), litestream.CheckpointModeRestart))
	e.sync()
	for i := 0; i < 8; i++ {
		e.txn(12, 300, 1200)
		e.sync()
	}
	gen0, err := e.ls.CurrentGeneration()
	must(err)
	e.stopLS()

	// While litestream is down the application keeps writing and runs its
	// own checkpoint.
	for i := 0; i < writesBefore; i++ {
		e.txn(8, 300, 1200)
	}
	switch name {
	case "none":
	case "passive", "restart", "truncate":
		e.exec(`PRAGMA wal_checkpoint(` + strings.ToUpper(name) + `)`)
	default:
		panic("unknown checkpoint mode " + name)
	}
	for i := 0; i < writesAfter; i++ {
		e.txn(3, 100, 300)
	}

	// Restart litestream and time catch-up.
	t0 := time.Now()
	e.startLS(minPN)
	e.sync()
	res.CatchMS = float64(time.Since(t0).Microseconds()) / 1000
	gen1, err := e.ls.CurrentGeneration()
	must(err)
	res.NewGen = gen1 != gen0
	if !restore {
		e.stopLS()
		e.closeApp()
		res.OK = true
		return res
	}
	want1, _ := e.digest(e.app)
	if err := e.restoreCheck("catchup", want1); err != nil {
		panic(err)
	}

	// Phase 3: keep writing through a litestream checkpoint and verify again.
	for i := 0; i < 10; i++ {
		e.txn(10, 300, 1200)
		e.sync()
	}
	must(e.ls.Checkpoint(context.Background(), litestream.CheckpointModeRestart))
	for i := 0; i < 4; i++ {
		e.txn(6, 300, 1200)
		e.sync()
	}
	want2, _ := e.digest(e.app)
	e.stopLS()
	if err := e.restoreCheck("final", want2); err != nil {
		panic(err)
	}
	e.closeApp()
	res.OK = true
	return res
}

func main() {
	scen := flag.String("checkpoint", "restart", "checkpoint run by the app while litestream is down: none, passive, restart, truncate")
	dir := flag.String("dir", "", "working directory (default: new temp dir)")
	before := flag.Int("writes-before", 4, "app transactions before its checkpoint")
	after := flag.Int("writes-after", 3, "app transactions after its checkpoint")
	seed := flag.Int64("seed", 1, "")
	bulk := flag.Int("bulk", 0, "MiB of history loaded before replication")
	restore := flag.Bool("restore", true, "restore and compare")
	flag.Parse()
	slog.SetDefault(slog.New(slog.NewTextHandler(io.Discard, nil)))
	if *dir == "" {
		d, err := os.MkdirTemp("", "restart-catchup-")
		must(err)
		*dir = d
		defer os.RemoveAll(d)
	}
	must(os.MkdirAll(*dir, 0755))
	res := run(*scen, *dir, *seed, *bulk, *before, *after, *restore)
	json.NewEncoder(os.Stdout).Encode(res)
	if !res.OK {
		os.Exit(1)
	}
}
