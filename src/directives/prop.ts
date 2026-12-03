import {
  normalizeClass,
  normalizeStyle,
  isString,
  isArray,
  hyphenate
} from '@vue/shared'

const forceAttrRE = /^(spellcheck|draggable|form|list|type)$/

const importantRE = /\s*!important$/

/**
 * Apply a single binding key/value to an element using the historical
 * petite-vue selection rules: IDL property first (except a small set of
 * forced attributes and SVG), otherwise the attribute API, with special
 * handling for v-model's raw true/false-value markers and the `value`
 * raw-value marker consumed by the v-model directive.
 */
export const setProp = (
  el: Element & { _class?: string },
  key: string,
  value: any,
  prevValue?: any
) => {
  if (key === 'class') {
    el.setAttribute(
      'class',
      normalizeClass(el._class ? [el._class, value] : value) || ''
    )
  } else if (key === 'style') {
    value = normalizeStyle(value)
    const { style } = el as HTMLElement
    if (!value) {
      el.removeAttribute('style')
    } else if (isString(value)) {
      if (value !== prevValue) style.cssText = value
    } else {
      for (const key in value) {
        setStyle(style, key, value[key])
      }
      if (prevValue && !isString(prevValue)) {
        for (const key in prevValue) {
          if (value[key] == null) {
            setStyle(style, key, '')
          }
        }
      }
    }
  } else if (
    !(el instanceof SVGElement) &&
    key in el &&
    !forceAttrRE.test(key)
  ) {
    // @ts-ignore
    el[key] = value
    if (key === 'value') {
      // @ts-ignore
      el._value = value
    }
  } else {
    // special case for <input v-model type="checkbox"> with
    // :true-value & :false-value
    // store value as dom properties since non-string values will be
    // stringified.
    if (key === 'true-value') {
      ;(el as any)._trueValue = value
    } else if (key === 'false-value') {
      ;(el as any)._falseValue = value
    } else if (value != null) {
      el.setAttribute(key, value)
    } else {
      el.removeAttribute(key)
    }
  }
}

export const setStyle = (
  style: CSSStyleDeclaration,
  name: string,
  val: string | string[]
) => {
  if (isArray(val)) {
    val.forEach((v) => setStyle(style, name, v))
  } else {
    if (name.startsWith('--')) {
      // custom property definition
      style.setProperty(name, val)
    } else {
      if (importantRE.test(val)) {
        // !important
        style.setProperty(
          hyphenate(name),
          val.replace(importantRE, ''),
          'important'
        )
      } else {
        style[name as any] = val
      }
    }
  }
}

/**
 * Remove a layer-managed key that no longer has any effective source.
 * Uses the same property-vs-attribute selection rule as {@link setProp};
 * for reflected content attributes the canonical reset is removing the
 * attribute (assigning `null` to a DOMString IDL property such as `title`
 * would stringify to the literal `"null"`), while non-reflected IDL props
 * keep the classic `el[key] = null` reset.
 */
export const clearProp = (
  el: Element & { _class?: string },
  key: string
): void => {
  if (key === 'true-value') {
    ;(el as any)._trueValue = undefined
    return
  }
  if (key === 'false-value') {
    ;(el as any)._falseValue = undefined
    return
  }
  const usesProperty =
    !(el instanceof SVGElement) && key in el && !forceAttrRE.test(key)
  if (!usesProperty) {
    el.removeAttribute(key)
    return
  }
  // A property assignment may have reflected to the content attribute
  // (possibly under the kebab-case name, e.g. `ariaLabel` -> `aria-label`).
  // Removing that attribute is the canonical reset and avoids a DOMString
  // IDL setter coerced `null` into the literal string "null".
  const kebab = hyphenate(key)
  if (el.hasAttribute(key)) {
    el.removeAttribute(key)
    return
  }
  if (kebab !== key && el.hasAttribute(kebab)) {
    el.removeAttribute(kebab)
    return
  }
  // @ts-ignore
  el[key] = null
  if (key === 'value') {
    // @ts-ignore
    el._value = null
  }
}
