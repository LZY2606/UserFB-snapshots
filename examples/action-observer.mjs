import { atom, computed, onAction, runAction } from '../index.js'

/**
 * Example of a settings panel where a toolbar records every UI action.
 *
 * Exports `runExample()`: it runs a theme action and a zoom action, keeps
 * an observer recording both records, and reads a mounted computed view
 * before and after them.
 */
export function runExample() {
  let $theme = atom('light')
  let $zoom = atom(100)

  // A mounted display value combining both stores. Its listener keeps the
  // computed store mounted, so its derived writes are attributed to actions.
  let $view = computed([$theme, $zoom], (theme, zoom) => `${theme} @ ${zoom}%`)
  let views = []
  let unbindView = $view.listen(value => views.push(value))

  let events = []
  let stopObserving = onAction(record => events.push(record))

  // Initial view value, produced before any action.
  views.length = 0
  views.push($view.get())

  runAction('set-theme-dark', () => {
    $theme.set('dark')
  })

  runAction('set-zoom-150', () => {
    $zoom.set(150)
  })

  stopObserving()
  unbindView()

  return { events, views }
}
