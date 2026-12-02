libass [![Coverity scan build status](https://scan.coverity.com/projects/3531/badge.svg)](https://scan.coverity.com/projects/3531) [![Build status](https://github.com/libass/libass/actions/workflows/ghci.yml/badge.svg?branch=master&event=push)](https://github.com/libass/libass/actions/workflows/ghci.yml?query=branch%3Amaster+event%3Apush)
======
libass is a portable subtitle renderer for the ASS/SSA (Advanced Substation Alpha/Substation Alpha) subtitle format. It is mostly compatible with VSFilter.

Get it
======
See [GitHub releases](https://github.com/libass/libass/releases) for the latest release 0.17.5 (released 2026-06-24).
See the [changelog](https://github.com/libass/libass/blob/master/Changelog) for a detailed list of changes.

Source code is available from our [GitHub repository](https://github.com/libass/libass).

Contact
=======
Please use the [issue tracker](https://github.com/libass/libass/issues?state=open) to report bugs or feature requests.

We have an IRC channel, too. Talk to us on [irc.libera.chat/#libass](https://web.libera.chat/#libass). Note that we cannot be online all the time and we cannot answer IRC questions if you leave the channel. Even if you do not get an immediate response, keep your IRC client open, and we will eventually get back to you.

Building
========

libass offers two build systems to choose from: Autotools and Meson.

Autotools is preferred for development since it integrates with our testing
infrastructure and is feature-complete on all platforms supported by Autotools.  
If you are packaging libass for distribution, Autotools is recommended;
when packaging for Windows Meson should work equally well.

Meson lacks integration with testing infrastructure, but works otherwise well on
Windows. It is suited for static-only builds on any platform well supported by
Meson and as a Meson subproject.
Notably, Meson supports MSVC and generation of VS project files.

Macro defines
-------------

Unless developing libass there’s usually no need to manually define macros
and there are no stability guarantees for these manual defines.

- `DEBUG_LEVEL=0..3`
  - `0` use the default set of asserts; implied if macro is not defined at all
  - `1` enable additional asserts that may mildly impact performance
  - `2` enable additional asserts that may seriously impact performance
  - `3` additionally assert assumptions usually pledged to the compiler for optimization purposes

Information about the ASS format:
=================================
- [ASS format overview](https://github.com/libass/libass/wiki/ASS-File-Format-Guide)
- [ASS override tags (Aegisub manual)](http://docs.aegisub.org/latest/ASS_Tags/)
- [VSFilter source code (Guliverkli2)](http://sourceforge.net/p/guliverkli2/code/HEAD/tree/src/subtitles/)

Other ASS/SSA implementations:
==============================
- VSFilter:
  - [xy-VSFilter/XySubFilter](https://github.com/Cyberbeing/xy-VSFilter/)
    - [pfmod](https://github.com/pinterf/xy-VSFilter/)
  - VSFilter in [MPC-HC](https://github.com/clsid2/mpc-hc/tree/develop/src/filters/transform/VSFilter/)
  - [VSFilterMod](https://code.google.com/archive/p/vsfiltermod/) with custom format extensions (defunct, subsumed by forks)
    - [sorayuki fork](https://github.com/sorayuki/VSFilterMod/) with some bugfixes (defunct)
    - various forks focussing on internal use
  - [Threaded VSFilter](https://code.google.com/p/threaded-vsfilter/) (defunct)
  - VSFilter in [Guliverkli2](http://sourceforge.net/projects/guliverkli2/) (defunct, subsumed by all of the above)
  - VSFilter in [guliverkli](http://sourceforge.net/projects/guliverkli/) (defunct, forked as Guliverkli2)
- [ffdshow](http://ffdshow-tryout.sourceforge.net/) (defunct)
- [Perian](https://github.com/MaddTheSane/perian) (defunct)
- [asa](https://web.archive.org/web/20110906033709/http://asa.diac24.net/) (defunct)
- [libjass](https://github.com/Arnavion/libjass) (defunct)
- [ASS.js](https://github.com/weizhenye/ASS)

Contextual line wrapping with `{\zbr}`
======================================

libass provides an opt-in, globally optimized line-breaking mode for
dialogue events that contain the complete standalone override tag
`{\zbr}` (an invisible, zero-width *optional breakpoint*).  The feature is
disabled by default on every renderer and is enabled per renderer with

```c
void ass_set_contextual_wrap_enabled(ASS_Renderer *renderer, int enabled);
```

(`enabled` non-zero turns it on; the setting is independent per
`ASS_Renderer` and takes effect on the next `ass_render_frame` call.
Toggling it invalidates the per-event collision layout cache; switching
back to 0 restores the traditional output pixel-for-pixel for events that
used the new path.)

When enabled and an event contains a canonical `{\zbr}` block, the new
planner takes over that event's automatic wrapping.  Events without the
tag, and all events while the switch is off, use the original parsing,
shaping, greedy wrapping and rendering path unchanged; `{\zbr}` is then
just an unknown transparent tag.

Rules implemented by `libass/ass_context_wrap.c`:

- Explicit `\N` (and, under `WrapStyle=2`, `\n`) are hard segment
  boundaries that can never be crossed.
- Within each hard segment the legal break candidates are the `{\zbr}`
  markers and maximal runs of ASCII spaces (`U+0020`).  A selected space
  run is removed from both line ends; an unselected space run stays part
  of the line with its normal advance and shaping context.  A `{\zbr}`
  marker that is not selected has no effect: both sides stay in one
  continuous shaping context.  Markers at segment edges, repeated markers
  at the same position and space runs touching a segment edge do not
  create empty lines.
- Before choosing breaks, the whole hard segment is shaped once (markers
  are not characters) to determine HarfBuzz clusters.  A `{\zbr}` marker
  that falls inside an unbroken shaping cluster (a combining-mark cluster,
  a ligature/Arabic joining cluster, ...) is removed from the candidate
  table and can never split that cluster.
- Every legal candidate line is shaped **independently** as its own
  bidirectional paragraph with the line's own logical content, font
  fallback and the style/override values evaluated for the real frame
  time (including `\t` font-size/color animations).  Boundary-external
  characters do not participate in joining, GSUB/GPOS, kerning or the
  line advance; widths are the actual 26.6 fixed-point HarfBuzz advances
  (with the per-glyph letter spacing used by the normal layout), not
  prefix sums of a whole-segment shape.  Each distinct candidate interval
  is shaped at most once per event layout.
- The available width `W` is the event's existing margin/frame
  computation, quantized to 1/64 pixel (`floor(64*w + 0.5)`).  A line is
  feasible when its measured advance `L` satisfies `L <= W`.  An
  over-wide interval is allowed to occupy a line by itself only when it
  is a single indivisible cell between two adjacent legal boundaries;
  over-wide combinations of multiple cells are rejected.  Every line
  advances the logical position.
- Segmentations are compared by the lexicographic tuple
  `(number of lines, sum over all lines of (W-L)^2 including the last
  line and negative overflows, lexicographic order of the logical
  breakpoint sequence)`, using checked wide integer arithmetic.  The
  selected lines' own independently shaped `GlyphInfo` chains are then
  fed through the existing glyph retrieval, whitespace trimming,
  measurement, bidi reorder, alignment, collision, clipping, caching and
  pixel output pipeline.  No temporary track or `ass_render_frame`
  scoring call is created; candidate glyph buffers have explicit
  ownership and are released before the event finishes (only the
  selected chains survive into `TextInfo` and are freed by the normal
  shaper cleanup).

Supported scope and automatic fallback to the legacy path (the event is
rendered exactly as before, with `{\zbr}` transparent):

- more than 256 decoded logical characters (including whitespace,
  excluding override text), or more than 64 internal break candidates
  before cluster filtering;
- explicit Unicode embedding/isolate control characters
  (`U+202A`–`U+202E`, `U+2066`–`U+2069`);
- vector drawings (`\p`), karaoke effects (`\k`/`\kf`/`\ko`),
  Banner/Scroll effects and vertical (`@`) fonts;
- blank/empty hard segments (consecutive or edge `\N`), non-finite
  geometry, shaping failures or cost/allocation overflow.

The bundled certification suite is `tests/context_wrap.c` (registered
with `task_support/check.h` as the `context_shapes`, `global_breaks` and
`render_lifetime` groups): it decodes inputs independently, enumerates
every legal segmentation with its own HarfBuzz/FreeType line shaping,
cross-checks candidate widths and the global choice, and verifies real
pictures plus reverse-frame, two-renderer, toggle and narrow/wide
re-layout lifetime behavior.  `examples/context_wrap_preview.c` renders
`task_support/context_fixture.ass` through the switch and writes a
320×180 P5 PGM coverage map.  The task harness
`task_support/run.sh target` links the production objects, runs the
public API consumer, the preview/check programs and the test suite.

Packaging status
================

[![Packaging status](https://repology.org/badge/vertical-allrepos/libass.svg?columns=3&header=libass&exclude_unsupported=1)](https://repology.org/project/libass/versions)
