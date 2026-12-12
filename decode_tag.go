package osmpbf

import "fmt"

// Make tags map from stringtable and two parallel arrays of IDs.
func extractTags(stringTable []string, keyIDs, valueIDs []uint32) (map[string]string, error) {
	if len(keyIDs) != len(valueIDs) {
		return nil, fmt.Errorf("%w: tag key/value ID arrays have different lengths: %d keys, %d values",
			errMalformedPBF, len(keyIDs), len(valueIDs))
	}

	tags := make(map[string]string, len(keyIDs))
	for index, keyID := range keyIDs {
		key, err := stringAt(stringTable, int64(keyID), "tag key")
		if err != nil {
			return nil, err
		}
		val, err := stringAt(stringTable, int64(valueIDs[index]), "tag value")
		if err != nil {
			return nil, err
		}
		tags[key] = val
	}
	return tags, nil
}

type tagUnpacker struct {
	stringTable []string
	keysVals    []int32
	index       int
}

// Make tags map from stringtable and array of IDs (used in DenseNodes encoding).
//
// The keys_vals array is a concatenation of per-node segments of the form
// (<key id> <value id>)* 0. A missing terminator, a missing value, a negative
// ID or an ID outside the string table is a malformed block and reported as an
// error instead of panicking.
func (tu *tagUnpacker) next() (map[string]string, error) {
	tags := make(map[string]string)

	// An empty keys_vals array means every node in the DenseNodes group is
	// tagless; this is a documented, valid encoding.
	if len(tu.keysVals) == 0 {
		return tags, nil
	}

	for tu.index < len(tu.keysVals) {
		keyID := tu.keysVals[tu.index]
		tu.index++
		if keyID == 0 {
			break // end of this node's tag segment
		}

		key, err := stringAt(tu.stringTable, int64(keyID), "dense tag key")
		if err != nil {
			return nil, err
		}

		if tu.index >= len(tu.keysVals) {
			return nil, fmt.Errorf("%w: dense tag segment for key %q is missing its value ID",
				errMalformedPBF, key)
		}
		valID := tu.keysVals[tu.index]
		tu.index++

		val, err := stringAt(tu.stringTable, int64(valID), "dense tag value")
		if err != nil {
			return nil, err
		}
		tags[key] = val
	}

	if tu.index > len(tu.keysVals) {
		return nil, fmt.Errorf("%w: dense tag stream read past end of keys_vals", errMalformedPBF)
	}
	// If the array ended right after a key/value pair without the 0
	// terminator the loop above exhausted the array without breaking.
	if tu.index == len(tu.keysVals) && tu.keysVals[len(tu.keysVals)-1] != 0 {
		return nil, fmt.Errorf("%w: dense tag segment is missing its terminating 0", errMalformedPBF)
	}

	return tags, nil
}
