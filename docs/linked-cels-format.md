# Linked cels — file format and behavior

This document describes the **linked cel** feature added to Piskel. A linked
cel is one mutable pixel canvas shared by several time slots (`Frame` instances)
of the **same layer**. Drawing in any member updates the shared backing
`Uint32Array` immediately; there is no image copying or timed synchronization.

Groups are strictly scoped to a layer:

- slots of different layers never share a group, even at the same time index;
- frames are never grouped because their pixels happen to be identical;
- a plain duplicate (`duplicateFrameAt`, the tile duplicate button, or
  `LayerUtils.clone` for a whole layer) always produces independent pixels;
- `duplicateLinkedFrameAt(index)` inserts a new slot after `index` in every
  layer and links each layer's new slot to that layer's cel at `index`;
- `unlinkCurrentCel()` detaches only the current layer / current slot into a
  private copy; calling it on an independent slot is a no-op with no history
  record.

At runtime a group is a `pskl.model.LinkGroup` (`{id, pixels: Uint32Array,
version}`). Every member `Frame` points its `frame.pixels` at the group buffer
and `frame.linkGroup` at the group. `Frame.getHash()` includes the shared group
version for linked frames, so `CachedFrameProcessor` cache keys change for
every member after any mutation (`setPixel`, `setPixels`, `clear`, pen
replay/strokes).

## `.piskel` JSON format (`Serializer` / `Deserializer`)

The outer file is the existing JSON envelope (`modelVersion: 2`,
`piskel.layers` is an array of **JSON strings**, one per layer). Each layer
JSON object gains an optional field:

```json
{
  "name": "Ink",
  "opacity": 1,
  "frameCount": 3,
  "chunks": [ ... existing spritesheet PNG chunks ... ],
  "linkedCels": [[0, 1], [2, 3]]
}
```

`linkedCels` is an array of groups; each group is an array of **ascending frame
indices** within that layer that share one cel. Only groups with at least two
members are written. Order of groups is the order of their first member.

On load (`Deserializer`), frames are decoded from the existing spritesheet PNG
chunks exactly as before (PNG pixel meaning is unchanged), then
`Layer.applyLinkedCels(linkedCels)` creates one fresh `LinkGroup` per entry and
makes the listed frames share the first member's decoded pixel buffer.

Compatibility:

- files without `linkedCels` (all older `.piskel` files, including
  `modelVersion` 1/0 handled by the backward deserializers) load with every
  slot independent;
- two independent frames that contain identical images stay independent after
  a round trip (`linkedCels` only contains explicit membership);
- every load builds new frames and new groups, so a loaded document never
  shares pixel buffers with the document it was loaded from or with another
  load of the same file.

## In-memory ArrayBuffer format (`ArrayBufferSerializer` / `ArrayBufferDeserializer`)

This compact binary format is used by `HistoryService` snapshots (and is also
supported standalone). The legacy layout (model/descriptor/layer metadata and
per-layer base64 PNG spritesheet regions) is unchanged and parsed with the
original positional arithmetic. A **link trailer** is appended after all
legacy layer regions, at the `Uint16` word cursor reached after parsing the
last layer. All integers are little-endian `Uint16` words:

| Word | Value |
| --- | --- |
| 0 | magic low `0x4E4C` (bytes `4C 4E` = `"LN"`) |
| 1 | magic high `0x434B` (bytes `4B 43` = `"KC"`) |
| 2 | trailer version (`1`) |
| 3 | number of linked layers `L` |
| per linked layer | layer index |
| | number of groups `G` |
| per group | member count `M` (`>= 2`) |
| | `M` ascending frame indices |

The serializer always emits the trailer (with `L = 0` when there are no
groups), so a new buffer always starts the trailer with the `"LNKC"` marker at
the computed offset. The deserializer validates magic/version and bounds while
parsing; if the marker is absent (a legacy ArrayBuffer produced by the original
serializer, or a buffer with the trailer truncated), it returns `null` and all
slots are restored as independent cels.

History snapshots taken at the automatic 50-state boundary therefore carry
linkage through the binary trailer; ordinary undo/redo replays the recorded
`duplicateLinkedFrameAt` / `unlinkCurrentCel` controller actions (and the
original per-stroke `SimplePen.replay` records) on top of the restored
snapshot, so pixels, groups and selection are all restored together.

## History

- Linked duplicate and a valid unlink each publish exactly one
  `PISKEL_SAVE_STATE` `REPLAY` action through `PublicPiskelController`; the
  captured replay re-invokes the raw `PiskelController` method with the
  original arguments (unlink replays against the selection recorded before the
  action).
- Drawing keeps the existing stroke records (`SimplePen.releaseToolAt` ->
  `{scope: SimplePen, replay: {pixels, color}}`); replay calls
  `Frame.setPixel` on the resolved slot, which writes the shared group buffer.
- `unlinkCurrentCel()` on an independent slot publishes nothing.

## UI entry points

In the frame list (right-hand film strip, `FramesListController`), each frame
tile shows hover actions:

- the existing **duplicate** button (bottom-right) creates an independent copy;
- the new **linked-duplicate** button (bottom-center, chain icon, tooltip
  *"Linked duplicate: insert a slot sharing this cel"*) calls
  `PublicPiskelController.duplicateLinkedFrameAt(tileIndex)`;
- tiles that belong to a linked group get a blue-tinted border and a
  always-visible **unlink** button (top-center, broken-chain icon, tooltip
  *"Unlink this cel: make this slot an independent copy"*) which selects that
  tile's slot and calls `unlinkCurrentCel()`.

The layers panel duplicate-layer action keeps working and now clones the
layer's internal link groups into a separate layer. Saving/loading `.piskel`
files, the pen and all other tools are unchanged.
