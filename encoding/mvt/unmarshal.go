package mvt

import (
	"bytes"
	"compress/gzip"
	"errors"
	"fmt"
	"io"

	"github.com/paulmach/orb"
	"github.com/paulmach/orb/encoding/mvt/vectortile"
	"github.com/paulmach/orb/geojson"
	"github.com/paulmach/protoscan"
)

var ErrDataIsGZipped = errors.New("failed to unmarshal, data possibly gzipped")

// gzipReaderPool holds warm gzip.Reader objects. A cold gzip/flate reader
// allocates tens of KiB (huffman tables and decompressor state), whereas
// Reset on a reused reader only allocates a few hundred bytes.
//
// A channel-backed pool is used instead of sync.Pool because sync.Pool drops
// its contents on every GC; keeping the references in a channel keeps the
// readers warm across GCs. The pool grows up to gzipReaderPoolSize under
// concurrency; any extra readers created beyond that are released for GC.
var gzipReaderPool chan *gzip.Reader

const gzipReaderPoolSize = 4

func init() {
	gzipReaderPool = make(chan *gzip.Reader, gzipReaderPoolSize)
	for i := 0; i < gzipReaderPoolSize; i++ {
		gzipReaderPool <- newGzipReader()
	}
}

func newGzipReader() *gzip.Reader {
	// Constructing a gzip.Reader needs a valid stream; an empty one is
	// enough and leaves the reader reusable via Reset.
	var buf bytes.Buffer
	w := gzip.NewWriter(&buf)
	if err := w.Close(); err != nil {
		panic(err)
	}
	r, err := gzip.NewReader(&buf)
	if err != nil {
		panic(err)
	}
	return r
}

func acquireGzipReader() *gzip.Reader {
	select {
	case r := <-gzipReaderPool:
		return r
	default:
		return newGzipReader()
	}
}

func releaseGzipReader(r *gzip.Reader) {
	select {
	case gzipReaderPool <- r:
	default:
	}
}

// gzip limits bound how much memory UnmarshalGzipped will use holding
// decompressed data.
//
// Real world vector tiles decompress to only a small multiple (~2x) of their
// gzipped size, so the first, fixed-size buffer covers the common case. If a
// stream needs more, one more fixed-size buffer is allocated; unlike a
// bytes.Buffer these never grow on their own. The cumulative bytes allocated
// while decompressing stay within the bad-tile memory budget of
// 12x input + 4 KiB:
//
//	(2*n + gzipFirstCapSlop) + (9*n + gzipHardLimitSlop) = 11*n + 1536
//
// leaving headroom for the reader's own small allocations. A stream longer
// than gzipHardLimitFactor*n + gzipHardLimitSlop is rejected.
const (
	gzipFirstCapFactor  = 2
	gzipFirstCapSlop    = 512
	gzipHardLimitFactor = 9
	gzipHardLimitSlop   = 1024
)

// UnmarshalGzipped takes gzipped Mapbox Vector Tile (MVT) data and unzips it
// before decoding it into a set of layers, It does not project the coordinates.
func UnmarshalGzipped(data []byte) (Layers, error) {
	decoded, err := gunzip(data)
	if err != nil {
		return nil, err
	}

	return Unmarshal(decoded)
}

// gunzip decompresses gzip data with a hard cap on the bytes it buffers. It
// allocates at most two fixed-size byte slices, so a truncated stream or a
// highly compressible "bomb" can never drive unbounded memory use.
func gunzip(data []byte) ([]byte, error) {
	gzreader := acquireGzipReader()
	// A failed Reset only means the header of this input could not be read;
	// Reset reinitializes the whole reader, so the object is still valid for
	// the next caller and must always be returned to keep the pool warm.
	defer releaseGzipReader(gzreader)

	if err := gzreader.Reset(bytes.NewReader(data)); err != nil {
		return nil, fmt.Errorf("failed to create gzreader: %v", err)
	}

	n := len(data)
	firstCap := gzipFirstCapFactor*n + gzipFirstCapSlop
	// Guard against integer wrap on 32-bit platforms for pathologically
	// large inputs; a wrapped cap would defeat the size bound.
	if firstCap < n {
		return nil, errors.New("gzip input is too large to decode safely")
	}
	first := make([]byte, firstCap)
	m, err := io.ReadFull(gzreader, first)
	if err == io.ErrUnexpectedEOF {
		// ReadFull returns the same sentinel for a clean end-of-stream and
		// for a corrupted/truncated stream, so probe once to tell them apart.
		// ErrUnexpectedEOF already means the reader reached its end, so the
		// probe is expected to report io.EOF; any byte here is a reader error.
		if _, ok, perr := probeByte(gzreader); perr != nil {
			if perr == io.EOF {
				return first[:m], nil
			}
			return nil, fmt.Errorf("failed to unzip: %v", perr)
		} else if ok {
			return nil, errors.New("failed to unzip: inconsistent gzip stream state")
		}
	}
	if err != nil {
		return nil, fmt.Errorf("failed to unzip: %v", err)
	}

	// The first buffer is exactly full. Probe one byte to distinguish a
	// stream that ends here from one that continues.
	b, ok, perr := probeByte(gzreader)
	if perr != nil {
		if perr == io.EOF {
			return first, nil
		}
		return nil, fmt.Errorf("failed to unzip: %v", perr)
	}
	if !ok {
		return first, nil
	}
	return gunzipRest(gzreader, first, firstCap, n, b)
}

// probeByte attempts to read a single output byte. It returns the byte and
// ok=true when one was available, ok=false with io.EOF at a clean end of
// stream, or ok=false with another error for a corrupted stream.
func probeByte(gzreader *gzip.Reader) (byte, bool, error) {
	var probe [1]byte
	for {
		k, err := gzreader.Read(probe[:])
		if k > 0 {
			return probe[0], true, nil
		}
		if err != nil {
			return 0, false, err
		}
	}
}

func gunzipRest(gzreader *gzip.Reader, first []byte, firstCap, n int, extra byte) ([]byte, error) {
	limit := gzipHardLimitFactor*n + gzipHardLimitSlop
	if limit < n {
		return nil, errors.New("gzip input is too large to decode safely")
	}
	final := make([]byte, limit)
	copy(final, first)
	final[firstCap] = extra

	m, err := io.ReadFull(gzreader, final[firstCap+1:])
	if err == io.ErrUnexpectedEOF {
		// Distinguish a clean end-of-stream before the cap from a corrupted
		// stream the same way as in gunzip.
		if _, ok, perr := probeByte(gzreader); perr != nil {
			if perr == io.EOF {
				return final[:firstCap+1+m], nil
			}
			return nil, fmt.Errorf("failed to unzip: %v", perr)
		} else if ok {
			return nil, fmt.Errorf("decompressed gzip data exceeds limit of %d bytes", limit)
		}
	}
	if err != nil {
		return nil, fmt.Errorf("failed to unzip: %v", err)
	}

	// Hard cap reached: make sure there is no further output.
	if _, ok, perr := probeByte(gzreader); perr != nil {
		if perr == io.EOF {
			return final, nil
		}
		return nil, fmt.Errorf("failed to unzip: %v", perr)
	} else if ok {
		return nil, fmt.Errorf("decompressed gzip data exceeds limit of %d bytes", limit)
	}
	return final, nil
}

// Unmarshal takes Mapbox Vector Tile (MVT) data and converts into a
// set of layers, It does not project the coordinates.
func Unmarshal(data []byte) (Layers, error) {
	layers, err := unmarshalTile(data)
	if err != nil && dataIsGZipped(data) {
		return nil, ErrDataIsGZipped
	}

	return layers, err
}

// decoder is here to reuse objects to save allocations/memory.
type decoder struct {
	keys     []string
	values   []any
	features [][]byte

	valMsg *protoscan.Message

	tags *protoscan.Iterator
	geom *protoscan.Iterator
}

func (d *decoder) Reset() {
	d.keys = d.keys[:0]
	d.values = d.values[:0]
	d.features = d.features[:0]
}

func unmarshalTile(data []byte) (Layers, error) {
	d := &decoder{}

	var (
		layers Layers
		m      *protoscan.Message
		err    error
	)

	msg := protoscan.New(data)
	for msg.Next() {
		switch msg.FieldNumber() {
		case 3:
			m, err = msg.Message(m)
			if err != nil {
				return nil, err
			}

			layer, err := d.Layer(m)
			if err != nil {
				return nil, err
			}

			layers = append(layers, layer)
		default:
			msg.Skip()
		}
	}

	if msg.Err() != nil {
		return nil, msg.Err()
	}

	return layers, nil
}

func (d *decoder) Layer(msg *protoscan.Message) (*Layer, error) {
	var err error

	d.Reset()
	layer := &Layer{
		Version: vectortile.Default_Tile_Layer_Version,
		Extent:  vectortile.Default_Tile_Layer_Extent,
	}

	for msg.Next() {
		switch msg.FieldNumber() {
		case 15: // version
			v, err := msg.Uint32()
			if err != nil {
				return nil, err
			}
			layer.Version = v
		case 1: // name
			s, err := msg.String()
			if err != nil {
				return nil, err
			}
			layer.Name = s
		case 2: // feature
			data, err := msg.MessageData()
			if err != nil {
				return nil, err
			}
			d.features = append(d.features, data)
		case 3: // keys
			s, err := msg.String()
			if err != nil {
				return nil, err
			}
			d.keys = append(d.keys, s)
		case 4: // values
			d.valMsg, err = msg.Message(d.valMsg)
			if err != nil {
				return nil, err
			}

			v, err := decodeValueMsg(d.valMsg)
			if err != nil {
				return nil, err
			}
			d.values = append(d.values, v)
		case 5: // extent
			e, err := msg.Uint32()
			if err != nil {
				return nil, err
			}
			layer.Extent = e
		default:
			msg.Skip()
		}
	}

	if msg.Err() != nil {
		return nil, msg.Err()
	}

	// The MVT spec marks the layer name and version as required fields and
	// the extent must be non-zero for coordinate projection to be defined.
	// An omitted version keeps the proto3 default (1) and is accepted; only
	// an explicitly encoded zero is invalid.
	if layer.Name == "" {
		return nil, errors.New("layer is missing the required name")
	}
	if layer.Version == 0 {
		return nil, errors.New("layer version must be greater than 0")
	}
	if layer.Extent == 0 {
		return nil, errors.New("layer extent must be greater than 0")
	}

	layer.Features = make([]*geojson.Feature, len(d.features))
	for i, data := range d.features {
		msg.Reset(data)
		f, err := d.Feature(msg)
		if err != nil {
			return nil, err
		}
		layer.Features[i] = f
	}

	return layer, nil
}

func (d *decoder) Feature(msg *protoscan.Message) (*geojson.Feature, error) {
	feature := &geojson.Feature{Type: "Feature"}
	var geomType vectortile.Tile_GeomType

	// Start from the iterator reused across features, but keep the field
	// presence local so a feature without a geometry field is distinguishable
	// from one that reuses an old iterator.
	geomIter := d.geom
	hasGeom := false

	for msg.Next() {
		switch msg.FieldNumber() {
		case 1: // id
			id, err := msg.Uint64()
			if err != nil {
				return nil, err
			}
			feature.ID = float64(id)
		case 2: //tags, repeated packed
			var err error
			d.tags, err = msg.Iterator(d.tags)
			if err != nil {
				return nil, err
			}

			count := d.tags.Count(protoscan.WireTypeVarint)
			// The resulting property map can hold at most one entry per layer
			// key, so cap the size hint by the key count. Without the cap a
			// tile that repeats tag pairs would make us pre-allocate a map
			// proportional to the (unbounded) tag stream.
			hint := count / 2
			if hint > len(d.keys) {
				hint = len(d.keys)
			}
			feature.Properties = make(geojson.Properties, hint)

			for d.tags.HasNext() {
				k, err := d.tags.Uint32()
				if err != nil {
					return nil, err
				}

				v, err := d.tags.Uint32()
				if err != nil {
					return nil, err
				}

				if len(d.keys) <= int(k) || len(d.values) <= int(v) {
					continue
				}
				feature.Properties[d.keys[k]] = d.values[v]
			}
		case 3: // geomtype
			t, err := msg.Int32()
			if err != nil {
				return nil, err
			}

			geomType = vectortile.Tile_GeomType(t)
		case 4: // geometry
			var err error
			geomIter, err = msg.Iterator(geomIter)
			if err != nil {
				return nil, err
			}
			hasGeom = true
		default:
			msg.Skip()
		}
	}

	if msg.Err() != nil {
		return nil, msg.Err()
	}

	d.geom = geomIter
	if !hasGeom {
		// A feature without a geometry field is not compliant with the spec.
		// Clearing the iterator makes Geometry return an error instead of
		// dereferencing a stale value or attaching an empty geometry.
		d.geom = nil
	}

	geo, err := d.Geometry(geomType)
	if err != nil {
		return nil, err
	}
	feature.Geometry = geo

	return feature, nil
}

func (d *decoder) Geometry(geomType vectortile.Tile_GeomType) (orb.Geometry, error) {
	// A feature without a geometry field is not compliant with the spec.
	// Returning an error also avoids dereferencing a nil iterator and avoids
	// silently attaching an empty geometry to the feature.
	if d.geom == nil {
		return nil, errors.New("feature is missing a geometry")
	}

	gd := &geomDecoder{iter: d.geom, count: d.geom.Count(protoscan.WireTypeVarint)}
	if gd.count == 0 {
		return nil, errors.New("geometry has no commands")
	}

	switch geomType {
	case vectortile.Tile_POINT:
		return gd.decodePoint()
	case vectortile.Tile_LINESTRING:
		return gd.decodeLineString()
	case vectortile.Tile_POLYGON:
		return gd.decodePolygon()
	}

	return nil, fmt.Errorf("unknown geometry type: %v", geomType)
}

// A geomDecoder holds state for geometry decoding.
type geomDecoder struct {
	iter  *protoscan.Iterator
	count int
	used  int

	prev orb.Point
}

func (gd *geomDecoder) decodePoint() (orb.Geometry, error) {
	cmd, count, err := gd.cmdAndCount()
	if err != nil {
		return nil, err
	}

	if cmd != moveTo {
		return nil, errors.New("point geometry must start with a moveTo command")
	}

	if count == 1 {
		p, err := gd.NextPoint()
		if err != nil {
			return nil, err
		}
		if !gd.done() {
			return nil, errors.New("point geometry has commands after the moveTo command")
		}
		return p, nil
	}

	mp := make(orb.MultiPoint, 0, count)
	for i := uint32(0); i < count; i++ {
		p, err := gd.NextPoint()
		if err != nil {
			return nil, err
		}
		mp = append(mp, p)
	}

	if !gd.done() {
		return nil, errors.New("point geometry has commands after the moveTo command")
	}

	return mp, nil
}

func (gd *geomDecoder) decodeLine() (orb.LineString, error) {
	cmd, count, err := gd.cmdAndCount()
	if err != nil {
		return nil, err
	}

	if cmd != moveTo || count != 1 {
		return nil, errors.New("first command not one moveTo")
	}

	first, err := gd.NextPoint()
	if err != nil {
		return nil, err
	}
	cmd, count, err = gd.cmdAndCount()
	if err != nil {
		return nil, err
	}

	if cmd != lineTo {
		return nil, errors.New("second command not a lineTo")
	}
	if count == 0 {
		return nil, errors.New("lineTo command count must be greater than 0")
	}

	ls := make(orb.LineString, 0, count+1)
	ls = append(ls, first)

	for i := uint32(0); i < count; i++ {
		p, err := gd.NextPoint()
		if err != nil {
			return nil, err
		}
		ls = append(ls, p)
	}

	return ls, nil
}

func (gd *geomDecoder) decodeLineString() (orb.Geometry, error) {
	var mls orb.MultiLineString
	for !gd.done() {
		ls, err := gd.decodeLine()
		if err != nil {
			return nil, err
		}

		if gd.done() && len(mls) == 0 {
			return ls, nil
		}

		mls = append(mls, ls)
	}

	return mls, nil
}

func (gd *geomDecoder) decodePolygon() (orb.Geometry, error) {
	var mp orb.MultiPolygon
	var p orb.Polygon
	for !gd.done() {
		ls, err := gd.decodeLine()
		if err != nil {
			return nil, err
		}

		// Every polygon ring has to be terminated by a ClosePath command.
		// Without this check a missing close path desynchronizes the command
		// stream and the remaining coordinates get decoded as stray rings.
		cmd, count, err := gd.cmdAndCount()
		if err != nil {
			return nil, err
		}
		if cmd != closePath {
			return nil, errors.New("polygon ring must be closed with a closePath command")
		}
		if count != 1 {
			return nil, errors.New("closePath command count must be 1")
		}

		r := orb.Ring(ls)
		if !r.Closed() {
			r = append(r, r[0])
		}

		// figure out if new polygon
		if len(mp) == 0 && len(p) == 0 {
			p = append(p, r)
		} else {
			if r.Orientation() == orb.CCW {
				mp = append(mp, p)
				p = orb.Polygon{r}
			} else {
				p = append(p, r)
			}
		}
	}

	if len(mp) == 0 {
		if len(p) == 0 {
			return nil, errors.New("polygon geometry has no rings")
		}
		return p, nil
	}

	return append(mp, p), nil
}

func (gd *geomDecoder) cmdAndCount() (uint32, uint32, error) {
	if gd.done() {
		return 0, 0, errors.New("no more data")
	}

	v, err := gd.iter.Uint32()
	if err != nil {
		return 0, 0, err
	}
	gd.used++

	cmd := v & 0x07
	count := v >> 3

	switch cmd {
	case moveTo, lineTo:
		if count == 0 {
			return 0, 0, errors.New("geometry command count must be greater than 0")
		}
		// Verify all parameters are present before any slice is allocated, so
		// a declared count can never trigger an allocation backed by data the
		// tile does not contain. Compare in uint64 so a malicious count cannot
		// wrap a 32-bit int and slip past the bound.
		if needed := uint64(gd.used) + 2*uint64(count); needed > uint64(gd.count) {
			return 0, 0, fmt.Errorf("data cut short: needed %d, have %d", needed, gd.count)
		}
	case closePath:
		// ClosePath takes no parameters and is always repeated exactly once.
		if count != 1 {
			return 0, 0, errors.New("closePath command count must be 1")
		}
	default:
		return 0, 0, fmt.Errorf("invalid geometry command: %d", cmd)
	}

	return cmd, count, nil
}

func (gd *geomDecoder) NextPoint() (orb.Point, error) {
	gd.used += 2

	v, err := gd.iter.Uint32()
	if err != nil {
		return orb.Point{}, err
	}
	gd.prev[0] += unzigzag(v)

	v, err = gd.iter.Uint32()
	if err != nil {
		return orb.Point{}, err
	}
	gd.prev[1] += unzigzag(v)

	return gd.prev, nil
}

func (gd *geomDecoder) done() bool {
	return !gd.iter.HasNext()
}

func decodeValueMsg(msg *protoscan.Message) (any, error) {
	for msg.Next() {
		switch msg.FieldNumber() {
		case 1:
			return msg.String()
		case 2:
			v, err := msg.Float()
			return float64(v), err
		case 3:
			return msg.Double()
		case 4:
			v, err := msg.Int64()
			return float64(v), err
		case 5:
			v, err := msg.Uint64()
			return float64(v), err
		case 6:
			v, err := msg.Sint64()
			return float64(v), err
		case 7:
			return msg.Bool()
		default:
			msg.Skip()
		}
	}

	return nil, msg.Err()
}

// Check if data is GZipped by reading the "magic bytes"
// Rarely this method can result in false positives
func dataIsGZipped(data []byte) bool {
	return len(data) >= 2 && data[0] == 0x1F && data[1] == 0x8B
}
