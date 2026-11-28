# Legacy arm64e THREADED fixup chains

Some older arm64e images describe their pointers through the
`BIND_OPCODE_THREADED` opcodes carried in an `LC_DYLD_INFO_ONLY` bind stream,
without an `LC_DYLD_CHAINED_FIXUPS` load command. go-macho parses these chains
read-only: it only interprets file bytes. It never loads a dependent dylib,
executes the image, or computes or verifies pointer authentication (PAC).

## Bind opcodes

The threaded opcodes share the `0xD0` major opcode; the sub-opcode occupies
the byte's low nibble:

| Byte                | Sub-opcode                                   |
| ------------------- | -------------------------------------------- |
| `0xD0` + ULEB128    | `THREADED_SET_BIND_ORDINAL_TABLE_SIZE_ULEB`  |
| `0xD1`              | `THREADED_APPLY`                             |

Before `THREADED_APPLY`, ordinary bind opcodes fill an ordinal table. Each
table entry is a **template** carrying only the symbol name, dylib ordinal,
symbol flags and addend. It deliberately carries no location: the segment,
section, virtual address and file offset of every resulting record come from
the slot reached during each `THREADED_APPLY`. The same table can be applied
from several segments, and applying it does not mutate the templates.

## Slot encoding

Each chain slot is an 8-byte little-endian word. The chain walk always
advances by `next * 8` bytes, where `next` is an 11-bit unsigned count, so
plain and authenticated slots interleave without changing the stride. A
`next` of zero ends the chain.

### Bit fields

| Bits      | Field         | Type/unit                                                                 |
| --------- | ------------- | ------------------------------------------------------------------------- |
| `63`      | auth          | 1 bit; `1` selects the authenticated encoding                             |
| `62`      | bind          | 1 bit; `0` = rebase, `1` = bind                                           |
| `61..51`  | next          | 11-bit unsigned; chain delta in 8-byte slots                              |
| `49..48`  | key           | 2 bits; PAC key selector (`0` IA, `1` IB, `2` DA, `3` DB), auth slots only |
| `48`      | addrDiv       | 1 bit; address-diversity flag, auth slots only                            |
| `47..32`  | diversity     | 16-bit raw discriminator, auth slots only                                 |

### Plain rebase (bind=0, auth=0)

The target uses the legacy arm64e target encoding: the low 43 bits hold the
target's low 43 bits and an 8-bit field at bits `50..43` holds target bits
`63..56`. The decoded value is a preferred virtual address (the high-8/low-43
reassembly). go-macho reports it without applying any slide.

### Authenticated rebase (bind=0, auth=1)

The low 32 bits are an unsigned offset relative to the image base
(`__TEXT` base address). The target is therefore `imageBase + uint32(target)`.
`diversity`, `addrDiv` and `key` describe the authentication source; nothing
is authenticated.

### Plain bind (bind=1, auth=0)

- Bits `15..0`: 16-bit ordinal selecting the ordinal-table template.
- Bits `50..32`: a **signed 19-bit** addend, sign-extended and added to the
  template addend: `resultAddend = templateAddend + slotAddend`.

### Authenticated bind (bind=1, auth=1)

- Bits `15..0`: 16-bit ordinal selecting the ordinal-table template.
- Bits `47..32`: diversity; bit `48` addrDiv; bits `49..48` key.
- There is no inline addend: only the template addend is used.

## Record fields

Both `types.Rebase` and `types.Bind` gain a nullable
`*types.ThreadedPointerInfo`. It is non-nil only for slots produced by a
threaded chain; classic dyld-info records leave it nil and never fabricate
authentication fields.

```go
type ThreadedPointerInfo struct {
    Target           uint64 // rebase: decoded target VM address; bind: 0
    Ordinal          uint64 // bind: ordinal-table index; rebase: 0
    Authenticated    bool   // auth bit (63)
    Key              uint8  // PAC key 0..3, meaningful only when Authenticated
    Diversity        uint16 // raw 16-bit discriminator (bits 47..32)
    AddressDiversity bool   // address-diversity bit (48), auth slots only
}
```

- `Target` is used for rebases; `Ordinal` is used for binds as the ordinal
  table index.
- `Authenticated`, `Key`, `Diversity` and `AddressDiversity` record the
  authentication **source** as encoded. For a plain (non-authenticated) record
  `Authenticated` is false and the key/diversity fields stay at their zero
  values rather than inventing PAC metadata.
- `Rebase.Value` and `Bind.Value` always keep the original raw slot word.

### Location fields

For threaded records the location is the applied slot, not the template:

- `Rebase.Start` / `Bind.Start`: VM address of the containing segment.
- `Rebase.Offset` / `Bind.SegOffset`: offset in bytes within that segment.
  The slot VM address is `Start + Offset` (or `Start + SegOffset`).
- `Bind.SegStart` / `Bind.Offset()`: segment file offset and absolute file
  offset of the slot.
- `Segment` / `Section`: names resolved from the applied slot.

## Reading pointers and metadata

- `GetRebaseInfo`, `GetBindInfo` and `GetSlidPointerAtAddress` may be called in
  any order; the streams are parsed once, cached, and repeated reads never add
  entries.
- Reading a rebase slot by address returns its decoded target. A self bind
  (`BIND_SPECIAL_DYLIB_SELF`) resolves through the image's own symbols, while an
  external bind keeps its raw slot value.
- `GetBindName` keeps its legacy behavior for dyld-info streams: it is queried
  with the slot's virtual address.
- Objective-C category name and class fields are resolved from their source
  slots, so an encoded chain word is never mistaken for a class address or a
  bind slot. An external `_OBJC_CLASS_$_Host` bind surfaces as class name
  `Host` while the local category name still reads normally.
- Pointers not registered in any chain are read as ordinary values.

## Error handling

A truncated chain (a slot that cannot be read inside its segment), an
out-of-range bind ordinal, an unknown segment, or a malformed opcode all return
an error rather than silently stopping or returning a partial walk.
