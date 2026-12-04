import { useSyncExternalStore } from 'react'
import type { ReactElement } from 'react'
import type { ViewGroup, ViewGroupView } from '../src/vanilla/utils.ts'

type PanelRoots = [{ theme: string }, { zoom: number }]
type PanelGroup = ViewGroup<PanelRoots>

type PanelViews = {
  theme: ViewGroupView<string>
  zoom: ViewGroupView<number>
}

const viewsCache = new WeakMap<PanelGroup, PanelViews>()

const getPanelViews = (group: PanelGroup): PanelViews => {
  let views = viewsCache.get(group)
  if (!views) {
    views = {
      theme: group.view(([editor]) => editor.theme),
      zoom: group.view(([, canvas]) => canvas.zoom),
    }
    viewsCache.set(group, views)
  }
  return views
}

/**
 * Reads the published panel values without subscribing, e.g. for the
 * server-side first render.
 */
export const readPanelValues = (group: PanelGroup): [string, number] => {
  const views = getPanelViews(group)
  return [views.theme.getSnapshot(), views.zoom.getSnapshot()]
}

export default function PropertyPanel({
  group,
}: {
  group: PanelGroup
}): ReactElement {
  const views = getPanelViews(group)
  const theme = useSyncExternalStore(
    views.theme.subscribe,
    views.theme.getSnapshot,
    views.theme.getSnapshot,
  )
  const zoom = useSyncExternalStore(
    views.zoom.subscribe,
    views.zoom.getSnapshot,
    views.zoom.getSnapshot,
  )
  return (
    <section className="property-panel">
      <header className="canvas-title">Theme: {theme}</header>
      <div className="toolbar">Zoom: {zoom}%</div>
    </section>
  )
}
