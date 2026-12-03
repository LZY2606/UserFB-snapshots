import { Directive } from '.'
import { camelize } from '@vue/shared'
import { setProp } from './prop'
import { applyLayerBind } from '../binding-layers'

export const bind: Directive<Element & { _class?: string }> = (ctx) => {
  const { el, get, effect, modifiers } = ctx
  let arg = ctx.arg

  // Explicit opt-in layered binding mode: sources are coordinated per
  // element with declaration-order precedence and fallback restoration.
  if (ctx.ctx.bindingLayers && ctx.layers) {
    return applyLayerBind(ctx)
  }

  let prevValue: any

  // record static class
  if (arg === 'class') {
    el._class = el.className
  }

  effect(() => {
    let value = get()
    if (arg) {
      if (modifiers?.camel) {
        arg = camelize(arg)
      }
      setProp(el, arg, value, prevValue)
    } else {
      for (const key in value) {
        setProp(el, key, value[key], prevValue && prevValue[key])
      }
      for (const key in prevValue) {
        if (!value || !(key in value)) {
          setProp(el, key, null)
        }
      }
    }
    prevValue = value
  })
}
