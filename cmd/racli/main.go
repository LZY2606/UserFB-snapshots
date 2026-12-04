// Command racli runs the real analysis engine against table files,
// including the compact fixture shape used by materials/cases.json
// ({ "domain": {...}, "rows": [...], "partial": {...} }). It is the
// executable entry point used by the automated checks.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"os"
	"strconv"
	"strings"

	"ruleserver/internal/engine"
	"ruleserver/internal/enumerate"
)

type fixture struct {
	Domain  map[string]json.RawMessage `json:"domain"`
	Rows    []map[string]any           `json:"rows"`
	Partial map[string]json.RawMessage `json:"partial"`
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: racli {analyze|partial|match|enumerate} -f file.json [-c field=value ...]")
		os.Exit(2)
	}
	cmd := os.Args[1]
	fs := flag.NewFlagSet(cmd, flag.ContinueOnError)
	file := fs.String("f", "", "table JSON file (RawSpec or cases.json fixture)")
	var cfgArgs []string
	fs.Func("c", "complete config assignment field=value (repeatable, match only)", func(s string) error {
		cfgArgs = append(cfgArgs, s)
		return nil
	})
	if err := fs.Parse(os.Args[2:]); err != nil {
		os.Exit(2)
	}
	if *file == "" {
		fmt.Fprintln(os.Stderr, "missing -f")
		os.Exit(2)
	}
	data, err := os.ReadFile(*file)
	must(err)

	raw, fix, err := loadTable(data)
	must(err)

	switch cmd {
	case "analyze":
		s, err := engine.Build(raw)
		must(err)
		printJSON(s.Analyze())
	case "match":
		// racli match -f file.json -c x=5 [-c y=a]
		s, err := engine.Build(raw)
		must(err)
		cfg, err := parseConfig(s, cfgArgs)
		must(err)
		ids, err := s.Matches(cfg)
		must(err)
		printJSON(map[string]any{"config": cfg, "rowIds": ids})
	case "partial":
		s, err := engine.Build(raw)
		must(err)
		p, err := convertPartial(s, fix)
		must(err)
		res, err := s.AnalyzePartial(p)
		must(err)
		printJSON(res)
	case "enumerate":
		res, err := enumerate.Check(raw)
		must(err)
		printJSON(res)
	default:
		fmt.Fprintln(os.Stderr, "unknown command:", cmd)
		os.Exit(2)
	}
}

// rawWithPartial is the standard RawSpec shape optionally carrying a
// top-level partial for the `partial` subcommand.
type rawWithPartial struct {
	Fields  []engine.Field             `json:"fields"`
	Rows    []engine.Row               `json:"rows"`
	Partial map[string]json.RawMessage `json:"partial"`
}

// loadTable accepts both the packaged RawSpec shape and the compact
// cases.json fixture shape, converting the latter into RawSpec.
func loadTable(data []byte) (*engine.RawSpec, *fixture, error) {
	var probe map[string]json.RawMessage
	if err := json.Unmarshal(data, &probe); err != nil {
		return nil, nil, fmt.Errorf("invalid JSON: %w", err)
	}
	if _, ok := probe["fields"]; ok {
		var wp rawWithPartial
		if err := json.Unmarshal(data, &wp); err != nil {
			return nil, nil, err
		}
		return &engine.RawSpec{Fields: wp.Fields, Rows: wp.Rows}, &fixture{Partial: wp.Partial}, nil
	}
	var fix fixture
	if err := json.Unmarshal(data, &fix); err != nil {
		return nil, nil, err
	}
	return convertFixture(&fix)
}

func convertFixture(fix *fixture) (*engine.RawSpec, *fixture, error) {
	raw := &engine.RawSpec{}
	// Field IDs sorted by ASCII, per the ordering contract.
	ids := make([]string, 0, len(fix.Domain))
	for id := range fix.Domain {
		ids = append(ids, id)
	}
	// simple insertion sort to avoid extra imports churn
	for i := 1; i < len(ids); i++ {
		for j := i; j > 0 && ids[j-1] > ids[j]; j-- {
			ids[j-1], ids[j] = ids[j], ids[j-1]
		}
	}
	for _, id := range ids {
		var pair [2]int
		if err := json.Unmarshal(fix.Domain[id], &pair); err != nil {
			return nil, nil, fmt.Errorf("domain %q: fixtures only support integer [min,max]: %w", id, err)
		}
		raw.Fields = append(raw.Fields, engine.Field{ID: id, Kind: "integer", Min: pair[0], Max: pair[1]})
	}
	for i, r := range fix.Rows {
		action, _ := r["action"].(string)
		row := engine.Row{ID: fmt.Sprintf("r%d", i+1), Action: action, Conditions: engine.Conditions{}}
		for _, id := range ids {
			v, ok := r[id]
			if !ok {
				continue
			}
			row.Conditions[id] = v
		}
		raw.Rows = append(raw.Rows, row)
	}
	return raw, fix, nil
}

func convertPartial(s *engine.Spec, fix *fixture) (engine.PartialInput, error) {
	p := engine.PartialInput{}
	for fid, raw := range fix.Partial {
		fi := -1
		for i, f := range s.Fields {
			if f.ID == fid {
				fi = i
			}
		}
		if fi < 0 {
			return nil, fmt.Errorf("partial: unknown field %q", fid)
		}
		f := s.Fields[fi]
		if f.Kind == "integer" {
			var pair [2]int
			if err := json.Unmarshal(raw, &pair); err != nil {
				return nil, fmt.Errorf("partial %q: %w", fid, err)
			}
			r := pair
			p[fid] = engine.PartialCondition{IntegerRange: &r}
		} else {
			var vals []string
			if err := json.Unmarshal(raw, &vals); err != nil {
				return nil, fmt.Errorf("partial %q: %w", fid, err)
			}
			p[fid] = engine.PartialCondition{EnumValues: vals}
		}
	}
	return p, nil
}

func printJSON(v any) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	enc.SetEscapeHTML(false)
	must(enc.Encode(v))
}

func must(err error) {
	if err != nil {
		fmt.Fprintln(os.Stderr, "racli: "+err.Error())
		os.Exit(1)
	}
}

// parseConfig builds a complete engine.Config from field=value arguments,
// coercing values according to each field kind.
func parseConfig(s *engine.Spec, args []string) (engine.Config, error) {
	cfg := engine.Config{}
	known := map[string]bool{}
	for _, arg := range args {
		eq := strings.IndexByte(arg, '=')
		if eq <= 0 {
			return nil, fmt.Errorf("bad -c %q, want field=value", arg)
		}
		fid, raw := arg[:eq], arg[eq+1:]
		var f *engine.Field
		for i := range s.Fields {
			if s.Fields[i].ID == fid {
				f = &s.Fields[i]
			}
		}
		if f == nil {
			return nil, fmt.Errorf("unknown field %q", fid)
		}
		if f.Kind == "integer" {
			n, err := strconv.Atoi(raw)
			if err != nil {
				return nil, fmt.Errorf("field %q: integer required, got %q", fid, raw)
			}
			cfg[fid] = n
		} else {
			cfg[fid] = raw
		}
		known[fid] = true
	}
	for _, f := range s.Fields {
		if !known[f.ID] {
			return nil, fmt.Errorf("complete config missing field %q", f.ID)
		}
	}
	return cfg, nil
}
