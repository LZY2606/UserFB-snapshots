// Package load 在 tree.Store 之上提供可暂停的懒加载。
//
// 每次展开产生一个加载请求；在“暂停”状态下回复被挂起，调用方可以先
// 制造父节点关系变化（例如移动节点），再放行回复。每个放行的回复都
// 携带发起时的父节点关系版本，过期回复由上层据此丢弃——加载器自身
// 也会在返回值里标注 stale，绝不静默地把已移动节点挂回旧父节点。
package load

import (
	"sync"

	"component-tree/internal/tree"
)

// Reply 是一次子节点加载的回复快照。
type Reply struct {
	ParentID   string      `json:"parentId"`
	ParentVer  int64       `json:"parentVer"` // 回复发起时父节点的关系版本
	CurrentVer int64       `json:"currentVer"`
	Stale      bool        `json:"stale"` // 发起后父节点关系已变化
	Children   []tree.Node `json:"children"`
	Loaded     bool        `json:"loaded"`
}

// pendingReply 是被暂停的回复。
type pendingReply struct {
	parentID  string
	parentVer int64
}

// Loader 串行化对同一存储的懒加载，并支持暂停/放行。
type Loader struct {
	store *tree.Store

	mu      sync.Mutex
	paused  bool
	pending []pendingReply
	loaded  map[string]bool // parentID -> 已成功（且未过期地）加载过
}

// New 创建 Loader。
func New(store *tree.Store) *Loader {
	return &Loader{store: store, loaded: map[string]bool{}}
}

// Pause 暂停后续 Request 的自动放行；已在途的请求同样会被挂起。
func (l *Loader) Pause() {
	l.mu.Lock()
	l.paused = true
	l.mu.Unlock()
}

// Resume 放行全部挂起回复，按挂起顺序返回它们（版本在放行时计算）。
func (l *Loader) Resume() []Reply {
	l.mu.Lock()
	l.paused = false
	queued := l.pending
	l.pending = nil
	l.mu.Unlock()

	out := make([]Reply, 0, len(queued))
	for _, p := range queued {
		out = append(out, l.complete(p))
	}
	return out
}

// PendingCount 返回当前挂起的回复数量。
func (l *Loader) PendingCount() int {
	l.mu.Lock()
	defer l.mu.Unlock()
	return len(l.pending)
}

// PendingFor 返回某父节点当前挂起的回复数量。
func (l *Loader) PendingFor(parentID string) int {
	l.mu.Lock()
	defer l.mu.Unlock()
	n := 0
	for _, p := range l.pending {
		if p.parentID == parentID {
			n++
		}
	}
	return n
}

// Request 发起一次子节点加载（仅用于非暂停状态）。
//
// 返回的 reply 记录请求发起瞬间的父节点关系版本；版本不匹配时 Stale 为
// true，调用方必须整体丢弃，不能把其中的成员挂到父节点上。
func (l *Loader) Request(parentID string) Reply {
	ver := l.store.ParentVersion(parentID)
	return l.complete(pendingReply{parentID: parentID, parentVer: ver})
}

// Enqueue 在暂停状态下登记一个挂起请求，返回发起时的关系版本。
// 回复内容要等 Resume 时才计算，因此这里不产生任何成员快照。
func (l *Loader) Enqueue(parentID string) int64 {
	ver := l.store.ParentVersion(parentID)
	l.mu.Lock()
	l.pending = append(l.pending, pendingReply{parentID: parentID, parentVer: ver})
	l.mu.Unlock()
	return ver
}

// IsPaused 报告加载器是否处于暂停状态。
func (l *Loader) IsPaused() bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.paused
}

// complete 计算一个挂起/即时请求在当前时刻的回复。
func (l *Loader) complete(p pendingReply) Reply {
	children, currentVer, known := l.store.Children(p.parentID)
	if !known {
		// 父节点本身已不存在（被删除的极端情况）：视为过期，不挂载任何东西。
		return Reply{ParentID: p.parentID, ParentVer: p.parentVer, CurrentVer: currentVer,
			Stale: true, Loaded: false, Children: []tree.Node{}}
	}
	stale := currentVer != p.parentVer
	r := Reply{
		ParentID:   p.parentID,
		ParentVer:  p.parentVer,
		CurrentVer: currentVer,
		Stale:      stale,
		Children:   children,
		Loaded:     !stale,
	}
	if !stale {
		l.mu.Lock()
		l.loaded[p.parentID] = true
		l.mu.Unlock()
	}
	return r
}

// IsLoaded 报告某父节点是否收到过版本匹配的加载回复。
func (l *Loader) IsLoaded(parentID string) bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.loaded[parentID]
}

// MarkLoaded 显式标记父节点为已加载（种子数据的根层级使用）。
func (l *Loader) MarkLoaded(parentID string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.loaded[parentID] = true
}
