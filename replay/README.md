Replays archives against the in-tree `tar` crate the way the upload service
reads them. `samples/` holds a few archives taken from the service's reject
queue plus two good ones.

    cd replay
    cargo run --release -- samples/*.tar
    cargo run --release -- --sparse 6000
