# TSM - Terminal Emulator State Machine

![Build Status](https://github.com/aetf/libtsm/actions/workflows/meson.yml/badge.svg?branch=main)

TSM is a state machine for DEC VT100-VT520 compatible terminal emulators. It
tries to support all common standards while keeping compatibility to existing
emulators like xterm, gnome-terminal, konsole, ...

This is a personal modified version.
Upstream development has restarted from this fork at [official repository](https://github.com/kmscon/libtsm)
Please submit new issues and PR there.

## Added feature
+ More color palettes:
    * soft-black
    * [base16](https://github.com/chriskempson/base16-default-schemes){-light,-dark}
    * solarized{,-black,-white}
    * custom: set via API
+ Support underline/italic rendering (with [a patched version of kmscon](https://github.com/Aetf/kmscon))
+ Support 24-bit true color
+ Support Ctrl + Arrow keys
+ Support custom title using OSC
+ Glyph-following ("tracking") selections, see below
+ Bug fixes:
    * [Response to 'CSI c' contains random bytes][91335]
    * [Fix invalid cpr values](https://github.com/Aetf/libtsm/pull/2)

[91335]: https://bugs.freedesktop.org/show_bug.cgi?id=91335

## Selection modes

Screen selections support two models. The default coordinate model is
unchanged: `tsm_screen_selection_start()` and `tsm_screen_selection_target()`
mark the continuous rectangle between two physical screen positions, and
ICH/DCH edits or scrolling move the two endpoints as coordinates. Copying
keeps its historical format, including blank columns.

The optional tracking mode is enabled with:

```c
tsm_screen_selection_set_tracking(con, true);   /* default is false */
```

In tracking mode a selection remembers the *glyphs* that were actually
written when the selection was made, not the screen coordinates:

+ ICH/DCH edits, whole-line insert/delete and scrolling move the highlight
  and the copy eligibility together with the surviving glyphs, including
  lines that have moved into the scrollback history.
+ Newly inserted blank columns and glyphs written later never join the
  selection automatically; overwriting or erasing a glyph removes it. With
  `ABCDE`, selecting `BCD`, inserting two columns before `C` and writing
  `xy` into the gap still copies `BCD`; overwriting `C` leaves `BD`; a new
  drag from `B` to the end then selects `BxyZ`.
+ Only written cells are selectable. An unwritten cell is excluded, while a
  genuinely written `U+0020` space is a selectable glyph.
+ A press on the continuation cell of a double-width glyph selects the whole
  glyph, whose two display cells are always highlighted, moved and destroyed
  together. ICH/DCH still move the requested number of *physical columns*;
  an edit that would split or clip a wide glyph invalidates that glyph and
  turns both of its cells into ordinary unwritten cells instead. These
  wide-glyph integrity rules also apply with tracking disabled.
+ `start` on an unwritten cell clears the selection and swallows later
  `target` calls until the next valid `start`; if the original start glyph is
  later deleted or trimmed by the scrollback capacity, the next `target`
  starts a fresh selection at its own cell.
+ Copying joins the surviving members of each physical row (skipping
  unselected gaps), separates rows with a single LF in oldest-to-newest
  history order, emits no trailing LF, wide placeholder or NUL, and returns
  the UTF-8 byte count. An empty selection returns 0 and a free-able empty
  string.

`tsm_screen_selection_word()` keeps its existing word boundaries and is
converted into the same glyph membership. `tsm_screen_selection_reset()`
clears all members and drag anchors, and reading a selection with
`tsm_screen_selection_copy()` never changes the selection state. Switching
the tracking mode on or off clears the selection and anchors (repeating the
active mode is a no-op); entering or leaving the alternate screen also
clears the selection while the tracking mode itself stays enabled. Window
resizes keep clipping without any line reflow, and glyphs or memberships cut
by a narrower width stay invalidated when the window is widened again.

A runnable, PTY-free demonstration lives in
`examples/tracking_selection.c`; the deterministic checks are in
`test/tracking_selection.c` and run through `bash task_support/run.sh target`.

## Build
```bash
meson setup build
cd build
meson compile
meson install
```

### Build options
Options may be supplied when configuring meson:
```bash
meson -Dtests=true -Dextra_debug=true -Dgtktsm=true
```
The following options are available:

|Name | Description | Default |
|:---:|:---|:---:|
| tests | Whether build the test suite | ON |
| extra_debug | Whether to enable several non-standard debug options | OFF |
| gtktsm | Whether to build the gtktsm example. This is linux-only as it uses epoll and friends. Therefore is disabled by default. | OFF |

## Dependencies
### Required
- [meson](https://mesonbuild.com) >= 3.5
### Optional
- `xkbcommon-keysyms.h` from xkbcommon (Optional. Will use private copy if not found.)
## Test suite
- [check](https://libcheck.github.io/check/) >= 0.9.10 (For the test suite)
## Gtktsm
- gtk3
- cairo
- pango
- xkbcommon
