// Command aofsoak drives an embedded godis server with concurrent writers
// while AOF rewrites run in the background, then restarts from the AOF and
// compares the reloaded dataset with the one that was in memory.
package main

import (
	"bytes"
	"flag"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"sync"
	"sync/atomic"
	"time"

	"github.com/hdt3213/godis/config"
	"github.com/hdt3213/godis/database"
	"github.com/hdt3213/godis/datastruct/dict"
	List "github.com/hdt3213/godis/datastruct/list"
	"github.com/hdt3213/godis/datastruct/set"
	SortedSet "github.com/hdt3213/godis/datastruct/sortedset"
	idb "github.com/hdt3213/godis/interface/database"
	"github.com/hdt3213/godis/lib/logger"
	"github.com/hdt3213/godis/lib/utils"
	"github.com/hdt3213/godis/redis/connection"
	"github.com/hdt3213/godis/redis/protocol"
)

func main() {
	writers := flag.Int("writers", 16, "concurrent writer clients")
	dur := flag.Duration("duration", 3*time.Second, "how long writers run")
	rewriters := flag.Int("rewriters", 2, "clients issuing REWRITEAOF in a loop")
	pause := flag.Duration("rewrite-pause", 200*time.Millisecond, "pause between REWRITEAOF calls per rewriter")
	keys := flag.Int("keys", 2000, "key space per writer")
	dbs := flag.Int("databases", 4, "number of databases")
	seed := flag.Int64("seed", 1, "random seed")
	fsync := flag.String("appendfsync", "always", "appendfsync policy")
	dir := flag.String("dir", "", "data directory (default: fresh temp dir)")
	flag.Parse()

	logger.Setup(&logger.Settings{Path: os.TempDir(), Name: "aofsoak", Ext: "log", TimeFormat: "2006-01-02"})

	if *dir == "" {
		d, err := os.MkdirTemp("", "aofsoak-")
		if err != nil {
			panic(err)
		}
		defer os.RemoveAll(d)
		*dir = d
	}
	config.Properties = &config.ServerProperties{
		Dir:            *dir,
		AppendOnly:     true,
		AppendFilename: filepath.Join(*dir, "appendonly.aof"),
		AppendFsync:    *fsync,
		Databases:      *dbs,
	}

	srv := database.NewStandaloneServer()

	var ops int64
	var stop atomic.Bool
	var wg sync.WaitGroup
	start := time.Now()
	for w := 0; w < *writers; w++ {
		wg.Add(1)
		go func(w int) {
			defer wg.Done()
			r := rand.New(rand.NewSource(*seed*1000 + int64(w)))
			conn := connection.NewFakeConn()
			conn.SelectDB(w % *dbs)
			p := "w" + strconv.Itoa(w) + ":"
			for i := 0; !stop.Load(); i++ {
				k := strconv.Itoa(r.Intn(*keys))
				var cmd [][]byte
				switch n := r.Intn(100); {
				case n < 40:
					cmd = utils.ToCmdLine("SET", p+"s"+k, strconv.Itoa(i))
				case n < 55:
					cmd = utils.ToCmdLine("INCR", p+"c"+strconv.Itoa(r.Intn(16)))
				case n < 70:
					cmd = utils.ToCmdLine("HSET", p+"h"+strconv.Itoa(r.Intn(64)), "f"+k, strconv.Itoa(i))
				case n < 80:
					cmd = utils.ToCmdLine("RPUSH", p+"l"+strconv.Itoa(r.Intn(32)), strconv.Itoa(i))
				case n < 88:
					cmd = utils.ToCmdLine("SADD", p+"t"+strconv.Itoa(r.Intn(32)), k)
				case n < 94:
					cmd = utils.ToCmdLine("ZADD", p+"z"+strconv.Itoa(r.Intn(16)), strconv.Itoa(i%997), k)
				default:
					cmd = utils.ToCmdLine("DEL", p+"s"+k)
				}
				if rep := srv.Exec(conn, cmd); protocol.IsErrorReply(rep) {
					fmt.Fprintf(os.Stderr, "writer %d: %s\n", w, rep.ToBytes())
					os.Exit(2)
				}
				atomic.AddInt64(&ops, 1)
				if w == 0 && i%5000 == 4999 {
					// client 0 occasionally hops between databases
					conn.SelectDB(r.Intn(*dbs))
					p = "w0d" + strconv.Itoa(conn.GetDBIndex()) + ":"
				}
			}
		}(w)
	}
	var rewrites int64
	var rwg sync.WaitGroup
	for j := 0; j < *rewriters; j++ {
		rwg.Add(1)
		go func(j int) {
			defer rwg.Done()
			conn := connection.NewFakeConn()
			time.Sleep(time.Duration(j) * *pause / time.Duration(*rewriters+1))
			for !stop.Load() {
				time.Sleep(*pause)
				if rep := srv.Exec(conn, utils.ToCmdLine("REWRITEAOF")); protocol.IsErrorReply(rep) {
					fmt.Fprintf(os.Stderr, "rewrite: %s\n", rep.ToBytes())
				}
				atomic.AddInt64(&rewrites, 1)
			}
		}(j)
	}
	time.Sleep(*dur)
	stop.Store(true)
	wg.Wait()
	elapsed := time.Since(start)
	rwg.Wait()
	before := snapshot(srv, *dbs)
	srv.Close()

	fmt.Printf("writers=%d rewriters=%d duration=%s appendfsync=%s\n", *writers, *rewriters, *dur, *fsync)
	fmt.Printf("acknowledged writes: %d (%.0f ops/s), rewrites completed: %d\n", ops, float64(ops)/elapsed.Seconds(), rewrites)

	var after map[string]string
	func() {
		defer func() {
			if e := recover(); e != nil {
				fmt.Printf("restart from the AOF panicked: %v\n", e)
			}
		}()
		reloaded := database.NewStandaloneServer()
		after = snapshot(reloaded, *dbs)
		reloaded.Close()
	}()
	if after == nil {
		fmt.Println("FAIL: could not restart from the AOF")
		os.Exit(1)
	}
	missing, extra, diff := compare(before, after)
	fmt.Printf("keys in memory: %d, keys after reload: %d\n", len(before), len(after))
	fmt.Printf("after reload: %d keys missing, %d unexpected keys, %d keys with different value\n", missing, extra, diff)
	if missing+extra+diff > 0 {
		fmt.Println("FAIL: dataset reloaded from the AOF differs from the acknowledged dataset")
		os.Exit(1)
	}
	fmt.Println("OK")
}

func snapshot(srv *database.Server, dbs int) map[string]string {
	out := make(map[string]string)
	for i := 0; i < dbs; i++ {
		srv.ForEach(i, func(key string, e *idb.DataEntity, _ *time.Time) bool {
			out[strconv.Itoa(i)+"/"+key] = render(e)
			return true
		})
	}
	return out
}

func render(e *idb.DataEntity) string {
	var parts []string
	ordered := false
	switch v := e.Data.(type) {
	case []byte:
		return "s:" + string(v)
	case List.List:
		ordered = true
		v.ForEach(func(_ int, x interface{}) bool {
			parts = append(parts, string(x.([]byte)))
			return true
		})
	case dict.Dict:
		v.ForEach(func(k string, x interface{}) bool {
			parts = append(parts, k+"="+string(x.([]byte)))
			return true
		})
	case *set.Set:
		v.ForEach(func(m string) bool {
			parts = append(parts, m)
			return true
		})
	case *SortedSet.SortedSet:
		v.ForEachByRank(0, v.Len(), true, func(el *SortedSet.Element) bool {
			parts = append(parts, el.Member+"@"+strconv.FormatFloat(el.Score, 'g', -1, 64))
			return true
		})
	default:
		return fmt.Sprintf("?%T", v)
	}
	if !ordered {
		sort.Strings(parts)
	}
	var b bytes.Buffer
	b.WriteString(fmt.Sprintf("%T:", e.Data))
	for _, p := range parts {
		b.WriteString(p)
		b.WriteByte(',')
	}
	return b.String()
}

func compare(a, b map[string]string) (missing, extra, diff int) {
	for k, v := range a {
		w, ok := b[k]
		if !ok {
			missing++
		} else if v != w {
			diff++
		}
	}
	for k := range b {
		if _, ok := a[k]; !ok {
			extra++
		}
	}
	return
}
