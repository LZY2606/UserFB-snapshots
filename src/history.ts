import RopeSequence from "rope-sequence"
import {Mapping, Step, StepMap, Transform} from "prosemirror-transform"
import {Plugin, Command, PluginKey, EditorState, Transaction, SelectionBookmark} from "prosemirror-state"

// ProseMirror's history isn't simply a way to roll back to a previous
// state, because ProseMirror supports applying changes without adding
// them to the history (for example during collaboration).
//
// To this end, each 'Branch' (one for the undo history and one for
// the redo history) keeps an array of 'Items', which can optionally
// hold a step (an actual undoable change), and always hold a position
// map (which is needed to move changes below them to apply to the
// current document).
//
// An item that has both a step and a selection bookmark is the start
// of an 'event' — a group of changes that will be undone or redone at
// once. (It stores only the bookmark, since that way we don't have to
// provide a document until the selection is actually applied, which
// is useful when compressing.)

// Used to schedule history compression
const max_empty_items = 500

class Branch {
  constructor(readonly items: RopeSequence<Item>, readonly eventCount: number) {}

  // Pop the latest event off the branch's history and apply it
  // to a document transform.
  popEvent(state: EditorState, preserveItems: boolean) {
    if (this.eventCount == 0) return null

    let end = this.items.length
    for (;; end--) {
      let next = this.items.get(end - 1)
      if (next.selection) { --end; break }
    }

    let remap: Mapping | undefined, mapFrom: number | undefined
    if (preserveItems) {
      remap = this.remapping(end, this.items.length)
      mapFrom = remap.maps.length
    }
    let transform = state.tr
    let selection: SelectionBookmark | undefined, remaining: Branch | undefined
    let eventId: string | undefined
    let addAfter: Item[] = [], addBefore: Item[] = []

    let finishEvent = (item: Item, i: number) => {
      selection = remap ? item.selection!.map(remap.slice(mapFrom)) : item.selection
      eventId = item.eventId
      remaining = new Branch(this.items.slice(0, end).append(addBefore.reverse().concat(addAfter)), this.eventCount - 1)
      return false
    }

    this.items.forEach((item, i) => {
      if (!item.step) {
        if (!remap) {
          remap = this.remapping(end, i + 1)
          mapFrom = remap.maps.length
        }
        mapFrom!--
        // A selection-only anchor is an empty event (all of its steps
        // had been mapped away). The anchor itself moves to the other
        // branch with the event, so it is not kept as residue here.
        if (i != end || !item.selection) addBefore.push(item)
        if (item.selection) return finishEvent(item, i)
        return
      }

      if (remap) {
        addBefore.push(new Item(item.map))
        let step = item.step.map(remap.slice(mapFrom)), map

        if (step && transform.maybeStep(step).doc) {
          map = transform.mapping.maps[transform.mapping.maps.length - 1]
          addAfter.push(new Item(map, undefined, undefined, addAfter.length + addBefore.length))
        }
        mapFrom!--
        if (map) remap.appendMap(map, mapFrom)
      } else {
        transform.maybeStep(item.step)
      }

      if (item.selection) return finishEvent(item, i)
    }, this.items.length, 0)

    return {remaining: remaining!, transform, selection: selection!, id: eventId}
  }

  // Pop a specific named event (identified by the id stored on its
  // anchor item) out of the branch, even when newer events sit after
  // it. The event's inverse steps are mapped into the current document
  // coordinates through every later item map, so later local events
  // and non-history (remote) changes keep their effects. The returned
  // remaining branch keeps the earlier and later events in place and
  // records residue maps (plus mirrors) for the removed event and the
  // applied inverse steps, using the same bookkeeping as popEvent so
  // that subsequent ordinary undo/redo stays coherent.
  popNamedEvent(state: EditorState, eventId: string): NamedPop | null {
    let target = -1
    this.items.forEach((item, i) => {
      if (item.selection && item.eventId == eventId) { target = i; return false }
    }, 0, this.items.length)
    if (target < 0) return null

    // Index of the next event anchor after the target, i.e. the end of
    // the target event's own run of items.
    let nextAnchor = this.items.length
    this.items.forEach((item, i) => {
      if (i > target && item.selection) { nextAnchor = i; return false }
    }, target + 1, this.items.length)

    // The full suffix mapping carries the target's own maps, all
    // later events' maps and any mirror links.
    let remap = this.remapping(target, this.items.length)
    let transform = state.tr
    let addAfter: Item[] = []
    let residue: Item[] = []

    // Rewrite the target region in place as map-only residue, mirroring
    // what popEvent leaves behind for a popped event. Iterate the
    // target's items backwards so its inverse steps compose in order.
    for (let i = nextAnchor - 1; i >= target; i--) {
      let item = this.items.get(i)!
      if (!item.step) {
        // A selection-only item is an empty event anchor: replace it
        // with a plain map residue so the anchor (and its id) leaves
        // the done branch together with the event.
        residue[i - target] = item.selection ? new Item(item.map) : item
        continue
      }

      residue[i - target] = new Item(item.map)
      let step = item.step.map(remap.slice(i - target + 1)), map: StepMap | undefined

      if (step && transform.maybeStep(step).doc) {
        map = transform.mapping.maps[transform.mapping.maps.length - 1]
        // Mirror offset is expressed in the assembled remaining rope:
        // the bridge item lands at index items.length + k and links
        // back to the source item's residue at its original index i.
        addAfter.push(new Item(map, undefined, undefined, addAfter.length + (this.items.length - i)))
        remap.appendMap(map, i - target)
      }
    }

    // The target anchor's saved bookmark is mapped through the whole
    // suffix chain (the event's own maps, all newer events and the
    // applied inverse maps) and later resolved on the result document.
    let targetItem = this.items.get(target)!
    let selection = targetItem.selection!.map(remap.slice(0))

    let bridge = RopeSequence.from(addAfter)
    let remainingItems = this.items.slice(0, target)
      .append(RopeSequence.from(residue))
      .append(this.items.slice(nextAnchor, this.items.length))
      .append(bridge)
    let remaining = new Branch(remainingItems, this.eventCount - 1)

    return {remaining, transform, selection, id: eventId}
  }

  // Create a new branch with the given transform added.
  addTransform(transform: Transform, selection: SelectionBookmark | undefined,
               histOptions: Required<HistoryOptions>, preserveItems: boolean,
               eventId?: string) {
    let newItems = [], eventCount = this.eventCount
    let oldItems = this.items, lastItem = !preserveItems && oldItems.length ? oldItems.get(oldItems.length - 1) : null

    for (let i = 0; i < transform.steps.length; i++) {
      let step = transform.steps[i].invert(transform.docs[i])
      let item = new Item(transform.mapping.maps[i], step, selection, undefined, selection ? eventId : undefined), merged
      if (merged = lastItem && lastItem.merge(item)) {
        item = merged
        if (i) newItems.pop()
        else oldItems = oldItems.slice(0, oldItems.length - 1)
      }
      newItems.push(item)
      if (selection) {
        eventCount++
        selection = undefined
        eventId = undefined
      }
      if (!preserveItems) lastItem = item
    }
    let overflow = eventCount - histOptions.depth
    if (overflow > DEPTH_OVERFLOW) {
      oldItems = cutOffEvents(oldItems, overflow)
      eventCount -= overflow
    }
    return new Branch(oldItems.append(newItems), eventCount)
  }

  // Append an event that has no steps (all of its inverse steps were
  // mapped away by newer changes). It still counts as a redoable event
  // and carries the given id so that selective undo/redo can track it.
  appendEmptyEvent(selection: SelectionBookmark, eventId: string) {
    return new Branch(this.items.append([new Item(StepMap.empty, undefined, selection, undefined, eventId)]),
                      this.eventCount + 1)
  }

  // Whether the done branch currently contains a named event with the
  // given id (as its anchor item).
  hasEvent(eventId: string) {
    let found = false
    this.items.forEach((item) => {
      if (item.selection && item.eventId == eventId) { found = true; return false }
    })
    return found
  }

  // Return the ids of the named events still present in this branch,
  // from oldest to newest.
  eventIds(): string[] {
    let ids: string[] = []
    this.items.forEach((item) => {
      if (item.selection && item.eventId != null) ids.push(item.eventId)
    })
    return ids
  }

  remapping(from: number, to: number): Mapping {
    let maps = new Mapping
    this.items.forEach((item, i) => {
      let mirrorPos = item.mirrorOffset != null && i - item.mirrorOffset >= from
          ? maps.maps.length - item.mirrorOffset : undefined
      maps.appendMap(item.map, mirrorPos)
    }, from, to)
    return maps
  }

  addMaps(array: readonly StepMap[]) {
    if (this.eventCount == 0) return this
    return new Branch(this.items.append(array.map(map => new Item(map))), this.eventCount)
  }

  // When the collab module receives remote changes, the history has
  // to know about those, so that it can adjust the steps that were
  // rebased on top of the remote changes, and include the position
  // maps for the remote changes in its array of items.
  rebased(rebasedTransform: Transform, rebasedCount: number) {
    if (!this.eventCount) return this

    let rebasedItems: Item[] = [], start = Math.max(0, this.items.length - rebasedCount)

    let mapping = rebasedTransform.mapping
    let newUntil = rebasedTransform.steps.length
    let eventCount = this.eventCount
    this.items.forEach(item => { if (item.selection) eventCount-- }, start)

    let iRebased = rebasedCount
    this.items.forEach(item => {
      let pos = mapping.getMirror(--iRebased)
      if (pos == null) return
      newUntil = Math.min(newUntil, pos)
      let map = mapping.maps[pos]
      if (item.step) {
        let step = rebasedTransform.steps[pos].invert(rebasedTransform.docs[pos])
        let selection = item.selection && item.selection.map(mapping.slice(iRebased + 1, pos))
        if (selection) eventCount++
        rebasedItems.push(new Item(map, step, selection, undefined, item.eventId))
      } else if (item.selection) {
        // Selection-only (empty) event anchor: keep the event alive.
        eventCount++
        rebasedItems.push(new Item(map, undefined, item.selection, undefined, item.eventId))
      } else {
        rebasedItems.push(new Item(map))
      }
    }, start)

    let newMaps = []
    for (let i = rebasedCount; i < newUntil; i++)
      newMaps.push(new Item(mapping.maps[i]))
    let items = this.items.slice(0, start).append(newMaps).append(rebasedItems)
    let branch = new Branch(items, eventCount)

    if (branch.emptyItemCount() > max_empty_items)
      branch = branch.compress(this.items.length - rebasedItems.length)
    return branch
  }

  emptyItemCount() {
    let count = 0
    this.items.forEach(item => { if (!item.step) count++ })
    return count
  }

  // Compressing a branch means rewriting it to push the air (map-only
  // items) out. During collaboration, these naturally accumulate
  // because each remote change adds one. The `upto` argument is used
  // to ensure that only the items below a given level are compressed,
  // because `rebased` relies on a clean, untouched set of items in
  // order to associate old items with rebased steps.
  compress(upto = this.items.length) {
    let remap = this.remapping(0, upto), mapFrom = remap.maps.length
    let items: Item[] = [], events = 0
    this.items.forEach((item, i) => {
      if (i >= upto) {
        items.push(item)
        if (item.selection) events++
      } else if (item.step) {
        let step = item.step.map(remap.slice(mapFrom)), map = step && step.getMap()
        mapFrom--
        if (map) remap.appendMap(map, mapFrom)
        if (step) {
          let selection = item.selection && item.selection.map(remap.slice(mapFrom))
          if (selection) events++
          let newItem = new Item(map!.invert(), step, selection, undefined, item.eventId), merged, last = items.length - 1
          if (merged = items.length && items[last].merge(newItem))
            items[last] = merged
          else
            items.push(newItem)
        }
      } else if (item.map) {
        mapFrom--
      }
    }, this.items.length, 0)
    return new Branch(RopeSequence.from(items.reverse()), events)
  }

  static empty = new Branch(RopeSequence.empty, 0)
}

function cutOffEvents(items: RopeSequence<Item>, n: number) {
  let cutPoint: number | undefined
  items.forEach((item, i) => {
    if (item.selection && (n-- == 0)) {
      cutPoint = i
      return false
    }
  })
  return items.slice(cutPoint!)
}

class Item {
  constructor(
    // The (forward) step map for this item.
    readonly map: StepMap,
    // The inverted step
    readonly step?: Step,
    // If this is non-null, this item is the start of a group, and
    // this selection is the starting selection for the group (the one
    // that was active before the first step was applied)
    readonly selection?: SelectionBookmark,
    // If this item is the inverse of a previous mapping on the stack,
    // this points at the inverse's offset
    readonly mirrorOffset?: number,
    // The stable id of the named event this item belongs to. Only
    // present on the event's anchor item (the one carrying the
    // selection bookmark), and carried along when the event moves
    // between branches or is rewritten by rebase/compression.
    readonly eventId?: string
  ) {}

  merge(other: Item) {
    if (this.step && other.step && !other.selection) {
      let step = other.step.merge(this.step)
      if (step) return new Item(step.getMap().invert(), step, this.selection, this.mirrorOffset, this.eventId)
    }
  }
}

// The value of the state field that tracks undo/redo history for that
// state. Will be stored in the plugin state when the history plugin
// is active.
class HistoryState {
  constructor(
    readonly done: Branch,
    readonly undone: Branch,
    readonly prevRanges: readonly number[] | null,
    readonly prevTime: number,
    readonly prevComposition: number,
    // Every event id ever introduced in this plugin's lifetime,
    // including ids whose events have since been undone, redone or
    // cut off by the depth limit. An id can only ever name one event.
    readonly usedEventIds: ReadonlySet<string> = new Set(),
    // The id of the named event that a consecutive same-id transaction
    // is allowed to continue, or null when grouping is open for an
    // anonymous event / no named event is being grouped.
    readonly activeEventId: string | null = null
  ) {}
}

// Metadata key (as a plain string meta) through which transactions
// name the history event they belong to.
const historyEventIdKey = "historyEventId"

function eventIdFrom(tr: Transaction): string | null {
  let id = tr.getMeta(historyEventIdKey)
  return typeof id == "string" ? id : null
}

interface NamedPop {
  remaining: Branch
  transform: Transaction
  selection: SelectionBookmark
  id: string
}

const DEPTH_OVERFLOW = 20

// Record a transformation in undo history.
function applyTransaction(history: HistoryState, state: EditorState, tr: Transaction, options: Required<HistoryOptions>) {
  let historyTr = tr.getMeta(historyKey), rebased
  if (historyTr) return historyTr.historyState

  if (tr.getMeta(closeHistoryKey)) history = new HistoryState(history.done, history.undone, null, 0, -1,
                                                               history.usedEventIds, null)

  let appended = tr.getMeta("appendedTransaction")

  if (tr.steps.length == 0) {
    return history
  } else if (appended && appended.getMeta(historyKey)) {
    if (appended.getMeta(historyKey).redo)
      return new HistoryState(history.done.addTransform(tr, undefined, options, mustPreserveItems(state)),
                              history.undone, rangesFor(tr.mapping.maps),
                              history.prevTime, history.prevComposition,
                              history.usedEventIds, history.activeEventId)
    else
      return new HistoryState(history.done, history.undone.addTransform(tr, undefined, options, mustPreserveItems(state)),
                              null, history.prevTime, history.prevComposition,
                              history.usedEventIds, history.activeEventId)
  } else if (tr.getMeta("addToHistory") !== false && !(appended && appended.getMeta("addToHistory") === false)) {
    // Group transforms that occur in quick succession into one event.
    let composition = tr.getMeta("composition")
    let eventId = eventIdFrom(tr)
    let newGroup: boolean
    let nextActiveId = history.activeEventId
    let nextUsedIds: ReadonlySet<string> = history.usedEventIds

    if (eventId != null) {
      if (history.usedEventIds.has(eventId) && history.activeEventId !== eventId)
        // The id names an event that has already ended (a different
        // event or a boundary followed it, or it was moved through
        // undo/redo or cut by depth). It must never name a new event.
        // Throwing here happens while computing the new plugin state,
        // so the old state is left completely untouched.
        throw new Error(`History event id ${JSON.stringify(eventId)} has already been used`)
      if (history.activeEventId === eventId) {
        // Consecutive transactions carrying the same id join the event
        // that is currently open for grouping.
        newGroup = false
      } else {
        newGroup = true
        nextActiveId = eventId
        if (!history.usedEventIds.has(eventId)) {
          let used = new Set(history.usedEventIds)
          used.add(eventId)
          nextUsedIds = used
        }
      }
    } else {
      // Id-less transactions never merge into a named event, and an
      // id-bearing event never merges into an id-less group: the two
      // kinds of grouping are isolated from each other.
      if (history.activeEventId != null) newGroup = true
      else
        newGroup = history.prevTime == 0 ||
          (!appended && history.prevComposition != composition &&
           (history.prevTime < (tr.time || 0) - options.newGroupDelay || !isAdjacentTo(tr, history.prevRanges!)))
      nextActiveId = null
    }

    let prevRanges = appended ? mapRanges(history.prevRanges!, tr.mapping) : rangesFor(tr.mapping.maps)
    return new HistoryState(history.done.addTransform(tr, newGroup ? state.selection.getBookmark() : undefined,
                                                      options, mustPreserveItems(state),
                                                      newGroup ? eventId ?? undefined : undefined),
                            Branch.empty, prevRanges, tr.time, composition == null ? history.prevComposition : composition,
                            nextUsedIds, nextActiveId)
  } else if (rebased = tr.getMeta("rebased")) {
    // Used by the collab module to tell the history that some of its
    // content has been rebased.
    return new HistoryState(history.done.rebased(tr, rebased),
                            history.undone.rebased(tr, rebased),
                            mapRanges(history.prevRanges!, tr.mapping), history.prevTime, history.prevComposition,
                            history.usedEventIds, history.activeEventId)
  } else {
    return new HistoryState(history.done.addMaps(tr.mapping.maps),
                            history.undone.addMaps(tr.mapping.maps),
                            mapRanges(history.prevRanges!, tr.mapping), history.prevTime, history.prevComposition,
                            history.usedEventIds, history.activeEventId)
  }
}

function isAdjacentTo(transform: Transform, prevRanges: readonly number[]) {
  if (!prevRanges) return false
  if (!transform.docChanged) return true
  let adjacent = false
  transform.mapping.maps[0].forEach((start, end) => {
    for (let i = 0; i < prevRanges.length; i += 2)
      if (start <= prevRanges[i + 1] && end >= prevRanges[i])
        adjacent = true
  })
  return adjacent
}

function rangesFor(maps: readonly StepMap[]) {
  let result: number[] = []
  for (let i = maps.length - 1; i >= 0 && result.length == 0; i--)
    maps[i].forEach((_from, _to, from, to) => result.push(from, to))
  return result
}

function mapRanges(ranges: readonly number[], mapping: Mapping) {
  if (!ranges) return null
  let result = []
  for (let i = 0; i < ranges.length; i += 2) {
    let from = mapping.map(ranges[i], 1), to = mapping.map(ranges[i + 1], -1)
    if (from <= to) result.push(from, to)
  }
  return result
}

// Apply the latest event from one branch to the document and shift the event
// onto the other branch.
function histTransaction(history: HistoryState, state: EditorState, redo: boolean): Transaction | null {
  let preserveItems = mustPreserveItems(state)
  let histOptions = (historyKey.get(state)!.spec as any).config as Required<HistoryOptions>
  let pop = (redo ? history.undone : history.done).popEvent(state, preserveItems)
  if (!pop) return null

  let selection = pop.selection!.resolve(pop.transform.doc)
  let added = (redo ? history.done : history.undone).addTransform(pop.transform, state.selection.getBookmark(),
                                                                  histOptions, preserveItems, pop.id)
  // An event whose inverse steps all mapped away still travels as a
  // redoable (empty) named event.
  if (pop.transform.steps.length == 0 && pop.id != null)
    added = added.appendEmptyEvent(state.selection.getBookmark(), pop.id)

  let newHist = new HistoryState(redo ? added : pop.remaining, redo ? pop.remaining : added, null, 0, -1,
                                 history.usedEventIds, null)
  return pop.transform.setSelection(selection).setMeta(historyKey, {redo, historyState: newHist})
}

// Build the transaction for selectively undoing one named event in the
// done branch. Unlike histTransaction this removes the event from the
// middle of the branch, mapping its inverse steps through all newer
// items while leaving newer events in place.
function undoEventTransaction(history: HistoryState, state: EditorState, eventId: string): Transaction | null {
  let preserveItems = mustPreserveItems(state)
  let histOptions = (historyKey.get(state)!.spec as any).config as Required<HistoryOptions>
  let pop = history.done.popNamedEvent(state, eventId)
  if (!pop) return null

  let selection = pop.selection.resolve(pop.transform.doc)
  let added = history.undone.addTransform(pop.transform, state.selection.getBookmark(),
                                         histOptions, preserveItems, pop.id)
  if (pop.transform.steps.length == 0)
    added = added.appendEmptyEvent(state.selection.getBookmark(), pop.id)

  let newHist = new HistoryState(pop.remaining, added, null, 0, -1, history.usedEventIds, null)
  return pop.transform.setSelection(selection).setMeta(historyKey, {redo: false, historyState: newHist})
}

let cachedPreserveItems = false, cachedPreserveItemsPlugins: readonly Plugin[] | null = null
// Check whether any plugin in the given state has a
// `historyPreserveItems` property in its spec, in which case we must
// preserve steps exactly as they came in, so that they can be
// rebased.
function mustPreserveItems(state: EditorState) {
  let plugins = state.plugins
  if (cachedPreserveItemsPlugins != plugins) {
    cachedPreserveItems = false
    cachedPreserveItemsPlugins = plugins
    for (let i = 0; i < plugins.length; i++) if ((plugins[i].spec as any).historyPreserveItems) {
      cachedPreserveItems = true
      break
    }
  }
  return cachedPreserveItems
}

/// Set a flag on the given transaction that will prevent further steps
/// from being appended to an existing history event (so that they
/// require a separate undo command to undo).
export function closeHistory(tr: Transaction) {
  return tr.setMeta(closeHistoryKey, true)
}

const historyKey = new PluginKey("history")
const closeHistoryKey = new PluginKey("closeHistory")

interface HistoryOptions {
  /// The amount of history events that are collected before the
  /// oldest events are discarded. Defaults to 100.
  depth?: number

  /// The delay between changes after which a new group should be
  /// started. Defaults to 500 (milliseconds). Note that when changes
  /// aren't adjacent, a new group is always started.
  newGroupDelay?: number
}

/// Returns a plugin that enables the undo history for an editor. The
/// plugin will track undo and redo stacks, which can be used with the
/// [`undo`](#history.undo) and [`redo`](#history.redo) commands.
///
/// You can set an `"addToHistory"` [metadata
/// property](#state.Transaction.setMeta) of `false` on a transaction
/// to prevent it from being rolled back by undo.
export function history(config: HistoryOptions = {}): Plugin {
  config = {depth: config.depth || 100,
            newGroupDelay: config.newGroupDelay || 500}

  return new Plugin({
    key: historyKey,

    state: {
      init() {
        return new HistoryState(Branch.empty, Branch.empty, null, 0, -1)
      },
      apply(tr, hist, state) {
        return applyTransaction(hist, state, tr, config as Required<HistoryOptions>)
      }
    },

    config,

    props: {
      handleDOMEvents: {
        beforeinput(view, e: Event) {
          let inputType = (e as InputEvent).inputType
          let command = inputType == "historyUndo" ? undo : inputType == "historyRedo" ? redo : null
          if (!command || !view.editable) return false
          e.preventDefault()
          return command(view.state, view.dispatch)
        }
      }
    }
  })
}

function buildCommand(redo: boolean, scroll: boolean): Command {
  return (state, dispatch) => {
    let hist = historyKey.getState(state)
    if (!hist || (redo ? hist.undone : hist.done).eventCount == 0) return false
    if (dispatch) {
      let tr = histTransaction(hist, state, redo)
      if (tr) dispatch(scroll ? tr.scrollIntoView() : tr)
    }
    return true
  }
}

/// A command function that undoes the last change, if any.
export const undo = buildCommand(false, true)

/// A command function that redoes the last undone change, if any.
export const redo = buildCommand(true, true)

/// A command function that undoes the last change. Don't scroll the
/// selection into view.
export const undoNoScroll = buildCommand(false, false)

/// A command function that redoes the last undone change. Don't
/// scroll the selection into view.
export const redoNoScroll = buildCommand(true, false)

/// The amount of undoable events available in a given state.
export function undoDepth(state: EditorState) {
  let hist = historyKey.getState(state)
  return hist ? hist.done.eventCount : 0
}

/// The amount of redoable events available in a given editor state.
export function redoDepth(state: EditorState) {
  let hist = historyKey.getState(state)
  return hist ? hist.undone.eventCount : 0
}

/// Return the ids of the named events that are still undoable in the
/// given state, ordered from oldest to newest. Only events in the done
/// branch are reported; events that have been undone (including via
/// [`undoEvent`](#history.undoEvent)) or discarded by the depth limit
/// are absent.
export function historyEvents(state: EditorState): readonly string[] {
  let hist = historyKey.getState(state)
  return hist ? hist.done.eventIds() : []
}

/// Create a command that undoes exactly the named event with the given
/// id from the done branch, leaving newer events and non-history
/// changes in place. The event becomes a normal redo item (carrying
/// its id across the done/undone move), so [`redo`](#history.redo)
/// restores it and ordinary undo/redo keep working.
///
/// Returns false (and dispatches nothing) when no such event is
/// currently undoable — unknown ids, ids already undone, or ids
/// evicted by the depth limit.
export function undoEvent(eventId: string): Command {
  return (state, dispatch) => {
    let hist = historyKey.getState(state)
    if (!hist || !hist.done.hasEvent(eventId)) return false
    if (!dispatch) return true
    let tr = undoEventTransaction(hist, state, eventId)
    if (!tr) return false
    dispatch(tr)
    return true
  }
}

/// Returns true if the given transaction was generated by the history
/// plugin.
export function isHistoryTransaction(tr: Transaction) {
  return tr.getMeta(historyKey) != null
}
