package consensus

import (
	"bytes"
	"fmt"
	"math/rand"
	"os"
	"path/filepath"
	"testing"
	"time"

	auto "github.com/cometbft/cometbft/libs/autofile"
)

// validatorSim writes the WAL the way a single validator does: messages from
// peers are written with Write, the node's own proposal/votes and the
// #ENDHEIGHT marker with WriteSync.
type validatorSim struct {
	t       testing.TB
	wal     *BaseWAL
	rng     *rand.Rand
	written []WALMessage // everything handed to the WAL, in order
	acked   int          // len(written) at the last successful WriteSync
	height  int64        // height currently being decided
}

func (v *validatorSim) write(msg WALMessage, sync bool) {
	v.t.Helper()
	var err error
	if sync {
		err = v.wal.WriteSync(msg)
	} else {
		err = v.wal.Write(msg)
	}
	if err != nil {
		v.t.Fatalf("wal write: %v", err)
	}
	v.written = append(v.written, msg)
	if sync {
		v.acked = len(v.written)
	}
}

func (v *validatorSim) payload(kind string, n int) []byte {
	b := make([]byte, n)
	v.rng.Read(b)
	copy(b, fmt.Sprintf("%s/h=%d/i=%d;", kind, v.height, len(v.written)))
	return b
}

// step writes one round step of the current height and calls onAck after
// each WriteSync.
func (v *validatorSim) runHeight(peerMsgs, size int, onAck func()) {
	own := []int{peerMsgs / 3, 2 * peerMsgs / 3, peerMsgs}
	next := 0
	for i := 0; i <= peerMsgs; i++ {
		if next < len(own) && i == own[next] {
			v.write(msgInfo{Msg: v.payload("own", size)}, true)
			onAck()
			next++
		}
		if i < peerMsgs {
			if i%7 == 3 {
				v.write(timeoutInfo{Duration: time.Second, Height: v.height, Round: 0, Step: RoundStepType(i % 8)}, false)
			} else {
				v.write(msgInfo{Msg: v.payload("peer", size/2+v.rng.Intn(size)), PeerID: fmt.Sprintf("peer%02d", i%11)}, false)
			}
		}
	}
	v.write(EndHeightMessage{Height: v.height}, true)
	onAck()
	v.height++
}

func copyDir(t testing.TB, src, dst string) {
	t.Helper()
	if err := os.MkdirAll(dst, 0o700); err != nil {
		t.Fatal(err)
	}
	ents, err := os.ReadDir(src)
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range ents {
		b, err := os.ReadFile(filepath.Join(src, e.Name()))
		if err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(filepath.Join(dst, e.Name()), b, 0o600); err != nil {
			t.Fatal(err)
		}
	}
}

func sameMsg(a, b WALMessage) bool {
	switch x := a.(type) {
	case msgInfo:
		y, ok := b.(msgInfo)
		return ok && x.PeerID == y.PeerID && bytes.Equal(x.Msg, y.Msg)
	default:
		return a == b
	}
}

type crashPoint struct {
	dir      string
	csHeight int64
	want     []WALMessage // messages that must be replayed
}

// TestWALCrashReplay takes a copy of the WAL directory right after every
// acknowledged WriteSync (what a kill -9 at that moment leaves behind),
// restarts a WAL on it and replays the current height.
func TestWALCrashReplay(t *testing.T) {
	root := t.TempDir()
	walFile := filepath.Join(root, "live", "wal")
	wal, err := NewWAL(walFile, auto.GroupHeadSizeLimit(8*1024))
	if err != nil {
		t.Fatal(err)
	}
	if err := wal.Start(); err != nil {
		t.Fatal(err)
	}
	v := &validatorSim{t: t, wal: wal, rng: rand.New(rand.NewSource(7)), height: 1}
	v.written = []WALMessage{EndHeightMessage{0}}
	v.acked = 1

	var points []crashPoint
	lastEnd := 1
	onAck := func() {
		if _, ok := v.written[v.acked-1].(EndHeightMessage); ok {
			lastEnd = v.acked
			return // replaying an empty height is not interesting
		}
		dir := filepath.Join(root, fmt.Sprintf("crash%03d", len(points)))
		copyDir(t, filepath.Dir(walFile), dir)
		points = append(points, crashPoint{dir: dir, csHeight: v.height,
			want: append([]WALMessage(nil), v.written[lastEnd:v.acked]...)})
	}
	for i := 0; i < 12; i++ {
		v.runHeight(24, 220, onAck)
	}
	if err := wal.Stop(); err != nil {
		t.Fatal(err)
	}

	bad := 0
	for i, p := range points {
		got, err := replayOnce(filepath.Join(p.dir, "wal"), p.csHeight)
		ok := err == nil && len(got) == len(p.want)
		for j := 0; ok && j < len(got); j++ {
			ok = sameMsg(got[j].Msg, p.want[j])
		}
		if !ok {
			bad++
			t.Errorf("crash point %d (height %d): replayed %d of %d messages, err=%v",
				i, p.csHeight, len(got), len(p.want), err)
		}
	}
	t.Logf("%d crash points, %d replayed incorrectly", len(points), bad)
}

func replayOnce(walFile string, csHeight int64) ([]*TimedWALMessage, error) {
	wal, err := NewWAL(walFile)
	if err != nil {
		return nil, err
	}
	if err := wal.Start(); err != nil {
		return nil, err
	}
	defer wal.Stop()
	var got []*TimedWALMessage
	err = CatchupReplay(wal, csHeight, 1, func(m *TimedWALMessage) error {
		got = append(got, m)
		return nil
	})
	return got, err
}

// TestWALWriteThroughput reports how many heights per second the WAL
// sustains, in blocks of heights, with real fsyncs.
func TestWALWriteThroughput(t *testing.T) {
	if testing.Short() {
		t.Skip("uses fsync")
	}
	walFile := filepath.Join(t.TempDir(), "wal")
	wal, err := NewWAL(walFile, auto.GroupHeadSizeLimit(16*1024))
	if err != nil {
		t.Fatal(err)
	}
	if err := wal.Start(); err != nil {
		t.Fatal(err)
	}
	defer wal.Stop()
	v := &validatorSim{t: t, wal: wal, rng: rand.New(rand.NewSource(1)), height: 1}
	const block = 8
	for b := 0; b < 4; b++ {
		start := time.Now()
		for i := 0; i < block; i++ {
			v.runHeight(30, 200, func() {})
		}
		el := time.Since(start)
		t.Logf("heights %3d-%3d: %6.1f heights/s (%v), files in group: %d",
			v.height-block, v.height-1, float64(block)/el.Seconds(), el.Round(time.Millisecond), wal.Group().MaxIndex()+1)
	}
}
