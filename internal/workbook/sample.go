// Package workbook loads the bundled sample into a session.
package workbook

import (
	_ "embed"
	"encoding/json"
	"fmt"
	"sort"

	"fingrid/internal/engine"
)

//go:embed sample.json
var sampleJSON []byte

type sampleFile struct {
	Name  string            `json:"name"`
	Cells map[string]string `json:"cells"`
	Hint  string            `json:"hint"`
}

// Sample is the parsed sample workbook.
func Sample() (sampleFile, error) {
	var s sampleFile
	if err := json.Unmarshal(sampleJSON, &s); err != nil {
		return sampleFile{}, fmt.Errorf("样例工作簿格式错误：%w", err)
	}
	return s, nil
}

// LoadSample resets nothing; it applies the sample cells on top of a fresh
// session. This models opening a workbook file: stored values and formulas
// are written in address order without the interactive result-cell guard, so
// a stored value inside an array rectangle produces the defined blocked state
// (source shows the blocking address; the stored value is never overwritten).
func LoadSample(sess *engine.Session) error {
	s, err := Sample()
	if err != nil {
		return err
	}
	addrs := make([]string, 0, len(s.Cells))
	for addr := range s.Cells {
		addrs = append(addrs, addr)
	}
	sort.Slice(addrs, func(i, j int) bool {
		ri, ei := engine.ParseCoord(addrs[i])
		rj, ej := engine.ParseCoord(addrs[j])
		if ei != nil || ej != nil {
			return addrs[i] < addrs[j]
		}
		if ri.Row != rj.Row {
			return ri.Row < rj.Row
		}
		return ri.Col < rj.Col
	})
	for _, addr := range addrs {
		c, err := engine.ParseCoord(addr)
		if err != nil {
			return fmt.Errorf("样例地址 %s 无效：%w", addr, err)
		}
		if r := sess.Seed(c, s.Cells[addr]); !r.OK {
			return fmt.Errorf("样例 %s=%s 失败：%s", addr, s.Cells[addr], r.Message)
		}
	}
	return nil
}
