// Package engine implements exhaustive coverage/conflict analysis for a
// conjunctive decision table whose fields are bounded integer ranges or
// finite enum sets. It never samples: the full domain is partitioned by
// rule endpoints and every region is visited exactly once.
package engine

// Field describes one input field domain.
type Field struct {
	ID     string   `json:"id"`
	Kind   string   `json:"kind"` // "integer" | "enum"
	Min    int      `json:"min,omitempty"`
	Max    int      `json:"max,omitempty"`
	Values []string `json:"values,omitempty"`
}

// Row is one decision-table rule. A condition is either [lo,hi] for an
// integer field or an enum-value list. A missing field condition means
// the whole domain for that field.
type Row struct {
	ID         string     `json:"id"`
	Conditions Conditions `json:"conditions"`
	Action     string     `json:"action"`
}

// Conditions is a raw condition map as found in the packaged JSON.
type Conditions map[string]any

// Spec is a validated, analysis-ready table definition.
type Spec struct {
	Fields []Field `json:"fields"`
	Rows   []Row   `json:"rows"`

	fieldIndex map[string]int
	// segs[i] are the disjoint ordered atomic segments for field i.
	segs [][]Segment
}

// Segment is one atomic piece of a field domain.
type Segment struct {
	Lo   int      `json:"lo"` // integer segment [lo,hi]; enum segment: Lo==Hi
	Hi   int      `json:"hi"`
	Enum string   `json:"enum,omitempty"`
	Vals []string `json:"vals,omitempty"` // enum segment values (size 1)
}

// Config is one complete field assignment keyed by field ID.
type Config map[string]any

// Witness pairs a complete configuration with the rules it hits.
type Witness struct {
	Config  Config   `json:"config"`
	RowIDs  []string `json:"rowIds"`
	Actions []string `json:"actions"`
}

// Finding is one coverage gap or conflict, with its lexicographically
// smallest complete witness (field order of the spec).
type Finding struct {
	Kind    string   `json:"kind"` // "gap" | "conflict"
	Witness Witness  `json:"witness"`
	Actions []string `json:"actions,omitempty"` // conflicting actions (conflict only)
}

// Analysis is the exhaustive result for a whole table.
type Analysis struct {
	Exhaustive bool      `json:"exhaustive"` // always true: regions are enumerated, not sampled
	Regions    int       `json:"regions"`
	Cells      int       `json:"cells"`
	Gaps       []Finding `json:"gaps"`
	Conflicts  []Finding `json:"conflicts"`
}

// PartialCondition is one supplied field of a partial input.
// Integer: [lo,hi]; enum: explicit value list.
type PartialCondition struct {
	IntegerRange *[2]int  `json:"integerRange,omitempty"`
	EnumValues   []string `json:"enumValues,omitempty"`
}

// PartialInput assigns zero or more fields; omitted fields stay unknown.
type PartialInput map[string]PartialCondition

// PartialAnalysis answers what can happen under a partial input.
type PartialAnalysis struct {
	PossibleActions  []string  `json:"possibleActions"`
	GapPossible      bool      `json:"gapPossible"`
	ConflictPossible bool      `json:"conflictPossible"`
	GapWitness       *Witness  `json:"gapWitness,omitempty"`
	ConflictWitness  *Witness  `json:"conflictWitness,omitempty"`
	ActionWitnesses  []Witness `json:"actionWitnesses"`
	Regions          int       `json:"regions"`
}
