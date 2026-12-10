package frame

import (
	"bufio"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"fmt"
	"hash"
	"io"

	"github.com/bluenviron/gomavlib/v4/pkg/dialect"
	"github.com/bluenviron/gomavlib/v4/pkg/message"
	"github.com/bluenviron/gomavlib/v4/pkg/x25"
)

const (
	bufferSize = 512 // frames cannot go beyond len(header) + 255 + len(check) + len(sig)
)

func hasEmptyBytes(buf []byte) bool {
	return len(buf) > 1 && buf[len(buf)-1] == 0x00
}

// ReadError is the error returned in case of non-fatal parsing errors.
type ReadError struct {
	str string
}

func (e ReadError) Error() string {
	return e.str
}

func newError(format string, args ...any) ReadError {
	return ReadError{
		str: fmt.Sprintf(format, args...),
	}
}

// header lengths needed to compute the length of a frame.
const (
	v1HeaderLen = 2
	v2HeaderLen = 3
)

// frameLen returns the total length of the frame that starts at the beginning
// of buf. buf must contain v1HeaderLen or v2HeaderLen bytes, depending on the
// magic byte. The second return value is false when the header cannot describe
// a valid frame (for instance because of an unknown incompatibility flag).
func frameLen(buf []byte) (int, bool) {
	switch buf[0] {
	case V1MagicByte:
		return 8 + int(buf[1]), true

	case V2MagicByte:
		incompatibilityFlag := buf[2]
		if incompatibilityFlag != 0 && incompatibilityFlag != V2FlagSigned {
			return 0, false
		}

		n := 12 + int(buf[1])
		if incompatibilityFlag&V2FlagSigned != 0 {
			n += 13
		}
		return n, true
	}

	return 0, false
}

func v1Checksum(seq, systemID, componentID byte, msgID uint32, payload []byte, crcExtra byte) uint16 {
	var h x25.X25
	h.Reset()

	var b [1]byte
	b[0] = byte(len(payload))
	h.Write(b[:])
	b[0] = seq
	h.Write(b[:])
	b[0] = systemID
	h.Write(b[:])
	b[0] = componentID
	h.Write(b[:])
	b[0] = byte(msgID)
	h.Write(b[:])
	h.Write(payload)
	b[0] = crcExtra
	h.Write(b[:])

	return h.Sum16()
}

func v2Checksum(incompatibilityFlag, compatibilityFlag, seq, systemID, componentID byte,
	msgID uint32, payload []byte, crcExtra byte,
) uint16 {
	var h x25.X25
	h.Reset()

	var b [3]byte
	b[0] = byte(len(payload))
	h.Write(b[:1])
	b[0] = incompatibilityFlag
	h.Write(b[:1])
	b[0] = compatibilityFlag
	h.Write(b[:1])
	b[0] = seq
	h.Write(b[:1])
	b[0] = systemID
	h.Write(b[:1])
	b[0] = componentID
	h.Write(b[:1])
	uint24Encode(b[:], msgID)
	h.Write(b[:])
	h.Write(payload)
	b[0] = crcExtra
	h.Write(b[:1])

	return h.Sum16()
}

// frameStatus describes the result of the analysis of a frame candidate.
type frameStatus int

const (
	// the candidate is not a verifiable frame; the next byte is skipped and
	// the search starts again.
	frameInvalid frameStatus = iota

	// the candidate is a verified frame and can be decoded.
	frameValid

	// the candidate is a structurally valid frame that must be discarded with
	// a specific error (for instance, a frame with an old signature).
	frameRejected
)

// Reader is a Frame reader.
type Reader struct {
	// underlying byte reader.
	BufByteReader *bufio.Reader

	// (optional) dialect which contains the messages that will be read.
	// If not provided, messages are decoded into the MessageRaw struct.
	DialectRW *dialect.ReadWriter

	// (optional) secret key used to validate incoming frames.
	// Non-signed frames are discarded. This feature requires v2 frames.
	InKey *V2Key

	//
	// private
	//

	curReadSignatureTime uint64

	// when true, each call parses a single, self-contained packet and never
	// resynchronizes across packet boundaries. It is used by datagram
	// endpoints, where the transport already delimits frames.
	datagram bool

	// reusable hasher and output buffer used to validate signatures without
	// allocating memory for every frame.
	hash    hash.Hash
	hashSum []byte

	// reusable buffer used to re-encode messages whose checksum must be
	// recomputed.
	encodeBuf []byte

	// reusable raw message passed to the decoder, in order to avoid an
	// allocation for every frame.
	rawMessage message.MessageRaw
}

// Initialize initializes a Reader.
func (r *Reader) Initialize() error {
	if r.BufByteReader == nil {
		return fmt.Errorf("BufByteReader not provided")
	}

	if r.InKey != nil {
		r.hash = sha256.New()
		r.hashSum = make([]byte, 0, sha256.Size)
	}

	if r.encodeBuf == nil {
		r.encodeBuf = make([]byte, bufferSize)
	}

	return nil
}

// v2Signature returns the signature of the frame bytes in buf, which must
// contain the whole frame up to (and including) the timestamp.
func (r *Reader) v2Signature(buf []byte) V2Signature {
	r.hash.Reset()
	r.hash.Write(r.InKey[:])
	r.hash.Write(buf)

	var sig V2Signature
	copy(sig[:], r.hash.Sum(r.hashSum)[:len(sig)])
	return sig
}

// unknownCandidateOK reports whether a candidate frame whose message is not in
// the dialect (and whose checksum therefore cannot be verified) can be trusted.
//
// A candidate that contains a whole checksum-valid frame is not a real frame:
// it is a truncated frame whose declared length swallowed the following frame.
// Such a candidate is always rejected.
//
// While resynchronizing after a damaged region, the candidate must also be
// immediately followed by another frame or by the end of the stream, so that
// garbage found inside a damaged region is not mistaken for a frame.
func (r *Reader) unknownCandidateOK(buf []byte, resync bool) bool {
	// without a dialect, no frame can be verified: frames are delimited by
	// their declared length only, as in the original implementation.
	if r.DialectRW == nil {
		return true
	}

	if hasNestedFrame(r.DialectRW, buf) {
		return false
	}

	if !resync {
		return true
	}

	next, err := r.BufByteReader.Peek(len(buf) + 1)
	if err != nil {
		// the end of the stream acts as a valid boundary.
		return err == io.EOF
	}

	return next[len(buf)] == V1MagicByte || next[len(buf)] == V2MagicByte
}

// hasNestedFrame reports whether buf contains, after its first byte, a whole
// frame whose checksum can be verified.
func hasNestedFrame(dialectRW *dialect.ReadWriter, buf []byte) bool {
	for i := 1; i < len(buf); i++ {
		if buf[i] != V1MagicByte && buf[i] != V2MagicByte {
			continue
		}

		if i+v2HeaderLen > len(buf) {
			continue
		}

		totalLen, ok := frameLen(buf[i:])
		if !ok || i+totalLen > len(buf) {
			continue
		}

		frame := buf[i : i+totalLen]

		var msgID uint32
		if frame[0] == V1MagicByte {
			msgID = uint32(frame[5])
		} else {
			msgID = uint24Decode(frame[7:])
		}

		if mp := dialectRW.GetMessage(msgID); mp != nil && frameChecksumValid(frame, mp) {
			return true
		}
	}

	return false
}

// frameChecksumValid verifies the checksum of a structurally complete frame.
func frameChecksumValid(buf []byte, mp *message.ReadWriter) bool {
	msgLen := int(buf[1])

	switch buf[0] {
	case V1MagicByte:
		return v1Checksum(buf[2], buf[3], buf[4], uint32(buf[5]),
			buf[6:6+msgLen:6+msgLen], mp.CRCExtra()) == binary.LittleEndian.Uint16(buf[6+msgLen:])

	case V2MagicByte:
		return v2Checksum(buf[2], buf[3], buf[4], buf[5], buf[6], uint24Decode(buf[7:]),
			buf[10:10+msgLen:10+msgLen], mp.CRCExtra()) == binary.LittleEndian.Uint16(buf[10+msgLen:])
	}

	return false
}

// analyze classifies a complete frame candidate contained in buf. resync is
// true when the candidate was preceded by discarded bytes.
func (r *Reader) analyze(buf []byte, resync bool) (frameStatus, ReadError) {
	switch buf[0] {
	case V1MagicByte:
		msgLen := int(buf[1])
		msgID := uint32(buf[5])
		payload := buf[6 : 6+msgLen : 6+msgLen]
		checksum := binary.LittleEndian.Uint16(buf[6+msgLen:])

		var mp *message.ReadWriter
		if r.DialectRW != nil {
			mp = r.DialectRW.GetMessage(msgID)
		}

		checksumValid := mp != nil &&
			v1Checksum(buf[2], buf[3], buf[4], msgID, payload, mp.CRCExtra()) == checksum

		if r.InKey != nil {
			// signed frames are required, hence V1 frames are not accepted.
			// Only discard the whole candidate when its checksum proves that
			// it is complete and well-formed, in order to avoid swallowing the
			// frames that follow a damaged stream.
			if checksumValid {
				return frameRejected, newError("signature required but packet is not v2")
			}
			return frameInvalid, ReadError{}
		}

		if mp != nil {
			if !checksumValid {
				return frameInvalid, ReadError{}
			}
			return frameValid, ReadError{}
		}

		// the message is not in the dialect: the checksum cannot be verified.
		// Use the surrounding stream as evidence, otherwise a damaged header
		// could swallow valid frames.
		if !r.unknownCandidateOK(buf, resync) {
			return frameInvalid, ReadError{}
		}
		return frameValid, ReadError{}

	case V2MagicByte:
		msgLen := int(buf[1])
		incompatibilityFlag := buf[2]
		msgID := uint24Decode(buf[7:])
		payload := buf[10 : 10+msgLen : 10+msgLen]
		checksum := binary.LittleEndian.Uint16(buf[10+msgLen:])

		var mp *message.ReadWriter
		if r.DialectRW != nil {
			mp = r.DialectRW.GetMessage(msgID)
		}

		checksumValid := mp != nil &&
			v2Checksum(incompatibilityFlag, buf[3], buf[4], buf[5], buf[6], msgID, payload, mp.CRCExtra()) == checksum

		if r.InKey != nil {
			if incompatibilityFlag&V2FlagSigned == 0 {
				if checksumValid {
					return frameRejected, newError("signature not present")
				}
				return frameInvalid, ReadError{}
			}

			signatureOffset := 12 + msgLen
			sig := r.v2Signature(buf[:signatureOffset+7])
			if subtle.ConstantTimeCompare(sig[:], buf[signatureOffset+7:signatureOffset+13]) != 1 {
				// the signature does not match: the frame is damaged (or the
				// key is wrong), hence its declared length cannot be trusted.
				return frameInvalid, ReadError{}
			}

			// the signature is valid, therefore the frame is complete.
			timestamp := uint48Decode(buf[signatureOffset+1:])

			// in UDP, packet order is not guaranteed. Therefore, we accept
			// frames with a timestamp within 10 seconds with respect to the
			// previous
			if r.curReadSignatureTime > 0 &&
				timestamp < (r.curReadSignatureTime-(10*100000)) {
				return frameRejected, newError("signature timestamp is too old")
			}

			// note: curReadSignatureTime is updated only after the frame has
			// been decoded, in order to keep this method free of side effects.

			if mp != nil && !checksumValid {
				return frameRejected, r.checksumError(buf, msgLen, msgID)
			}

			return frameValid, ReadError{}
		}

		if mp != nil {
			if !checksumValid {
				return frameInvalid, ReadError{}
			}
			return frameValid, ReadError{}
		}

		if !r.unknownCandidateOK(buf, resync) {
			return frameInvalid, ReadError{}
		}
		return frameValid, ReadError{}
	}

	return frameInvalid, ReadError{}
}

func (r *Reader) checksumError(buf []byte, msgLen int, msgID uint32) ReadError {
	mp := r.DialectRW.GetMessage(msgID)
	payload := buf[10 : 10+msgLen : 10+msgLen]

	return newError("wrong checksum, expected %.4x, got %.4x, message id is %d",
		v2Checksum(buf[2], buf[3], buf[4], buf[5], buf[6], msgID, payload, mp.CRCExtra()),
		binary.LittleEndian.Uint16(buf[10+msgLen:]), msgID)
}

func cloneBytes(buf []byte) []byte {
	if len(buf) == 0 {
		return nil
	}

	out := make([]byte, len(buf))
	copy(out, buf)
	return out
}

// decodeV1 decodes a V1 frame contained in buf, which must be a valid frame.
func (r *Reader) decodeV1(buf []byte) (Frame, error) {
	msgLen := int(buf[1])
	msgID := uint32(buf[5])
	payload := buf[6 : 6+msgLen : 6+msgLen]

	f := &V1Frame{
		SequenceNumber: buf[2],
		SystemID:       buf[3],
		ComponentID:    buf[4],
		Checksum:       binary.LittleEndian.Uint16(buf[6+msgLen:]),
	}

	if r.DialectRW != nil {
		if mp := r.DialectRW.GetMessage(msgID); mp != nil {
			r.rawMessage = message.MessageRaw{ID: msgID, Payload: payload}
			msg, err := mp.Read(&r.rawMessage, false)
			if err != nil {
				return nil, newError("unable to decode message: %s", err.Error())
			}

			// some libraries generate non-standard messages, in particular
			// messages with junk after string termination.
			// The specification says that we must support these messages (and we are)
			// but there might be troubles when re-encoding them, since checksum is different.
			// re-compute the checksum.
			if mp.HasStringFields() {
				raw2 := mp.WriteTo(msg, false, r.encodeBuf)
				f.Checksum = v1Checksum(f.SequenceNumber, f.SystemID, f.ComponentID,
					msgID, raw2, mp.CRCExtra())
			}

			f.Message = msg
			return f, nil
		}
	}

	f.Message = &message.MessageRaw{
		ID:      msgID,
		Payload: cloneBytes(payload),
	}

	return f, nil
}

// decodeV2 decodes a V2 frame contained in buf, which must be a valid frame.
func (r *Reader) decodeV2(buf []byte) (Frame, error) {
	msgLen := int(buf[1])
	msgID := uint24Decode(buf[7:])
	payload := buf[10 : 10+msgLen : 10+msgLen]

	f := &V2Frame{
		IncompatibilityFlag: buf[2],
		CompatibilityFlag:   buf[3],
		SequenceNumber:      buf[4],
		SystemID:            buf[5],
		ComponentID:         buf[6],
		Checksum:            binary.LittleEndian.Uint16(buf[10+msgLen:]),
	}

	// the signature is always decoded when present, even when it is not
	// validated (i.e. when InKey is nil), so that the frame can be re-encoded.
	if f.IsSigned() {
		signatureOffset := 12 + msgLen
		f.SignatureLinkID = buf[signatureOffset]
		f.SignatureTimestamp = uint48Decode(buf[signatureOffset+1:])
		f.Signature = new(V2Signature)
		copy(f.Signature[:], buf[signatureOffset+7:signatureOffset+13])

		if r.InKey != nil {
			// the frame has been validated, hence its timestamp can now be used
			// as the reference for the following frames.
			if f.SignatureTimestamp > r.curReadSignatureTime {
				r.curReadSignatureTime = f.SignatureTimestamp
			}
		}
	}

	if r.DialectRW != nil {
		if mp := r.DialectRW.GetMessage(msgID); mp != nil {
			r.rawMessage = message.MessageRaw{ID: msgID, Payload: payload}
			msg, err := mp.Read(&r.rawMessage, true)
			if err != nil {
				return nil, newError("unable to decode message: %s", err.Error())
			}

			// some libraries generate non-standard messages, in particular:
			// - messages with junk after string termination
			// - v2 messages with trailing empty bytes
			// The specification says that we must support these messages (and we are)
			// but there might be troubles when re-encoding them, since checksum is different.
			// re-compute the checksum.
			if mp.HasStringFields() || hasEmptyBytes(payload) {
				raw2 := mp.WriteTo(msg, true, r.encodeBuf)
				f.Checksum = v2Checksum(f.IncompatibilityFlag, f.CompatibilityFlag,
					f.SequenceNumber, f.SystemID, f.ComponentID,
					msgID, raw2, mp.CRCExtra())
			}

			f.Message = msg
			return f, nil
		}
	}

	f.Message = &message.MessageRaw{
		ID:      msgID,
		Payload: cloneBytes(payload),
	}

	return f, nil
}

// Read reads a Frame from the reader.
// It must not be called by multiple routines in parallel.
func (r *Reader) Read() (Frame, error) {
	if r.datagram {
		return r.readDatagram()
	}

	// number of bytes discarded since the last frame returned. When a frame
	// is found after a damaged region, a single ReadError is reported and the
	// frame is left in the buffer, so that it is returned by the next call.
	skipped := 0

	for {
		magic, err := r.BufByteReader.Peek(1)
		if err != nil {
			if skipped > 0 && err == io.EOF {
				return nil, newError("skipped %d bytes", skipped)
			}
			return nil, err
		}

		// Peek may move the contents of the internal buffer, hence the magic
		// byte must be extracted before any further call to the reader.
		magicByte := magic[0]

		var headerLen int
		switch magicByte {
		case V1MagicByte:
			headerLen = v1HeaderLen
		case V2MagicByte:
			headerLen = v2HeaderLen
		default:
			r.BufByteReader.Discard(1) //nolint:errcheck
			skipped++
			continue
		}

		header, err := r.BufByteReader.Peek(headerLen)
		if err != nil {
			if err == io.EOF {
				return nil, r.truncatedError()
			}
			return nil, err
		}

		totalLen, ok := frameLen(header)
		if !ok {
			r.BufByteReader.Discard(1) //nolint:errcheck
			skipped++
			continue
		}

		frameBuf, err := r.BufByteReader.Peek(totalLen)
		if err != nil {
			if err == io.EOF || err == bufio.ErrBufferFull {
				// a frame longer than the internal buffer cannot exist.
				return nil, r.truncatedError()
			}
			return nil, err
		}

		status, frameErr := r.analyze(frameBuf, skipped > 0)

		switch status {
		case frameInvalid:
			r.BufByteReader.Discard(1) //nolint:errcheck
			skipped++
			continue

		case frameRejected:
			if skipped > 0 {
				// report the damaged region first; the frame is reported by
				// the next call.
				return nil, newError("skipped %d bytes", skipped)
			}
			r.BufByteReader.Discard(totalLen) //nolint:errcheck
			return nil, frameErr

		default: // frameValid
			if skipped > 0 {
				return nil, newError("skipped %d bytes", skipped)
			}

			// analyze may call Peek with different lengths (which can move the
			// internal buffer and invalidate previously returned slices), hence
			// the frame bytes are acquired again before decoding.
			frameBuf, err = r.BufByteReader.Peek(totalLen)
			if err != nil {
				return nil, err
			}

			var f Frame
			switch magicByte {
			case V1MagicByte:
				f, err = r.decodeV1(frameBuf)
			case V2MagicByte:
				f, err = r.decodeV2(frameBuf)
			}
			if err != nil {
				r.BufByteReader.Discard(totalLen) //nolint:errcheck
				return nil, err
			}

			r.BufByteReader.Discard(totalLen) //nolint:errcheck
			return f, nil
		}
	}
}

// truncatedError returns the error reported when the stream ends in the middle
// of a frame.
func (r *Reader) truncatedError() error {
	r.BufByteReader.Discard(r.BufByteReader.Buffered()) //nolint:errcheck
	return newError("truncated frame")
}

// readDatagram parses a single frame from a datagram, without resynchronizing
// across packet boundaries. It preserves the behavior of the original parser,
// which is required by datagram endpoints.
func (r *Reader) readDatagram() (Frame, error) {
	magicByte, err := r.BufByteReader.ReadByte()
	if err != nil {
		return nil, err
	}

	var f Frame

	switch magicByte {
	case V1MagicByte:
		f = &V1Frame{}

	case V2MagicByte:
		f = &V2Frame{}

	default:
		return nil, newError("invalid magic byte: %x", magicByte)
	}

	err = f.unmarshal(r.BufByteReader)
	if err != nil {
		return nil, newError("%s", err.Error())
	}

	if r.InKey != nil {
		ff, ok := f.(*V2Frame)
		if !ok {
			return nil, newError("signature required but packet is not v2")
		}

		if ff.Signature == nil {
			return nil, newError("signature not present")
		}

		if sig := ff.GenerateSignature(r.InKey); subtle.ConstantTimeCompare(sig[:], ff.Signature[:]) != 1 {
			return nil, newError("wrong signature")
		}

		// in UDP, packet order is not guaranteed. Therefore, we accept frames
		// with a timestamp within 10 seconds with respect to the previous
		if r.curReadSignatureTime > 0 &&
			ff.SignatureTimestamp < (r.curReadSignatureTime-(10*100000)) {
			return nil, newError("signature timestamp is too old")
		}

		if ff.SignatureTimestamp > r.curReadSignatureTime {
			r.curReadSignatureTime = ff.SignatureTimestamp
		}
	}

	// decode message if in dialect and validate checksum
	if r.DialectRW != nil {
		if mp := r.DialectRW.GetMessage(f.GetMessage().GetID()); mp != nil {
			if sum := f.GenerateChecksum(mp.CRCExtra()); sum != f.GetChecksum() {
				return nil, newError("wrong checksum, expected %.4x, got %.4x, message id is %d",
					sum, f.GetChecksum(), f.GetMessage().GetID())
			}

			_, isV2 := f.(*V2Frame)
			rawMessage := f.GetMessage().(*message.MessageRaw)

			var msg message.Message
			msg, err = mp.Read(rawMessage, isV2)
			if err != nil {
				return nil, newError("unable to decode message: %s", err.Error())
			}

			// some libraries generate non-standard messages, in particular:
			// - messages with junk after string termination
			// - v2 messages with trailing empty bytes
			// The specification says that we must support these messages (and we are)
			// but there might be troubles when re-encoding them, since checksum is different.
			// re-compute the checksum.
			if mp.HasStringFields() || (isV2 && hasEmptyBytes(rawMessage.Payload)) {
				raw2 := mp.Write(msg, isV2)
				switch ff := f.(type) {
				case *V1Frame:
					ff.Message = raw2
					ff.Checksum = ff.GenerateChecksum(mp.CRCExtra())
				case *V2Frame:
					ff.Message = raw2
					ff.Checksum = ff.GenerateChecksum(mp.CRCExtra())
				}
			}

			switch ff := f.(type) {
			case *V1Frame:
				ff.Message = msg
			case *V2Frame:
				ff.Message = msg
			}
		}
	}

	return f, nil
}
