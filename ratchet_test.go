package main

import (
	"bytes"
	"errors"
	"strings"
	"testing"
)

// memStore 内存版 Store，可切换失败开关。
type memStore struct {
	saved *State
	fail  bool
}

func (m *memStore) Save(s *State) error {
	if m.fail {
		return errSimulated
	}
	m.saved = s.clone()
	return nil
}

func (m *memStore) Failing() bool  { return m.fail }
func (m *memStore) SetFail(b bool) { m.fail = b }

var errSimulated = errors.New("模拟持久化失败")

func newTestEngine(t *testing.T) (*Engine, *memStore) {
	t.Helper()
	st, err := NewState([]byte{1, 2, 3, 4, 5, 6, 7, 8}, bytes.Repeat([]byte{0xAB}, 32))
	if err != nil {
		t.Fatal(err)
	}
	ms := &memStore{}
	return NewEngine(ms, st), ms
}

func sendN(t *testing.T, e *Engine, n int, prefix string) [][]byte {
	t.Helper()
	var frames [][]byte
	for i := 0; i < n; i++ {
		f, idx, reused, err := e.Send(prefix+string(rune('a'+i)), prefix+"-payload-"+string(rune('a'+i)))
		if err != nil {
			t.Fatal(err)
		}
		if reused || idx != uint64(i) {
			t.Fatalf("idx=%d reused=%v", idx, reused)
		}
		frames = append(frames, f)
	}
	return frames
}

func TestOutOfOrderAndDuplicate(t *testing.T) {
	e, _ := newTestEngine(t)
	frames := sendN(t, e, 3, "m")
	// 乱序：2, 0, 1
	for _, i := range []int{2, 0, 1} {
		if _, _, err := e.Receive(frames[i]); err != nil {
			t.Fatalf("接收 #%d 失败: %v", i, err)
		}
	}
	if got := e.Snapshot().RecvN; got != 3 {
		t.Fatalf("RecvN=%d, 期望 3", got)
	}
	if got := e.Snapshot().SkippedCount; got != 0 {
		t.Fatalf("跳过缓存=%d, 期望 0", got)
	}
	// 重复 0 拒绝
	if _, _, err := e.Receive(frames[0]); err == nil || !strings.Contains(err.Error(), "重复") {
		t.Fatalf("重复消息应被拒绝, err=%v", err)
	}
}

func TestTamperedTagNotCommitted(t *testing.T) {
	e, _ := newTestEngine(t)
	frames := sendN(t, e, 4, "t")
	// 篡改 #3 的标签
	bad := append([]byte(nil), frames[3]...)
	bad[len(bad)-1] ^= 1
	if _, _, err := e.Receive(bad); err == nil {
		t.Fatal("篡改帧应被拒绝")
	}
	s := e.Snapshot()
	if s.RecvN != 0 || s.SkippedCount != 0 {
		t.Fatalf("篡改后状态不应变化: RecvN=%d skipped=%d", s.RecvN, s.SkippedCount)
	}
	// 原帧仍可接收
	if _, _, err := e.Receive(frames[3]); err != nil {
		t.Fatalf("原帧应可接收: %v", err)
	}
	if got := e.Snapshot().SkippedCount; got != 3 {
		t.Fatalf("跳过缓存=%d, 期望 3", got)
	}
}

func TestForgedLargeIndexBounded(t *testing.T) {
	e, _ := newTestEngine(t)
	frames := sendN(t, e, 11, "f")
	// 填满跳过缓存：接收 #8 -> 缓存 {0..7}，RecvN=9
	if _, _, err := e.Receive(frames[8]); err != nil {
		t.Fatal(err)
	}
	if got := e.Snapshot().SkippedCount; got != 8 {
		t.Fatalf("跳过缓存=%d, 期望 8", got)
	}
	// 缓存已满（剩余容量 0），需要跳过容量的 #10 有界拒绝
	if _, _, err := e.Receive(frames[10]); err == nil || !strings.Contains(err.Error(), "有界拒绝") {
		t.Fatalf("#10 应有界拒绝, err=%v", err)
	}
	// 伪造大序号：篡改 index 字段为 1000（认证必然失败，但应先被容量检查拒绝）
	forged := append([]byte(nil), frames[0]...)
	for i := 8; i < 16; i++ {
		forged[i] = 0
	}
	forged[15] = 0xE8
	forged[14] = 0x03 // index = 1000
	if _, _, err := e.Receive(forged); err == nil || !strings.Contains(err.Error(), "有界拒绝") {
		t.Fatalf("伪造大序号应有界拒绝, err=%v", err)
	}
	// 合法缓存未被挤掉
	s := e.Snapshot()
	if s.SkippedCount != 8 || s.RecvN != 9 {
		t.Fatalf("合法缓存不应被挤掉: %+v", s)
	}
	// 顺序帧不需要跳过容量，#9、#10 依次正常接收
	for _, i := range []int{9, 10} {
		if _, _, err := e.Receive(frames[i]); err != nil {
			t.Fatalf("顺序帧 #%d 应正常接收: %v", i, err)
		}
	}
	// 缓存中的迟到消息仍可交付
	if _, _, err := e.Receive(frames[0]); err != nil {
		t.Fatalf("迟到 #0 应可交付: %v", err)
	}
}

func TestPersistFailureNoCommitThenRetry(t *testing.T) {
	e, ms := newTestEngine(t)
	frames := sendN(t, e, 1, "p")
	ms.SetFail(true)
	if _, _, err := e.Receive(frames[0]); err == nil || !strings.Contains(err.Error(), "保存失败") {
		t.Fatalf("持久化失败应报错, err=%v", err)
	}
	if got := e.Snapshot().RecvN; got != 0 {
		t.Fatalf("失败时不应提交: RecvN=%d", got)
	}
	ms.SetFail(false)
	pt, _, err := e.Receive(frames[0])
	if err != nil {
		t.Fatalf("重试原密文应成功: %v", err)
	}
	if pt != "p-payload-a" {
		t.Fatalf("明文=%q", pt)
	}
}

func TestSendRetrySemantics(t *testing.T) {
	e, _ := newTestEngine(t)
	f1, _, reused1, err := e.Send("x", "payload-1")
	if err != nil || reused1 {
		t.Fatalf("首次发送: reused=%v err=%v", reused1, err)
	}
	f2, _, reused2, err := e.Send("x", "payload-1")
	if err != nil || !reused2 || !bytes.Equal(f1, f2) {
		t.Fatalf("重试应返回原密文: reused=%v err=%v", reused2, err)
	}
	if _, _, _, err := e.Send("x", "payload-2"); err == nil || !strings.Contains(err.Error(), "不能复用") {
		t.Fatalf("换载荷应拒绝复用序号, err=%v", err)
	}
	if got := e.Snapshot().SendN; got != 1 {
		t.Fatalf("SendN=%d, 期望 1", got)
	}
}

func TestSkippedKeyConsumedOnLateArrival(t *testing.T) {
	e, _ := newTestEngine(t)
	frames := sendN(t, e, 2, "s")
	if _, _, err := e.Receive(frames[1]); err != nil {
		t.Fatal(err)
	}
	if got := e.Snapshot().SkippedCount; got != 1 {
		t.Fatalf("跳过缓存=%d, 期望 1", got)
	}
	if _, _, err := e.Receive(frames[0]); err != nil {
		t.Fatalf("迟到 #0 应成功: %v", err)
	}
	s := e.Snapshot()
	if s.SkippedCount != 0 || s.RecvN != 2 {
		t.Fatalf("消费后: %+v", s)
	}
	// 再次交付 #0 = 重复，拒绝
	if _, _, err := e.Receive(frames[0]); err == nil {
		t.Fatal("重复 #0 应被拒绝")
	}
}
