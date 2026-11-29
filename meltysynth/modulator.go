package meltysynth

import (
	"errors"
	"io"
)

// Since modulators will not be supported, we discard the data.
func discardModulatorData(r io.Reader, size int32) error {
	if size%10 != 0 {
		return errors.New("the modulator list is invalid")
	}
	return discardBytes(r, size)
}

// discardBytes consumes exactly size bytes, tolerating short reads.
func discardBytes(r io.Reader, size int32) error {
	remaining := int64(size)
	buffer := make([]byte, 4096)
	for remaining > 0 {
		chunk := int64(len(buffer))
		if remaining < chunk {
			chunk = remaining
		}
		n, err := io.ReadFull(r, buffer[:chunk])
		if err != nil {
			return errors.New("failed to read chunk data")
		}
		remaining -= int64(n)
	}
	return nil
}
