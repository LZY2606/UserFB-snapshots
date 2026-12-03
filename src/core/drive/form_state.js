// Opt-in capture and restoration of unsubmitted form control state.
//
// Regions marked [data-turbo-restore="form-state"] have their control values
// (text, textarea, checkbox, radio, select), text selections, and scroll
// positions captured when the page is cached for history. The captured state
// is bound to a history entry (a restoration identifier), never to a URL, and
// is only applied back when a restoration visit renders a cached snapshot.
//
// Password and file inputs, controls without a stable identity (no id and no
// name), permanent elements, and subtrees marked [data-turbo-restore="none"]
// are never captured.

const restoreRegionSelector = '[data-turbo-restore="form-state"]'
const restoreNoneSelector = '[data-turbo-restore="none"]'
const permanentSelector = "[data-turbo-permanent]"
const controlSelector = "input, textarea, select"
const uncapturedInputTypes = new Set(["password", "file", "hidden", "submit", "reset", "button", "image"])

export function captureFormState(root) {
  const regions = queryRestoreRegions(root)
  if (regions.length == 0) return null

  const controls = []
  const controlIndexes = new Map()
  const scrolledRegions = []

  regions.forEach((region, regionIndex) => {
    const scrolls = []
    captureScrollPosition(scrolls, region, -1)

    const descendants = [...region.querySelectorAll("*")]
    descendants.forEach((element, elementIndex) => {
      if (element.closest(restoreNoneSelector)) return
      if (element.closest(permanentSelector)) return
      if (element.closest(restoreRegionSelector) !== region) return
      captureScrollPosition(scrolls, element, elementIndex)
    })

    if (scrolls.length > 0) {
      scrolledRegions.push({ id: region.id || null, index: regionIndex, scrolls })
    }

    for (const control of region.querySelectorAll(controlSelector)) {
      if (control.closest(restoreRegionSelector) !== region) continue
      const state = captureControl(control, controlIndexes)
      if (state) controls.push(state)
    }
  })

  if (controls.length == 0 && scrolledRegions.length == 0) return null
  return { controls, regions: scrolledRegions }
}

export function restoreFormState(root, state) {
  if (!state) return

  for (const controlState of state.controls || []) {
    restoreControl(root, controlState)
  }

  const regions = queryRestoreRegions(root)
  for (const regionState of state.regions || []) {
    const region = (regionState.id && regions.find((element) => element.id == regionState.id)) ||
      regions[regionState.index]
    if (!region) continue

    for (const scroll of regionState.scrolls || []) {
      const element = findScrollableElement(region, scroll)
      if (!element || element.closest(permanentSelector)) continue
      element.scrollTop = scroll.top
      element.scrollLeft = scroll.left
    }
  }
}

export function cloneFormState(state) {
  return state == null ? state : JSON.parse(JSON.stringify(state))
}

// Resets controls inside restore regions of a cloned snapshot back to their
// default values, so previews and cached copies never leak unsubmitted input.
// Restoration is what reapplies the captured state for a history entry.
export function resetFormStateRegions(root) {
  for (const region of queryRestoreRegions(root)) {
    for (const control of region.querySelectorAll(controlSelector)) {
      if (!isCapturedControl(control)) continue
      resetControlToDefault(control)
    }
  }
}

// Private

function queryRestoreRegions(root) {
  const regions = [...root.querySelectorAll(restoreRegionSelector)]
  if (root.matches && root.matches(restoreRegionSelector)) regions.unshift(root)
  return regions.filter((region) => !region.closest(restoreNoneSelector))
}

function isCapturedControl(control) {
  if (!control.closest(restoreRegionSelector)) return false
  if (control.closest(restoreNoneSelector)) return false
  if (control.closest(permanentSelector)) return false
  if (control.tagName.toLowerCase() == "input" && uncapturedInputTypes.has(control.type)) return false
  return true
}

function captureControl(control, controlIndexes) {
  if (!isCapturedControl(control)) return null

  const tag = control.tagName.toLowerCase()
  const type = tag == "input" ? control.type : tag == "select" ? control.type : "textarea"
  const { id, name } = control
  if (!id && !name) return null

  const state = { tag, type, id: id || null, name: name || null, index: 0 }
  if (!id && name) {
    const key = `${tag}|${type}|${name}`
    const index = controlIndexes.get(key) || 0
    controlIndexes.set(key, index + 1)
    state.index = index
  }

  if (tag == "input" && (type == "checkbox" || type == "radio")) {
    state.checked = control.checked
  } else if (tag == "select") {
    state.options = [...control.selectedOptions].map((option) => option.value)
  } else {
    state.value = control.value
    Object.assign(state, captureSelection(control))
  }

  return state
}

function captureSelection(control) {
  try {
    const { selectionStart, selectionEnd } = control
    if (typeof selectionStart == "number" && typeof selectionEnd == "number") {
      return { selectionStart, selectionEnd }
    }
  } catch {
    // Some input types do not support text selection.
  }
  return {}
}

function captureScrollPosition(scrolls, element, index) {
  const { scrollTop, scrollLeft } = element
  if (scrollTop || scrollLeft) {
    scrolls.push({ id: element.id || null, index, top: scrollTop, left: scrollLeft })
  }
}

function restoreControl(root, state) {
  const control = findControl(root, state)
  if (!control) return
  if (!isCapturedControl(control)) return

  if ("checked" in state) {
    control.checked = state.checked
  } else if ("options" in state) {
    for (const option of control.options) {
      option.selected = state.options.includes(option.value)
    }
  } else {
    control.value = state.value
    restoreSelection(control, state)
  }
}

function findControl(root, { id, name, index, tag, type }) {
  let control = null

  if (id) {
    control = root.querySelector(`#${CSS.escape(id)}`)
  } else if (name) {
    const candidates = [...root.querySelectorAll(`${tag}[name="${CSS.escape(name)}"]`)].filter((element) => {
      return !element.id && element.tagName.toLowerCase() == tag && controlType(element) == type && isCapturedControl(element)
    })
    control = candidates[index] || null
  }

  if (!control) return null
  if (control.tagName.toLowerCase() != tag) return null
  if (controlType(control) != type) return null
  return control
}

function controlType(control) {
  const tag = control.tagName.toLowerCase()
  return tag == "input" ? control.type : tag == "select" ? control.type : "textarea"
}

function restoreSelection(control, { selectionStart, selectionEnd }) {
  if (typeof selectionStart == "number" && typeof selectionEnd == "number") {
    try {
      control.setSelectionRange(selectionStart, selectionEnd)
    } catch {
      // Some input types do not support text selection.
    }
  }
}

function findScrollableElement(region, { id, index }) {
  if (index < 0) {
    return id && region.id != id ? null : region
  } else if (id) {
    return region.querySelector(`#${CSS.escape(id)}`)
  } else {
    return region.querySelectorAll("*")[index] || null
  }
}

function resetControlToDefault(control) {
  const tag = control.tagName.toLowerCase()

  if (tag == "input") {
    if (control.type == "checkbox" || control.type == "radio") {
      control.checked = control.defaultChecked
    } else {
      control.value = control.defaultValue
    }
  } else if (tag == "textarea") {
    control.value = control.defaultValue
  } else if (tag == "select") {
    for (const option of control.options) {
      option.selected = option.defaultSelected
    }
  }
}
