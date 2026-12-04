import {Window} from 'happy-dom'
export function installDOM() {
  const window = new Window({url:'http://localhost/'})
  for (const name of ['window','document','MutationObserver','ResizeObserver','HTMLElement','Element','Node','Text','DOMRect','Range','navigator','Window','KeyboardEvent','MouseEvent','getComputedStyle','requestAnimationFrame','cancelAnimationFrame']) {
    let value = name === 'window' ? window : window[name]
    if (typeof value === 'function' && ['getComputedStyle','requestAnimationFrame','cancelAnimationFrame'].includes(name)) value = value.bind(window)
    Object.defineProperty(globalThis,name,{value,writable:true,configurable:true})
  }
  return window
}
