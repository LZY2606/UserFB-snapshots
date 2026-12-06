import { createViewGroup, proxy } from '../.task-build/runtime.mjs'

/**
 * Values that the property panel renders. Kept as a pure helper so it can be
 * shared by the React component and the server-side reader.
 */
export function readPanelValues(themeSnap, zoomSnap) {
  return { theme: themeSnap.theme, zoom: zoomSnap.zoom }
}

/**
 * Vanilla example: a theme root and a zoom root published as one view group.
 *
 * Observes two views (theme and zoom) through the group and reports the values
 * shown before, during and after a hold. While held, publication is paused and
 * the displayed values stay at `before`; once released they reflect the latest
 * state.
 */
export async function runExample() {
  const themeState = proxy({ theme: 'light', revision: 0 })
  const zoomState = proxy({ zoom: 100, revision: 0 })
  const group = createViewGroup([themeState, zoomState])

  const themeView = group.view(([theme]) => theme.theme)
  const zoomView = group.view(([, zoom]) => String(zoom.zoom))

  const display = () => [themeView.getSnapshot(), zoomView.getSnapshot()]

  // Read synchronously created views from the published root snapshots.
  const before = display()

  // Backstage writes keep happening while the group is paused.
  const release = group.hold()
  themeState.theme = 'dark'
  themeState.revision += 1
  zoomState.zoom = 125
  zoomState.revision += 1
  await Promise.resolve()
  const during = display()

  release()
  await Promise.resolve()
  const after = display()

  group.dispose()
  return { before, during, after }
}

const isMain =
  typeof process !== 'undefined' &&
  Array.isArray(process.argv) &&
  process.argv[1] &&
  /view-group\.m?js$/.test(process.argv[1])

if (isMain) {
  runExample().then((result) => {
    console.log(JSON.stringify(result))
  })
}
