import {
  normalizeClass,
  normalizeStyle,
  parseStringStyle,
  isString,
  isArray,
  isObject,
  camelize
} from '@vue/shared'
import { evaluate } from './eval'
import { setProp, clearProp, setStyle } from './directives/prop'
import type { DirectiveContext } from './directives'

/**
 * BindingLayers mode
 * ------------------
 * When `createApp(data, { bindingLayers: true })` is used, every element that
 * carries bind directives gets a per-element `BindingLayers` coordinator.
 *
 * Each source on the element - a raw HTML attribute, a `v-bind` object, a
 * single `:key` binding or a dynamic `:[expr]` binding - is a *layer* with a
 * position (`order`) equal to its index in the original attribute list.
 * Layers are applied in declaration order; a later effective source overrides
 * earlier ones for the same plain key. `null`/`undefined` values mean the
 * source currently has no contribution for that key, so reconciliation falls
 * back to the next lower still-effective layer instead of deleting the key.
 *
 * `class` is merged as normalized tokens from every active source and `style`
 * cascades per CSS property. Reconciliation always recomputes the full result
 * from the current layer snapshots, so correctness never depends on the order
 * in which individual effects happen to flush.
 */

const modifierRE = /\.([\w-]+)/g

export interface ParsedBindName {
  /** Static argument name (without brackets), when the argument is literal. */
  arg?: string
  /** Raw expression inside a dynamic bracket argument. */
  dynamicArg?: string
  modifiers?: Record<string, true>
}

/**
 * Parse a bind directive name in bindingLayers mode.
 *
 * Dynamic arguments use brackets: `:[targets[index].name].camel`. The bracket
 * scan is nesting/quote aware, so dots and nested `[...]` inside the parameter
 * expression are part of the expression; only `.modifier` segments found
 * AFTER the closing bracket are treated as modifiers.
 *
 * Returns `null` for names that are not bind-family directives (caller falls
 * back to the classic parser).
 */
export const parseBindDirectiveName = (raw: string): ParsedBindName | null => {
  let body: string
  if (raw[0] === ':') {
    body = raw.slice(1)
  } else if (raw === 'v-bind') {
    // object form: v-bind="object"
    return { arg: undefined }
  } else if (raw.startsWith('v-bind:')) {
    body = raw.slice('v-bind:'.length)
  } else {
    return null
  }

  if (!body) {
    return null
  }

  if (body[0] === '[') {
    const close = matchClosingBracket(body, 0)
    if (close === -1) {
      return null
    }
    const dynamicArg = body.slice(1, close)
    const tail = body.slice(close + 1)
    return { dynamicArg, modifiers: parseModifiers(tail) }
  }

  // Static argument: `.xxx` segments are modifiers (classic semantics).
  const modifiers: Record<string, true> = {}
  const arg = body.replace(modifierRE, (_match, m: string) => {
    modifiers[m] = true
    return ''
  })
  return {
    arg,
    modifiers: Object.keys(modifiers).length ? modifiers : undefined
  }
}

/** Find the `]` that closes the `[` at `open`, honoring nested brackets and
 *  string literals so expressions like `targets[index].name` scan correctly. */
const matchClosingBracket = (s: string, open: number): number => {
  let depth = 0
  let quote: string | null = null
  for (let i = open; i < s.length; i++) {
    const ch = s[i]
    if (quote !== null) {
      if (ch === '\\') {
        i++
        continue
      }
      if (ch === quote) {
        quote = null
      }
      continue
    }
    if (ch === '"' || ch === "'" || ch === '`') {
      quote = ch
    } else if (ch === '[') {
      depth++
    } else if (ch === ']') {
      depth--
      if (depth === 0) {
        return i
      }
    }
  }
  return -1
}

const parseModifiers = (tail: string): Record<string, true> | undefined => {
  const modifiers: Record<string, true> = {}
  tail.replace(modifierRE, (_match, m: string) => {
    modifiers[m] = true
    return ''
  })
  return Object.keys(modifiers).length ? modifiers : undefined
}

/**
 * Validate a resolved dynamic attribute name. Bracket/dot characters are
 * legal attribute name characters; only the characters the DOM attribute
 * machinery rejects (whitespace, quotes, `=`, `<`, `>`, controls) make a name
 * invalid.
 */
const invalidAttrNameRE = /[\u0000-\u001F "'<>=]/

export const isValidAttrName = (name: string): boolean =>
  name.length > 0 && !invalidAttrNameRE.test(name)

type LayerKind = 'static' | 'key' | 'object' | 'dynamic'

interface Layer {
  id: number
  order: number
  kind: LayerKind
  // static raw HTML attribute
  name?: string
  text?: string
  // single-property / dynamic source
  key?: string | null
  value?: any
  // v-bind="object" source
  object?: any
}

let layerSeq = 0

export class BindingLayers {
  readonly el: Element
  private layers: Layer[] = []
  private appliedKeys = new Set<string>()
  private classApplied = false
  private styleApplied = false

  constructor(el: Element) {
    this.el = el
  }

  addStatic(order: number, name: string, text: string): void {
    this.layers.push({ id: ++layerSeq, order, kind: 'static', name, text })
  }

  addKey(order: number, key: string): Layer {
    const layer: Layer = { id: ++layerSeq, order, kind: 'key', key }
    this.layers.push(layer)
    return layer
  }

  addObject(order: number): Layer {
    const layer: Layer = { id: ++layerSeq, order, kind: 'object' }
    this.layers.push(layer)
    return layer
  }

  addDynamic(order: number): Layer {
    const layer: Layer = { id: ++layerSeq, order, kind: 'dynamic', key: null }
    this.layers.push(layer)
    return layer
  }

  /**
   * Recompute the effective attribute state for the element from every layer's
   * current snapshot and apply it. Pure reconciliation: callers only mutate
   * their own layer before invoking this, so flush ordering is irrelevant.
   */
  reconcile(): void {
    const winners = new Map<string, any>()
    const classTokens: string[] = []
    const seenClassTokens = new Set<string>()
    let classContribution = false
    const styleCascade = new Map<string, any>()
    let styleContribution = false

    const ordered = this.layers.slice().sort((a, b) => a.order - b.order || a.id - b.id)

    const contributeClass = (value: any) => {
      if (value == null) return
      classContribution = true
      for (const token of classTokensOf(value)) {
        if (!seenClassTokens.has(token)) {
          seenClassTokens.add(token)
          classTokens.push(token)
        }
      }
    }

    const contributeStyle = (value: any) => {
      if (value == null) return
      styleContribution = true
      collectStyleEntries(value, styleCascade)
    }

    const contributePlain = (key: string, value: any) => {
      // null/undefined: this source has no contribution on this key right now.
      if (value == null) return
      winners.set(key, value)
    }

    for (const layer of ordered) {
      if (layer.kind === 'static') {
        const key = layer.name!
        if (key === 'class') {
          contributeClass(layer.text)
        } else if (key === 'style') {
          contributeStyle(layer.text)
        } else {
          contributePlain(key, layer.text)
        }
      } else if (layer.kind === 'key' || layer.kind === 'dynamic') {
        // A dynamic argument resolving to null/undefined leaves the source
        // without any bound key for this round.
        if (layer.key == null) continue
        const key = layer.key
        if (key === 'class') {
          contributeClass(layer.value)
        } else if (key === 'style') {
          contributeStyle(layer.value)
        } else {
          contributePlain(key, layer.value)
        }
      } else {
        const object = layer.object
        if (object == null) continue
        for (const key in object) {
          if (!Object.prototype.hasOwnProperty.call(object, key)) continue
          const value = object[key]
          if (key === 'class') {
            contributeClass(value)
          } else if (key === 'style') {
            contributeStyle(value)
          } else {
            contributePlain(key, value)
          }
        }
      }
    }

    // Plain keys: apply winners, restore/remove keys that no longer have any
    // effective source (including keys abandoned by a dynamic target switch or
    // an object's deleted own key).
    const target = this.el as Element & { _class?: string }
    for (const [key, value] of winners) {
      setProp(target, key, value)
    }
    for (const key of this.appliedKeys) {
      if (!winners.has(key)) {
        clearProp(target, key)
      }
    }
    this.appliedKeys = new Set(winners.keys())

    // class: union of normalized tokens from static + every active source.
    if (classContribution) {
      this.el.setAttribute('class', classTokens.join(' '))
      this.classApplied = true
    } else if (this.classApplied) {
      this.el.removeAttribute('class')
      this.classApplied = false
    }

    // style: per-property cascade; rebuild the inline declaration from the
    // winning entries so a source leaving style only drops its own props.
    if (styleContribution) {
      const style = (this.el as HTMLElement).style
      style.cssText = ''
      for (const [name, value] of styleCascade) {
        setStyle(style, name, value)
      }
      this.styleApplied = true
    } else if (this.styleApplied) {
      this.el.removeAttribute('style')
      this.styleApplied = false
    }
  }
}

const classTokensOf = (value: unknown): string[] => {
  const normalized = normalizeClass(value as any)
  return normalized ? normalized.split(/\s+/).filter(Boolean) : []
}

/** Flatten any supported style value (string / object / array) into a
 *  property-name -> value map. Later callers overwrite earlier entries,
 *  which gives the per-property layer cascade. */
const collectStyleEntries = (value: unknown, out: Map<string, any>): void => {
  if (isString(value)) {
    const parsed = parseStringStyle(value)
    for (const rawName in parsed) {
      const name = rawName.startsWith('--') ? rawName : camelize(rawName)
      out.set(name, parsed[rawName])
    }
  } else if (isArray(value)) {
    const normalized = normalizeStyle(value)
    if (isObject(normalized)) {
      collectStyleEntries(normalized, out)
    }
  } else if (isObject(value)) {
    for (const name in value) {
      if (Object.prototype.hasOwnProperty.call(value, name) && value[name] != null) {
        out.set(name, value[name])
      }
    }
  }
}

/**
 * Directive body for a bind source inside a `bindingLayers` element.
 * Registers one ordered layer and keeps its snapshot fresh inside a reactive
 * effect; the coordinator performs the deterministic reconciliation.
 */
export const applyLayerBind = (dc: DirectiveContext): (() => void) | void => {
  const { el, get, effect, ctx, modifiers, dynamicArg, layers, order = 0 } = dc
  const stack = layers as BindingLayers

  if (dynamicArg !== undefined) {
    // Dynamic `:[expr]` source: the argument expression is evaluated with the
    // same evaluator as every other expression and tracked reactively, so
    // `targets[index].name` switches re-run this effect.
    const layer = stack.addDynamic(order)
    effect(() => {
      const resolved = evaluate(ctx.scope, dynamicArg, el)
      const value = get()

      if (resolved == null) {
        // null/undefined target: this source temporarily contributes nothing;
        // reconciliation restores the next lower layer for its old key.
        layer.key = null
        layer.value = value
        stack.reconcile()
        return
      }

      if (typeof resolved !== 'string' || !isValidAttrName(resolved)) {
        // Report the source error and keep the previous valid association
        // untouched: never withdraw the old key before validating the new one.
        console.error(
          `[petite-vue] Invalid dynamic v-bind argument ` +
            `${JSON.stringify(resolved)} from expression "${dynamicArg}" ` +
            `on <${el.tagName.toLowerCase()}>: expected a non-empty string ` +
            `attribute name. Keeping the previous binding` +
            (layer.key != null ? ` to "${layer.key}".` : '.')
        )
        return
      }

      layer.key = modifiers?.camel ? camelize(resolved) : resolved
      layer.value = value
      stack.reconcile()
    })
    return
  }

  if (dc.arg === undefined) {
    // Object form `v-bind="object"`.
    const layer = stack.addObject(order)
    effect(() => {
      layer.object = get()
      stack.reconcile()
    })
    return
  }

  // Static single-property form `:key="value"` (or `v-bind:key="value"`).
  let key = dc.arg
  if (modifiers?.camel) {
    key = camelize(key)
  }
  const layer = stack.addKey(order, key)
  effect(() => {
    layer.value = get()
    stack.reconcile()
  })
}
