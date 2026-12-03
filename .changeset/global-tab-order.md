---
'focus-trap': minor
---

Add an opt-in `globalTabOrder` mode that lets one focus trap span multiple non-adjacent containers and navigate a single deduplicated candidate sequence in global order: positive `tabindex` nodes first by ascending value, ties resolved by the caller-given container order and then the combined light-DOM/open-ShadowRoot/slot tree order within the container, followed by `tabindex="0"` nodes. Tab, Shift+Tab, custom nav keys, and focus-in re-entry all use the same sequence, which is recomputed on every navigation round so disabled, removed, or re-tabbied buttons are reflected; wrap-around stays within the given containers. Default mode behavior is unchanged, including the error thrown for positive tabindexes in multi-container traps.
