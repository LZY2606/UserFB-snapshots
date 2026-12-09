package parquet

import (
	"fmt"
	"io"

	"github.com/parquet-go/parquet-go/format"
)

// Bounds used to reject damaged page headers before any allocation they
// control. The parquet footer's column chunk totals are read once when the
// file is opened and form the trust boundary for page data: every length and
// count a page header declares has to fit inside the chunk it belongs to.
const (
	// maxPageHeaderBytes caps the on-disk size of a single page header. A
	// compact-thrift page header carries only a handful of small fields, so
	// real headers are far smaller; a header claiming more is a damaged or
	// hostile stream rather than a page worth decoding.
	maxPageHeaderBytes = 1 << 20

	// maxLevelByteLength caps the encoded repetition/definition level
	// section of one data page. The level byte count is bounded by the page
	// value count (one level byte per value), so it cannot legitimately be
	// larger than the biggest page the chunk allows; this is a defensive
	// upper bound for headers that contradict the value count.
	maxLevelByteLength = 1 << 24
)

// pageReadBudget tracks how much of a column chunk's footer-declared byte and
// value budget remains while its pages are read. The footer fields are exact
// parquet invariants:
//
//   - ColumnMetaData.TotalCompressedSize equals the sum over every page of
//     header size plus CompressedPageSize.
//   - ColumnMetaData.TotalUncompressedSize equals the sum of every page's
//     UncompressedPageSize.
//   - ColumnMetaData.NumValues equals the sum of NumValues over the data
//     pages (dictionary pages are not counted).
//
// A damaged page header that inflates one of these fields is rejected before
// the corresponding buffer is allocated, so the reader never sizes memory
// from an untrusted count.
type pageReadBudget struct {
	// Bytes of page header and page body still inside the chunk.
	compressed int64
	// Bytes of uncompressed page payload still inside the chunk.
	uncompressed int64
	// Data-page values still inside the chunk.
	values int64
}

func newPageReadBudget(totalCompressed, totalUncompressed, numValues int64) pageReadBudget {
	return pageReadBudget{
		compressed:   max(totalCompressed, 0),
		uncompressed: max(totalUncompressed, 0),
		values:       max(numValues, 0),
	}
}

// chargeHeader accounts for the bytes a page header consumed. Footer totals
// for both compressed and uncompressed size include the page headers, so the
// header size is deducted from each budget. It returns an error wrapped around
// ErrCorrupted when the header does not fit in the remaining chunk.
func (b *pageReadBudget) chargeHeader(headerSize int64) error {
	if headerSize <= 0 || headerSize > maxPageHeaderBytes || headerSize > b.compressed {
		return fmt.Errorf("page header of %d bytes does not fit in %d remaining chunk bytes: %w",
			headerSize, b.compressed, ErrCorrupted)
	}
	b.compressed -= headerSize
	b.uncompressed -= headerSize
	return nil
}

// chargeBody validates the compressed and uncompressed sizes of a page body
// against the remaining chunk and the bytes the stream can still supply.
// readable is the number of bytes the underlying reader can return after the
// header (negative when unknown); it bounds the compressed buffer to the real
// file content even when the footer totals themselves are damaged.
func (b *pageReadBudget) chargeBody(compressed, uncompressed, readable int64) error {
	if compressed < 0 || compressed > b.compressed {
		return fmt.Errorf("compressed page size %d exceeds %d remaining chunk bytes: %w",
			compressed, b.compressed, ErrCorrupted)
	}
	if readable >= 0 && compressed > readable {
		return fmt.Errorf("compressed page size %d exceeds %d readable bytes: %w",
			compressed, readable, io.ErrUnexpectedEOF)
	}
	if uncompressed < 0 || uncompressed > b.uncompressed {
		return fmt.Errorf("uncompressed page size %d exceeds %d remaining chunk bytes: %w",
			uncompressed, b.uncompressed, ErrCorrupted)
	}
	b.compressed -= compressed
	b.uncompressed -= uncompressed
	return nil
}

// chargeDataValues validates the value count a data page declares against the
// remaining value budget and accounts for it.
func (b *pageReadBudget) chargeDataValues(numValues int64) error {
	if numValues < 0 || numValues > b.values {
		return fmt.Errorf("data page declares %d values but only %d remain in the column chunk: %w",
			numValues, b.values, ErrCorrupted)
	}
	b.values -= numValues
	return nil
}

// checkDataPageV1 validates the fields specific to a version 1 data page.
func (b *pageReadBudget) checkDataPageV1(h *format.DataPageHeader) error {
	return b.chargeDataValues(int64(h.NumValues))
}

// checkEncryptedPage validates a page header decrypted from an encrypted
// stream. The on-disk envelope carries encryption overhead that cannot be
// charged to the compressed budget once decrypted, so only the uncompressed
// size, value counts, and (for v2) level lengths are checked. Body reads are
// independently bounded by the envelope reader against the remaining file.
// bodyLen is the decrypted plaintext body length actually available.
func (b *pageReadBudget) checkEncryptedPage(header *format.PageHeader, bodyLen int64) error {
	uncompressed := int64(header.UncompressedPageSize)
	if uncompressed < 0 || uncompressed > b.uncompressed {
		return fmt.Errorf("uncompressed page size %d exceeds %d remaining chunk bytes: %w",
			uncompressed, b.uncompressed, ErrCorrupted)
	}
	b.uncompressed -= uncompressed
	switch {
	case header.DataPageHeader.Valid:
		return b.chargeDataValues(int64(header.DataPageHeader.V.NumValues))
	case header.DataPageHeaderV2.Valid:
		return b.checkDataPageV2(&header.DataPageHeaderV2.V, bodyLen)
	default:
		return nil
	}
}

// checkDataPageV2 validates the fields specific to a version 2 data page,
// including the level byte lengths that are sliced directly from the page
// body. bodyLength is the compressed page size, the number of body bytes
// actually available.
func (b *pageReadBudget) checkDataPageV2(h *format.DataPageHeaderV2, bodyLength int64) error {
	if err := b.chargeDataValues(int64(h.NumValues)); err != nil {
		return err
	}
	if h.NumNulls < 0 || h.NumNulls > h.NumValues {
		return fmt.Errorf("data page v2 num_nulls=%d is outside [0,num_values=%d]: %w",
			h.NumNulls, h.NumValues, ErrCorrupted)
	}
	if h.NumRows < 0 || h.NumRows > h.NumValues {
		return fmt.Errorf("data page v2 num_rows=%d is outside [0,num_values=%d]: %w",
			h.NumRows, h.NumValues, ErrCorrupted)
	}
	repLen := int64(h.RepetitionLevelsByteLength)
	defLen := int64(h.DefinitionLevelsByteLength)
	if repLen < 0 || defLen < 0 || repLen > maxLevelByteLength || defLen > maxLevelByteLength {
		return fmt.Errorf("data page v2 level byte lengths rep=%d def=%d are invalid: %w",
			repLen, defLen, ErrCorrupted)
	}
	// Levels are stored uncompressed at the start of the page body, so both
	// sections together have to fit in the body bytes that were read. This
	// guards the data[:length] slices taken while decoding the levels.
	if repLen+defLen < 0 || repLen+defLen > bodyLength {
		return fmt.Errorf("data page v2 level sections (%d+%d bytes) do not fit in %d page body bytes: %w",
			repLen, defLen, bodyLength, io.ErrUnexpectedEOF)
	}
	return nil
}
