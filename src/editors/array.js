import { AbstractEditor } from '../editor.js'
import { extend, generateUUID, trigger, deepCopy } from '../utilities.js'
import rules from './array.css.js'

/* Discriminate the composite editor shapes. Note ObjectEditor also keeps a
   `rows` array (category tabs), so arrays must be detected via
   getElementEditor rather than Array.isArray(rows) alone. */
function editorKind (editor) {
  if (!editor) return null
  if (Array.isArray(editor.editors) && typeof editor.switchEditor === 'function') return 'multiple'
  if (editor.cached_editors && typeof editor.addObjectProperty === 'function') return 'object'
  if (Array.isArray(editor.rows) && typeof editor.getElementEditor === 'function') return 'array'
  return 'leaf'
}

/* Duck-typed editor tree walk used by row-draft migration. The container
   shapes are: ObjectEditor.cached_editors (object map),
   MultipleEditor.editors (sparse branch array) and ArrayEditor.rows. */
function collectSubtreeEditors (editor, out = [], seen = new Set()) {
  if (!editor || seen.has(editor)) return out
  seen.add(editor)
  out.push(editor)

  const kind = editorKind(editor)
  if (kind === 'multiple') {
    editor.editors.forEach(child => collectSubtreeEditors(child, out, seen))
  } else if (kind === 'object') {
    Object.values(editor.cached_editors).forEach(child => collectSubtreeEditors(child, out, seen))
  } else if (kind === 'array') {
    editor.rows.forEach(child => collectSubtreeEditors(child, out, seen))
  }
  return out
}

/* Capture the complete editable draft state of a row subtree: the active
   oneOf branch selection plus every built branch's own drafts, and nested
   arrays/objects. The result is plain data with no editor/DOM references,
   so it can be replayed into a freshly built independent copy. */
function captureRowDrafts (editor) {
  if (!editor) return null

  const kind = editorKind(editor)
  if (kind === 'multiple') {
    return {
      kind: 'multiple',
      type: typeof editor.type === 'number' ? editor.type : 0,
      branches: editor.editors.map(branch => captureRowDrafts(branch))
    }
  }

  if (kind === 'object') {
    const props = {}
    Object.keys(editor.cached_editors).forEach(key => {
      const child = editor.cached_editors[key]
      if (child) props[key] = captureRowDrafts(child)
    })
    return { kind: 'object', props }
  }

  if (kind === 'array') {
    return { kind: 'array', rows: editor.rows.map(row => captureRowDrafts(row)) }
  }

  return { kind: 'value', value: deepCopy(editor.value) }
}

/* Replay a capture produced by captureRowDrafts() into a freshly built row
   editor tree. */
function restoreRowDrafts (editor, snapshot) {
  if (!editor || !snapshot) return

  if (snapshot.kind === 'multiple') {
    snapshot.branches.forEach((branchSnapshot, i) => {
      if (!branchSnapshot) return
      if (!editor.editors[i]) editor.buildChildEditor(i)
      restoreRowDrafts(editor.editors[i], branchSnapshot)
    })
    /* Go through switchEditor so the recorded branch becomes registered,
       visible and dependency-recomputed at the current index before the
       change is published. */
    editor.switchEditor(snapshot.type)
    return
  }

  if (snapshot.kind === 'object') {
    Object.keys(snapshot.props).forEach(key => {
      let child = editor.cached_editors && editor.cached_editors[key]
      if (!child && editor.editors && editor.editors[key]) child = editor.editors[key]
      if (!child && typeof editor.addObjectProperty === 'function') {
        editor.addObjectProperty(key)
        child = (editor.editors && editor.editors[key]) || (editor.cached_editors && editor.cached_editors[key])
      }
      if (child) restoreRowDrafts(child, snapshot.props[key])
    })
    if (typeof editor.refreshValue === 'function') editor.refreshValue()
    return
  }

  if (snapshot.kind === 'array') {
    snapshot.rows.forEach(rowSnapshot => {
      const row = editor.addRow()
      restoreRowDrafts(row, rowSnapshot)
    })
    if (typeof editor.refreshValue === 'function') editor.refreshValue(true)
    return
  }

  if (typeof editor.setValue === 'function') {
    editor.setValue(deepCopy(snapshot.value))
  } else {
    editor.value = deepCopy(snapshot.value)
  }
}

export class ArrayEditor extends AbstractEditor {
  askConfirmation () {
    if (this.jsoneditor.options.prompt_before_delete === true) {
      if (window.confirm(this.translate('button_delete_node_warning')) === false) {
        return false
      }
    }
    return true
  }

  register () {
    super.register()
    if (this.rows) {
      this.rows.forEach(row => row.register())
    }
  }

  unregister () {
    super.unregister()
    if (this.rows) {
      this.rows.forEach(row => row.unregister())
    }
  }

  getNumColumns () {
    const info = this.getItemInfo(0)
    /* Tabs require extra horizontal space */
    if (this.tabs_holder && this.schema.format !== 'tabs-top') {
      return Math.max(Math.min(12, info.width + 2), 4)
    }
    return info.width
  }

  enable () {
    if (!this.always_disabled) {
      this.setAvailability(this, false)

      if (this.rows) {
        this.rows.forEach(row => {
          row.enable()
          this.setAvailability(row, false)
        })
      }
      super.enable()
    }
  }

  disable (alwaysDisabled) {
    if (alwaysDisabled) this.always_disabled = true
    this.setAvailability(this, true)

    if (this.rows) {
      this.rows.forEach(row => {
        row.disable(alwaysDisabled)
        this.setAvailability(row, true)
      })
    }
    super.disable()
  }

  setAvailability (element, val) {
    if (element.add_row_button) element.add_row_button.disabled = val
    if (element.remove_all_rows_button) element.remove_all_rows_button.disabled = val
    if (element.delete_last_row_button) element.delete_last_row_button.disabled = val
    if (element.copy_button) element.copy_button.disabled = val
    if (element.delete_button) element.delete_button.disabled = val
    if (element.moveup_button) element.moveup_button.disabled = val
    if (element.movedown_button) element.movedown_button.disabled = val
  }

  preBuild () {
    super.preBuild()

    this.rows = []
    this.row_cache = []

    this.hide_delete_buttons = this.options.disable_array_delete || this.jsoneditor.options.disable_array_delete
    this.hide_delete_all_rows_buttons = this.hide_delete_buttons || this.options.disable_array_delete_all_rows || this.jsoneditor.options.disable_array_delete_all_rows
    this.hide_delete_last_row_buttons = this.hide_delete_buttons || this.options.disable_array_delete_last_row || this.jsoneditor.options.disable_array_delete_last_row
    this.hide_move_buttons = this.options.disable_array_reorder || this.jsoneditor.options.disable_array_reorder
    this.hide_add_button = this.options.disable_array_add || this.jsoneditor.options.disable_array_add
    this.show_copy_button = this.options.enable_array_copy || this.jsoneditor.options.enable_array_copy
    this.array_controls_top = this.options.array_controls_top || this.jsoneditor.options.array_controls_top

    /* preserve_row_drafts migrates the whole row edit state (oneOf branch
       selection and every branch draft, including nested objects/arrays)
       through reorder/copy/delete instead of only the active getValue()
       payload. Configured arrays opt in explicitly; descendant arrays of a
       preserved row inherit the mode so nested structure ops use the same
       identity rules. Unconfigured arrays keep the historical index/value
       behaviour. */
    this.preserveRowDrafts = this._resolvePreserveRowDrafts()
  }

  _resolvePreserveRowDrafts () {
    const local = this.options.preserve_row_drafts ??
      (this.schema && this.schema.options && this.schema.options.preserve_row_drafts) ??
      this.jsoneditor.options.preserve_row_drafts
    if (local === true) return true

    let parent = this.parent
    while (parent) {
      if (parent && parent.preserveRowDrafts === true && Array.isArray(parent.rows)) {
        return true
      }
      parent = parent.parent
    }
    return false
  }

  build () {
    if (!this.options.compact) {
      this.header = document.createElement('span')
      this.header.textContent = this.getTitle()
      this.title = this.theme.getHeader(this.header, this.getPathDepth())
      this.container.appendChild(this.title)
      if (this.options.infoText) {
        this.infoButton = this.theme.getInfoButton(this.translateProperty(this.options.infoText))
        this.container.appendChild(this.infoButton)
      }
      this.title_controls = this.theme.getHeaderButtonHolder()
      this.title.appendChild(this.title_controls)
      if (this.schema.description) {
        this.description = this.theme.getDescription(this.translateProperty(this.schema.description))
        this.container.appendChild(this.description)
      }
      this.error_holder = document.createElement('div')
      this.container.appendChild(this.error_holder)

      if (this.schema.format === 'tabs-top') {
        this.controls = this.theme.getHeaderButtonHolder()
        this.title.appendChild(this.controls)
        this.tabs_holder = this.theme.getTopTabHolder(this.getValidId(this.getItemTitle()))
        this.container.appendChild(this.tabs_holder)
        this.row_holder = this.theme.getTopTabContentHolder(this.tabs_holder)

        this.active_tab = null
      } else if (this.schema.format === 'tabs') {
        this.controls = this.theme.getHeaderButtonHolder()
        this.title.appendChild(this.controls)
        this.tabs_holder = this.theme.getTabHolder(this.getValidId(this.getItemTitle()))
        this.container.appendChild(this.tabs_holder)
        this.row_holder = this.theme.getTabContentHolder(this.tabs_holder)

        this.active_tab = null
      } else {
        this.panel = this.theme.getIndentedPanel()
        this.container.appendChild(this.panel)
        this.row_holder = document.createElement('div')
        this.panel.appendChild(this.row_holder)
        this.controls = this.theme.getButtonHolder()
        if (this.array_controls_top) {
          this.title.appendChild(this.controls)
        } else {
          this.panel.appendChild(this.controls)
        }
      }
    } else {
      /* compact mode */
      this.title = this.theme.getHeader('', this.getPathDepth())
      this.container.appendChild(this.title)
      this.panel = this.theme.getIndentedPanel()
      this.container.appendChild(this.panel)
      this.title_controls = this.theme.getHeaderButtonHolder()
      this.title.appendChild(this.title_controls)
      this.controls = this.theme.getHeaderButtonHolder()
      this.title.appendChild(this.controls)
      this.row_holder = document.createElement('div')
      this.panel.appendChild(this.row_holder)
    }

    /* Add controls */
    this.addControls()
  }

  postBuild () {
    super.postBuild()

    if (this.schema.readOnly || this.schema.readonly) {
      this.disable()
    }
  }

  onChildEditorChange (editor, eventData) {
    this.refreshValue()
    this.refreshTabs(true)
    this.is_dirty = true
    super.onChildEditorChange(editor, eventData)
  }

  getItemTitle () {
    if (!this.item_title) {
      if (this.schema.items && !Array.isArray(this.schema.items)) {
        const tmp = this.jsoneditor.expandRefs(this.schema.items)
        this.item_title = this.translateProperty(tmp.title) || this.translate('default_array_item_title')
      } else {
        this.item_title = this.translate('default_array_item_title')
      }
    }
    return this.cleanText(this.item_title)
  }

  getItemSchema (i) {
    if (Array.isArray(this.schema.items)) {
      if (i >= this.schema.items.length) {
        if (this.schema.additionalItems === true) {
          return {}
        } else if (this.schema.additionalItems) {
          return extend({}, this.schema.additionalItems)
        }
      } else {
        return extend({}, this.schema.items[i])
      }
    } else if (this.schema.items) {
      return extend({}, this.schema.items)
    } else {
      return {}
    }
  }

  getItemInfo (i) {
    let schema = this.getItemSchema(i)

    /* Check if it's cached */
    this.item_info = this.item_info || {}
    const stringified = JSON.stringify(schema)
    if (typeof this.item_info[stringified] !== 'undefined') return this.item_info[stringified]

    /* Get the schema for this item */
    schema = this.jsoneditor.expandRefs(schema)

    this.item_info[stringified] = {
      title: this.translateProperty(schema.title) || this.translate('default_array_item_title'),
      default: schema.default,
      width: 12,
      child_editors: schema.properties || schema.items
    }

    return this.item_info[stringified]
  }

  getElementEditor (i) {
    const itemInfo = this.getItemInfo(i)
    let schema = this.getItemSchema(i)
    schema = this.jsoneditor.expandRefs(schema)
    schema.title = `${itemInfo.title} ${i + 1}`

    const editor = this.jsoneditor.getEditorClass(schema)

    let holder
    if (this.tabs_holder) {
      if (this.schema.format === 'tabs-top') {
        holder = this.theme.getTopTabContent()
      } else {
        holder = this.theme.getTabContent()
      }
      holder.id = `${this.path}.${i}`
    } else if (itemInfo.child_editors) {
      holder = this.theme.getChildEditorHolder()
    } else {
      holder = this.theme.getIndentedPanel()
    }

    this.row_holder.appendChild(holder)

    const ret = this.jsoneditor.createEditor(editor, {
      jsoneditor: this.jsoneditor,
      schema,
      container: holder,
      path: `${this.path}.${i}`,
      parent: this,
      required: true
    })
    ret.preBuild()
    ret.build()
    ret.postBuild()

    if (!ret.title_controls) {
      ret.array_controls = this.theme.getButtonHolder()
      holder.appendChild(ret.array_controls)
    }

    return ret
  }

  checkParent (elem) {
    return elem && elem.parentNode
  }

  destroy () {
    this.empty(true)
    if (this.checkParent(this.title)) this.title.parentNode.removeChild(this.title)
    if (this.checkParent(this.description)) this.description.parentNode.removeChild(this.description)
    if (this.checkParent(this.row_holder)) this.row_holder.parentNode.removeChild(this.row_holder)
    if (this.checkParent(this.controls)) this.controls.parentNode.removeChild(this.controls)
    if (this.checkParent(this.panel)) this.panel.parentNode.removeChild(this.panel)

    this.rows = this.row_cache = this.title = this.description = this.row_holder = this.panel = this.controls = null

    super.destroy()
  }

  empty (hard) {
    if (this.rows === null) return

    this.rows.forEach((row, i) => {
      if (hard) {
        if (this.checkParent(row.tab)) row.tab.parentNode.removeChild(row.tab)
        this.destroyRow(row, true)
        this.row_cache[i] = null
      }
      this.rows[i] = null
    })
    if (hard) {
      for (let j = this.rows.length; j < this.row_cache.length; j++) {
        this.destroyRow(this.row_cache[j], true)
        this.row_cache[j] = null
      }
    }
    this.rows = []
    if (hard) this.row_cache = []
  }

  destroyRow (row, hard) {
    const holder = row.container
    if (hard) {
      row.destroy()
      if (holder.parentNode) holder.parentNode.removeChild(holder)
      if (this.checkParent(row.tab)) row.tab.parentNode.removeChild(row.tab)
    } else {
      if (row.tab) row.tab.style.display = 'none'
      holder.style.display = 'none'
      row.unregister()
    }
  }

  getMax () {
    if ((Array.isArray(this.schema.items)) && this.schema.additionalItems === false) {
      return Math.min(this.schema.items.length, this.schema.maxItems || Infinity)
    }
    return this.schema.maxItems || Infinity
  }

  refreshTabs (refreshHeaders) {
    this.rows.forEach(row => {
      if (!row.tab) return

      if (refreshHeaders) {
        row.tab_text.textContent = row.getHeaderText()
      } else if (row.tab === this.active_tab) {
        this.theme.markTabActive(row)
      } else {
        this.theme.markTabInactive(row)
      }
    })
  }

  ensureArraySize (value) {
    if (!(Array.isArray(value))) value = [value]

    if (this.schema.minItems) {
      while (value.length < this.schema.minItems) {
        value.push(this.getItemInfo(value.length).default)
      }
    }
    if (this.getMax() && value.length > this.getMax()) {
      value = value.slice(0, this.getMax())
    }
    return value
  }

  setValue (value = [], initial) {
    value = this.applyConstFilter(value)
    /* Make sure value has between minItems and maxItems items in it */
    value = this.ensureArraySize(value)

    /* A business-side setValue replaces the whole array: discard every
       dormant row draft and rebuild branch state from the supplied values.
       Row identity is never inferred from value equality or references. */
    if (this.preserveRowDrafts && !initial) {
      return this._preserveReplaceAll(value)
    }

    const serialized = JSON.stringify(value)
    if (serialized === this.serialized) {
      if (initial) {
        this.refreshValue(initial)
      }
      return
    }

    value.forEach((val, i) => {
      if (this.rows[i]) {
        /* TODO: don't set the row's value if it hasn't changed */
        this.rows[i].setValue(val, initial)
      } else if (this.row_cache[i]) {
        this.rows[i] = this.row_cache[i]
        this.rows[i].setValue(val, initial)
        this.rows[i].container.style.display = ''
        if (this.rows[i].tab) this.rows[i].tab.style.display = ''
        this.rows[i].register()
        this.jsoneditor.trigger('addRow', this.rows[i])
      } else {
        const editor = this.addRow(val, initial)
        this.jsoneditor.trigger('addRow', editor)
      }
    })

    for (let j = value.length; j < this.rows.length; j++) {
      this.destroyRow(this.rows[j])
      this.rows[j] = null
    }
    this.rows = this.rows.slice(0, value.length)

    /* Set the active tab */
    const row = this.rows.find(row => row.tab === this.active_tab)
    let newActiveTab = typeof row !== 'undefined' ? row.tab : null
    if (!newActiveTab && this.rows.length) newActiveTab = this.rows[0].tab

    this.active_tab = newActiveTab

    this.refreshValue(initial)
    this.refreshTabs(true)
    this.refreshTabs()

    this.onChange()

    /* TODO: sortable */
  }

  setButtonState (element, display) {
    const buttonStateMode = this.options.button_state_mode || this.jsoneditor.options.button_state_mode

    switch (buttonStateMode) {
      case 1:
        element.style.display = display ? '' : 'none'
        break
      case 2:
        element.disabled = !display
        break
      default:
        element.style.display = display ? '' : 'none'
    }
  }

  setupButtons (minItems) {
    const controlsNeeded = []

    if (!this.value.length) {
      this.setButtonState(this.delete_last_row_button, false)
      this.setButtonState(this.remove_all_rows_button, false)
    } else if (this.value.length === 1) {
      this.setButtonState(this.remove_all_rows_button, false)

      /* If there are minItems items in the array, or configured to hide the delete_last_row button, hide the delete button beneath the rows */
      const display = !(minItems || this.hide_delete_last_row_buttons)
      this.setButtonState(this.delete_last_row_button, display)
      controlsNeeded.push(display)
    } else {
      const display1 = !(minItems || this.hide_delete_last_row_buttons)
      this.setButtonState(this.delete_last_row_button, display1)
      controlsNeeded.push(display1)

      const display2 = !(minItems || this.hide_delete_all_rows_buttons)
      this.setButtonState(this.remove_all_rows_button, display2)
      controlsNeeded.push(display2)
    }

    /* If there are maxItems in the array, hide the add button beneath the rows */
    const display = !((this.getMax() && this.getMax() <= this.rows.length) || this.hide_add_button)
    this.setButtonState(this.add_row_button, display)
    controlsNeeded.push(display)

    return controlsNeeded.some(e => e)
  }

  refreshValue (force) {
    const oldi = this.value ? this.value.length : 0
    /* Get the value for this editor */
    this.value = this.rows.map(editor => editor.getValue())

    if (oldi !== this.value.length || force) {
      /* If we currently have minItems items in the array */
      const minItems = this.schema.minItems && this.schema.minItems >= this.rows.length

      this.rows.forEach((editor, i) => {
        /* Hide the move down button for the last row */
        if (editor.movedown_button) {
          const display = (i !== this.rows.length - 1)
          this.setButtonState(editor.movedown_button, display)
        }

        /* Hide the delete button if we have minItems items */
        if (editor.delete_button) {
          this.setButtonState(editor.delete_button, !minItems)
        }

        /* Get the value for this editor */
        this.value[i] = editor.getValue()
      })

      if (this.setupButtons(minItems) && !this.collapsed) {
        this.controls.style.display = 'inline-block'
      } else {
        this.controls.style.display = 'none'
      }
    }
    this.serialized = JSON.stringify(this.value)
  }

  /* ------------------------------------------------------------------ */
  /* preserve_row_drafts: identity-migrating structural operations        */
  /* ------------------------------------------------------------------ */

  /* Replace every row from a business value, destroying the old editor
     subtrees (and all of their dormant oneOf/array drafts and watchers). */
  _preserveReplaceAll (value) {
    this.empty(true)

    value.forEach((val) => {
      const editor = this.addRow(val)
      this.jsoneditor.trigger('addRow', editor)
    })

    this.active_tab = this.rows.length ? this.rows[0].tab : null

    this.refreshValue(true)
    this.refreshTabs(true)
    this.refreshTabs()
    this.onChange(true)
  }

  /* Reorder live row editor instances (and their DOM) from `from` to `to`
     using the same remove/insert semantics as the legacy value swap. The
     whole subtree is then re-pathed so getEditor(path), control names and
     relative dependency paths reflect the new indices. */
  _preserveMoveRow (from, to) {
    if (from === to || from < 0 || to < 0 || from >= this.rows.length || to >= this.rows.length) {
      return this.rows[to] || this.rows[from]
    }

    const [moved] = this.rows.splice(from, 1)
    this.rows.splice(to, 0, moved)
    this.row_cache = this.rows.slice()

    this._syncRowDomOrder()
    this._repathRows()
    this._syncButtonIndices()

    this.refreshValue(true)
    this.refreshTabs(true)
    this.refreshTabs()

    return moved
  }

  /* Hard-remove one row: destroy its full editor subtree (releasing
     dependency/schema watchers), drop its cache slot and remap the rows
     that shifted up. */
  _preserveDeleteRow (i) {
    const row = this.rows[i]
    if (!row) return null

    this.destroyRow(row, true)
    this.rows.splice(i, 1)
    if (Array.isArray(this.row_cache)) this.row_cache.splice(i, 1)

    this._syncRowDomOrder()
    this._repathRows()
    this._syncButtonIndices()

    this.refreshValue(true)
    this.refreshTabs(true)
    this.refreshTabs()

    return row
  }

  /* Duplicate a row as a brand-new independent editor tree replayed from
     a plain-data capture of the source's full draft state. Returns the
     new copy row (the final last position). */
  _preserveCopyRow (i) {
    const source = this.rows[i]
    if (!source) return null

    const snapshot = captureRowDrafts(source)
    const copy = this.addRow()
    restoreRowDrafts(copy, snapshot)

    this._syncButtonIndices()
    this.refreshValue(true)
    this.refreshTabs(true)
    this.refreshTabs()

    return this.rows[this.rows.length - 1] || copy
  }

  _syncRowDomOrder () {
    if (!this.row_holder) return
    this.rows.forEach(row => {
      if (row.container) this.row_holder.appendChild(row.container)
    })

    /* Tabs formats keep a separate tab strip; keep it in the same order. */
    if (this.tabs_holder) {
      const tabsStrip = this.tabs_holder.children && this.tabs_holder.children[0]
      if (tabsStrip) {
        this.rows.forEach(row => {
          if (row.tab) tabsStrip.appendChild(row.tab)
        })
      }
    }
  }

  _syncButtonIndices () {
    this.rows.forEach((row, i) => {
      /* A row created at index 0 never got a move-up button; after an
         identity migration it may now sit at a non-first index, so create
         the missing control with the shared handler. */
      const controlsHolder = row.title_controls || row.array_controls
      if (i > 0 && !row.moveup_button && controlsHolder && !this.hide_move_buttons) {
        row.moveup_button = this._createMoveUpButton(i, controlsHolder)
      }

      [row.delete_button, row.copy_button, row.moveup_button, row.movedown_button].forEach(button => {
        if (button) button.setAttribute('data-i', i)
      })

      if (row.moveup_button) {
        if (this.hide_move_buttons) {
          row.moveup_button.style.display = 'none'
        } else {
          this.setButtonState(row.moveup_button, i > 0)
        }
      }
    })
  }

  _rowPathIndex (row) {
    const prefix = `${this.path}.`
    if (row.path && row.path.startsWith(prefix)) {
      const segment = row.path.slice(prefix.length).split('.')[0]
      const n = Number(segment)
      if (Number.isInteger(n)) return n
    }
    return null
  }

  _repathRows () {
    /* Coordinated remap: all old-path registry entries and watcher
       subscriptions are torn down before any path is rewritten, otherwise
       a swapping row's old-path unregister() would null the other row's
       freshly registered new-path keys (oneOf branches share the multiple
       editor's path segment). */
    const moves = []
    this.rows.forEach((row, newIndex) => {
      const oldIndex = this._rowPathIndex(row)
      if (oldIndex !== null && oldIndex !== newIndex) {
        moves.push({ row, oldIndex, newIndex })
      }
    })
    if (!moves.length) return

    const allEditors = []
    moves.forEach(({ row }) => collectSubtreeEditors(row, allEditors))
    const seen = new Set()
    const editors = allEditors.filter(editor => {
      if (seen.has(editor)) return false
      seen.add(editor)
      return true
    })

    /* 1. Remove every moved subtree from jsoneditor.editors at old paths. */
    moves.forEach(({ row }) => row.unregister())

    /* 2. Remove dependency subscriptions bound at the old paths. */
    editors.forEach(editor => {
      if (typeof editor.unregisterDependencies === 'function') editor.unregisterDependencies()
    })

    /* 3. Rewrite paths, form names and control identity attributes. */
    moves.forEach(({ row, oldIndex, newIndex }) => {
      const oldPrefix = `${this.path}.${oldIndex}`
      const newPrefix = `${this.path}.${newIndex}`
      collectSubtreeEditors(row).forEach(editor => {
        if (!editor.path) return
        let nextPath = editor.path
        if (editor.path === oldPrefix) {
          nextPath = newPrefix
        } else if (editor.path.startsWith(`${oldPrefix}.`)) {
          nextPath = `${newPrefix}${editor.path.slice(oldPrefix.length)}`
        }
        if (nextPath !== editor.path) {
          if (typeof editor.repath === 'function') editor.repath(nextPath)
          else editor.path = nextPath
        }
      })
    })

    /* 4. Re-bind dependency watchers at the current (new) paths. */
    editors.forEach(editor => {
      if (typeof editor.registerDependencies === 'function') editor.registerDependencies()
    })

    /* 5. Re-register moved subtrees at their new indices (moves are in
       current row order). */
    moves.forEach(({ row }) => row.register())

    /* 6. Recompute dependency state for live contexts. Inactive oneOf
       branches are skipped by the context gate. */
    editors.forEach(editor => {
      if (editor.options && editor.options.dependencies && typeof editor.evaluateDependencies === 'function') {
        editor.evaluateDependencies()
      }
    })
  }

  addRow (value, initial) {
    const i = this.rows.length

    this.rows[i] = this.getElementEditor(i)
    this.row_cache[i] = this.rows[i]

    if (this.tabs_holder) {
      this.rows[i].tab_text = document.createElement('span')
      this.rows[i].tab_text.textContent = this.rows[i].getHeaderText()
      if (this.schema.format === 'tabs-top') {
        this.rows[i].tab = this.theme.getTopTab(this.rows[i].tab_text, this.getValidId(this.rows[i].path))
        this.theme.addTopTab(this.tabs_holder, this.rows[i].tab)
      } else {
        this.rows[i].tab = this.theme.getTab(this.rows[i].tab_text, this.getValidId(this.rows[i].path))
        this.theme.addTab(this.tabs_holder, this.rows[i].tab)
      }
      this.rows[i].tab.addEventListener('click', (e) => {
        this.active_tab = this.rows[i].tab
        this.refreshTabs()
        e.preventDefault()
        e.stopPropagation()
      })
      this._supportDragDrop(this.rows[i].tab)
    } else {
      this._supportDragDrop(this.rows[i].container, true)
    }

    const controlsHolder = this.rows[i].title_controls || this.rows[i].array_controls

    /* Buttons to delete row, move row up, and move row down */
    if (!this.hide_delete_buttons) {
      this.rows[i].delete_button = this._createDeleteButton(i, controlsHolder)
    }

    /* Button to copy an array element and add it as last element */
    if (this.show_copy_button) {
      this.rows[i].copy_button = this._createCopyButton(i, controlsHolder)
    }

    if (i && !this.hide_move_buttons) {
      this.rows[i].moveup_button = this._createMoveUpButton(i, controlsHolder)
    }

    if (!this.hide_move_buttons) {
      this.rows[i].movedown_button = this._createMoveDownButton(i, controlsHolder)
    }

    if (typeof value !== 'undefined') this.rows[i].setValue(value, initial)
    this.refreshTabs()

    return this.rows[i]
  }

  _createDeleteButton (i, holder) {
    const button = this.getButton(this.getItemTitle(), 'delete', 'button_delete_row_title', [this.getItemTitle()])
    button.classList.add('delete', 'json-editor-btntype-delete')
    button.setAttribute('data-i', i)
    button.addEventListener('click', e => {
      e.preventDefault()
      e.stopPropagation()

      if (!this.askConfirmation()) {
        return false
      }

      const i = e.currentTarget.getAttribute('data-i') * 1

      if (this.preserveRowDrafts) {
        const editor = this.rows[i]
        /* deleteRow keeps the original deleted value argument, captured
           before the subtree is destroyed. */
        const editorValue = editor ? editor.getValue() : undefined

        this._preserveDeleteRow(i)

        let newActiveTab = (this.rows[i] && this.rows[i].tab) || (this.rows[i - 1] && this.rows[i - 1].tab) || null
        if (newActiveTab) {
          this.active_tab = newActiveTab
          this.refreshTabs()
        }

        this.onChange(true)
        /* Callbacks reading editor.getValue() here observe the final array
           because refreshValue() ran inside _preserveDeleteRow. */
        this.jsoneditor.trigger('deleteRow', editorValue)
        return
      }

      const newval = this.getValue().filter((row, j) => j !== i)
      let newActiveTab = null

      const editor = this.rows[i]
      const editorValue = editor.getValue()

      this.setValue(newval)

      if (this.rows[i]) {
        newActiveTab = this.rows[i].tab
      } else if (this.rows[i - 1]) {
        newActiveTab = this.rows[i - 1].tab
      }

      if (newActiveTab) {
        this.active_tab = newActiveTab
        this.refreshTabs()
      }

      this.onChange(true)
      this.jsoneditor.trigger('deleteRow', editorValue)
    })

    if (holder) {
      holder.appendChild(button)
    }
    return button
  }

  _createCopyButton (i, holder) {
    const button = this.getButton(this.getItemTitle(), 'copy', 'button_copy_row_title', [this.getItemTitle()])
    const schema = this.schema
    button.classList.add('copy', 'json-editor-btntype-copy')
    button.setAttribute('data-i', i)
    button.addEventListener('click', e => {
      e.preventDefault()
      e.stopPropagation()
      const i = e.currentTarget.getAttribute('data-i') * 1

      if (this.preserveRowDrafts) {
        /* Full independent clone of the row's branch selections and drafts,
           including nested objects/arrays/oneOf. copyRow receives the new
           copy editor at its final (last) index. */
        const copy = this._preserveCopyRow(i)
        this.onChange(true)
        this.jsoneditor.trigger('copyRow', copy)
        return
      }

      const value = this.getValue()

      value.forEach((row, j) => {
        if (j === i) {
          let duplicatedRow = (typeof row === 'object' && row !== null) ? { ...row } : row
          /* Force generation of new UUID if the item has been cloned. */
          if (schema.items.type === 'string' && schema.items.format === 'uuid') {
            duplicatedRow = generateUUID()
          } else if (schema.items.type === 'object' && schema.items.properties) {
            for (const key of Object.keys(duplicatedRow)) {
              if (schema.items.properties && schema.items.properties[key] && schema.items.properties[key].format === 'uuid') {
                duplicatedRow[key] = generateUUID()
              }
            }
          }
          value.push(duplicatedRow)
        }
      })

      this.setValue(value)
      this.refreshValue(true)
      this.onChange(true)
      this.jsoneditor.trigger('copyRow', this.rows[i - 1])
    })

    holder.appendChild(button)
    return button
  }

  _createMoveUpButton (i, holder) {
    const button = this.getButton('', (this.schema.format === 'tabs-top' ? 'moveleft' : 'moveup'), 'button_move_up_title')
    button.classList.add('moveup', 'json-editor-btntype-move')
    button.setAttribute('data-i', i)
    button.addEventListener('click', e => {
      e.preventDefault()
      e.stopPropagation()
      const i = e.currentTarget.getAttribute('data-i') * 1

      if (i <= 0) return

      if (this.preserveRowDrafts) {
        this._preserveMoveRow(i, i - 1)
        const moved = this.rows[i - 1]
        this.active_tab = moved && moved.tab
        this.refreshTabs()

        this.onChange(true)
        this.jsoneditor.trigger('moveRow', moved)
        return
      }

      const rows = this.getValue()
      const tmp = rows[i - 1]
      rows[i - 1] = rows[i]
      rows[i] = tmp

      this.setValue(rows)
      this.active_tab = this.rows[i - 1].tab
      this.refreshTabs()

      this.onChange(true)

      this.jsoneditor.trigger('moveRow', this.rows[i - 1])
    })

    if (holder) {
      holder.appendChild(button)
    }
    return button
  }

  _createMoveDownButton (i, holder) {
    const button = this.getButton('', (this.schema.format === 'tabs-top' ? 'moveright' : 'movedown'), 'button_move_down_title')
    button.classList.add('movedown', 'json-editor-btntype-move')
    button.setAttribute('data-i', i)
    button.addEventListener('click', e => {
      e.preventDefault()
      e.stopPropagation()
      const i = e.currentTarget.getAttribute('data-i') * 1

      if (this.preserveRowDrafts) {
        if (i >= this.rows.length - 1) return
        this._preserveMoveRow(i, i + 1)
        const moved = this.rows[i + 1]
        this.active_tab = moved && moved.tab
        this.refreshTabs()
        this.onChange(true)

        this.jsoneditor.trigger('moveRow', moved)
        return
      }

      const rows = this.getValue()
      if (i >= rows.length - 1) return
      const tmp = rows[i + 1]
      rows[i + 1] = rows[i]
      rows[i] = tmp

      this.setValue(rows)
      this.active_tab = this.rows[i + 1].tab
      this.refreshTabs()
      this.onChange(true)

      this.jsoneditor.trigger('moveRow', this.rows[i + 1])
    })

    if (holder) {
      holder.appendChild(button)
    }
    return button
  }

  _supportDragDrop (tab, useTrigger) {
    supportDragDrop(tab, (i, j) => {
      if (this.preserveRowDrafts) {
        /* Same identity migration as the move buttons: i/j are DOM positions
           in the row holder, which stay in sync with this.rows. */
        this._preserveMoveRow(i, j)
        const moved = this.rows[j]
        this.active_tab = moved && moved.tab
        this.refreshTabs()

        this.onChange(true)

        this.jsoneditor.trigger('moveRow', moved)
        return
      }

      const rows = this.getValue()
      const tmp = rows[i]
      rows.splice(i, 1)
      rows.splice(j, 0, tmp)

      this.setValue(rows)
      this.active_tab = this.rows[j].tab
      this.refreshTabs()

      this.onChange(true)

      this.jsoneditor.trigger('moveRow', this.rows[j])
    }, { useTrigger })
  }

  addControls () {
    this.collapsed = false
    this.toggle_button = this._createToggleButton()

    /* If it should start collapsed */
    if (this.options.collapsed) {
      trigger(this.toggle_button, 'click')
    }

    /* Collapse button disabled */
    if (this.schema.options && typeof this.schema.options.disable_collapse !== 'undefined') {
      if (this.schema.options.disable_collapse) this.toggle_button.style.display = 'none'
    } else if (this.jsoneditor.options.disable_collapse) {
      this.toggle_button.style.display = 'none'
    }

    /* Add "new row" and "delete last" buttons below editor */
    this.add_row_button = this._createAddRowButton()
    this.delete_last_row_button = this._createDeleteLastRowButton()
    this.remove_all_rows_button = this._createRemoveAllRowsButton()

    if (this.tabs) {
      this.add_row_button.classList.add('je-array-control-btn')
      this.delete_last_row_button.classList.add('je-array-control-btn')
      this.remove_all_rows_button.classList.add('je-array-control-btn')
    }
  }

  _createToggleButton () {
    const button = this.getButton('', 'collapse', 'button_collapse')
    button.classList.add('json-editor-btntype-toggle')
    this.title.insertBefore(button, this.title.childNodes[0])

    const rowHolderDisplay = this.row_holder.style.display
    const controlsDisplay = this.controls.style.display
    button.addEventListener('click', e => {
      e.preventDefault()
      e.stopPropagation()
      if (this.panel) this.setButtonState(this.panel, this.collapsed)
      if (this.tabs_holder) this.setButtonState(this.tabs_holder, this.collapsed)
      if (this.collapsed) {
        this.collapsed = false
        this.row_holder.style.display = rowHolderDisplay
        this.controls.style.display = controlsDisplay
        this.setButtonText(e.currentTarget, '', 'collapse', 'button_collapse')
      } else {
        this.collapsed = true
        this.row_holder.style.display = 'none'
        this.controls.style.display = 'none'
        this.setButtonText(e.currentTarget, '', 'expand', 'button_expand')
      }
    })
    return button
  }

  _createAddRowButton () {
    const button = this.getButton(this.getItemTitle(), 'add', 'button_add_row_title', [this.getItemTitle()])
    button.classList.add('json-editor-btntype-add')
    button.addEventListener('click', (e) => {
      e.preventDefault()
      e.stopPropagation()
      const i = this.rows.length
      let editor
      if (this.preserveRowDrafts) {
        /* Never revive a cached/destroyed slot: deleted rows were hard
           destroyed and their cache entries removed, so a new row is built
           from schema defaults with no dormant drafts. */
        editor = this.addRow()
      } else if (this.row_cache[i]) {
        editor = this.rows[i] = this.row_cache[i]
        this.rows[i].setValue(this.rows[i].getDefault(), true)
        // override cached value, so optional properties are not checked.
        if (typeof this.rows[i].deactivateNonRequiredProperties === 'function') {
          this.rows[i].deactivateNonRequiredProperties(true)
        }
        this.rows[i].container.style.display = ''
        if (this.rows[i].tab) this.rows[i].tab.style.display = ''
        this.rows[i].register()
      } else {
        editor = this.addRow()
      }
      this.active_tab = this.rows[i] ? this.rows[i].tab : editor.tab
      this.refreshTabs()
      this.refreshValue()
      this.onChange(true)
      this.jsoneditor.trigger('addRow', editor)
    })
    this.controls.appendChild(button)
    return button
  }

  _createDeleteLastRowButton () {
    const button = this.getButton('button_delete_last', 'subtract', 'button_delete_last_title', [this.getItemTitle()])
    button.classList.add('json-editor-btntype-deletelast')
    button.addEventListener('click', (e) => {
      e.preventDefault()
      e.stopPropagation()

      if (!this.askConfirmation()) {
        return false
      }

      if (this.preserveRowDrafts) {
        const lastIndex = this.rows.length - 1
        if (lastIndex < 0) return
        const lastRow = this.rows[lastIndex]
        const editorValue = lastRow ? lastRow.getValue() : undefined

        this._preserveDeleteRow(lastIndex)

        const remaining = this.rows[this.rows.length - 1]
        if (remaining && remaining.tab) {
          this.active_tab = remaining.tab
          this.refreshTabs()
        }

        this.onChange(true)
        this.jsoneditor.trigger('deleteRow', editorValue)
        return
      }

      const rows = this.getValue()
      let newActiveTab = null

      const editorValue = rows.pop()

      this.setValue(rows)

      if (this.rows[this.rows.length - 1]) {
        newActiveTab = this.rows[this.rows.length - 1].tab
      }

      if (newActiveTab) {
        this.active_tab = newActiveTab
        this.refreshTabs()
      }

      this.onChange(true)
      this.jsoneditor.trigger('deleteRow', editorValue)
    })
    this.controls.appendChild(button)
    return button
  }

  _createRemoveAllRowsButton () {
    const button = this.getButton('button_delete_all', 'delete', 'button_delete_all_title')
    button.classList.add('json-editor-btntype-deleteall')
    button.addEventListener('click', (e) => {
      e.preventDefault()
      e.stopPropagation()

      if (!this.askConfirmation()) {
        return false
      }

      const values = this.getValue()

      this.empty(true)
      this.setValue([])
      this.onChange(true)
      this.jsoneditor.trigger('deleteAllRows', values)
    })
    this.controls.appendChild(button)
    return button
  }

  showValidationErrors (errors) {
    /* Get all the errors that pertain to this editor */
    const myErrors = []
    const otherErrors = []
    errors.forEach(error => {
      if (error.path === this.path) {
        myErrors.push(error)
      } else {
        otherErrors.push(error)
      }
    })

    /* Show errors for this editor */
    if (this.error_holder) {
      if (myErrors.length) {
        this.error_holder.innerHTML = ''
        this.error_holder.style.display = ''
        myErrors.forEach(error => {
          this.error_holder.appendChild(this.theme.getErrorMessage(error.message))
        })
        /* Hide error area */
      } else {
        this.error_holder.style.display = 'none'
      }
    }

    /* Show errors for child editors */
    this.rows.forEach(row =>
      row.showValidationErrors(otherErrors)
    )
  }
}
ArrayEditor.rules = rules

// drag/drop array item to adjust order
// handler(fromIdx, toIdx, fromDom, toDom), opt={useTrigger}
// useTrigger=true: pressing ctrl to enable drag
export function supportDragDrop (tab, handler, opt = {}) {
  if (opt.useTrigger) {
    tab.addEventListener('mousedown', e => {
      if (e.ctrlKey) {
        // window.console.log('enable drag')
        tab.draggable = true
        const fn = e => {
          tab.draggable = false
          // window.console.log('disable drag')
          document.removeEventListener('dragend', fn)
          document.removeEventListener('mouseup', fn)
        }
        document.addEventListener('dragend', fn)
        document.addEventListener('mouseup', fn)
      }
    })
  } else {
    tab.draggable = true
  }
  tab.addEventListener('dragstart', e => {
    window.curDrag = tab
  })
  tab.addEventListener('dragover', e => {
    if (window.curDrag === null || window.curDrag === tab || window.curDrag.parentElement !== tab.parentElement) {
      e.dataTransfer.dropEffect = 'none'
    } else {
      e.dataTransfer.dropEffect = 'move'
    }
    e.preventDefault()
  })
  tab.addEventListener('drop', e => {
    e.preventDefault()
    e.stopPropagation()
    if (window.curDrag === null || window.curDrag === tab || window.curDrag.parentElement !== tab.parentElement) {
      return
    }
    const getPos = item => {
      let i = 0
      let a = item.parentElement.firstElementChild
      while (a !== item && a !== null) {
        a = a.nextSibling
        ++i
      }
      return i
    }
    const i = getPos(window.curDrag)
    const j = getPos(tab)
    handler(i, j, window.curDrag, tab)
    window.curDrag = null
  })
}
