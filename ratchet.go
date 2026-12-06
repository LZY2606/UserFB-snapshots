// ratchet.go 实现教学用单向密钥链（hash chain）协议核心。
//
// 派生约定（仅教学，不是生产协议，也不宣称实现 Signal）：
//
//	msgKey  = HMAC-SHA256(chainKey, UTF8("message"))
//	nextKey = HMAC-SHA256(chainKey, UTF8("chain"))
//
// 帧格式：channelID(8) || index(8, 大端) || ciphertext || GCM tag(16)
// nonce 固定为 12 个零字节（每个 msgKey 只加密一份密文，故安全）；
// AAD 为帧头 16 字节（channelID || index 大端）。
package main

import (
	"bytes"
	"crypto/aes"
	"crypto/cipher"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"sort"
	"strconv"
	"sync"
	"time"
)

const (
	// MaxSkippedKeys 是跳过消息密钥缓存的上限。
	MaxSkippedKeys = 8
	labelMessage   = "message"
	labelChain     = "chain"
	frameHeaderLen = 16 // channelID(8) || index(8)
	gcmTagLen      = 16
	maxLogEntries  = 200
)

var zeroNonce = make([]byte, 12)

// SentRecord 记录一条已发送的逻辑消息；同一逻辑消息重试必须返回原密文。
type SentRecord struct {
	Index   uint64 `json:"index"`
	Payload string `json:"payload"`
	Frame   []byte `json:"frame"`
}

// State 是一条单向通道的全部可持久化状态。
type State struct {
	ChannelID []byte                 `json:"channelID"`
	SendKey   []byte                 `json:"sendKey"`
	SendN     uint64                 `json:"sendN"`
	RecvKey   []byte                 `json:"recvKey"`
	RecvN     uint64                 `json:"recvN"`
	Skipped   map[string][]byte      `json:"skipped"` // 十进制序号 -> 跳过消息密钥
	Sent      map[string]*SentRecord `json:"sent"`    // 逻辑消息ID -> 发送记录
}

func skippedKey(index uint64) string { return strconv.FormatUint(index, 10) }

func (s *State) clone() *State {
	ns := &State{
		ChannelID: append([]byte(nil), s.ChannelID...),
		SendKey:   append([]byte(nil), s.SendKey...),
		SendN:     s.SendN,
		RecvKey:   append([]byte(nil), s.RecvKey...),
		RecvN:     s.RecvN,
		Skipped:   make(map[string][]byte, len(s.Skipped)),
		Sent:      make(map[string]*SentRecord, len(s.Sent)),
	}
	for k, v := range s.Skipped {
		ns.Skipped[k] = append([]byte(nil), v...)
	}
	for k, v := range s.Sent {
		c := *v
		c.Frame = append([]byte(nil), v.Frame...)
		ns.Sent[k] = &c
	}
	return ns
}

// NewState 用样例提供的 channelID 与 32 字节根密钥构造初始状态。
func NewState(channelID, rootKey []byte) (*State, error) {
	if len(channelID) != 8 {
		return nil, fmt.Errorf("channelID 必须为 8 字节，得到 %d", len(channelID))
	}
	if len(rootKey) != 32 {
		return nil, fmt.Errorf("根链密钥必须为 32 字节，得到 %d", len(rootKey))
	}
	return &State{
		ChannelID: append([]byte(nil), channelID...),
		SendKey:   append([]byte(nil), rootKey...),
		RecvKey:   append([]byte(nil), rootKey...),
		Skipped:   map[string][]byte{},
		Sent:      map[string]*SentRecord{},
	}, nil
}

func hmacLabel(key []byte, label string) []byte {
	m := hmac.New(sha256.New, key)
	m.Write([]byte(label))
	return m.Sum(nil)
}

// derive 由当前链密钥派生本步消息密钥与下一链密钥。
func derive(chainKey []byte) (msgKey, nextKey []byte) {
	return hmacLabel(chainKey, labelMessage), hmacLabel(chainKey, labelChain)
}

func gcmAEAD(msgKey []byte) (cipher.AEAD, error) {
	block, err := aes.NewCipher(msgKey)
	if err != nil {
		return nil, err
	}
	return cipher.NewGCM(block)
}

// sealFrame 用本步 msgKey 加密载荷并组帧。
func sealFrame(channelID []byte, index uint64, msgKey, payload []byte) ([]byte, error) {
	aead, err := gcmAEAD(msgKey)
	if err != nil {
		return nil, err
	}
	header := make([]byte, frameHeaderLen)
	copy(header[:8], channelID)
	binary.BigEndian.PutUint64(header[8:], index)
	ct := aead.Seal(nil, zeroNonce, payload, header)
	return append(header, ct...), nil
}

func openFrame(msgKey, aad, ct []byte) ([]byte, error) {
	aead, err := gcmAEAD(msgKey)
	if err != nil {
		return nil, err
	}
	return aead.Open(nil, zeroNonce, ct, aad)
}

func parseFrame(frame []byte) (channelID []byte, index uint64, ct []byte, err error) {
	if len(frame) < frameHeaderLen+gcmTagLen {
		return nil, 0, nil, fmt.Errorf("帧长度 %d 小于最小帧长 %d", len(frame), frameHeaderLen+gcmTagLen)
	}
	return frame[:8], binary.BigEndian.Uint64(frame[8:frameHeaderLen]), frame[frameHeaderLen:], nil
}

// Store 抽象状态持久化；Save 失败时调用方不得提交内存状态。
type Store interface {
	Save(s *State) error
	Failing() bool
	SetFail(on bool)
}

// Engine 持有当前状态，所有状态变更都走“临时副本 -> 认证 -> 持久化 -> 提交”。
type Engine struct {
	mu    sync.Mutex
	state *State
	store Store
	log   []string
}

func NewEngine(store Store, initial *State) *Engine {
	return &Engine{state: initial, store: store}
}

func (e *Engine) logf(format string, args ...any) {
	line := time.Now().Format("15:04:05") + " " + fmt.Sprintf(format, args...)
	e.log = append(e.log, line)
	if len(e.log) > maxLogEntries {
		e.log = e.log[len(e.log)-maxLogEntries:]
	}
}

// Send 发送一条逻辑消息。同一 logicalID 重试返回原密文（reused=true）；
// 同一 logicalID 换载荷则报错，不复用原序号。
func (e *Engine) Send(logicalID, payload string) (frame []byte, index uint64, reused bool, err error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if logicalID == "" {
		return nil, 0, false, errors.New("逻辑消息ID不能为空")
	}
	st := e.state
	if rec, ok := st.Sent[logicalID]; ok {
		if rec.Payload != payload {
			return nil, 0, false, fmt.Errorf("逻辑消息 %q 已占用序号 %d，换载荷不能复用原序号", logicalID, rec.Index)
		}
		e.logf("发送 #%d 重试：返回原已保存密文", rec.Index)
		return rec.Frame, rec.Index, true, nil
	}
	msgKey, nextKey := derive(st.SendKey)
	frame, err = sealFrame(st.ChannelID, st.SendN, msgKey, []byte(payload))
	if err != nil {
		return nil, 0, false, err
	}
	ns := st.clone()
	ns.SendKey = nextKey
	ns.SendN = st.SendN + 1
	ns.Sent[logicalID] = &SentRecord{Index: st.SendN, Payload: payload, Frame: frame}
	if err := e.store.Save(ns); err != nil {
		e.logf("发送 #%d 状态保存失败，发送未提交", st.SendN)
		return nil, 0, false, fmt.Errorf("状态保存失败，发送未提交: %w", err)
	}
	e.state = ns
	e.logf("发送 #%d 已加密组帧", st.SendN)
	return frame, st.SendN, false, nil
}

// Receive 接收一帧。认证成功且持久化成功才提交状态并发布明文；
// 任何失败都不推进链、不删除旧密钥、不发布明文。
func (e *Engine) Receive(frame []byte) (plaintext string, index uint64, err error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	st := e.state
	chID, index, ct, err := parseFrame(frame)
	if err != nil {
		e.logf("接收拒绝：%v", err)
		return "", 0, err
	}
	if !bytes.Equal(chID, st.ChannelID) {
		err := errors.New("channelID 不匹配，帧被拒绝")
		e.logf("#%d 接收拒绝：channelID 不匹配", index)
		return "", index, err
	}
	aad := frame[:frameHeaderLen]

	// 迟到消息：命中跳过缓存，认证成功并持久化后才消费该密钥。
	if mk, ok := st.Skipped[skippedKey(index)]; ok {
		pt, err := openFrame(mk, aad, ct)
		if err != nil {
			e.logf("#%d 命中跳过缓存但认证失败，跳过密钥保留、状态不变", index)
			return "", index, fmt.Errorf("序号 %d 认证失败（跳过密钥保留，状态未变）", index)
		}
		ns := st.clone()
		delete(ns.Skipped, skippedKey(index))
		if err := e.store.Save(ns); err != nil {
			e.logf("#%d 认证成功但状态保存失败，整次接收不提交", index)
			return "", index, fmt.Errorf("状态保存失败，整次接收不提交: %w", err)
		}
		e.state = ns
		e.logf("#%d 迟到消息认证成功，消费对应跳过密钥并发布明文", index)
		return string(pt), index, nil
	}

	// 重复消息：序号已在链头之后且不在缓存中。
	if index < st.RecvN {
		e.logf("#%d 重复消息，拒绝", index)
		return "", index, fmt.Errorf("序号 %d 是重复消息，已拒绝", index)
	}

	// 有界拒绝：序号差不得超过剩余跳过缓存容量，先拒绝再派生，
	// 伪造的大序号不会触发循环派生，也不会挤掉合法缓存。
	gap := index - st.RecvN
	remaining := MaxSkippedKeys - len(st.Skipped)
	if gap > uint64(remaining) {
		e.logf("#%d 序号差 %d 超过剩余跳过容量 %d，有界拒绝", index, gap, remaining)
		return "", index, fmt.Errorf("序号 %d 距当前 %d 差 %d，超过剩余跳过容量 %d，有界拒绝", index, st.RecvN, gap, remaining)
	}

	// 派生临时副本并认证；认证前不触碰正式状态。
	msgKeys := make([][]byte, gap+1)
	ck := append([]byte(nil), st.RecvKey...)
	for i := range msgKeys {
		msgKeys[i], ck = derive(ck)
	}
	pt, err := openFrame(msgKeys[gap], aad, ct)
	if err != nil {
		e.logf("#%d 认证失败（疑似篡改），链状态与跳过缓存不变", index)
		return "", index, fmt.Errorf("序号 %d 认证失败，状态未变", index)
	}

	ns := st.clone()
	for i := uint64(0); i < gap; i++ {
		ns.Skipped[skippedKey(st.RecvN+i)] = msgKeys[i]
	}
	ns.RecvKey = ck
	ns.RecvN = index + 1
	if err := e.store.Save(ns); err != nil {
		e.logf("#%d 认证成功但状态保存失败，整次接收不提交", index)
		return "", index, fmt.Errorf("状态保存失败，整次接收不提交: %w", err)
	}
	e.state = ns
	e.logf("#%d 认证成功，推进链并发布明文（新增跳过密钥 %d 个）", index, gap)
	return string(pt), index, nil
}

// Snapshot 是界面可见的状态摘要：只有计数与密钥摘要，不暴露密钥本身。
type Snapshot struct {
	SendN         uint64   `json:"sendN"`
	RecvN         uint64   `json:"recvN"`
	Skipped       []uint64 `json:"skipped"`
	SkippedCount  int      `json:"skippedCount"`
	RemainingSkip int      `json:"remainingSkip"`
	SendKeyDigest string   `json:"sendKeyDigest"`
	RecvKeyDigest string   `json:"recvKeyDigest"`
	PersistFail   bool     `json:"persistFail"`
	SentCount     int      `json:"sentCount"`
	Log           []string `json:"log"`
}

func digest(b []byte) string {
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])[:16] + "…"
}

func (e *Engine) Snapshot() Snapshot {
	e.mu.Lock()
	defer e.mu.Unlock()
	st := e.state
	var skipped []uint64
	for k := range st.Skipped {
		n, _ := strconv.ParseUint(k, 10, 64)
		skipped = append(skipped, n)
	}
	sort.Slice(skipped, func(i, j int) bool { return skipped[i] < skipped[j] })
	log := make([]string, len(e.log))
	copy(log, e.log)
	return Snapshot{
		SendN:         st.SendN,
		RecvN:         st.RecvN,
		Skipped:       skipped,
		SkippedCount:  len(st.Skipped),
		RemainingSkip: MaxSkippedKeys - len(st.Skipped),
		SendKeyDigest: digest(st.SendKey),
		RecvKeyDigest: digest(st.RecvKey),
		PersistFail:   e.store.Failing(),
		SentCount:     len(st.Sent),
		Log:           log,
	}
}

// Reset 用初始状态替换当前状态并立即持久化（持久化失败则整体不生效）。
func (e *Engine) Reset(initial *State) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := e.store.Save(initial); err != nil {
		return fmt.Errorf("重置时状态保存失败: %w", err)
	}
	e.state = initial
	e.log = nil
	e.logf("实验已重置：链序号归 0，跳过缓存清空")
	return nil
}
