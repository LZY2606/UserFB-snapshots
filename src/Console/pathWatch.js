import Log from './Log'
import { isArr, escape, dateFormat } from '../lib/util'
import getAbstract from '../lib/getAbstract'

/**
 * Path watching for Logger.
 *
 * Every (object identity, property key) pair that is intercepted owns exactly
 * one shared Unit. Direct assignments to the property go through the Unit's
 * accessor descriptor; reads return the Unit's current value. Watches subscribe
 * to the Units that make up their current path prefix and are rewired
 * synchronously when a branch is replaced.
 */

const WATCH_LOG_TYPE = 'watchPath'
const HIDDEN_CLASS = 'eruda-hidden'

function isObjectNode(value) {
  return value !== null && (typeof value === 'object' || typeof value === 'function')
}

function isValidKey(key) {
  return typeof key === 'string' || typeof key === 'symbol'
}

function formatKey(key) {
  if (typeof key === 'symbol') return key.toString()
  return JSON.stringify(key)
}

function formatPath(path) {
  return path.map(formatKey).join(' . ')
}

function copyState(state) {
  if (state.status === 'value') return { status: 'value', value: state.value }
  return { status: 'unavailable', at: state.at }
}

function statesEqual(a, b) {
  if (a.status !== b.status) return false
  if (a.status === 'unavailable') return a.at === b.at
  return Object.is(a.value, b.value)
}

// Compact, HTML-safe rendering of a leaf value for the watch row.
function formatWatchValue(value) {
  if (value === undefined) return '<span class="eruda-watch-undefined">undefined</span>'
  if (value === null) return '<span class="eruda-watch-null">null</span>'
  const type = typeof value
  if (type === 'string') return `<span class="eruda-watch-string">${escape(JSON.stringify(value))}</span>`
  if (type === 'number') return `<span class="eruda-watch-number">${String(value)}</span>`
  if (type === 'boolean') return `<span class="eruda-watch-boolean">${value}</span>`
  if (type === 'symbol') return `<span class="eruda-watch-special">${escape(value.toString())}</span>`
  if (type === 'function') return '<span class="eruda-watch-fn">ƒ ()</span>'
  try {
    return getAbstract(value, { unenumerable: false })
  } catch (e) {
    return escape(String(value))
  }
}

function stateSummary(state) {
  if (state.status === 'value') return formatWatchValue(state.value)
  return `<span class="eruda-watch-unavailable-at">unavailable@${state.at}</span>`
}

// Full validation before any descriptor is touched. Throws TypeError for bad
// arguments and RangeError when a reachable segment cannot be intercepted.
// Segments already wrapped by this manager's shared units are accepted: they
// are the same valid data properties under temporary interception.
function validateRegistration(root, path) {
  if (root === null || typeof root !== 'object') {
    throw new TypeError('watchPath: root must be a non-null object (plain object or array)')
  }
  if (!isArr(path) || path.length === 0) {
    throw new TypeError('watchPath: path must be a non-empty array of string or Symbol keys')
  }
  for (let i = 0; i < path.length; i++) {
    if (!isValidKey(path[i])) {
      throw new TypeError('watchPath: every path segment must be a string or Symbol')
    }
  }
}

class Unit {
  constructor(manager, obj, key, desc) {
    this.manager = manager
    this.obj = obj
    this.key = key
    this.original = {
      value: desc.value,
      writable: desc.writable !== false,
      enumerable: desc.enumerable === true,
      configurable: desc.configurable !== false
    }
    // The slot that backs both the getter and the restored data value.
    this.current = desc.value
    this.watches = new Set()
    this.alive = true
    this.getter = () => this.current
    this.setter = value => {
      // Direct assignment always stores the caller's value, even if the unit
      // has been detached from the property by an external defineProperty.
      this.current = value
      if (this.alive) this.manager.onUnitAssign(this)
    }
  }
  install() {
    Object.defineProperty(this.obj, this.key, {
      get: this.getter,
      set: this.setter,
      enumerable: this.original.enumerable,
      configurable: true
    })
  }
  owns(desc) {
    return !!desc &&
      desc.configurable === true &&
      typeof desc.get === 'function' &&
      desc.get === this.getter &&
      desc.set === this.setter
  }
  addWatch(watch) {
    this.watches.add(watch)
  }
  removeWatch(watch) {
    this.watches.delete(watch)
    if (this.watches.size === 0) this.dispose()
  }
  dispose() {
    if (!this.alive) return
    this.alive = false
    const map = this.manager.units.get(this.obj)
    if (map && map.get(this.key) === this) map.delete(this.key)
    // Keep the per-object Map in the WeakMap: ensureUnit may immediately
    // install a replacement unit into the same Map after ownership loss, and
    // WeakMap collection reclaims the Map together with its key object.
    // Never overwrite a descriptor that external code replaced with something
    // other than our wrapper.
    const desc = Object.getOwnPropertyDescriptor(this.obj, this.key)
    if (this.owns(desc)) {
      Object.defineProperty(this.obj, this.key, {
        value: this.current,
        writable: this.original.writable,
        enumerable: this.original.enumerable,
        configurable: this.original.configurable
      })
    }
  }
}

class Watch {
  constructor(manager, root, path, id) {
    this.manager = manager
    this.logger = manager.logger
    this.id = id
    this.root = root
    this.path = path.slice()
    this.stopped = false
    this.chain = new Set()
    this.state = { status: 'value', value: undefined }
    this.history = []
    this.log = null
    this.ui = null
    this.historyOpen = false
    this.handle = {
      id,
      getState: () => this.getState(),
      refresh: () => this.refresh(),
      stop: () => this.stop()
    }
  }
  getState() {
    return copyState(this.state)
  }
  refresh() {
    return this.manager.refreshWatch(this)
  }
  stop() {
    return this.manager.stopWatch(this)
  }
  detachAll() {
    for (const unit of Array.from(this.chain)) unit.removeWatch(this)
    this.chain.clear()
  }
}

export default class PathWatchManager {
  constructor(logger) {
    this.logger = logger
    // Registration order of all watches (stopped ones stay for ordering/history).
    this.watches = []
    // object identity -> Map(property key -> Unit)
    this.units = new WeakMap()
    this.seq = 0
    // Jobs drained synchronously around business assignments; reentrant
    // assignments/refresh append here and are processed in occurrence order.
    this.queue = []
    this.draining = false
  }

  watch(root, path) {
    validateRegistration(root, path)
    // Complete validation before installing anything.
    this.validateChain(root, path)

    const watch = new Watch(this, root, path, ++this.seq)
    let log = null
    try {
      const resolved = this.applyPath(watch)
      watch.state = resolved.ok
        ? { status: 'value', value: resolved.value }
        : { status: 'unavailable', at: resolved.at }

      log = this.createLog(watch)
      watch.log = log
      this.logger._logs.push(log)
      this.logger._attachLog(log)
      this.logger.emit('insert', log)

      this.watches.push(watch)
    } catch (err) {
      watch.detachAll()
      throw err
    }

    return watch.handle
  }

  // Pure read-only validation walk. Never invokes accessors and never mutates.
  validateChain(root, path) {
    let node = root
    for (let i = 0; i < path.length; i++) {
      const key = path[i]
      if (!isObjectNode(node)) {
        throw new RangeError(
          `watchPath: path segment ${i} (${formatKey(key)}) has a non-object parent`
        )
      }
      const desc = Object.getOwnPropertyDescriptor(node, key)
      const unit = this.findUnit(node, key)
      if (unit && unit.alive && unit.owns(desc)) {
        // Already intercepted by a shared unit: valid, and its slot holds
        // the current value for the next segment.
        node = unit.current
        continue
      }
      if (
        !desc ||
        !('value' in desc) ||
        !desc.configurable ||
        !desc.writable
      ) {
        throw new RangeError(
          `watchPath: path segment ${i} (${formatKey(key)}) is not an own configurable writable data property`
        )
      }
      node = desc.value
    }
  }

  _unitMap(obj) {
    let map = this.units.get(obj)
    if (!map) {
      map = new Map()
      this.units.set(obj, map)
    }
    return map
  }

  findUnit(obj, key) {
    const map = this.units.get(obj)
    return map ? map.get(key) || null : null
  }

  ensureUnit(obj, key, desc) {
    const map = this._unitMap(obj)
    const existing = map.get(key)
    if (existing && existing.alive && existing.owns(Object.getOwnPropertyDescriptor(obj, key))) {
      return existing
    }
    // The old shared unit lost ownership (e.g. external defineProperty).
    if (existing) existing.dispose()
    const unit = new Unit(this, obj, key, desc)
    map.set(key, unit)
    unit.install()
    return unit
  }

  // Walk the whole path from root using descriptors and unit slots only;
  // external accessors are never invoked. Returns the valid prefix bindings
  // and the first segment index that could not be traversed.
  resolvePath(watch) {
    const bindings = []
    let node = watch.root
    const path = watch.path

    for (let i = 0; i < path.length; i++) {
      const key = path[i]
      if (!isObjectNode(node)) return { ok: false, at: i, bindings }

      const desc = Object.getOwnPropertyDescriptor(node, key)
      if (!desc) return { ok: false, at: i, bindings }

      const unit = this.findUnit(node, key)
      if (unit && unit.alive && unit.owns(desc)) {
        bindings.push({ key, unit, value: unit.current })
        node = unit.current
        continue
      }

      if ('value' in desc) {
        if (!desc.configurable || !desc.writable) {
          return { ok: false, at: i, bindings }
        }
        const nextUnit = this.ensureUnit(node, key, desc)
        bindings.push({ key, unit: nextUnit, value: nextUnit.current })
        node = nextUnit.current
        continue
      }

      // Accessor descriptor that is not our wrapper: unsupported.
      return { ok: false, at: i, bindings }
    }

    const leaf = bindings[bindings.length - 1]
    return { ok: true, bindings, value: leaf.value }
  }

  // Resolve the path and reconcile this watch's shared-unit subscriptions.
  applyPath(watch) {
    const resolved = this.resolvePath(watch)
    const nextUnits = new Set(resolved.bindings.map(binding => binding.unit))

    for (const unit of nextUnits) unit.addWatch(watch)
    for (const unit of Array.from(watch.chain)) {
      if (!nextUnits.has(unit)) unit.removeWatch(watch)
    }
    watch.chain = nextUnits

    return resolved
  }

  reconcile(watch) {
    if (watch.stopped) return null
    const resolved = this.applyPath(watch)
    const previous = watch.state
    const next = resolved.ok
      ? { status: 'value', value: resolved.value }
      : { status: 'unavailable', at: resolved.at }

    if (statesEqual(previous, next)) return null
    watch.state = next
    return { previous, next }
  }

  onUnitAssign(unit) {
    this.enqueue({ kind: 'assign', unit })
  }

  refreshWatch(watch) {
    if (watch.stopped) return watch.getState()
    this.enqueue({ kind: 'refresh', watch })
    return watch.getState()
  }

  stopWatch(watch) {
    if (!watch.stopped) {
      watch.stopped = true
      watch.detachAll()
      if (watch.ui) watch.ui.markStopped()
    }
    return watch.getState()
  }

  stopForLog(log) {
    const watch = log && log._watchController
    if (watch) this.stopWatch(watch)
  }

  handleLogsCleared(logs) {
    for (const log of logs) this.stopForLog(log)
  }

  enqueue(job) {
    this.queue.push(job)
    if (!this.draining) this.drain()
  }

  drain() {
    if (this.draining) return
    this.draining = true
    try {
      while (this.queue.length > 0) {
        const job = this.queue.shift()
        try {
          if (job.kind === 'assign') this.processAssign(job.unit)
          else if (job.kind === 'refresh') this.processRefresh(job.watch)
        } catch (err) {
          // A failure in the machinery must never escape the business
          // assignment that triggered the drain.
          if (job.watch) this.emitWatchError(job.watch.id, err)
        }
      }
    } finally {
      this.draining = false
    }
  }

  processAssign(unit) {
    if (!unit.alive) return
    const affected = []
    for (const watch of unit.watches) {
      if (!watch.stopped) affected.push(watch)
    }
    // watchChange is published in watch registration order.
    affected.sort((a, b) => a.id - b.id)

    const batch = []
    for (const watch of affected) {
      try {
        const change = this.reconcile(watch)
        if (change) batch.push({ watch, previous: change.previous, current: change.next })
      } catch (err) {
        this.emitWatchError(watch.id, err)
      }
    }

    for (const change of batch) {
      const { watch, previous, current } = change
      try {
        this.appendHistory(watch, previous, current)
        this.renderWatch(watch)
      } catch (err) {
        this.emitWatchError(watch.id, err)
      }
      this.emitChange(watch, previous, current)
    }
  }

  processRefresh(watch) {
    if (watch.stopped) return
    let change
    try {
      change = this.reconcile(watch)
    } catch (err) {
      this.emitWatchError(watch.id, err)
      return
    }
    if (!change) return
    try {
      this.appendHistory(watch, change.previous, change.next)
      this.renderWatch(watch)
    } catch (err) {
      this.emitWatchError(watch.id, err)
    }
    this.emitChange(watch, change.previous, change.next)
  }

  emitChange(watch, previous, current) {
    const payload = { id: watch.id, previous, current }
    const listeners = this.logger._events && this.logger._events.watchChange
    if (!listeners || listeners.length === 0) return
    // Snapshot so listener (un)subscription during dispatch is safe.
    for (const listener of listeners.slice()) {
      try {
        listener.call(this.logger, payload)
      } catch (err) {
        this.emitWatchError(watch.id, err)
      }
    }
  }

  emitWatchError(id, error) {
    const listeners = this.logger._events && this.logger._events.watchError
    if (!listeners || listeners.length === 0) return
    for (const listener of listeners.slice()) {
      try {
        listener.call(this.logger, { id, error })
      } catch (e) {
        // watchError listeners must not escape the business assignment and
        // must not recursively publish.
      }
    }
  }

  appendHistory(watch, previous, current) {
    const entry = { time: dateFormat('HH:MM:ss'), previous, current }
    watch.history.push(entry)
    const ui = watch.ui
    if (!ui) return

    const item = document.createElement('div')
    item.className = 'eruda-watch-history-item'
    item.innerHTML =
      `<span class="eruda-watch-history-time">${escape(entry.time)}</span>` +
      `<span class="eruda-watch-history-state eruda-watch-history-prev">${stateSummary(previous)}</span>` +
      '<span class="eruda-watch-history-arrow">→</span>' +
      `<span class="eruda-watch-history-state eruda-watch-history-next">${stateSummary(current)}</span>`
    ui.historyEl.appendChild(item)
    ui.countEl.textContent = String(watch.history.length)
    watch.log && watch.log.updateSize(false)
  }

  toggleHistory(watch) {
    watch.historyOpen = !watch.historyOpen
    const ui = watch.ui
    if (!ui) return
    ui.historyEl.classList.toggle(HIDDEN_CLASS, !watch.historyOpen)
    ui.toggle.setAttribute('aria-expanded', String(watch.historyOpen))
    ui.caret.textContent = watch.historyOpen ? '▾' : '▸'
    watch.log && watch.log.updateSize(false)
  }

  renderWatch(watch) {
    const ui = watch.ui
    if (!ui) return
    const state = watch.state
    if (state.status === 'value') {
      ui.badge.textContent = 'value'
      ui.badge.className = 'eruda-watch-badge eruda-watch-badge-value'
      ui.valueEl.innerHTML = formatWatchValue(state.value)
      ui.root.classList.remove('eruda-watch-is-unavailable')
    } else {
      ui.badge.textContent = `unavailable@${state.at}`
      ui.badge.className = 'eruda-watch-badge eruda-watch-badge-unavailable'
      const key = watch.path[state.at]
      ui.valueEl.textContent = typeof key === 'undefined'
        ? 'path segment out of range'
        : `cannot traverse segment ${state.at} (${formatKey(key)})`
      ui.root.classList.add('eruda-watch-is-unavailable')
    }
    if (watch.stopped) ui.markStopped()
    watch.log && watch.log.updateSize(false)
  }

  createLog(watch) {
    const log = new Log({
      type: WATCH_LOG_TYPE,
      args: [],
      id: this.logger._allocLogId()
    })
    log._watchController = watch

    const content = log._content
    content.classList.add('eruda-watch-content')
    const ui = this.buildUI(watch)
    content.appendChild(ui.root)
    watch.ui = ui

    // Same size-update -> viewport re-render path as ordinary Log rows.
    log.on('updateSize', () => {
      this.logger._isAtBottom = false
      this.logger.renderViewport()
    })

    this.renderWatch(watch)
    return log
  }

  buildUI(watch) {
    const doc = document
    const root = doc.createElement('div')
    root.className = 'eruda-watch'
    root.setAttribute('data-watch-id', String(watch.id))

    const bar = doc.createElement('div')
    bar.className = 'eruda-watch-bar'

    const toggle = doc.createElement('button')
    toggle.type = 'button'
    toggle.className = 'eruda-watch-history-toggle'
    toggle.setAttribute('aria-expanded', 'false')
    const caret = doc.createElement('span')
    caret.className = 'eruda-watch-caret'
    caret.textContent = '▸'
    const toggleLabel = doc.createElement('span')
    toggleLabel.className = 'eruda-watch-history-label'
    toggleLabel.textContent = '历史'
    const countEl = doc.createElement('span')
    countEl.className = 'eruda-watch-history-count'
    countEl.textContent = '0'
    toggle.appendChild(caret)
    toggle.appendChild(toggleLabel)
    toggle.appendChild(countEl)

    const pathEl = doc.createElement('code')
    pathEl.className = 'eruda-watch-path'
    pathEl.textContent = formatPath(watch.path)
    pathEl.title = watch.path.map(formatKey).join(', ')

    const badge = doc.createElement('span')
    badge.className = 'eruda-watch-badge eruda-watch-badge-value'
    badge.textContent = 'value'

    const valueEl = doc.createElement('span')
    valueEl.className = 'eruda-watch-value'

    const spacer = doc.createElement('span')
    spacer.className = 'eruda-watch-spacer'

    const refreshBtn = doc.createElement('button')
    refreshBtn.type = 'button'
    refreshBtn.className = 'eruda-watch-btn eruda-watch-refresh-btn'
    refreshBtn.title = 'Re-check path and rewire'
    refreshBtn.setAttribute('aria-label', 'Refresh watch path')
    refreshBtn.textContent = '↻'

    const stopBtn = doc.createElement('button')
    stopBtn.type = 'button'
    stopBtn.className = 'eruda-watch-btn eruda-watch-stop-btn'
    stopBtn.title = 'Stop watching'
    stopBtn.setAttribute('aria-label', 'Stop watch')
    stopBtn.textContent = '■'

    bar.appendChild(toggle)
    bar.appendChild(pathEl)
    bar.appendChild(badge)
    bar.appendChild(valueEl)
    bar.appendChild(spacer)
    bar.appendChild(refreshBtn)
    bar.appendChild(stopBtn)

    const historyEl = doc.createElement('div')
    historyEl.className = `eruda-watch-history ${HIDDEN_CLASS}`

    root.appendChild(bar)
    root.appendChild(historyEl)

    const ui = {
      root,
      bar,
      toggle,
      caret,
      countEl,
      historyEl,
      badge,
      valueEl,
      refreshBtn,
      stopBtn,
      historyOpen: false,
      markStopped() {
        stopBtn.disabled = true
        refreshBtn.disabled = true
        stopBtn.classList.add('eruda-watch-btn-stopped')
        root.classList.add('eruda-watch-is-stopped')
      }
    }

    // stopPropagation keeps the Logger row/group delegation from treating the
    // controls as row clicks or group carets.
    toggle.addEventListener('click', event => {
      event.stopPropagation()
      this.toggleHistory(watch)
    })
    refreshBtn.addEventListener('click', event => {
      event.stopPropagation()
      watch.refresh()
    })
    stopBtn.addEventListener('click', event => {
      event.stopPropagation()
      watch.stop()
    })

    return ui
  }
}
