package ln

import (
	"fmt"
	"io/ioutil"
	"strings"
)

// ToSVG serializes already-expanded ink fragments. Each fragment keeps its
// own width and uses round caps and joins; no stroke-dasharray is emitted
// because the dash geometry is fully expanded into real ink segments.
func (segs InkSegments) ToSVG(width, height float64) string {
	var lines []string
	lines = append(lines, fmt.Sprintf("<svg width=\"%f\" height=\"%f\" version=\"1.1\" baseProfile=\"full\" xmlns=\"http://www.w3.org/2000/svg\">", width, height))
	lines = append(lines, fmt.Sprintf("<g transform=\"translate(0,%f) scale(1,-1)\">", height))
	for _, seg := range segs {
		var coords []string
		for _, v := range seg.Points {
			coords = append(coords, fmt.Sprintf("%f,%f", v.X, v.Y))
		}
		lines = append(lines, fmt.Sprintf(
			"<polyline stroke=\"black\" fill=\"none\" stroke-width=\"%f\" stroke-linecap=\"round\" stroke-linejoin=\"round\" points=\"%s\" />",
			seg.Width, strings.Join(coords, " ")))
	}
	lines = append(lines, "</g></svg>")
	return strings.Join(lines, "\n")
}

// WriteToSVG writes the styled ink fragments to an SVG file.
func (segs InkSegments) WriteToSVG(path string, width, height float64) error {
	return ioutil.WriteFile(path, []byte(segs.ToSVG(width, height)), 0644)
}
