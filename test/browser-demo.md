# Manual browser demo (three-window dock + simulated unplug)

The automated checks in `test/checks.mjs` drive the real Go implementation. This
page is the equivalent visual walkthrough; run it after starting the server:

```bash
go run ./cmd/workspace -addr 127.0.0.1:8765 -data ./workspace.json
```

Then open <http://127.0.0.1:8765/>.

## Scenario 1 — three windows docked left/right

1. Click **三窗停靠演示**. Observe the status line:
   - `三窗停靠：3 窗，比例 33.33% / 33.33% / 33.33%，各窗宽 300 / 300 / 300`
   - all three sit in one group (authored box 900 logical px) on the
     secondary monitor `m2`.
2. Drag the divider between Inspector and Layers to the right. The neighbouring
   window shrinks but never below its **250** logical-pixel minimum.
3. Release. The **工作区文件（逻辑像素）** card shows the new
   `groups[0].ratios` — fractions of the group box, no monitor scale involved.

## Scenario 2 — simulated unplug

1. In **场景** choose `拔掉副屏（只剩主屏）`.
2. The whole group moves onto `m1` as ONE group:
   - the `组 g-main` label sits on the primary monitor,
   - all three child windows are still laid out left-to-right with no gap,
   - `status` shows a migration notice mentioning the disappeared monitor.
3. Choose `双屏（1x + 2x）` again. Nothing moves: logical rects were never
   rewritten by the migration, only the *rendered* position changed.

## Scenario 3 — minimum width wins, group scrolls

1. In **场景** choose `极小主屏 600px`.
2. Each window stays exactly **250** logical px wide (3 × 250 = 750 > 600),
   the group bar shows `↔ 内容 750 > 视口 600，保留最小宽并滚动`,
   and the group content scrolls horizontally. No window reaches zero width.

## Scenario 4 — scale switch with no drift

1. Click **保存**.
2. Switch **主屏倍率** from `1x` to `2x` five times.
3. Click **保存** again after each switch, then **恢复 / 重载**.
4. The **工作区文件** card always shows the same logical `x/y/w/h`
   (e.g. Palette at `120, 90, 360×260`). The file never contains `w: 720`.

## Scenario 5 — undock restores individually

1. Double-click the title bar of **Layers**. It leaves the group and returns
   to its own `float` rect (`1560, 200, 380×280`).
2. Restart the server (Ctrl-C, `go run ./cmd/workspace ...` again) and reopen.
   Layers is restored independently, still `1560, 200, 380×280`.
3. The remaining two windows are still docked together with their saved ratios.

## Scenario 6 — drag an independent window

1. Drag the Palette title bar anywhere on the primary monitor.
2. The body text updates live in logical pixels; the canvas zoom does not
   affect the numbers.
3. Release → the new logical rect is persisted verbatim by the Go server.
4. The title bar's top-left 32×32 area is always kept on a monitor; the server
   re-clamps on save, so a window can never be lost off-screen.
