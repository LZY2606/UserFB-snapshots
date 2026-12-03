Opus timing/framing reference: RFC 6716 sections 3.1 and 3.2, https://www.rfc-editor.org/rfc/rfc6716.html#section-3 .

TOC upper five bits select configuration. Configurations 0..11 repeat 10/20/40/60 ms; 12..15 alternate 10/20 ms; 16..31 repeat 2.5/5/10/20 ms. The low two bits select one frame, two equal-size frames, two variable-size frames, or a following frame-count byte. Duration is per channel at 48 kHz; padding has no duration. Packet duration cannot exceed 120 ms.

For a variable frame length, an initial byte below 252 is the length; otherwise add four times the following byte. Code 3's count byte has VBR and padding flags plus a six-bit frame count. Padding length bytes contribute 254 for each continuation byte 255, then the final byte's value. Frame payloads follow the lengths; packet padding is at the tail. Zero-length frame bodies are permitted. No entropy decoder is included.

Matroska mapping: https://www.matroska.org/technical/codec_specs.html#A_OPUS . CodecDelay is a timestamp offset; do not subtract OpusHead pre-skip again. BlockGroup DiscardPadding applies to the complete laced group.
