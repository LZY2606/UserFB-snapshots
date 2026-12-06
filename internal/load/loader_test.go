package load_test

import (
	"testing"

	"component-tree/internal/load"
	"component-tree/internal/tree"
)

// 恢复场景：暂停的旧回复在节点移动后放行，必须被标记为 stale，
// 且不会把已移动节点挂回旧父节点。
func TestStaleReplyAfterMove(t *testing.T) {
	store := tree.NewStore()
	_ = store.AddNode(tree.Node{ID: "p", ParentID: tree.RootParentID, HasChild: true})
	_ = store.AddNode(tree.Node{ID: "q", ParentID: tree.RootParentID, HasChild: true})
	_ = store.AddNode(tree.Node{ID: "x", ParentID: "p"})

	l := load.New(store)
	l.Pause()
	l.Enqueue("p") // 回复被挂起，记录 p 的当前版本
	if l.PendingCount() != 1 {
		t.Fatalf("pending = %d, want 1", l.PendingCount())
	}
	if err := store.Move("x", "q"); err != nil {
		t.Fatalf("move: %v", err)
	}
	replies := l.Resume()
	if len(replies) != 1 {
		t.Fatalf("replies = %d, want 1", len(replies))
	}
	r := replies[0]
	if !r.Stale {
		t.Fatal("reply must be stale after parent relationship changed")
	}
	if r.Loaded {
		t.Fatal("stale reply must not mark parent loaded")
	}
	// 回复快照里仍带着移动前的子列表，但 Stale 标志要求调用方整体丢弃，
	// 因此加载状态保持未加载，旧成员不会被挂载。
	if l.IsLoaded("p") {
		t.Fatal("parent p must remain unloaded after stale reply")
	}
}

func TestFreshReplyMarksLoaded(t *testing.T) {
	store := tree.NewStore()
	_ = store.AddNode(tree.Node{ID: "p", ParentID: tree.RootParentID, HasChild: true})
	_ = store.AddNode(tree.Node{ID: "a", ParentID: "p"})
	l := load.New(store)
	r := l.Request("p")
	if r.Stale || !r.Loaded || len(r.Children) != 1 {
		t.Fatalf("unexpected fresh reply: %+v", r)
	}
}
