import React, { CSSProperties, useEffect, useRef, useState } from 'react'
import Panzoom from '../../src/panzoom.js'
import { PanzoomObject, ZoomToRegionResult } from '../../src/types.js'
import Code from '../Code.js'
import Demo from '../Demo.js'

const code = (
  <Code>{`\
const panzoom = Panzoom(elem, { animate: true })
// Regions are in the content's own, untransformed coordinates
panzoom.zoomToRegion({ x: 120, y: 80, width: 260, height: 200 }, {
  padding: 24,
  animate: true
})
// The result reports what is actually visible
const { scale, visibleRegion, clipped, reason } = result
// Cancel a running framing at any time
result.cancel()`}</Code>
)

const CONTENT_WIDTH = 900
const CONTENT_HEIGHT = 640

const REGIONS = [
  { label: 'Head', x: 250, y: 60, width: 220, height: 180 },
  { label: 'Stripes', x: 330, y: 250, width: 260, height: 240 },
  { label: 'Tail', x: 700, y: 220, width: 180, height: 220 },
  { label: 'Whole drawing', x: 0, y: 0, width: CONTENT_WIDTH, height: CONTENT_HEIGHT }
]

const stageStyle: CSSProperties = {
  position: 'relative',
  overflow: 'hidden',
  background: '#0a2a33',
  display: 'flex',
  alignItems: 'center',
  justifyContent: 'center'
}

const sidebarStyle: CSSProperties = {
  flex: '0 0 auto',
  transition: 'width 240ms ease',
  overflow: 'hidden',
  background: '#dd3333',
  color: 'white',
  display: 'flex',
  alignItems: 'center',
  justifyContent: 'center',
  fontWeight: 600
}

export default function ZoomToRegion() {
  const stageRow = useRef<HTMLDivElement>(null)
  const elem = useRef<HTMLDivElement>(null)
  const panzoomRef = useRef<PanzoomObject>(null)
  let panzoom = panzoomRef.current

  const [sidebarOpen, setSidebarOpen] = useState(true)
  const [parentScale, setParentScale] = useState(1)
  const [padding, setPadding] = useState(16)
  const [result, setResult] = useState<ZoomToRegionResult>(null)
  const [lastLabel, setLastLabel] = useState('')

  useEffect(() => {
    panzoom = panzoomRef.current = Panzoom(elem.current, { animate: true, minScale: 0.2 })
    return () => panzoom.destroy()
  }, [])

  function frame(region: (typeof REGIONS)[number]) {
    if (!panzoom) {
      return
    }
    const next = panzoom.zoomToRegion(region, { padding, animate: true, duration: 700 })
    setResult(next)
    setLastLabel(region.label)
    console.log('zoomToRegion result', {
      scale: next.scale,
      visibleRegion: next.visibleRegion,
      clipped: next.clipped,
      reason: next.reason
    })
  }

  function frameAheadOfResize() {
    if (!panzoom) {
      return
    }
    const next = panzoom.zoomToRegion(REGIONS[1], { padding, animate: true, duration: 1400 })
    setResult(next)
    setLastLabel(REGIONS[1].label + ' (sidebar toggles mid-animation)')
    // Let the animation start, then resize the container under it.
    setTimeout(() => setSidebarOpen((open) => !open), 500)
  }

  return (
    <Demo
      code={code}
      subtitle="The region is expressed in the drawing's own coordinates. Padding and limits are measured in what the user sees, even when the parent has CSS scale, borders, or padding, and when the sidebar changes the container's width while an animation is running."
      title="Framing a region of a drawing"
    >
      <div className="buttons">
        {REGIONS.map((region) => (
          <button key={region.label} onClick={() => frame(region)}>
            {region.label}
          </button>
        ))}
        <button onClick={frameAheadOfResize}>Frame while sidebar moves</button>
        <button
          onClick={() => {
            if (panzoom) {
              panzoom.reset()
              setResult(null)
              setLastLabel('')
            }
          }}
        >
          Reset
        </button>
      </div>
      <div className="buttons">
        <label>
          Padding
          <input
            max="80"
            min="0"
            style={{ marginLeft: 8, width: 120 }}
            type="range"
            value={padding}
            onChange={(event) => setPadding(event.target.valueAsNumber)}
          />
        </label>
        <label>
          Parent CSS scale: {parentScale.toFixed(2)}
          <input
            max="1.5"
            min="0.5"
            step="0.25"
            style={{ marginLeft: 8, width: 120 }}
            type="range"
            value={parentScale}
            onChange={(event) => setParentScale(event.target.valueAsNumber)}
          />
        </label>
        <button onClick={() => setSidebarOpen((open) => !open)}>
          {sidebarOpen ? 'Close sidebar' : 'Open sidebar'}
        </button>
      </div>
      <div
        ref={stageRow}
        style={{
          display: 'flex',
          flexDirection: 'row',
          overflow: 'hidden',
          // Ancestor CSS scale: the Panzoom element's client rect is
          // scaled even though its layout size is unchanged.
          transform: `scale(${parentScale})`,
          transformOrigin: '0 0',
          width: `${100 / parentScale}%`,
          height: 480 / parentScale
        }}
      >
        <div style={{ ...sidebarStyle, width: sidebarOpen ? 190 : 0 }}>
          {sidebarOpen ? 'Filters' : ''}
        </div>
        <div
          className="panzoom-parent"
          style={{
            ...stageStyle,
            flex: '1 1 auto',
            margin: 0,
            padding: 24,
            border: '12px solid #000'
          }}
        >
          <div
            ref={elem}
            className="panzoom"
            style={{ width: CONTENT_WIDTH, height: CONTENT_HEIGHT, flex: '0 0 auto' }}
          >
            <img
              alt="Drawing"
              src="awesome_tiger.svg"
              style={{ display: 'block', width: '100%', height: '100%' }}
            />
          </div>
        </div>
      </div>
      <p style={{ padding: '12px 20px', margin: 0, background: '#111', color: '#baffc1' }}>
        {result ? (
          <>
            <strong>{lastLabel}</strong> — scale {result.scale.toFixed(3)}; visible content region (
            {Math.round(result.visibleRegion.x)}, {Math.round(result.visibleRegion.y)},{' '}
            {Math.round(result.visibleRegion.width)}, {Math.round(result.visibleRegion.height)});
            {result.clipped ? ` clipped (${result.clipReasons.join(', ')})` : ' fully visible'}
          </>
        ) : (
          'Pick a region to frame it.'
        )}
      </p>
    </Demo>
  )
}
