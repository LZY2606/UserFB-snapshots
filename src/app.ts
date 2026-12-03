import { reactive } from '@vue/reactivity'
import { Block } from './block'
import { Directive } from './directives'
import { bindContextMethods, createContext } from './context'
import { toDisplayString } from './directives/text'
import { nextTick } from './scheduler'

const escapeRegex = (str: string) =>
  str.replace(/[-.*+?^${}()|[\]\/\\]/g, '\\$&')

export interface CreateAppOptions {
  /**
   * Enable the explicit `bindingLayers` mode: bracket dynamic v-bind
   * arguments (`:[expr].modifier="value"`) plus declaration-ordered
   * layered attribute precedence with fallback restoration.
   * Defaults to off; apps without it keep the classic behavior.
   */
  bindingLayers?: boolean
}

const resolveBindingLayers = (
  initialData?: any,
  options?: CreateAppOptions | boolean
): boolean => {
  if (options === true) return true
  if (options && typeof options === 'object' && options.bindingLayers) {
    return true
  }
  // Also accept the mode flag carried on the root data object, e.g.
  // createApp({ bindingLayers: true, ...state }).
  if (initialData && typeof initialData === 'object' && initialData.bindingLayers) {
    return true
  }
  return false
}

export const createApp = (
  initialData?: any,
  options?: CreateAppOptions | boolean
) => {
  // root context
  const ctx = createContext()
  ctx.bindingLayers = resolveBindingLayers(initialData, options)

  if (initialData) {
    ctx.scope = reactive(initialData)
    bindContextMethods(ctx.scope)

    // handle custom delimiters
    if (initialData.$delimiters) {
      const [open, close] = (ctx.delimiters = initialData.$delimiters)
      ctx.delimitersRE = new RegExp(
        escapeRegex(open) + '([^]+?)' + escapeRegex(close),
        'g'
      )
    }
  }

  // global internal helpers
  ctx.scope.$s = toDisplayString
  ctx.scope.$nextTick = nextTick
  ctx.scope.$refs = Object.create(null)

  let rootBlocks: Block[]

  return {
    directive(name: string, def?: Directive) {
      if (def) {
        ctx.dirs[name] = def
        return this
      } else {
        return ctx.dirs[name]
      }
    },

    mount(el?: string | Element | null, mountOptions?: CreateAppOptions) {
      if (mountOptions?.bindingLayers) {
        ctx.bindingLayers = true
      }

      if (typeof el === 'string') {
        el = document.querySelector(el)
        if (!el) {
          import.meta.env.DEV &&
            console.error(`selector ${el} has no matching element.`)
          return
        }
      }

      el = el || document.documentElement
      let roots: Element[]
      if (el.hasAttribute('v-scope')) {
        roots = [el]
      } else {
        roots = [...el.querySelectorAll(`[v-scope]`)].filter(
          (root) => !root.matches(`[v-scope] [v-scope]`)
        )
      }
      if (!roots.length) {
        roots = [el]
      }

      if (
        import.meta.env.DEV &&
        roots.length === 1 &&
        roots[0] === document.documentElement
      ) {
        console.warn(
          `Mounting on documentElement - this is non-optimal as petite-vue ` +
            `will be forced to crawl the entire page's DOM. ` +
            `Consider explicitly marking elements controlled by petite-vue ` +
            `with \`v-scope\`.`
        )
      }

      rootBlocks = roots.map((el) => new Block(el, ctx, true))
      return this
    },

    unmount() {
      rootBlocks.forEach((block) => block.teardown())
    }
  }
}
