# Test vectors for spectral report regression

These are legal MPEG-1 Layer-3 conformance bitstreams from the
[minimp3](https://github.com/lieff/minimp3) `vectors/` collection
(https://raw.githubusercontent.com/lieff/minimp3/master/vectors/), which are
the ISO/IEC 11172-3 / 13818-3 Layer-3 conformance vectors. The minimp3
project and its vectors are released under **CC0 1.0** (see
https://github.com/lieff/minimp3/blob/master/LICENSE). They are used here
as untrusted test data: only the repository's own decoder parses them.

| File | Source | Frames | Content exercised |
| --- | --- | --- | --- |
| `spectral_joint_mixed.mp3` | `l3-he_mode.bit` | 128 (MPEG-1, 44.1 kHz) | Channel-mode switching; 19 frames are stereo-source **mixed blocks** in joint-stereo mode (intensity stereo). Used for the joint-stereo + mixed-block indexing and left/right known-value checks. |
| `spectral_joint_mixed.reference.pcm` | `l3-he_mode.pcm` | 262656 native-channel int16 samples | minimp3 reference output (mono frames 1 channel, stereo/joint/dual frames 2). The spectral reader's PCM matches it with max absolute difference 28 LSB. |
| `spectral_mixed_windows.mp3` | `l3-si_block.bit` | 64 (MPEG-1, 44.1 kHz, single channel) | Side-information block-type vector; frames 21/22/24 contain **mixed blocks** whose three short windows carry strongly separated real energies (the transient moves between windows). Used for the three-window known-value checks and mono-duplication checks. |
| `spectral_mixed_windows.reference.pcm` | `l3-si_block.pcm` | 73728 native-channel int16 samples | minimp3 reference output (mono). The spectral reader's PCM matches it with max absolute difference 1 LSB. |

The embedded golden energy constants in `../spectral_report_test.go` were
produced by `../task_support/spectralcheck` using its own hardcoded scalefactor
tables and post-reorder index mapping, independently of the implementation's
band-energy code.
