# rtmp
golang rtmp lib



## pubsub

`pubsub.PubSub` fans one live publisher (`SetPub`) out to many subscribers.

- `AddSub(close, w)` is the original entry point: it writes the backlogged GOP
  as fast as possible and keeps forwarding new packets. Its behavior is
  unchanged.
- `AddSubTimed(close, w, opts)` is the media-time playback entry point used for
  local replay of a cached live stream. It paces H264 (and optional AAC)
  packets against a clock, restarts at a key frame when playback falls behind,
  and gives every subscriber its own cursor and anchor.

### Timed playback

`PlaybackOptions.MaxLag` must be strictly positive; an invalid value is
returned as an error before any packet is written. `Clock` is optional — pass
`nil` to use the real wall clock, or implement `PlaybackClock` /
`PlaybackTimer` to drive time in memory (for example in tests).

```go
package main

import (
    "log"
    "time"

    "github.com/notedit/rtmp/av"
    "github.com/notedit/rtmp/pubsub"
)

func replay(ps *pubsub.PubSub, w av.PacketWriter, close <-chan bool) {
    err := ps.AddSubTimed(close, w, pubsub.PlaybackOptions{
        // A packet scheduled more than 2s in the past is dropped; playback
        // resumes from the newest key frame not already handed to this client.
        MaxLag: 2 * time.Second,
        Clock:  nil, // real wall clock; implement pubsub.PlaybackClock to fake it
    })
    if err != nil {
        // nil when close fires; otherwise the writer's error, returned as-is.
        log.Printf("timed subscription ended: %v", err)
    }
}
```

Behavior summary:

- The first video packet of a stream is a key frame emitted at `Time == 0`;
  its DTS and the current `Clock.Now()` establish the playback anchor, and
  later audio/video are scheduled from their DTS deltas. `CTime` and payloads
  are preserved.
- Metadata and H264/AAC sequence headers are written immediately in front of
  the media they belong to (same `Time`, no extra wait). A publisher change
  re-sends them even when the bytes are identical.
- When the next packet is more than `MaxLag` behind schedule, the stale stretch
  is skipped and playback restarts on the newest unhanded key frame; if there
  is none yet, it waits for the next key frame instead of replaying an old GOP.
- Waits use the clock's timer and the publisher notification channel: no
  polling, no real `sleep`, and the publishing lock is never held while
  waiting. Closing `close` stops the subscription immediately.
- The cache owns its bytes, so a publisher that reuses its buffers or a writer
  that mutates a received slice cannot corrupt the cache or another
  subscriber.

## Thanks 
 - [joy5](https://github.com/nareix/joy5)  
