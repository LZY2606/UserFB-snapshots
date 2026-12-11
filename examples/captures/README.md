Stub -> client byte streams in the form gdbserver, OpenOCD and QEMU put on the
wire (run-length encoded replies, `}`-escaped binary `qXfer`/`vFile` data,
`%Stop` notifications), one session per file. GDB itself accepts every packet
in these files.

- `x86_64-gdbserver.rsp`, `arm-openocd.rsp`: a short session each.
- `qemu-bulk-read.rsp`: large memory and file reads.

Replay them with `cargo run --release --example replay`.
