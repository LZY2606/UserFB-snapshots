package prometheus

import (
	"strings"
	"testing"
	"time"

	"github.com/segmentio/stats/v5"
)

// TestUnsortedTagsProduceOneSeries covers a component that bypasses the
// engine and calls HandleMeasures directly with tags in varying order. The
// label set — not its ordering — identifies the series, so all reports must
// accumulate into the single sorted series rather than splitting across
// duplicate rows.
func TestUnsortedTagsProduceOneSeries(t *testing.T) {
	now := time.Date(2017, 6, 4, 22, 12, 0, 0, time.UTC)
	handler := &Handler{}

	report := func(tags ...stats.Tag) {
		handler.HandleMeasures(now, stats.Measure{
			Name:   "svc.jobs",
			Fields: []stats.Field{stats.MakeField("done", 1, stats.Counter)},
			Tags:   tags,
		})
	}
	report(stats.T("route", "/a"), stats.T("region", "eu"), stats.T("host", "h1"))
	report(stats.T("host", "h1"), stats.T("route", "/a"), stats.T("region", "eu"))
	report(stats.T("region", "eu"), stats.T("host", "h1"), stats.T("route", "/a"))

	var buf strings.Builder
	handler.WriteStats(&buf)
	out := buf.String()

	want := `svc_jobs_done_total{host="h1",region="eu",route="/a"} 3` + "\n"
	if !strings.Contains(out, want) {
		t.Fatalf("expected single merged series %q; output:\n%s", want, out)
	}
	if n := strings.Count(out, "svc_jobs_done_total{"); n != 1 {
		t.Fatalf("expected exactly one jobs series, got %d; output:\n%s", n, out)
	}
}

// TestDuplicateTagNamesLastValueWins mirrors stats.SortTags: when a direct
// caller repeats a tag name the last value survives and the series matches
// the one reported with that single resolved tag.
func TestDuplicateTagNamesLastValueWins(t *testing.T) {
	now := time.Date(2017, 6, 4, 22, 12, 0, 0, time.UTC)
	handler := &Handler{}

	handler.HandleMeasures(now, stats.Measure{
		Name:   "svc.dup",
		Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
		Tags:   []stats.Tag{{Name: "k", Value: "first"}, {Name: "k", Value: "last"}},
	})
	handler.HandleMeasures(now, stats.Measure{
		Name:   "svc.dup",
		Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
		Tags:   []stats.Tag{stats.T("k", "last")},
	})

	var buf strings.Builder
	handler.WriteStats(&buf)
	out := buf.String()

	want := `svc_dup_count_total{k="last"} 2` + "\n"
	if !strings.Contains(out, want) {
		t.Fatalf("expected merged last-value-wins series %q; output:\n%s", want, out)
	}
	if strings.Contains(out, `k="first"`) {
		t.Fatalf("first duplicate value leaked into a series; output:\n%s", out)
	}
	if n := strings.Count(out, "svc_dup_count_total{"); n != 1 {
		t.Fatalf("expected one series, got %d; output:\n%s", n, out)
	}
}

// TestUnnamedTagsDropped keeps unnamed-tag handling aligned with stats.SortTags.
func TestUnnamedTagsDropped(t *testing.T) {
	now := time.Date(2017, 6, 4, 22, 12, 0, 0, time.UTC)
	handler := &Handler{}

	handler.HandleMeasures(now, stats.Measure{
		Name:   "svc.unnamed",
		Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
		Tags:   []stats.Tag{{Name: "", Value: "skip"}, {Name: "k", Value: "v"}},
	})

	var buf strings.Builder
	handler.WriteStats(&buf)
	if strings.Contains(buf.String(), `=""`) {
		t.Fatalf("unnamed tag was not dropped; output:\n%s", buf.String())
	}
}

// TestSortedTagsUnchanged is a regression guard: engine-sorted, unique tags
// take the same path and produce the same canonical, sorted label series.
func TestSortedTagsUnchanged(t *testing.T) {
	now := time.Date(2017, 6, 4, 22, 12, 0, 0, time.UTC)
	handler := &Handler{}

	handler.HandleMeasures(now, stats.Measure{
		Name:   "svc.sorted",
		Fields: []stats.Field{stats.MakeField("count", 1, stats.Counter)},
		Tags:   stats.SortTags([]stats.Tag{stats.T("b", "2"), stats.T("a", "1")}),
	})

	var buf strings.Builder
	handler.WriteStats(&buf)
	want := `svc_sorted_count_total{a="1",b="2"} 1` + "\n"
	if !strings.Contains(buf.String(), want) {
		t.Fatalf("expected %q; output:\n%s", want, buf.String())
	}
}
