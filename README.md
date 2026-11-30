This is a self-contained Nintendo DSP codec working slice of vgmstream.

The upstream C decoder, DSP metadata reader, and their local header closure are preserved byte for byte. The complete player, optional codec libraries and plugin builds are outside this slice. `src/meta/ngc_dsp_std.c` supplies the production DSP container layout reference; the baseline compiles and calls `decode_ngc_dsp` directly through its genuine `STREAMFILE` callback interface.

Run `bash task_support/run.sh baseline` with a C99 compiler and bash. The task runner will call the new encoder/trainer production modules, tests and example once they have been added. No optional vgmstream dependencies, device or network are required.
