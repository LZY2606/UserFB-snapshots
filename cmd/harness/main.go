// Command harness exposes the real virtual-network engine over stdin/stdout as
// JSON. It lets the JavaScript checks drive the Go implementation directly,
// without a browser or network access.
package main

import (
	"encoding/json"
	"fmt"
	"os"

	"faultlab/internal/sim"
)

type probeSpec struct {
	Queue   [][3]any            `json:"queue"`
	Creates map[string][][3]any `json:"creates"`
	Advance int64               `json:"advance"`
}

type command struct {
	Op      string          `json:"op"`
	Session string          `json:"session,omitempty"`
	Script  json.RawMessage `json:"script,omitempty"`
	Request string          `json:"request,omitempty"`
	To      *int64          `json:"to,omitempty"`
	By      *int64          `json:"by,omitempty"`
	Paused  *bool           `json:"paused,omitempty"`
	Probe   *probeSpec      `json:"probe,omitempty"`
}

type input struct {
	Commands []command `json:"commands"`
}

type output struct {
	OK      bool             `json:"ok"`
	Error   string           `json:"error,omitempty"`
	Results []map[string]any `json:"results"`
}

func probeEntries(rows [][3]any) ([]sim.ProbeEntry, error) {
	var out []sim.ProbeEntry
	for _, row := range rows {
		t, ok := row[0].(float64)
		if !ok {
			return nil, fmt.Errorf("probe time must be a number")
		}
		seq, ok := row[1].(float64)
		if !ok {
			return nil, fmt.Errorf("probe seq must be a number")
		}
		label, ok := row[2].(string)
		if !ok {
			return nil, fmt.Errorf("probe label must be a string")
		}
		out = append(out, sim.ProbeEntry{Time: int64(t), Seq: int64(seq), Label: label})
	}
	return out, nil
}

func main() {
	var in input
	dec := json.NewDecoder(os.Stdin)
	if err := dec.Decode(&in); err != nil {
		writeJSON(output{OK: false, Error: "invalid harness input: " + err.Error()})
		os.Exit(2)
	}
	engine := sim.NewEngine()
	out := output{OK: true, Results: []map[string]any{}}
	fail := func(err error) {
		out.OK = false
		out.Error = err.Error()
		writeJSON(out)
		os.Exit(1)
	}
	probeSession := sim.NewProbeSession()
	for i, cmd := range in.Commands {
		switch cmd.Op {
		case "probe":
			if cmd.Probe == nil {
				fail(fmt.Errorf("command %d: probe spec required", i))
			}
			entries, err := probeEntries(cmd.Probe.Queue)
			if err != nil {
				fail(err)
			}
			creates := map[string][]sim.ProbeEntry{}
			for label, rows := range cmd.Probe.Creates {
				list, err := probeEntries(rows)
				if err != nil {
					fail(err)
				}
				creates[label] = list
			}
			if err := probeSession.LoadProbeQueue(entries, creates); err != nil {
				fail(err)
			}
			executed, err := probeSession.RunProbes(cmd.Probe.Advance)
			if err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"executed": executed})
		case "create":
			script := sim.MustDefaultScript()
			if len(cmd.Script) > 0 {
				parsed, err := sim.ParseScript(cmd.Script)
				if err != nil {
					fail(err)
				}
				script = parsed
			}
			s, err := engine.Create(script)
			if err != nil {
				fail(err)
			}
			if cmd.Session != "" && cmd.Session != s.ID {
				engine.Rename(s.ID, cmd.Session)
			}
			out.Results = append(out.Results, map[string]any{"session": s.ID, "state": s.State()})
		case "start":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			if err := s.Start(cmd.Request); err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"snapshot": s.Snapshot()})
		case "retry":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			if err := s.Retry(cmd.Request); err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"snapshot": s.Snapshot()})
		case "cancel":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			if err := s.Cancel(cmd.Request); err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"snapshot": s.Snapshot()})
		case "advance":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			var snaps []sim.Snapshot
			var err error
			if cmd.By != nil {
				snaps, err = s.AdvanceBy(*cmd.By)
			} else if cmd.To != nil {
				snaps, err = s.Advance(*cmd.To)
			} else {
				fail(fmt.Errorf("command %d: advance needs to or by", i))
			}
			if err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"snapshots": snaps, "state": s.State()})
		case "pause":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			if cmd.Paused == nil {
				fail(fmt.Errorf("command %d: pause needs paused", i))
			}
			s.Pause(*cmd.Paused)
			out.Results = append(out.Results, map[string]any{"paused": *cmd.Paused, "state": s.State()})
		case "lateComplete":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			if err := s.InjectLateComplete(cmd.Request); err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"snapshot": s.Snapshot()})
		case "replay":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			rep, err := s.Replay()
			if err != nil {
				fail(err)
			}
			out.Results = append(out.Results, map[string]any{"replay": rep, "state": s.State()})
		case "state":
			s, ok := engine.Get(cmd.Session)
			if !ok {
				fail(fmt.Errorf("unknown session %q", cmd.Session))
			}
			out.Results = append(out.Results, map[string]any{"state": s.State()})
		default:
			fail(fmt.Errorf("command %d: unknown op %q", i, cmd.Op))
		}
	}
	writeJSON(out)
}

func writeJSON(v any) {
	enc := json.NewEncoder(os.Stdout)
	enc.SetEscapeHTML(false)
	_ = enc.Encode(v)
}
