# L-SMASH CENC passthrough for fragmented MP4

This tree adds a small, self-contained **CENC (ISO/IEC 23001-7 "Common
Encryption") passthrough** layer to the L-SMASH fragmented-MP4 muxing
chain.  It lets an application that already holds encrypted (protected)
media samples together with their auxiliary information wrap them directly
into a playable ISO-BMFF/CENC single-file fragmented MP4 — without ever
writing the protected data as ordinary `avc1`/`mp4a` sample entries.

The implementation **does not** perform encryption or decryption, license
requests, key rotation, constant-IV signalling or CBCS pattern encryption.
The caller supplies the ciphertext and the per-sample IV/subsample records;
the library only encapsulates them.  All pre-existing plain-text usage
(`lsmash_append_sample()`, the multi-track append / pool / flush / fragment
output chain) is unchanged.

## Added / changed files

| File | Purpose |
| --- | --- |
| `core/cenc.h` | Public API: `lsmash_cenc_subsample_t`, `lsmash_cenc_sample_info_t`, `lsmash_set_cenc_protection()`, `lsmash_append_cenc_sample()`. Includes `lsmash.h`. |
| `core/cenc.c` | Production implementation: per-root CENC state, validation/copying of auxiliary data, `encv`/`enca` + `sinf/frma/schm/schi/tenc` initialization boxes, and `senc`/`saiz`/`saio` per protected track fragment with offset/address integration. |
| `core/box.h` | Adds a private `void *cenc_private` field to `struct lsmash_root_tag`. |
| `core/box.c` | Destroys the CENC state from `lsmash_destroy_root()`. |
| `core/isom.c` | Hooks `lsmash_append_sample()` to reject plain writes into protected descriptions and in-fragment description switches, and to mark descriptions as having accepted samples. |
| `core/fragment.c` | Calls the CENC hooks while finishing the initialization movie and each movie fragment, before the `moof` is written. |
| `configure` | Adds `core/cenc.c` to `SRC_CORE`, so `make lib` builds it into `liblsmash.a`. |
| `tests/cenc_fragment.c` | Independent four-group assertion suite (`protection`, `association`, `offsets`, `lifecycle`) registered through `task_cases`/`task_case_count` and `TASK_CHECK`. It has no `main()`; `task_support/driver.c` provides it. |
| `task_support/run.sh` | `bash task_support/run.sh baseline` builds and runs the plain two-track baseline; `bash task_support/run.sh target` rebuilds the library and the new header/source, runs the fixed public-API consumer (`task_support/api_consumer.c`), the four-group suite and the plain baseline. |

## Building

The normal L-SMASH build picks the new source up automatically:

```sh
./configure
make lib
```

The task harness performs a clean out-of-tree build and additionally
compiles `core/cenc.c` standalone with the public header force-included and
links the API consumer and the test driver against it:

```sh
bash task_support/run.sh baseline   # plain two-track fragmented output
bash task_support/run.sh target      # CENC consumer + four test groups + baseline
```

`run.sh target` expects every group to finish with
`GROUP <name> cases=... checks=... COMPLETE` and finally
`TARGET_COMPLETE cases=9`.

## Usage

```c
#include "lsmash.h"
#include "core/cenc.h"

/* 1. Create the root, a seekless ISO6 fragmented file and two tracks with
 *    ordinary avc1/mp4a sample entries exactly as before. */
lsmash_root_t *root = lsmash_create_root();
lsmash_file_parameters_t p;
/* ... fill p (WRITE|BOX|FRAGMENTED|INITIALIZATION|MEDIA, major_brand=iso6,
 *     opaque/write sink, ...) and lsmash_set_file(root, &p); ... */

uint32_t video = lsmash_create_track(root, ISOM_MEDIA_HANDLER_TYPE_VIDEO_TRACK);
/* ... track/media parameters and the avc1 summary + lsmash_add_sample_entry()
 *     return entry index 1 (plain) and, if needed, index 2 (protected) ... */
int v_plain = cfc_add_avc1(root, video);   /* ordinary avc1 entry */
int v_cenc  = cfc_add_avc1(root, video);   /* second avc1 entry to protect */

uint8_t kid[16] = { /* the CENC default_KID for this track */ };

/* 2. Mark the avc1/mp4a description protected.  Allowed only before the
 *    initialization segment (moov) has been output and before the entry has
 *    accepted any sample.  Repeating the same KID is idempotent; a different
 *    KID or a non-avc1/mp4a mode returns a negative LSMASH_ERR_* value. */
if (lsmash_set_cenc_protection(root, video, (uint32_t)v_cenc, kid) < 0)
    return -1;

/* 3. Output the initialization segment / open the first movie fragment.
 *    The protected entry is written as 'encv' (or 'enca' for audio) with
 *    the original codec configuration preserved and a sinf box containing
 *    frma (original format), schm ('cenc', version 0x00010000) and
 *    schi/tenc (version 0, IsProtected=1, Per_Sample_IV_Size=8, KID). */
lsmash_create_fragment_movie(root);

/* 4. Append protected samples.  Zero subsamples means the whole sample is
 *    protected; otherwise the sum of (clear_bytes + encrypted_bytes) over
 *    the subsamples must equal the sample length.  Each encoded auxiliary
 *    record must fit one saiz byte (<= 255). */
lsmash_sample_t *s = lsmash_create_sample(sample_len);
memcpy(s->data, ciphertext, sample_len);   /* already-encrypted bytes */
s->index = (uint32_t)v_cenc;
s->dts = dts; s->cts = cts;
s->prop.ra_flags = ISOM_SAMPLE_RANDOM_ACCESS_FLAG_SYNC;

lsmash_cenc_subsample_t subs[] = { { 4, sample_len - 4 } }; /* clear/encrypted */
lsmash_cenc_sample_info_t info;
memset(&info, 0, sizeof(info));
memcpy(info.iv, iv8, 8);                    /* 8-byte per-sample IV */
info.subsample_count = 1;
info.subsamples = subs;

if (lsmash_append_cenc_sample(root, video, s, &info) < 0)
{
    /* On failure the sample is NOT taken over; the caller still owns s. */
    lsmash_delete_sample(s);
    return -1;
}
/* On success ownership follows lsmash_append_sample(): the library frees s.
 * info, the subsample array and the KID are copied, so the caller may
 * overwrite or release them immediately. */

/* 5. Flush and continue the existing multi-track/fragment chain.  Every
 *    non-empty protected traf receives senc/saiz/saio in track decode order
 *    across all its truns; protected trafs use default-base-is-moof and the
 *    trun/tfhd addressing is adjusted for the inserted auxiliary box size
 *    (the explicit-base output path is handled as well). */
lsmash_flush_pooled_samples(root, video, last_duration);
/* ... more fragments via lsmash_create_fragment_movie(root) ... */
lsmash_finish_movie(root, NULL);
lsmash_destroy_root(root);
```

## Semantics enforced by the library

* Each track may have plain (`avc1`/`mp4a`) and protected (`encv`/`enca`)
  descriptions, but every non-empty `traf` uses exactly one description.
  Switching description inside an open fragment is rejected **before** the
  sample is taken over.
* Plain `lsmash_append_sample()` cannot write an auxiliary-less sample into
  a protected description; `lsmash_append_cenc_sample()` cannot attach
  auxiliary data to a plain description.
* Invalid parameters, IV/subsample length mismatch, an over-long auxiliary
  record or a policy violation return a negative value without taking
  ownership of the sample and without modifying the pool, timeline,
  auxiliary queue or output bytes.
* Auxiliary state is per fragment: records are consumed when the `moof` is
  finished and never accumulate across fragments; half-finished state is
  released by `lsmash_destroy_root()`.
* The added `senc`/`saiz`/`saio` sizes are included in the `moof` size and
  in the trun/tfhd address arithmetic, so cross-track interleaving, multiple
  runs, consecutive fragments and sparse tracks remain address-correct.
  `saio` has one entry pointing at the first IV of `senc`, offset relative
  to the start of the enclosing `moof`; version 0/1 is selected by range so
  offsets are never truncated.

## Validation

`tests/cenc_fragment.c` independently parses the emitted bytes (it does not
use the library's own reader) and checks, with real assertions across four
groups:

* **protection** — `encv`/`enca`, `sinf/frma/schm/schi/tenc` fields and
  distinct KIDs, preserved AVC/AAC configuration, set policy and rejection;
* **association** — every `senc` record belongs to the correct sample in
  decode order across all truns, IVs/sub-sample ranges, `saiz` sizes and
  `senc` flags, DTS/CTS/duration and sample flags, plus the original
  ciphertext at the `trun`-addressed location;
* **offsets** — every `saio` target equals `senc+16`, every `trun` target
  resolves to the paired `mdat` payload for ISO6 default-base-is-moof,
  explicit-base (`isom` brand) and seekable indexed (`mfra/tfra`) outputs;
* **lifecycle** — rejection followed by legal continuation, caller-side
  rewrite of IV/subsample/KID buffers, repeated/empty flushes, destruction
  of a half-finished fragment and description switching across fragments
  together with the plain baseline path.

## Ownership and license

This contribution is part of L-SMASH and is distributed under the same
ISC license as the rest of the project (see `LICENSE` and the copyright
notices in the source files).  L-SMASH is copyright the L-SMASH project
authors (Yusuke Nakamura and contributors).  The CENC module in
`core/cenc.c`/`core/cenc.h` and the test in `tests/cenc_fragment.c` are
new code added for this task and are provided "AS IS", without warranty;
the application remains responsible for the keys, encryption and DRM
policy that this passthrough layer deliberately does not implement.
