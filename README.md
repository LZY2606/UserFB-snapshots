This workspace exports nestegg's production demuxer, public header and original indexing tests. The added in-memory WebM fixture builds two tracks, four cue-addressed clusters, and TOC-described Opus packet payloads. No entropy decoder is present; successful container parsing does not prove decoded PCM validity.

`bash task_support/run.sh baseline` compiles the original demuxer, runs the upstream indexing tests and asserts track metadata, the actual single-track seek point, lace bytes, BlockDuration and DiscardPadding.

`bash task_support/run.sh target` also compiles and runs the new Opus repacketization tests once implemented. No installation or online dependency is needed.
