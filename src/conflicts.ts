import {EditorView, Decoration, DecorationSet, ViewPlugin, ViewUpdate} from "@codemirror/view"
import {EditorState, StateEffect, StateField, RangeSetBuilder, EditorSelection, Text} from "@codemirror/state"
import {Change, DiffConfig, diff, diffIsPrecise} from "./diff"
import {mergeConfig} from "./merge"

/// A single base-aware conflict group. All coordinates are UTF-16 code
/// unit offsets (the same coordinate space JavaScript strings and the
/// package's diff use). `baseFrom`/`baseTo` span the group's edit
/// segments on the common base; `fromA`/`toA` and `fromB`/`toB` are the
/// actual half-open intervals in the A/B documents that replace the
/// group when that side's resolution is accepted.
export interface BaseConflict {
  readonly baseFrom: number
  readonly baseTo: number
  readonly fromA: number
  readonly toA: number
  readonly fromB: number
  readonly toB: number
}

/// Result of a base-aware conflict projection. `precise` is false when
/// the configured scan budget forced the diff to fall back to its crude
/// path; in that case `conflicts` is empty because crude blocks must not
/// be presented as safely acceptable conflicts.
export interface ConflictAnalysis {
  readonly precise: boolean
  readonly conflicts: readonly BaseConflict[]
}

interface Seg {
  readonly side: "a" | "b"
  /// Interval in the common base string (half-open; equal ends for an
  /// insertion point).
  readonly b0: number
  readonly b1: number
  /// Interval in the side document (half-open; equal ends for a
  /// deletion).
  readonly s0: number
  readonly s1: number
}

interface SideDiff {
  readonly changes: readonly Change[]
  readonly segs: readonly Seg[]
  readonly precise: boolean
}

function collectSide(base: string, side: string, sideName: "a" | "b", conf?: DiffConfig): SideDiff {
  // diff(base, side): the Change's A coordinates refer to `base` and
  // its B coordinates to `side`.
  const changes = diff(base, side, conf)
  const precise = diffIsPrecise()
  const segs: Seg[] = changes.map(ch => ({
    side: sideName,
    b0: ch.fromA,
    b1: ch.toA,
    s0: ch.fromB,
    s1: ch.toB
  }))
  return {changes, segs, precise}
}

/// Establish a cross-side association between two edit segments using
/// only their intervals on the common base. Endpoint-only contact
/// (including a non-empty interval ending exactly where another begins)
/// never associates.
function crossAssociates(x: Seg, y: Seg): boolean {
  const xInsertion = x.b0 === x.b1
  const yInsertion = y.b0 === y.b1
  if (!xInsertion && !yInsertion) {
    // Strict intersection of two non-empty base intervals.
    return Math.max(x.b0, y.b0) < Math.min(x.b1, y.b1)
  }
  if (xInsertion && !yInsertion) {
    // An insertion point strictly inside the other side's interval.
    return y.b0 < x.b0 && x.b0 < y.b1
  }
  if (!xInsertion && yInsertion) {
    return x.b0 < y.b0 && y.b0 < x.b1
  }
  // Both sides insert at the same base position.
  return x.b0 === y.b0
}

/// Map a base position onto a side document through a `diff(base, side)`
/// change list. Boundaries coinciding with change edges map to the
/// corresponding edge of the side replacement.
function mapBasePosToSide(changes: readonly Change[], p: number): number {
  let bPos = 0
  let sPos = 0
  for (const c of changes) {
    if (p < c.fromA) return sPos + (p - bPos)
    if (p === c.fromA) return c.fromB
    if (p <= c.toA) return p === c.toA ? c.toB : c.fromB
    bPos = c.toA
    sPos = c.toB
  }
  return sPos + (p - bPos)
}

/// The actual half-open interval on one side that represents the
/// group: it starts at the projection of the group's base start and
/// ends at the far end of that side's own participating edit span.
/// The resulting slice is exactly the content an acceptance copies.
function sideGroupRange(sideSegs: readonly Seg[], changes: readonly Change[], baseFrom: number): [number, number] {
  const from = mapBasePosToSide(changes, baseFrom)
  let to = from
  for (const s of sideSegs) if (s.s1 > to) to = s.s1
  return [from, to]
}

/// Compute the base-aware conflict groups for a common `base` and the
/// two derived documents `a`/`b`. Pure: no DOM or editor involvement.
export function analyzeBaseConflicts(base: string, a: string, b: string, conf?: DiffConfig): ConflictAnalysis {
  const da = collectSide(base, a, "a", conf)
  const db = collectSide(base, b, "b", conf)
  if (!da.precise || !db.precise) return {precise: false, conflicts: []}

  const all: Seg[] = [...da.segs, ...db.segs]
  const parent = all.map((_, i) => i)
  const find = (i: number): number => {
    while (parent[i] !== i) {
      parent[i] = parent[parent[i]]
      i = parent[i]
    }
    return i
  }
  const union = (i: number, j: number) => { parent[find(i)] = find(j) }

  for (let i = 0; i < all.length; i++) {
    for (let j = i + 1; j < all.length; j++) {
      if (all[i].side === all[j].side) continue
      if (crossAssociates(all[i], all[j])) union(i, j)
    }
  }

  const groups = new Map<number, Seg[]>()
  all.forEach((seg, i) => {
    const root = find(i)
    let group = groups.get(root)
    if (!group) { group = []; groups.set(root, group) }
    group.push(seg)
  })

  const conflicts: BaseConflict[] = []
  for (const group of groups.values()) {
    let hasA = false, hasB = false
    for (const s of group) (s.side === "a" ? (hasA = true) : (hasB = true))
    // A group touching only one side is a ordinary unilateral edit and
    // stays out of conflict navigation.
    if (!hasA || !hasB) continue

    const baseFrom = Math.min(...group.map(s => s.b0))
    const baseTo = Math.max(...group.map(s => s.b1))
    const groupA = group.filter(s => s.side === "a")
    const groupB = group.filter(s => s.side === "b")
    const [fromA, toA] = sideGroupRange(groupA, da.changes, baseFrom)
    const [fromB, toB] = sideGroupRange(groupB, db.changes, baseFrom)

    const conflict: BaseConflict = {baseFrom, baseTo, fromA, toA, fromB, toB}
    // Applying the group's edits yields identical replacement content
    // on both sides (including identical bilateral edits): no choice
    // is needed.
    if (a.slice(fromA, toA) === b.slice(fromB, toB)) continue
    conflicts.push(Object.freeze(conflict))
  }

  conflicts.sort((x, y) => x.baseFrom - y.baseFrom || x.baseTo - y.baseTo)
  return {precise: true, conflicts: Object.freeze(conflicts) as readonly BaseConflict[]}
}

/// Effect carrying the current base-conflict set into both editors.
export const setBaseConflicts = StateEffect.define<readonly BaseConflict[]>()

/// State field holding the base-conflict set for the decoration plugin.
export const BaseConflictField = StateField.define<readonly BaseConflict[]>({
  create: () => [] as readonly BaseConflict[],
  update(value, tr) {
    for (const e of tr.effects) if (e.is(setBaseConflicts)) value = e.value
    return value
  }
})

const conflictMark = (index: number) => Decoration.mark({
  class: "cm-baseConflict",
  attributes: {"data-conflict-index": String(index), title: "共同版本冲突"}
})
const conflictLine = Decoration.line({class: "cm-baseConflictLine"})

function buildConflictDeco(view: EditorView): DecorationSet {
  const conflicts = view.state.field(BaseConflictField, false)
  if (!conflicts || !conflicts.length) return Decoration.none
  const side = view.state.facet(mergeConfig).side
  const builder = new RangeSetBuilder<Decoration>()
  const {from: vpFrom, to: vpTo} = view.viewport
  // RangeSetBuilder requires additions sorted by `from`; collect the
  // inline marks and whole-line markers first and order them.
  const entries: {from: number, to: number, deco: Decoration, point: boolean}[] = []
  const lined = new Set<number>()
  for (let i = 0; i < conflicts.length; i++) {
    const c = conflicts[i]
    const from = side === "a" ? c.fromA : c.fromB
    const to = side === "a" ? c.toA : c.toB
    if (to < vpFrom || from > vpTo) continue
    if (from < to) entries.push({from, to, deco: conflictMark(i), point: false})
    const lineFrom = view.state.doc.lineAt(Math.min(from, view.state.doc.length)).from
    if (!lined.has(lineFrom)) {
      lined.add(lineFrom)
      entries.push({from: lineFrom, to: lineFrom, deco: conflictLine, point: true})
    }
  }
  entries.sort((x, y) => x.from - y.from || Number(y.point) - Number(x.point) || (x.to - x.from) - (y.to - y.from))
  for (const e of entries) builder.add(e.from, e.to, e.deco)
  return builder.finish()
}

/// View plugin highlighting base-conflict ranges in each editor.
export const decorateBaseConflicts = ViewPlugin.fromClass(class {
  deco: DecorationSet
  constructor(view: EditorView) { this.deco = buildConflictDeco(view) }
  update(update: ViewUpdate) {
    if (update.docChanged || update.viewportChanged ||
        update.startState.field(BaseConflictField, false) !== update.state.field(BaseConflictField, false))
      this.deco = buildConflictDeco(update.view)
  }
}, {
  decorations: d => d.deco
})

/// Minimal structural interface the controller needs from a MergeView.
export interface ConflictHost {
  readonly a: EditorView
  readonly b: EditorView
  readonly dom: HTMLElement
  orientation: "a-b" | "b-a"
  readonly diffConf?: DiffConfig
  acceptConflict?: (index: number, side: "a" | "b") => boolean
  goToConflict?: (direction: -1 | 1, side: "a" | "b") => boolean
}

const KEEP_LEFT_LABEL = "保留左侧"
const KEEP_RIGHT_LABEL = "保留右侧"

/// Owns the conflict projection state, the conflict panel with
/// accessible accept buttons and the navigation/accept actions for a
/// MergeView that was constructed with a fixed `base`.
export class BaseConflictController {
  conflicts: readonly BaseConflict[] = []
  precise = true
  private panel: HTMLElement
  private warning: HTMLElement
  private navSide: "a" | "b" = "a"

  constructor(private host: ConflictHost, readonly base: string) {
    this.panel = document.createElement("div")
    this.panel.className = "cm-baseConflictBar"
    this.panel.setAttribute("role", "region")
    this.panel.setAttribute("aria-label", "共同版本冲突导航与接受")
    this.panel.addEventListener("click", e => this.onPanelClick(e))
    host.dom.insertBefore(this.panel, host.dom.firstChild)

    this.warning = document.createElement("div")
    this.warning.className = "cm-baseConflictWarning"
    this.warning.setAttribute("role", "status")
    this.warning.dataset.conflictWarning = ""
    this.warning.textContent = "冲突检测超出 diff 扫描预算，结果不精确，已禁用冲突接受与导航。"
  }

  /// Run the projection against the current documents (or the
  /// post-change document of the side that just changed).
  recompute(changed?: {side: "a" | "b", doc: Text}) {
    const aText = changed && changed.side === "a" ? changed.doc.toString() : this.host.a.state.doc.toString()
    const bText = changed && changed.side === "b" ? changed.doc.toString() : this.host.b.state.doc.toString()
    const analysis = analyzeBaseConflicts(this.base, aText, bText, this.host.diffConf)
    this.precise = analysis.precise
    this.conflicts = analysis.conflicts
    return analysis
  }

  /// Push the current conflict set into both editors' decoration field.
  pushConflicts() {
    this.host.a.dispatch({effects: setBaseConflicts.of(this.conflicts)})
    this.host.b.dispatch({effects: setBaseConflicts.of(this.conflicts)})
  }

  init() {
    this.recompute()
    this.renderPanel()
    this.pushConflicts()
  }

  /// Re-render after an orientation change so position labels stay
  /// mapped to the correct a/b document side.
  orientationChanged() { this.renderPanel() }

  destroy() { this.panel.remove() }

  private leftSide(): "a" | "b" { return this.host.orientation === "b-a" ? "b" : "a" }
  private rightSide(): "a" | "b" { return this.host.orientation === "b-a" ? "a" : "b" }

  renderPanel() {
    const bar = this.panel
    bar.textContent = ""

    const header = document.createElement("div")
    header.className = "cm-baseConflictHeader"
    const title = document.createElement("span")
    title.className = "cm-baseConflictTitle"
    title.dataset.conflictCount = String(this.conflicts.length)
    title.textContent = this.precise
      ? (this.conflicts.length ? `共同版本冲突：${this.conflicts.length} 处` : "共同版本：没有需要人工选择的冲突")
      : "共同版本冲突：分析不精确"
    header.appendChild(title)

    const nav = document.createElement("div")
    nav.className = "cm-baseConflictNav"
    nav.appendChild(this.navButton(-1, "上一个冲突"))
    nav.appendChild(this.navButton(1, "下一个冲突"))
    header.appendChild(nav)
    bar.appendChild(header)

    if (!this.precise) {
      bar.appendChild(this.warning)
      for (const b of nav.querySelectorAll("button")) (b as HTMLButtonElement).disabled = true
      return
    }

    const list = document.createElement("div")
    list.className = "cm-baseConflictList"
    this.conflicts.forEach((c, i) => {
      const item = document.createElement("div")
      item.className = "cm-baseConflictItem"
      item.dataset.conflictIndex = String(i)

      const label = document.createElement("span")
      label.className = "cm-baseConflictLabel"
      label.textContent = `冲突 ${i + 1}`
      item.appendChild(label)

      item.appendChild(this.acceptButton(i, "left", this.leftSide(), KEEP_LEFT_LABEL))
      item.appendChild(this.acceptButton(i, "right", this.rightSide(), KEEP_RIGHT_LABEL))
      list.appendChild(item)
    })
    bar.appendChild(list)

    if (!this.conflicts.length) {
      const empty = document.createElement("div")
      empty.className = "cm-baseConflictEmpty"
      empty.textContent = "两侧的相同修改已自动一致，单侧修改仍在普通差异中显示。"
      bar.appendChild(empty)
    }
  }

  private navButton(direction: -1 | 1, label: string): HTMLButtonElement {
    const btn = document.createElement("button")
    btn.type = "button"
    btn.className = "cm-baseConflictNavButton"
    btn.dataset.conflictNav = String(direction)
    btn.setAttribute("aria-label", label)
    btn.textContent = direction === -1 ? "‹ " + label : label + " ›"
    btn.disabled = !this.precise || this.conflicts.length === 0
    return btn
  }

  private acceptButton(index: number, keep: "left" | "right", side: "a" | "b", label: string): HTMLButtonElement {
    const btn = document.createElement("button")
    btn.type = "button"
    btn.className = "cm-baseConflictAccept " + (keep === "left" ? "cm-keepLeft" : "cm-keepRight")
    btn.dataset.conflictAccept = keep
    btn.dataset.conflictIndex = String(index)
    btn.dataset.acceptSide = side
    btn.setAttribute("aria-label", `${label}（冲突 ${index + 1}，对应 ${side === "a" ? "A" : "B"} 文档）`)
    btn.title = `${label}：用${side === "a" ? "左" : "右"}侧文档内容替换对侧冲突区间`
    btn.textContent = label
    btn.disabled = !this.precise
    return btn
  }

  private onPanelClick(e: MouseEvent) {
    const target = e.target as HTMLElement | null
    if (!target) return
    const acceptBtn = target.closest("button[data-conflict-accept]") as HTMLButtonElement | null
    if (acceptBtn && this.panel.contains(acceptBtn)) {
      e.preventDefault()
      const index = Number(acceptBtn.dataset.conflictIndex)
      const side = acceptBtn.dataset.acceptSide as "a" | "b"
      // Go through the same public path the API exposes.
      this.host.acceptConflict?.(index, side)
      return
    }
    const navBtn = target.closest("button[data-conflict-nav]") as HTMLButtonElement | null
    if (navBtn && this.panel.contains(navBtn) && !navBtn.disabled) {
      const direction = Number(navBtn.dataset.conflictNav) as -1 | 1
      this.host.goToConflict?.(direction, this.navSide)
    }
  }

  /// Accept `index` for the chosen `side` ("a" keeps document A, "b"
  /// keeps document B). Exactly one transaction is dispatched to the
  /// opposite editor; the chosen editor and everything outside the
  /// group are untouched. Returns false (without dispatching) when the
  /// index is unknown or the projection is not precise.
  accept(index: number, side: "a" | "b"): boolean {
    if (!this.precise || (side !== "a" && side !== "b")) return false
    const c = this.conflicts[index]
    if (!c) return false

    const winner = side === "a" ? this.host.a : this.host.b
    const loser = side === "a" ? this.host.b : this.host.a
    const wFrom = side === "a" ? c.fromA : c.fromB
    const wTo = side === "a" ? c.toA : c.toB
    const lFrom = side === "a" ? c.fromB : c.fromA
    const lTo = side === "a" ? c.toB : c.toA
    const wLen = winner.state.doc.length
    const lLen = loser.state.doc.length
    if (![wFrom, wTo, lFrom, lTo].every(Number.isInteger) ||
        wFrom < 0 || lFrom < 0 || wTo < wFrom || lTo < lFrom ||
        wTo > wLen || lTo > lLen) return false

    const insert = winner.state.sliceDoc(wFrom, wTo)
    loser.dispatch({
      changes: {from: lFrom, to: lTo, insert},
      userEvent: "acceptBaseConflict"
    })
    return true
  }

  /// Cycle the main selection of `side` through the conflicts, using
  /// that side's current main cursor as the start. A cursor inside a
  /// group skips that group; with a single group its start is selected.
  goTo(direction: -1 | 1, side: "a" | "b"): boolean {
    const list = this.conflicts
    if (!this.precise || list.length === 0) return false
    const view = side === "a" ? this.host.a : this.host.b
    const rangeOf = (c: BaseConflict): [number, number] => side === "a" ? [c.fromA, c.toA] : [c.fromB, c.toB]
    const head = view.state.selection.main.head
    const n = list.length
    let target: number

    if (n === 1) {
      target = 0
    } else {
      let current = -1
      for (let i = 0; i < n; i++) {
        const [from, to] = rangeOf(list[i])
        if (head >= from && head <= to) { current = i; break }
      }
      if (current >= 0) {
        target = (current + (direction === 1 ? 1 : n - 1)) % n
      } else if (direction === 1) {
        target = list.findIndex(c => rangeOf(c)[0] > head)
        if (target < 0) target = 0
      } else {
        target = -1
        for (let i = n - 1; i >= 0; i--) {
          if (rangeOf(list[i])[0] < head) { target = i; break }
        }
        if (target < 0) target = n - 1
      }
    }

    const [from] = rangeOf(list[target])
    view.dispatch({
      selection: EditorSelection.cursor(from),
      effects: EditorView.scrollIntoView(from),
      userEvent: "select.baseConflict"
    })
    return true
  }
}
