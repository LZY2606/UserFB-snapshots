// Package osmpbf decodes OpenStreetMap (OSM) PBF files.
// Use this package by creating a NewDecoder and passing it a PBF file.
// Use Start to start decoding process.
// Use Decode to return Node, Way and Relation structs.
package osmpbf // import "github.com/qedus/osmpbf"

import (
	"bytes"
	"compress/zlib"
	"encoding/binary"
	"fmt"
	"io"
	"runtime/debug"
	"sync"
	"time"

	"github.com/qedus/osmpbf/OSMPBF"
	"google.golang.org/protobuf/proto"
)

const (
	maxBlobHeaderSize = 64 * 1024

	initialBlobBufSize = 1 * 1024 * 1024

	// MaxBlobSize is maximum supported blob size.
	MaxBlobSize = 32 * 1024 * 1024

	// maxRawBlobSize bounds the decompressed size of a single Blob payload.
	// It only guards against decompression bombs and bogus size declarations;
	// ordinary OSM PrimitiveBlocks are orders of magnitude smaller.
	maxRawBlobSize = 64 * 1024 * 1024
)

var (
	parseCapabilities = map[string]bool{
		"OsmSchema-V0.6": true,
		"DenseNodes":     true,
	}
)

type BoundingBox struct {
	Left   float64
	Right  float64
	Top    float64
	Bottom float64
}

type Header struct {
	BoundingBox                      *BoundingBox
	RequiredFeatures                 []string
	OptionalFeatures                 []string
	WritingProgram                   string
	Source                           string
	OsmosisReplicationTimestamp      time.Time
	OsmosisReplicationSequenceNumber int64
	OsmosisReplicationBaseUrl        string
}

type Info struct {
	Version   int32
	Uid       int32
	Timestamp time.Time
	Changeset int64
	User      string
	Visible   bool
}

type Node struct {
	ID   int64
	Lat  float64
	Lon  float64
	Tags map[string]string
	Info Info
}

type Way struct {
	ID      int64
	Tags    map[string]string
	NodeIDs []int64
	Info    Info
}

type Relation struct {
	ID      int64
	Tags    map[string]string
	Members []Member
	Info    Info
}

type MemberType int

const (
	NodeType MemberType = iota
	WayType
	RelationType
)

type Member struct {
	ID   int64
	Type MemberType
	Role string
}

type pair struct {
	i interface{}
	e error
}

// A Decoder reads and decodes OpenStreetMap PBF data from an input stream.
type Decoder struct {
	r          io.Reader
	serializer chan pair

	buf *bytes.Buffer

	// store header block
	header *Header
	// synchronize header deserialization
	headerOnce sync.Once
	headerErr  error

	// for data decoders
	inputs  []chan<- pair
	outputs []<-chan pair

	// done is closed once the pipeline has reached a terminal state
	// (clean EOF or the first error). Every decoder-spawned goroutine
	// selects on it while blocked on channel operations so that a failing
	// file never leaves workers or the reader/pump behind.
	done     chan struct{}
	stopOnce sync.Once
	wg       sync.WaitGroup
}

// NewDecoder returns a new decoder that reads from r.
func NewDecoder(r io.Reader) *Decoder {
	d := &Decoder{
		r:          r,
		serializer: make(chan pair, 8000), // typical PrimitiveBlock contains 8k OSM entities
		done:       make(chan struct{}),
	}
	d.SetBufferSize(initialBlobBufSize)
	return d
}

// SetBufferSize sets initial size of decoding buffer. Default value is 1MB, you can set higher value
// (for example, MaxBlobSize) for (probably) faster decoding, or lower value for reduced memory consumption.
// Any value will produce valid results; buffer will grow automatically if required.
func (dec *Decoder) SetBufferSize(n int) {
	dec.buf = bytes.NewBuffer(make([]byte, 0, n))
}

// Header returns file header.
func (dec *Decoder) Header() (*Header, error) {
	// deserialize the file header
	return dec.header, dec.readOSMHeader()
}

// shutdown signals all pipeline goroutines to stop. It is safe to call more
// than once; the pump calls it exactly when the terminal pair is observed.
func (dec *Decoder) shutdown() {
	dec.stopOnce.Do(func() {
		close(dec.done)
	})
}

// Start decoding process using n goroutines.
func (dec *Decoder) Start(n int) error {
	if n < 1 {
		n = 1
	}

	if err := dec.readOSMHeader(); err != nil {
		return err
	}

	// start data decoders
	for i := 0; i < n; i++ {
		input := make(chan pair)
		output := make(chan pair)

		dec.inputs = append(dec.inputs, input)
		dec.outputs = append(dec.outputs, output)

		dec.wg.Add(1)
		go dec.decodeWorker(input, output)
	}

	// start reading OSMData
	dec.wg.Add(1)
	go dec.readBlocks()

	// start collecting decoded results in file order
	dec.wg.Add(1)
	go dec.collectResults()

	return nil
}

// decodeWorker decodes Blobs sent on input and forwards the result on output.
// A panic while parsing an untrusted block is converted into an error so a
// malformed file can never crash the whole process and take other in-flight
// uploads with it.
func (dec *Decoder) decodeWorker(input <-chan pair, output chan<- pair) {
	defer dec.wg.Done()

	dd := new(dataDecoder)
	for {
		select {
		case p, ok := <-input:
			if !ok {
				return
			}

			var result pair
			func() {
				defer func() {
					if rec := recover(); rec != nil {
						result = pair{nil, fmt.Errorf("osmpbf: recovered from malformed PBF block: %v\n%s",
							rec, debug.Stack())}
					}
				}()
				if p.e == nil {
					// send decoded objects or decoding error
					objects, err := dd.Decode(p.i.(*OSMPBF.Blob))
					result = pair{objects, err}
				} else {
					// send input error as is
					result = pair{nil, p.e}
				}
			}()

			select {
			case output <- result:
			case <-dec.done:
				return
			}

		case <-dec.done:
			return
		}
	}
}

// readBlocks is the single reader of the underlying stream. It dispatches
// blocks to workers round-robin and forwards the terminal read error/EOF to
// the next worker in the same rotation used for block dispatch.
func (dec *Decoder) readBlocks() {
	defer dec.wg.Done()

	var inputIndex int
	for {
		input := dec.inputs[inputIndex]
		inputIndex = (inputIndex + 1) % len(dec.inputs)

		blobHeader, blob, err := dec.readFileBlock()
		if err == nil && blobHeader.GetType() != "OSMData" {
			err = fmt.Errorf("unexpected fileblock of type %q", blobHeader.GetType())
		}

		var p pair
		if err == nil {
			p = pair{i: blob}
		} else {
			p = pair{e: err}
		}

		select {
		case input <- p:
		case <-dec.done:
			return
		}

		if err != nil {
			// The terminal pair (clean EOF or a framing error) continues
			// through a worker to the collector, which broadcasts shutdown.
			return
		}
	}
}

// collectResults reads worker outputs in strict round-robin order. Because
// blocks are dispatched in the same rotation, results reach the serializer in
// file order. The first terminal pair is forwarded to the consumer, the
// serializer is closed (so Decode reports io.EOF afterwards) and the whole
// pipeline is torn down.
func (dec *Decoder) collectResults() {
	defer dec.wg.Done()

	var outputIndex int
	for {
		output := dec.outputs[outputIndex]
		outputIndex = (outputIndex + 1) % len(dec.outputs)

		p := <-output
		if p.i != nil {
			// send decoded objects one by one
			for _, o := range p.i.([]interface{}) {
				dec.serializer <- pair{i: o}
			}
		}
		if p.e != nil {
			// send input or decoding error (or the clean io.EOF)
			dec.serializer <- pair{e: p.e}
			close(dec.serializer)
			dec.shutdown()
			return
		}
	}
}

// Decode reads the next object from the input stream and returns either a
// pointer to Node, Way or Relation struct representing the underlying OpenStreetMap PBF
// data, or error encountered. The end of the input stream is reported by an io.EOF error.
//
// Decode is safe for parallel execution. Only first error encountered will be returned,
// subsequent invocations will return io.EOF.
func (dec *Decoder) Decode() (interface{}, error) {
	p, ok := <-dec.serializer
	if !ok {
		return nil, io.EOF
	}
	return p.i, p.e
}

func (dec *Decoder) readFileBlock() (*OSMPBF.BlobHeader, *OSMPBF.Blob, error) {
	blobHeaderSize, err := dec.readBlobHeaderSize()
	if err != nil {
		return nil, nil, err
	}

	blobHeader, err := dec.readBlobHeader(blobHeaderSize)
	if err != nil {
		return nil, nil, err
	}

	blob, err := dec.readBlob(blobHeader)
	if err != nil {
		return nil, nil, err
	}

	return blobHeader, blob, err
}

// readBlobHeaderSize reads the 4-byte big-endian BlobHeader length prefix.
// A clean end of stream with zero bytes left is reported as io.EOF (the
// normal end of a well-formed file). A partially written prefix is reported
// as io.ErrUnexpectedEOF so callers can distinguish a truncated upload.
func (dec *Decoder) readBlobHeaderSize() (uint32, error) {
	var prefix [4]byte
	if _, err := io.ReadFull(dec.r, prefix[:]); err != nil {
		return 0, err
	}

	size := binary.BigEndian.Uint32(prefix[:])

	if size >= maxBlobHeaderSize {
		return 0, fmt.Errorf("BlobHeader size %d >= 64Kb", size)
	}
	return size, nil
}

func (dec *Decoder) readBlobHeader(size uint32) (*OSMPBF.BlobHeader, error) {
	raw, err := dec.readExact(int64(size), "BlobHeader")
	if err != nil {
		return nil, err
	}

	blobHeader := new(OSMPBF.BlobHeader)
	if err := proto.Unmarshal(raw, blobHeader); err != nil {
		return nil, fmt.Errorf("unmarshal BlobHeader: %w", err)
	}

	datasize := blobHeader.GetDatasize()
	if datasize < 0 {
		return nil, fmt.Errorf("BlobHeader datasize %d is negative", datasize)
	}
	if datasize >= MaxBlobSize {
		return nil, fmt.Errorf("Blob size %d >= 32Mb", datasize)
	}
	return blobHeader, nil
}

func (dec *Decoder) readBlob(blobHeader *OSMPBF.BlobHeader) (*OSMPBF.Blob, error) {
	raw, err := dec.readExact(int64(blobHeader.GetDatasize()), "Blob")
	if err != nil {
		return nil, err
	}

	blob := new(OSMPBF.Blob)
	if err := proto.Unmarshal(raw, blob); err != nil {
		return nil, fmt.Errorf("unmarshal Blob: %w", err)
	}
	return blob, nil
}

// readExact reads exactly n bytes from the underlying reader into dec.buf.
// The buffer grows only with bytes actually arriving: a length declared by a
// malicious file is never used as an allocation capacity, so a huge declared
// size backed by a tiny file cannot trigger a large allocation. A short read
// is normalized to io.ErrUnexpectedEOF (wrapped with context).
func (dec *Decoder) readExact(n int64, what string) ([]byte, error) {
	if n < 0 {
		return nil, fmt.Errorf("%s length %d is negative", what, n)
	}

	dec.buf.Reset()
	// bytes.Buffer.ReadFrom swallows io.EOF and grows lazily; the length
	// check below is what detects a truncated framing element.
	if _, err := dec.buf.ReadFrom(io.LimitReader(dec.r, n)); err != nil {
		return nil, fmt.Errorf("read %s: %w", what, err)
	}
	if int64(dec.buf.Len()) != n {
		return nil, fmt.Errorf("read %s: %w: declared %d bytes but only %d available",
			what, io.ErrUnexpectedEOF, n, dec.buf.Len())
	}
	return dec.buf.Bytes(), nil
}

func getData(blob *OSMPBF.Blob) ([]byte, error) {
	switch blob.Data.(type) {
	case *OSMPBF.Blob_Raw:
		raw := blob.GetRaw()
		// raw_size documents the uncompressed size even for raw blobs on
		// some writers; when present it must match the payload.
		if rawSize := blob.GetRawSize(); rawSize != 0 && int64(rawSize) != int64(len(raw)) {
			return nil, fmt.Errorf("raw blob data size %d but expected %d", len(raw), rawSize)
		}
		return raw, nil

	case *OSMPBF.Blob_ZlibData:
		r, err := zlib.NewReader(bytes.NewReader(blob.GetZlibData()))
		if err != nil {
			return nil, fmt.Errorf("open zlib blob: %w", err)
		}
		defer r.Close()

		// Decompress into a lazily growing buffer capped at maxRawBlobSize.
		// Do NOT size the buffer from blob.raw_size: an attacker-controlled
		// raw_size of 1.5 GiB used to make the decoder allocate that much
		// before noticing the mismatch.
		var buf bytes.Buffer
		if _, err := buf.ReadFrom(io.LimitReader(r, maxRawBlobSize+1)); err != nil {
			return nil, fmt.Errorf("decompress zlib blob: %w", err)
		}
		if buf.Len() > maxRawBlobSize {
			return nil, fmt.Errorf("decompressed blob exceeds limit of %d bytes", maxRawBlobSize)
		}
		if buf.Len() != int(blob.GetRawSize()) {
			err = fmt.Errorf("raw blob data size %d but expected %d", buf.Len(), blob.GetRawSize())
			return nil, err
		}
		return buf.Bytes(), nil

	default:
		return nil, fmt.Errorf("unhandled blob data type %T", blob.Data)
	}
}

func (dec *Decoder) readOSMHeader() error {
	dec.headerOnce.Do(func() {
		var blobHeader *OSMPBF.BlobHeader
		var blob *OSMPBF.Blob
		blobHeader, blob, dec.headerErr = dec.readFileBlock()
		if dec.headerErr == nil {
			if blobHeader.GetType() == "OSMHeader" {
				dec.headerErr = dec.decodeOSMHeader(blob)
			} else {
				dec.headerErr = fmt.Errorf("unexpected first fileblock of type %q", blobHeader.GetType())
			}
		}
	})

	return dec.headerErr
}

func (dec *Decoder) decodeOSMHeader(blob *OSMPBF.Blob) error {
	data, err := getData(blob)
	if err != nil {
		return err
	}

	headerBlock := new(OSMPBF.HeaderBlock)
	if err := proto.Unmarshal(data, headerBlock); err != nil {
		return err
	}

	// Check we have the parse capabilities
	requiredFeatures := headerBlock.GetRequiredFeatures()
	for _, feature := range requiredFeatures {
		if !parseCapabilities[feature] {
			return fmt.Errorf("parser does not have %s capability", feature)
		}
	}

	// Read properties to header struct
	header := &Header{
		RequiredFeatures:                 headerBlock.GetRequiredFeatures(),
		OptionalFeatures:                 headerBlock.GetOptionalFeatures(),
		WritingProgram:                   headerBlock.GetWritingprogram(),
		Source:                           headerBlock.GetSource(),
		OsmosisReplicationBaseUrl:        headerBlock.GetOsmosisReplicationBaseUrl(),
		OsmosisReplicationSequenceNumber: headerBlock.GetOsmosisReplicationSequenceNumber(),
	}

	// convert timestamp epoch seconds to golang time structure if it exists
	if headerBlock.OsmosisReplicationTimestamp != nil {
		header.OsmosisReplicationTimestamp = time.Unix(*headerBlock.OsmosisReplicationTimestamp, 0)
	}
	// read bounding box if it exists
	if headerBlock.Bbox != nil {
		// Units are always in nanodegree and do not obey granularity rules. See osmformat.proto
		header.BoundingBox = &BoundingBox{
			Left:   1e-9 * float64(*headerBlock.Bbox.Left),
			Right:  1e-9 * float64(*headerBlock.Bbox.Right),
			Bottom: 1e-9 * float64(*headerBlock.Bbox.Bottom),
			Top:    1e-9 * float64(*headerBlock.Bbox.Top),
		}
	}

	dec.header = header

	return nil
}
