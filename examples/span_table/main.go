// Command span_table demonstrates Table's optional跨行/跨列 (row/column
// spanning) layout with a grouped terminal-settings parameter table.
//
// It runs in a real terminal: use the mouse or the arrow keys to move between
// merged group cells, Enter to activate the selected row, and Esc or Ctrl-C
// to quit.
//
// Run from the module root with:
//
//	go run ./examples/span_table
package main

import (
	"fmt"

	"github.com/gdamore/tcell/v2"
	"github.com/rivo/tview"
)

// paramGroup describes one group of parameters whose description cell is
// merged across all of the group's rows.
type paramRow struct {
	name   string
	value  string
	range_ string
	desc   string
}

type paramGroup struct {
	title string
	rows  []paramRow
}

func main() {
	app := tview.NewApplication()

	table := tview.NewTable().
		SetBorders(true). // Span mode always draws its own grid; this also gives the window a titled outer frame.
		SetSpanColumns([]int{14, 12, 18, 30}).
		SetFixed(1, 1). // Keep the top header row and the left name column fixed.
		SetSelectable(true, true)

	table.SetBorder(true)
	table.SetTitle(" 终端设置 · 分组参数对照表 — 方向键/鼠标选择合并格，Esc 退出 ")
	table.SetBorderColor(tcell.ColorWhite)

	// Header row (fixed).
	headerStyle := tcell.StyleDefault.
		Foreground(tcell.ColorYellow).
		Background(tcell.ColorDarkBlue).
		Attributes(tcell.AttrBold)
	for c, text := range []string{"参数项", "当前设置", "可选范围", "说明"} {
		cell := tview.NewTableCell(text).SetStyle(headerStyle)
		table.SetCell(0, c, cell)
	}

	groups := []paramGroup{
		{
			title: "外观与字体",
			rows: []paramRow{
				{name: "字体", value: "Menlo 14", range_: "Menlo/Monaco/SF Mono", desc: "终端使用的等宽字体与字号；中文按双宽字符计算，修改后立即生效。"},
				{name: "字号", value: "14", range_: "10 – 28", desc: "字号以点为单位；跨组合并的说明格会按固定列宽自动折行并撑高最后一行。"},
				{name: "配色主题", value: "深色", range_: "Dark/Light/Solarized", desc: "配色方案决定前景、背景与选中色；切换主题不会改动已经保存的参数值。"},
				{name: "光标样式", value: "块状", range_: "块/线/下划线", desc: "光标形状可选块状、竖线或下划线；闪烁频率可在辅助功能中单独调整。"},
			},
		},
		{
			title: "终端行为",
			rows: []paramRow{
				{name: "回滚行数", value: "10000", range_: "100 – 100000", desc: "回滚缓冲区保留的历史行数；超出上限后最早的输出会被自动丢弃。"},
				{name: "鼠标支持", value: "开启", range_: "开启/关闭", desc: "开启后可点击合并格的任意覆盖位置，命中与选中都会归一到同一个锚点。"},
				{name: "自动换行", value: "开启", range_: "开启/关闭", desc: "输出超过终端宽度时自动折行；关闭后超长行被裁剪，可横向滚动查看。"},
			},
		},
		{
			title: "快捷键与剪贴板",
			rows: []paramRow{
				{name: "复制选中", value: "Cmd+C", range_: "快捷键", desc: "复制当前选中的文本到系统剪贴板；没有选中文本时向前台进程发送中断信号。"},
				{name: "粘贴", value: "Cmd+V", range_: "快捷键", desc: "将系统剪贴板内容作为输入写入终端；多行内容会按逐行输入处理。"},
				{name: "清屏", value: "Cmd+K", range_: "快捷键", desc: "清空当前屏幕并把提示符回到顶部；回滚历史中的内容仍然保留。"},
			},
		},
	}

	row := 1

	// Group banner: one anchor spanning all four logical columns. It crosses
	// the fixed left-column boundary, so its fragments are projected from
	// the same logical text position.
	banner := func(title string) {
		cell := tview.NewTableCell("  "+title).
			SetSpan(1, 4).
			SetTextColor(tcell.ColorWhite).
			SetBackgroundColor(tcell.ColorDarkCyan).
			SetAttributes(tcell.AttrBold)
		table.SetCell(row, 0, cell)
		// The remaining covered positions keep their own (unused) cells so the
		// original content stays available when span mode is switched off.
		for c := 1; c < 4; c++ {
			table.SetCell(row, c, tview.NewTableCell(""))
		}
		row++
	}

	for _, g := range groups {
		banner(g.title)
		for i, pr := range g.rows {
			table.SetCell(row, 0, tview.NewTableCell(pr.name).SetTextColor(tcell.ColorWhite))
			table.SetCell(row, 1, tview.NewTableCell(pr.value).SetTextColor(tcell.ColorLightGreen))
			table.SetCell(row, 2, tview.NewTableCell(pr.range_).SetTextColor(tcell.ColorAqua))
			if i == 0 {
				// The description of the whole group is one merged cell that
				// spans every row of this group (row span only).
				desc := tview.NewTableCell(g.rows[0].desc).
					SetSpan(len(g.rows), 1).
					SetTextColor(tcell.ColorLightGray)
				table.SetCell(row, 3, desc)
			} else {
				// Covered positions still hold their original description
				// text; it is not copied into the merged cell and reappears
				// if span layout is disabled.
				table.SetCell(row, 3, tview.NewTableCell(pr.desc))
			}
			row++
		}
	}

	// Footer note: a genuine 2x2 span (both row and column spanning) anchored
	// at the third logical column of the last two rows.
	note := tview.NewTableCell("提示：点击合并说明格的任意位置都会选中整个锚点；↑/↓ 跨过整段覆盖行并保持目标列，←/→ 从格子边缘移动；NotSelectable 的格子会整格跳过。").
		SetSpan(2, 2).
		SetTextColor(tcell.ColorYellow)
	table.SetCell(row, 2, note)
	table.SetCell(row, 3, tview.NewTableCell(""))
	table.SetCell(row, 0, tview.NewTableCell("操作提示").SetTextColor(tcell.ColorWhite))
	table.SetCell(row, 1, tview.NewTableCell("鼠标 / 方向键").SetTextColor(tcell.ColorLightGreen))
	table.SetCell(row+1, 0, tview.NewTableCell("退出").SetTextColor(tcell.ColorWhite))
	table.SetCell(row+1, 1, tview.NewTableCell("Esc / Ctrl-C").SetTextColor(tcell.ColorLightGreen))
	table.SetCell(row+1, 2, tview.NewTableCell(""))
	table.SetCell(row+1, 3, tview.NewTableCell(""))

	// Selection feedback: report the anchor coordinates in the title.
	table.SetSelectionChangedFunc(func(r, c int) {
		table.SetTitle(fmt.Sprintf(" 终端设置 · 分组参数对照表 — 已选中锚点 (%d,%d)，Esc 退出 ", r, c))
	})
	table.SetSelectedFunc(func(r, c int) {
		// Enter on a group anchor could open an editor in a real app; here
		// we update the title to show the activated anchor.
		table.SetTitle(fmt.Sprintf(" 终端设置 · 分组参数对照表 — 激活锚点 (%d,%d) ", r, c))
	})
	table.SetDoneFunc(func(tcell.Key) {
		app.Stop()
	})

	app.EnableMouse(true)
	app.SetInputCapture(func(event *tcell.EventKey) *tcell.EventKey {
		if event.Key() == tcell.KeyCtrlC {
			app.Stop()
			return nil
		}
		return event
	})

	if err := app.SetRoot(table, true).Run(); err != nil {
		panic(err)
	}
}
