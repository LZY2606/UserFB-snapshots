package osmpbf

import (
	"errors"
	"fmt"
)

// errMalformedPBF marks a PBF block whose framing or internal structure is
// inconsistent (truncated arrays, out-of-range string-table IDs, mismatched
// parallel columns, ...). Such files must never make the decoder panic or
// return io.EOF as if the file had ended cleanly.
var errMalformedPBF = errors.New("malformed OSM PBF data")

// stringAt returns the string-table entry at id. Every ID taken from a PBF
// block (tag keys/values, relation roles, user names) must index the block's
// own string table; index 0 is conventionally the reserved empty string.
// Negative IDs (possible for signed packed fields after delta decoding) and
// out-of-range IDs are structural errors.
func stringAt(stringTable []string, id int64, what string) (string, error) {
	if id < 0 || id >= int64(len(stringTable)) {
		return "", fmt.Errorf("%w: %s references string-table index %d but table has %d entries",
			errMalformedPBF, what, id, len(stringTable))
	}
	return stringTable[id], nil
}
