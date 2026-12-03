import { Context } from '../context'
import { effect as rawEffect } from '@vue/reactivity'
import { bind } from './bind'
import { on } from './on'
import { show } from './show'
import { text } from './text'
import { html } from './html'
import { model } from './model'
import { effect } from './effect'
import type { BindingLayers } from '../binding-layers'

export interface Directive<T = Element> {
  (ctx: DirectiveContext<T>): (() => void) | void
}

export interface DirectiveContext<T = Element> {
  el: T
  get: (exp?: string) => any
  effect: typeof rawEffect
  exp: string
  arg?: string
  modifiers?: Record<string, true>
  ctx: Context
  /**
   * Expression inside a dynamic bracket argument, e.g.
   * `targets[index].name` for `:[targets[index].name]`.
   * Only present in bindingLayers mode.
   */
  dynamicArg?: string
  /** Per-element ordered binding-source coordinator (bindingLayers mode). */
  layers?: BindingLayers
  /** Attribute index in the original attribute list, used for layer order. */
  order?: number
}

export const builtInDirectives: Record<string, Directive<any>> = {
  bind,
  on,
  show,
  text,
  html,
  model,
  effect
}
