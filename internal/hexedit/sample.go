package hexedit

// FirmwareSample is the bundled training sample.
//
//	row 0 (offsets 0..15): 00 7F 80 FF | "FIRMWARE-V1."
//	row 1 (offsets 16..19, incomplete final row): "0.0\n"
//
// It deliberately contains 0x00, 0x7F (DEL, non-printable), 0x80 and 0xFF
// (high bytes) plus a final row shorter than RowWidth, so the ASCII pane must
// render dots for the non-printable bytes while keeping every dot clickable
// back to its original offset.
func FirmwareSample() []byte {
	return []byte{
		0x00, 0x7F, 0x80, 0xFF,
		'F', 'I', 'R', 'M', 'W', 'A', 'R', 'E', '-', 'V', '1', '.',
		'0', '.', '0', '\n',
	}
}

// LargePattern returns exactly MaxFileSize (16 MiB) of deterministic data. It
// is used to prove the page stays fast with paged/virtualized rows instead of
// materializing all ~1,048,576 DOM rows.
func LargePattern() []byte {
	b := make([]byte, MaxFileSize)
	for i := range b {
		// A repeating byte pattern with a slowly varying stride so adjacent
		// rows are distinguishable in screenshots.
		b[i] = byte(i*7 + (i >> 8))
	}
	return b
}

// SampleKind selects a built-in sample.
func SampleKind(kind string) ([]byte, string, bool) {
	switch kind {
	case "firmware", "demo", "":
		return FirmwareSample(), "firmware-sample.bin", true
	case "large", "16mib", "16MiB":
		return LargePattern(), "firmware-16mib-pattern.bin", true
	default:
		return nil, "", false
	}
}
