package otlp

import (
	"context"
	"testing"
	"time"

	"go.opentelemetry.io/otel/attribute"
	otelmetric "go.opentelemetry.io/otel/metric"
	sdkmetric "go.opentelemetry.io/otel/sdk/metric"
	"go.opentelemetry.io/otel/sdk/resource"

	"github.com/segmentio/stats/v5"
)

func benchProvider(b *testing.B) (*sdkmetric.MeterProvider, otelmetric.Meter) {
	b.Helper()
	reader := sdkmetric.NewManualReader()
	provider := sdkmetric.NewMeterProvider(
		sdkmetric.WithReader(reader),
		sdkmetric.WithResource(resource.Empty()),
	)
	b.Cleanup(func() { _ = provider.Shutdown(context.Background()) })
	return provider, provider.Meter("bench")
}

func BenchmarkCounterAddSingleOpt(b *testing.B) {
	_, meter := benchProvider(b)
	counter, _ := meter.Float64Counter("c")
	set := attribute.NewSet(attribute.String("env", "bench"))
	opt := otelmetric.WithAttributeSet(set)
	ctx := context.Background()
	b.ReportAllocs()
	b.ResetTimer()
	for range b.N {
		counter.Add(ctx, 0.3, opt)
	}
}

func BenchmarkCounterAddSliceOpt(b *testing.B) {
	_, meter := benchProvider(b)
	counter, _ := meter.Float64Counter("c")
	set := attribute.NewSet(attribute.String("env", "bench"))
	opts := []otelmetric.AddOption{otelmetric.WithAttributeSet(set)}
	ctx := context.Background()
	b.ReportAllocs()
	b.ResetTimer()
	for range b.N {
		counter.Add(ctx, 0.3, opts...)
	}
}

func BenchmarkAttributeCacheHit(b *testing.B) {
	cache := newAttributeCache()
	tags := []stats.Tag{{Name: "env", Value: "bench"}, {Name: "region", Value: "eu"}}
	cache.get(tags) // prime
	b.ReportAllocs()
	b.ResetTimer()
	for range b.N {
		_ = cache.get(tags)
	}
}

func BenchmarkHandleOneField(b *testing.B) {
	ctx := context.Background()
	h := &SDKHandler{
		provider:    nil,
		meter:       nil,
		shutdownCtx: ctx,
		instruments: map[stats.Key]instrument{},
		attrs:       newAttributeCache(),
	}
	reader := sdkmetric.NewManualReader()
	provider := sdkmetric.NewMeterProvider(
		sdkmetric.WithReader(reader),
		sdkmetric.WithResource(resource.Empty()),
	)
	b.Cleanup(func() { _ = provider.Shutdown(ctx) })
	h.provider = provider
	h.meter = provider.Meter("bench")

	m := stats.Measure{
		Name:   "bench.test",
		Tags:   []stats.Tag{{Name: "env", Value: "bench"}},
		Fields: []stats.Field{stats.MakeField("count", 0.3, stats.Counter)},
	}
	h.HandleMeasures(time.Time{}, m) // prime instruments and attr cache
	b.ReportAllocs()
	b.ResetTimer()
	for range b.N {
		h.HandleMeasures(time.Time{}, m)
	}
}

// BenchmarkHandleThreeFields mirrors the allocation harness in cmd/dualwrite:
// one measure, three fields (counter/counter/histogram) and three tags, with
// the final tag rotating over four values so several attribute sets stay hot.
func BenchmarkHandleThreeFields(b *testing.B) {
	ctx := context.Background()
	reader := sdkmetric.NewManualReader()
	provider := sdkmetric.NewMeterProvider(
		sdkmetric.WithReader(reader),
		sdkmetric.WithResource(resource.Empty()),
	)
	b.Cleanup(func() { _ = provider.Shutdown(ctx) })

	h := &SDKHandler{
		shutdownCtx: ctx,
		instruments: map[stats.Key]instrument{},
		attrs:       newAttributeCache(),
		provider:    provider,
		meter:       provider.Meter("bench"),
	}

	tags := []stats.Tag{
		{Name: "host", Value: "h1"},
		{Name: "region", Value: "eu"},
		{Name: "route", Value: "/a"},
	}
	m := stats.Measure{
		Name: "svc.api",
		Tags: tags,
		Fields: []stats.Field{
			stats.MakeField("calls", 1, stats.Counter),
			stats.MakeField("bytes", 512, stats.Counter),
			stats.MakeField("latency", 3*time.Millisecond, stats.Histogram),
		},
	}
	routes := []string{"/a", "/b", "/c", "/d"}
	for i := range 200 { // prime every attribute combination
		tags[2].Value = routes[i%4]
		h.HandleMeasures(time.Time{}, m)
	}
	b.ReportAllocs()
	b.ResetTimer()
	for i := range b.N {
		tags[2].Value = routes[i%4]
		h.HandleMeasures(time.Time{}, m)
	}
}
