package plot

import (
	"encoding/json"
	"fmt"
	"html/template"
	"io"
	"math"
	"sort"
	"strconv"
	"strings"
	"time"

	vegeta "github.com/tsenart/vegeta/v12/lib"
	"github.com/tsenart/vegeta/v12/lib/lttb"
)

// An Plot represents an interactive HTML time series
// plot of Result latencies over time.
type Plot struct {
	title     string
	threshold int
	sources   []map[string]*labeledSeries
	label     Labeler
}

// An Labeler is a function that returns a label
// to partition and represent Results in separate (but overlaid) line charts
// in the rendered plot.
type Labeler func(*vegeta.Result) (label string)

// ErrorLabeler is an HTMLPlotLabeler which
// labels a result with an OK or ERROR label
// based on whether it has an error set.
func ErrorLabeler(r *vegeta.Result) (label string) {
	switch r.Error {
	case "":
		return "OK"
	default:
		return "ERROR"
	}
}

// labeledSeries groups timeSeries by a label function applied to
// each incoming result. It re-orders and buffers out-of-order results
// of a single input source by their sequence number before adding
// them to the labeled timeSeries.
type labeledSeries struct {
	began  time.Time
	seq    uint64
	buf    map[uint64]point
	series map[string]*timeSeries
	label  Labeler
}

// a point to be added to a timeSeries.
type point struct {
	ts  *timeSeries
	seq uint64
	t   time.Time
	v   float64
}

func newLabeledSeries(label Labeler) *labeledSeries {
	return &labeledSeries{
		buf:    map[uint64]point{},
		series: map[string]*timeSeries{},
		label:  label,
	}
}

func (ls *labeledSeries) add(r *vegeta.Result) (err error) {
	label := ls.label(r)

	ts, ok := ls.series[label]
	if !ok {
		ts = newTimeSeries(r.Attack, label)
		ls.series[label] = ts
	}

	p := point{
		ts:  ts,
		seq: r.Seq,
		t:   r.Timestamp,
		v:   r.Latency.Seconds() * 1000,
	}

	if ls.buf[p.seq] = p; p.seq != ls.seq {
		return nil // buffer
	} else if ls.seq == 0 {
		ls.began = r.Timestamp // first point in attack
	}

	for len(ls.buf) > 0 {
		p, ok := ls.buf[ls.seq]
		if !ok {
			break
		}
		delete(ls.buf, ls.seq)

		// timestamp in ms precision
		err = p.ts.add(uint64(p.t.Sub(ls.began))/1e6, p.v)
		if err != nil {
			return fmt.Errorf("point with sequence number %d in %v", p.seq, err)
		}

		ls.seq++
	}

	return nil
}

// Opt is a functional option type for Plot.
type Opt func(*Plot)

// Title returns an Opt that sets the title of a Plot.
func Title(title string) Opt {
	return func(p *Plot) { p.title = title }
}

// Downsample returns an Opt that enables downsampling
// to the given threshold number of data points per labeled series.
func Downsample(threshold int) Opt {
	return func(p *Plot) { p.threshold = threshold }
}

// Label returns an Opt that sets the given Labeler
// to be used to partition results into multiple overlaid line charts.
func Label(l Labeler) Opt {
	return func(p *Plot) { p.label = l }
}

// New returns a Plot with the given Opts applied.
// If no Label opt is given, ErrorLabeler will be used as default.
func New(opts ...Opt) *Plot {
	p := &Plot{sources: []map[string]*labeledSeries{{}}}
	for _, opt := range opts {
		opt(p)
	}

	if p.label == nil {
		p.label = ErrorLabeler
	}

	return p
}

// NewSource makes the Plot treat subsequently Added results as belonging
// to a new, independent input source (e.g. another results file) with its
// own sequence number space and time base. The time series of all sources
// with the same attack name are merged together when the Plot is rendered,
// with the X axis starting at the earliest request of all of them.
func (p *Plot) NewSource() {
	if len(p.sources[len(p.sources)-1]) == 0 {
		return // don't add a source before the current one saw any results
	}
	p.sources = append(p.sources, map[string]*labeledSeries{})
}

// Add adds the given Result to the Plot time series.
func (p *Plot) Add(r *vegeta.Result) error {
	source := p.sources[len(p.sources)-1]
	s, ok := source[r.Attack]
	if !ok {
		s = newLabeledSeries(p.label)
		source[r.Attack] = s
	}
	return s.add(r)
}

// Close closes the HTML plot for writing.
func (p *Plot) Close() {
	for _, source := range p.sources {
		for _, as := range source {
			for _, ts := range as.series {
				ts.data.Finish()
			}
		}
	}
}

// WriteTo writes the HTML plot to the give io.Writer.
func (p *Plot) WriteTo(w io.Writer) (n int64, err error) {
	type uiOpts struct {
		Title  string   `json:"title"`
		Labels []string `json:"labels,omitempty"`
		Colors []string `json:"colors,omitempty"`
	}

	type plotData struct {
		Title     string
		UPlotCSS  template.CSS
		UPlotJS   template.JS
		PluginsJS template.JS
		Data      template.JS
		Opts      template.JS
	}

	dp, labels, err := p.data()
	if err != nil {
		return 0, err
	}

	var sz int
	if len(dp) > 0 {
		sz = len(dp) * len(dp[0]) * 12 // heuristic
	}

	data := dp.Append(make([]byte, 0, sz))

	opts := uiOpts{
		Title:  p.title,
		Labels: labels,
		Colors: labelColors(labels[1:]),
	}

	optsJSON, err := json.MarshalIndent(&opts, "    ", " ")
	if err != nil {
		return 0, err
	}

	assets := map[string][]byte{}
	for _, path := range []string{"uPlot.min.js", "uPlot.min.css", "uplot-plugins.js"} {
		bs, err := asset(path)
		if err != nil {
			return 0, err
		}
		assets[path] = bs
	}

	cw := countingWriter{w: w}
	err = plotTemplate.Execute(&cw, &plotData{
		Title:     p.title,
		UPlotCSS:  template.CSS(assets["uPlot.min.css"]),
		UPlotJS:   template.JS(assets["uPlot.min.js"]),
		PluginsJS: template.JS(assets["uplot-plugins.js"]),
		Data:      template.JS(data),
		Opts:      template.JS(optsJSON),
	})

	return cw.n, err
}

var (
	failures = []string{
		"#EE7860",
		"#DD624E",
		"#CA4E3E",
		"#B63A30",
		"#9F2823",
		"#881618",
		"#6F050E",
	}
	successes = []string{
		"#E9D758",
		"#297373",
		"#39393A",
		"#A1CDF4",
		"#593C8F",
		"#171738",
		"#A1674A",
	}
)

func labelColors(labels []string) []string {
	colors := make([]string, 0, len(labels))

	var failure, success int
	for _, label := range labels {
		var color string
		if strings.Contains(label, "ERROR") {
			color = failures[failure%len(failures)]
			failure++
		} else {
			color = successes[success%len(successes)]
			success++
		}
		colors = append(colors, color)
	}

	return colors
}

// See http://dygraphs.com/data.html
func (p *Plot) data() (dataPoints, []string, error) {
	// began holds the earliest time base seen for each attack
	// across all input sources.
	began := map[string]time.Time{}
	for _, source := range p.sources {
		for attack, s := range source {
			if s.began.IsZero() {
				continue
			}
			if b, ok := began[attack]; !ok || s.began.Before(b) {
				began[attack] = s.began
			}
		}
	}

	// mergedSeries groups the runs of a single labeled series of an
	// attack across all input sources.
	type mergedSeries struct {
		attack, label string
		count         int
		runs          []run
	}

	var (
		series []*mergedSeries
		index  = map[struct{ attack, label string }]*mergedSeries{}
		count  int // points after downsampling
	)

	for _, source := range p.sources {
		for attack, s := range source {
			var offset uint64 // milliseconds
			if !s.began.IsZero() {
				offset = uint64(s.began.Sub(began[attack])) / 1e6
			}

			for label, ts := range s.series {
				key := struct{ attack, label string }{attack, label}
				ms, ok := index[key]
				if !ok {
					ms = &mergedSeries{attack: attack, label: label}
					index[key] = ms
					series = append(series, ms)
				}

				ms.count += ts.len
				ms.runs = append(ms.runs, run{ts: ts, offset: offset})

				if n := ts.len; p.threshold <= 0 || n <= p.threshold {
					count += n
				} else {
					count += p.threshold
				}
			}
		}
	}

	var (
		size   = 1 + len(series)
		nan    = math.NaN()
		labels = make([]string, size)
		data   = make(dataPoints, 0, count)
	)

	labels[0] = "Seconds"

	sort.Slice(series, func(i, j int) bool {
		return series[i].attack+series[i].label <
			series[j].attack+series[j].label
	})

	for i, s := range series {
		points, err := lttb.Downsample(s.count, p.threshold, mergeRuns(s.runs))
		if err != nil {
			return nil, nil, err
		}

		for _, p := range points {
			pt := make([]float64, size)
			for j := range pt {
				pt[j] = nan
			}
			pt[0], pt[i+1] = p.X, p.Y
			data = append(data, pt)
		}

		labels[i+1] = s.attack + ": " + s.label
	}

	sort.Stable(data)

	return data, labels, nil
}

func asset(path string) ([]byte, error) {
	file, err := Assets.Open(path)
	if err != nil {
		return nil, err
	}
	return io.ReadAll(file)
}

type countingWriter struct {
	n int64
	w io.Writer
}

func (cw *countingWriter) Write(p []byte) (int, error) {
	n, err := cw.w.Write(p)
	cw.n += int64(n)
	return n, err
}

type dataPoints [][]float64

func (ps dataPoints) Len() int { return len(ps) }

func (ps dataPoints) Less(i, j int) bool {
	// Sort by X axis (seconds elapsed)
	return ps[i][0] < ps[j][0]
}

func (ps dataPoints) Swap(i, j int) {
	ps[i], ps[j] = ps[j], ps[i]
}

func (ps dataPoints) Append(buf []byte) []byte {
	buf = append(buf, "[\n  "...)

	for i, p := range ps {
		buf = append(buf, "  ["...)

		for j, f := range p {
			if math.IsNaN(f) {
				buf = append(buf, "null"...)
			} else {
				buf = strconv.AppendFloat(buf, f, 'f', -1, 64)
			}

			if j < len(p)-1 {
				buf = append(buf, ',')
			}
		}

		if buf = append(buf, "]"...); i < len(ps)-1 {
			buf = append(buf, ",\n  "...)
		}
	}

	return append(buf, "  ]"...)
}

var plotTemplate = func() *template.Template {
	bs, err := asset("plot.html.tpl")
	if err != nil {
		panic(err)
	}
	return template.Must(template.New("plot").Parse(string(bs)))
}()
