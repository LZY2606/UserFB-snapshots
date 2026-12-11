# rust-bio (trimmed)

Trimmed copy of [rust-bio](https://github.com/rust-bio/rust-bio) (MIT) at commit
`1493d647a97ef454aa54a5d5800b1d6d4ef7586b`, keeping only the alphabet utilities and the
q-gram index that our read seeding step depends on.

    cargo test --release
    cargo run --release --example repeat_seeds
    cargo run --release --example soft_masked
