package lr

// ParseRequest is the JSON body of /api/parse. WhichTable selects
// "canonical" or "lalr". Decisions are identity based, never state
// numbers, so they remain valid after grammar edits.
type ParseRequest struct {
	Grammar    Grammar         `json:"grammar"`
	Tokens     []string        `json:"tokens"`
	WhichTable string          `json:"whichTable"`
	Decisions  []ParseDecision `json:"decisions"`
}

// ParseStepDTO renders one parser step for the UI.
type ParseStepDTO struct {
	StateStack  []int       `json:"stateStack"`
	SymbolStack []string    `json:"symbolStack"`
	Remaining   []string    `json:"remaining"`
	Lookahead   string      `json:"lookahead"`
	Status      string      `json:"status"` // "ok" | "accept" | "conflict" | "error"
	Message     string      `json:"message,omitempty"`
	Candidates  []ActionDTO `json:"candidates"`
	Chosen      *ActionDTO  `json:"chosen,omitempty"`
	StateID     int         `json:"stateId"`
	Fingerprint string      `json:"fingerprint"`
}

// ParseResponse is the full parse result.
type ParseResponse struct {
	OK            bool             `json:"ok"`
	Error         string           `json:"error,omitempty"`
	Status        string           `json:"status"` // "accepted" | "conflict" | "error"
	Steps         []ParseStepDTO   `json:"steps"`
	ConflictCell  *ConflictCellDTO `json:"conflictCell,omitempty"`
	UsedDecisions []ParseDecision  `json:"usedDecisions"`
}

// ConflictCellDTO identifies the stopping cell by identity.
type ConflictCellDTO struct {
	StateID     int         `json:"stateId"`
	Fingerprint string      `json:"fingerprint"`
	Symbol      string      `json:"symbol"`
	Candidates  []ActionDTO `json:"candidates"`
}

// Parse builds the requested table and runs the input through it.
func Parse(req *ParseRequest) (*ParseResponse, error) {
	gi, err := req.Grammar.prepare()
	if err != nil {
		return &ParseResponse{OK: false, Error: err.Error()}, nil
	}
	m := gi.buildMachine()
	canon := gi.buildCanonicalTable(m)

	var table *lrTable
	fps := map[int]string{}
	if req.WhichTable == "lalr" {
		lalr := gi.buildLALR(m, canon)
		table = lalr.table
		for merged, ids := range lalr.groups {
			fps[merged] = gi.coreFingerprint(m.states[ids[0]].items)
		}
	} else {
		table = canon
		for _, s := range m.states {
			fps[s.id] = gi.canonicalFingerprint(s.items)
		}
	}
	if m.incomplete {
		return &ParseResponse{OK: false, Error: "construction exceeded the 2000-state limit; refusing to parse an incomplete table"}, nil
	}

	pr, perr := gi.runParse(table, fps, req.Tokens, req.Decisions)
	if perr != nil {
		return &ParseResponse{OK: false, Error: perr.Error()}, nil
	}
	resp := &ParseResponse{OK: true, Status: pr.status, Steps: []ParseStepDTO{}, UsedDecisions: []ParseDecision{}}
	if pr.usedDecisions != nil {
		resp.UsedDecisions = pr.usedDecisions
	}
	for i, st := range pr.steps {
		dto := ParseStepDTO{
			StateStack:  append([]int{}, st.stateStack...),
			SymbolStack: stringsOrEmpty(st.symbolStack),
			Remaining:   append([]string{}, st.remaining...),
			Lookahead:   st.lookahead,
			Status:      st.status,
			Message:     st.message,
			Candidates:  []ActionDTO{},
			StateID:     st.stateStack[len(st.stateStack)-1],
			Fingerprint: fps[st.stateStack[len(st.stateStack)-1]],
		}
		for _, a := range st.candidates {
			dto.Candidates = append(dto.Candidates, gi.actionDTO(a, fps))
		}
		if st.chosen != nil {
			chosen := gi.actionDTO(st.chosen, fps)
			dto.Chosen = &chosen
		}
		resp.Steps = append(resp.Steps, dto)
		if st.status == "conflict" && i == pr.conflictAt {
			resp.ConflictCell = &ConflictCellDTO{
				StateID:     dto.StateID,
				Fingerprint: dto.Fingerprint,
				Symbol:      st.lookahead,
				Candidates:  dto.Candidates,
			}
		}
	}
	return resp, nil
}
