package id3v2

import (
	"encoding/json"
	"io"
	"os"
)

type fieldExpectation struct {
	file    string
	wantErr error
}

// parseFieldExpectations reads the expected.json shipped with the public
// field samples and resolves its symbolic error names to the exported
// error values.
func parseFieldExpectations(path string) ([]fieldExpectation, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}

	var entries []struct {
		File  string `json:"file"`
		Error string `json:"error"`
	}
	if err := json.Unmarshal(raw, &entries); err != nil {
		return nil, err
	}

	out := make([]fieldExpectation, 0, len(entries))
	for _, e := range entries {
		fe := fieldExpectation{file: e.File}
		switch e.Error {
		case "":
		case "io.ErrUnexpectedEOF":
			fe.wantErr = io.ErrUnexpectedEOF
		case "id3v2.ErrInvalidSizeFormat":
			fe.wantErr = ErrInvalidSizeFormat
		case "id3v2.ErrBodyOverflow":
			fe.wantErr = ErrBodyOverflow
		default:
			fe.wantErr = ErrInvalidSizeFormat // unknown marker: force a visible failure
		}
		out = append(out, fe)
	}
	return out, nil
}
