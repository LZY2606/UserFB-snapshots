PDMP3
=====

Public domain mp3 decoder

This project is a fork of the mp3 decoder written by Krister Lagerstrom as part of a master's thesis. This version implements a subset op the libmpg123 API which should be a 100% compatible replacement. If it's not that is considered a bug. In theory more libmpg123 compatible functions could be implemented quite easily.

Available functions for the streaming API are:

pdmp3_handle * pdmp3_new(const char *decoder,int *error);
void pdmp3_delete(pdmp3_handle * id);
int pdmp3_open_feed(pdmp3_handle * id);
int pdmp3_feed(pdmp3_handle * id,const unsigned char * in,size_t size);
int pdmp3_read(pdmp3_handle * id,unsigned char * outmemory,size_t outsize,size_t * done);
int pdmp3_decode(pdmp3_handle * id,const unsigned char * in,size_t insize,unsigned char * out,size_t outsize,size_t * done);
int pdmp3_getformat(pdmp3_handle * id,long * rate,int * channels,int * encoding);

Format changes
--------------

Several MPEG-1 Layer III segments with different sample rates or channel
counts can be fed back to back through one handle. The active output format is
the sample rate, the actual channel count and the sample encoding
(`PDMP3_ENC_SIGNED_16`). A change of bitrate, padding, CRC presence or between
stereo and joint stereo is *not* a format change.

`PDMP3_NEW_FORMAT` is the only point at which the output format switches:

* A notice is published only after a complete physical MP3 frame (header,
  side info and main data) is available in the input buffer. A truncated
  frame waits for more input; it does not alter the current format, the
  decoder history, or produce PCM.
* Before a notice is returned, all PCM still buffered in the old format is
  delivered. If a `pdmp3_read` call delivers old PCM, it returns `PDMP3_OK`
  and the notice is reported by a later call.
* `PDMP3_NEW_FORMAT` is always returned with `*done == 0`. Repeated
  `pdmp3_read` calls before confirmation return the same notice again and do
  not decode the new segment.
* Call `pdmp3_getformat` to confirm the notice. It returns the pending rate,
  channel count and encoding and clears the pending event; from then on PCM
  in that format is produced. With no pending event, `pdmp3_getformat` is a
  plain query of the active format. Before a complete first frame exists it
  returns `PDMP3_NEED_MORE` and leaves the output arguments untouched.
* Confirmation resets only that handle's bit reservoir, IMDCT overlap and
  polyphase synthesis history. Same-format consecutive frames keep their
  history, so a segment decodes exactly as if it were decoded on its own.
  Handles are independent; deleting or reopening one does not disturb another.

`pdmp3_read` and `pdmp3_decode` share this barrier. `pdmp3_decode` accepts at
most the remaining input capacity; a zero-length input can be used to drain
buffered output.

Return values:

* `PDMP3_NEED_MORE` - no PCM can be delivered and more input is needed.
* `PDMP3_NO_SPACE` - no pending event and no old PCM, but the output buffer
  cannot hold one complete output sample frame for the current format.
  `*done` is 0 and the handle state is preserved.
* `PDMP3_NEW_FORMAT` - a format event is waiting to be confirmed.
* `PDMP3_OK` - PCM (possibly zero bytes while draining) was handled.

Lengths and sizes are always in bytes. `*done` is the number of bytes written
to the output buffer. PCM is native S16 interleaved samples; one output sample
frame is `channels * sizeof(short)` bytes, and one decoded MPEG-1 Layer III
frame yields 1152 samples per channel.


TODO
----
  * cleanup,
  * switch to bitfields,
  * fix some of the horribly nested logic

>    License: My work is placed in the public domain. You may do whatever you wish with it, including using it for commercial applications.

The thesis and original code are available at:
 * https://sites.google.com/a/kmlager.com/www/projects

From the abstract:

>    Digital compression of audio data is important due to the bandwidth and storage limitations inherent in networks and computers. Algorithms based on perceptual coding are effective and have become feasible with faster computers. The ISO standard 11172-3 MPEG-1 layer III (a.k.a. MP3) is a perceptual codec that is presently very common for compression of CD quality music. An MP3 decoder has a complex structure and is computationally demanding.

>    The purpose of this master's thesis is to present a tutorial on the standard. We have analysed several algorithms suitable for implementing an MP3 decoder, their advantages and disadvantages with respect to speed, memory demands and implementation complexity. We have also designed and implemented a portable reference MP3 decoder in C.

If you are trying to implement an mp3 decoder and found the 11172-3 reference to be vague, the thesis is a a good read.

Some other good references are:
 * http://blog.bjrn.se/2008/10/lets-build-mp3-decoder.html
 * http://www.multiweb.cz/twoinches/mp3inside.htm
 * http://www.mp3-converter.com/mp3codec/
 * http://oreilly.com/catalog/9781565926615
