package main

import "errors"

// Command 是遥控端发出的翻页指令。
// 动作 ID 用于去重（断线重连重发不多翻页），
// 文稿版本与出发页 ID 用于防止旧版本/乱序指令生效。
type Command struct {
	ActionID string `json:"action_id"`
	Revision int    `json:"revision"`
	FromPage string `json:"from_page"`
	Op       string `json:"op"` // "next" | "prev"
	ToPage   string `json:"to_page"`
	Status   string `json:"status"` // pending | confirmed
}

var (
	ErrDuplicate     = errors.New("duplicate_action")
	ErrStaleRevision = errors.New("stale_revision")
	ErrFromMismatch  = errors.New("from_mismatch")
	ErrNoTarget      = errors.New("no_target")
	ErrNotHead       = errors.New("not_head")
)

// Core 是演示文稿的状态机，所有字段可 JSON 序列化以便持久化与重开恢复。
type Core struct {
	Revision      int             `json:"revision"`
	Slides        []string        `json:"slides"`
	Current       string          `json:"current"` // 最后确认位置（空串表示空文稿）
	Pending       []Command       `json:"pending"` // 未确认指令，按发送顺序排列
	Seen          map[string]bool `json:"seen"`    // 已接受的动作 ID（去重）
	ConfirmedIDs  []string        `json:"confirmed_ids"`
	LastConfirmed *Command        `json:"last_confirmed"`

	NetworkUp  bool `json:"network_up"`
	AutoAck    bool `json:"auto_ack"`
	AckDelayMs int  `json:"ack_delay_ms"`
}

func NewCore() *Core {
	return &Core{Seen: map[string]bool{}, NetworkUp: true, AutoAck: true, AckDelayMs: 500}
}

func (c *Core) ensure() {
	if c.Seen == nil {
		c.Seen = map[string]bool{}
	}
}

// Projected 返回所有未确认指令按顺序生效后应到达的页。
func (c *Core) Projected() string {
	if n := len(c.Pending); n > 0 {
		return c.Pending[n-1].ToPage
	}
	return c.Current
}

// Submit 接受一条翻页指令。重复动作 ID 幂等返回 ErrDuplicate，不改变状态。
func (c *Core) Submit(cmd Command) (Command, error) {
	if c.Seen[cmd.ActionID] {
		return cmd, ErrDuplicate
	}
	if cmd.Revision != c.Revision {
		return cmd, ErrStaleRevision
	}
	if cmd.FromPage != c.Projected() {
		return cmd, ErrFromMismatch
	}
	to, err := c.target(cmd.FromPage, cmd.Op)
	if err != nil {
		return cmd, err
	}
	cmd.ToPage = to
	cmd.Status = "pending"
	c.Pending = append(c.Pending, cmd)
	c.Seen[cmd.ActionID] = true
	return cmd, nil
}

func (c *Core) target(from, op string) (string, error) {
	idx := -1
	for i, p := range c.Slides {
		if p == from {
			idx = i
			break
		}
	}
	if idx < 0 {
		return "", ErrNoTarget
	}
	j := idx
	switch op {
	case "next":
		j++
	case "prev":
		j--
	default:
		return "", ErrNoTarget
	}
	if j < 0 || j >= len(c.Slides) {
		return "", ErrNoTarget
	}
	return c.Slides[j], nil
}

// Ack 由投屏端确认队首指令；只允许按发送顺序确认。
func (c *Core) Ack(actionID string) (Command, error) {
	if len(c.Pending) == 0 || c.Pending[0].ActionID != actionID {
		return Command{}, ErrNotHead
	}
	head := c.Pending[0]
	c.Pending = c.Pending[1:]
	head.Status = "confirmed"
	c.Current = head.ToPage
	cp := head
	c.LastConfirmed = &cp
	c.ConfirmedIDs = append(c.ConfirmedIDs, head.ActionID)
	if len(c.ConfirmedIDs) > 200 {
		c.ConfirmedIDs = c.ConfirmedIDs[len(c.ConfirmedIDs)-200:]
	}
	return head, nil
}

// ChangeDeck 切换文稿版本：旧版本的未确认指令全部作废，
// 当前页按旧顺序重定位到新文稿中仍存在的页。
func (c *Core) ChangeDeck(slides []string) {
	old := c.Slides
	c.Pending = nil // 旧版本的“下一页”不得作用于新版本
	c.Slides = append([]string(nil), slides...)
	c.Revision++
	c.Current = relocate(c.Current, old, c.Slides)
}

// relocate：当前页仍存在则保持；否则取旧顺序中其后第一个仍存在的页，
// 没有则取前一个仍存在的页；全部删掉则为空文稿。
func relocate(cur string, oldDeck, newDeck []string) string {
	inNew := make(map[string]bool, len(newDeck))
	for _, p := range newDeck {
		inNew[p] = true
	}
	if cur != "" && inNew[cur] {
		return cur
	}
	idx := -1
	for i, p := range oldDeck {
		if p == cur {
			idx = i
			break
		}
	}
	if idx >= 0 {
		for i := idx + 1; i < len(oldDeck); i++ {
			if inNew[oldDeck[i]] {
				return oldDeck[i]
			}
		}
		for i := idx - 1; i >= 0; i-- {
			if inNew[oldDeck[i]] {
				return oldDeck[i]
			}
		}
	}
	if len(newDeck) > 0 {
		return newDeck[0]
	}
	return ""
}
