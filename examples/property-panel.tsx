import { useMemo, useSyncExternalStore } from 'react'
import type { ViewGroup } from '../src/vanilla/utils/createViewGroup.ts'

type ThemeState = { theme: string }
type ZoomState = { zoom: number }

/** Group shape expected by the property panel */
export type PanelGroup = ViewGroup<readonly [ThemeState, ZoomState]>

export type PanelProps = {
  group: PanelGroup
}

/**
 * Server-side reader for the first render (SSR / renderToString).
 *
 * Creates the same two views used by the component and reads their published
 * root snapshots. `getSnapshot()` only reads the published result, so the
 * server never catches up with source state here.
 */
export function readServerValues(group: PanelGroup): {
  theme: string
  zoom: number
} {
  const themeView = group.view(([theme]) => theme.theme)
  const zoomView = group.view(([, zoom]) => zoom.zoom)
  const values = {
    theme: themeView.getSnapshot(),
    zoom: zoomView.getSnapshot(),
  }
  themeView.dispose()
  zoomView.dispose()
  return values
}

/**
 * React property panel connected to a view group.
 *
 * The theme comes from `roots[0]` and the zoom from `roots[1]`. Both views are
 * read through `useSyncExternalStore` and therefore always report the group's
 * published result for the current round.
 */
export default function PropertyPanel({ group }: PanelProps) {
  const { themeView, zoomView } = useMemo(
    () => ({
      themeView: group.view(([theme]) => theme.theme),
      zoomView: group.view(([, zoom]) => zoom.zoom),
    }),
    [group],
  )

  const theme = useSyncExternalStore(
    themeView.subscribe,
    themeView.getSnapshot,
    themeView.getSnapshot,
  )
  const zoom = useSyncExternalStore(
    zoomView.subscribe,
    zoomView.getSnapshot,
    zoomView.getSnapshot,
  )

  return (
    <div className="property-panel">
      <div>
        <span className="label">Theme</span>
        <span className="value">{theme}</span>
      </div>
      <div>
        <span className="label">Zoom</span>
        <span className="value">{zoom}</span>
      </div>
    </div>
  )
}
