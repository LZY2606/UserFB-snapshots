RTMP module
-----------

This module implements Real Time Messaging Protocol (RTMP) [1].




Functional overview:
-------------------

```
RTMP Specification v1.0 .......... YES
RTMP with TCP transport .......... YES

RTMPS (RTMP over TLS) ............ NO
RTMPE (RTMP over Adobe Encryption) NO
RTMPT (RTMP over HTTP) ........... NO
RTMFP (RTMP over UDP) ............ NO

Transport:
Client ........................... YES
Server ........................... YES
IPv4 ............................. YES
IPv6 ............................. YES
DNS Resolving A/AAAA ............. YES

RTMP Components:
RTMP Handshake ................... YES
RTMP Header encoding and decoding. YES
RTMP Chunking .................... YES
RTMP Dechunking .................. YES
AMF0 (Action Message Format) ..... YES
AMF3 (Action Message Format) ..... NO
Send and receive audio/video ..... YES
Regular and extended timestamp ... YES
Multiple streams ................. YES
```




TODO:
----

- [x] improve AMF encoding API
- [x] implement AMF transaction matching
- [x] add support for Data Message
- [x] add support for AMF Strict Array (type 10)
- [ ] add support for TLS encryption
- [x] add support for extended timestamp




Protocol stack:
--------------

    .-------.  .-------.  .-------.
    |  AMF  |  | Audio |  | Video |
    '-------'  '-------'  '-------'
        |          |          |
        +----------+----------'
                   |
               .-------.
               |  RTMP |
               '-------'
                   |
                   |
               .-------.
               |  TCP  |
               '-------'




Message Sequence:
----------------


```
Client                                      Server

|----------------- TCP Connect -------------->|
|                                             |
|                                             |
|                                             |
|<-------------- 3-way Handshake ------------>|
|                                             |
|                                             |
|                                             |
|----------- Command Message(connect) ------->| chunkid=3, streamid=0, tid=1
|                                             |
|<------- Window Acknowledgement Size --------| chunkid=2, streamid=0
|                                             |
|<----------- Set Peer Bandwidth -------------| chunkid=2, streamid=0
|                                             |
|-------- Window Acknowledgement Size ------->|
|                                             |
|<------ User Control Message(StreamBegin) ---| chunkid=2, streamid=0
|                                             |
|<------------ Command Message ---------------| chunkid=3, streamid=0, tid=1
|        (_result- connect response)          |
```


Interop:
-------

- Wowza Streaming Engine 4.7.1
- Youtube service
- FFmpeg's RTMP module



Sender flow control:
--------------------

The sender keeps three per-connection positions:

- effective window (`flow.window`),
- cumulative send position (`flow.sent`),
- cumulative acknowledgement position (`flow.acked`).

`flow.sent` starts at connection establishment and includes the handshake
and every RTMP header and payload byte successfully handed to TCP. Bytes
only queued inside the RTMP layer are not counted until they are emitted.
The state is per connection and is never shared with, or inherited by,
another `rtmp_conn`.

Set Peer Bandwidth updates the effective window:

- hard (0):    the new window replaces the current window;
- soft (1):    the smaller of the current and the new window wins, and when
               no limit exists yet the new window is taken;
- dynamic (2): handled like hard only while a hard limit is active,
               otherwise ignored.

A zero window, a window at/above 2^31 or an unknown limit type is a
protocol error and leaves the existing state untouched. Window
Acknowledgement Size remains independent: it only decides when this side
sends receive acknowledgements, never releases sender credit, and Set Peer
Bandwidth never changes that receive threshold.

Acknowledgement messages carry a 32 bit value that is expanded to the
current 64 bit send position. Only acknowledgements that move forward
monotonically and never pass the send position release credit; duplicate,
stale and future acknowledgements are ignored.

Media is emitted one chunk at a time. A chunk may be committed while the
unacknowledged count is below the window even if it then crosses it; once
the window is reached the sender stops at the chunk boundary and waits for
an ACK or a larger window. This guarantees that a window smaller than one
chunk cannot deadlock the sender. Protocol control messages (types 1-6)
keep the control chunk stream, are always emitted, may overtake blocked
media and still count towards the send position; AMF commands have no such
priority. On an ACK or a larger window the queue drains immediately,
without retransmitting or skipping bytes, and messages on the same chunk
stream keep their submission order.

`rtmp_send_audio()`, `rtmp_send_video()` and the control/AMF entry points
copy the payload into an owned queue entry before returning, so the caller
may release its buffer as soon as the call succeeds: a zero return means
the message was accepted (possibly still queued for flow credit), not that
all of it reached the wire. Closing the connection releases the queue; a
TCP send failure keeps the existing close semantics.




References:
----------

[1] http://wwwimages.adobe.com/www.adobe.com/content/dam/acom/en/devnet/rtmp/pdf/rtmp_specification_1.0.pdf

[2] https://wwwimages2.adobe.com/content/dam/acom/en/devnet/flv/video_file_format_spec_v10_1.pdf

[3] https://en.wikipedia.org/wiki/Action_Message_Format

[4] https://wwwimages2.adobe.com/content/dam/acom/en/devnet/pdf/amf0-file-format-specification.pdf
