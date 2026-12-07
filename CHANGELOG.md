## Unreleased

- add option `closeGrace` (ms, default `0`) to stage a close instead of destroying the window immediately
- add `winbox.requestClose()` returning a ticket with `undo()`, `commit()` and a `finished` Promise (`"restored"`, `"closed"`, `"vetoed"`)
- staged windows leave the live stack, focus chain and minimized bar while keeping the same WinBox, DOM, content nodes, input values and listeners; mounted content is returned to its backstore only on a real close
- the close button enters staged closing when `closeGrace > 0`; direct `close(force)` and the synchronous `onclose` veto contract are unchanged

## v0.2.7

- support option "overflow" to allow the window moving outside the viewports border
- add static function `WinBox.stack()` which returns an Array containing every window instance ordered by focus history
- support drag move from maximized state
- automatically focus previous focused window on minimize window

## v0.2.5

- support custom toolbar icon
- support custom toolbar controls
- support custom toolbar height
- support custom window index
- support window autosize
- support new callbacks
- improve drag pointer calculation when outside the viewport
- improve toolbar template
- improve window states
- improve performance

#### Migrations:

- the classname `wb-icon` was renamed to `wb-control`
- instead the new window heading toolbar icon was named as `wb-icon`
