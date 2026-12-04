import { createViewGroup, proxy } from '../.task-build/runtime.mjs'

// Mirrors the property panel: a title view and a toolbar view that must
// always show values from the same published round.
export async function runExample() {
  const editor = proxy({ theme: 'light' })
  const canvas = proxy({ zoom: 100 })
  const group = createViewGroup([editor, canvas])
  const themeView = group.view(([editorSnap]) => editorSnap.theme)
  const zoomView = group.view(([, canvasSnap]) => canvasSnap.zoom)
  const displayed = () => [themeView.getSnapshot(), zoomView.getSnapshot()]

  const before = displayed()

  const release = group.hold()
  editor.theme = 'dark'
  canvas.zoom = 150
  group.flush() // only marks while held
  await Promise.resolve()
  const during = displayed()

  release()
  group.flush()
  const after = displayed()

  group.dispose()
  return { before, during, after }
}
