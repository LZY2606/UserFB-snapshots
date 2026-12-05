// Package plan turns a device image and a requested target into an explicit,
// auditable programming plan. Planning is pure: it never writes the image, so
// any plan that cannot be executed is reported with zero write actions.
package plan

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"

	"otpwriter/internal/model"
)

// Plan statuses.
const (
	StatusReady         = "ready"          // a bank can be programmed
	StatusNoop          = "noop"           // active configuration already equals target
	StatusCorrupted     = "corrupted"      // active bank parity is broken
	StatusExhausted     = "exhausted"      // no later bank can absorb the target
	StatusInvalidTarget = "invalid-target" // target would discard the calibration
	StatusNoActive      = "no-active"      // no committed configuration exists
)

// Step kinds. Steps are executed in slice order and each write step persists
// the image before the next step is allowed to run.
const (
	KindWriteData   = "write-data"
	KindWriteParity = "write-parity"
	KindVerify      = "readback-verify"
	KindWriteCommit = "write-commit"
)

// Request is the operator's target. Calibration defaults to the active
// calibration because changing mode must preserve it.
type Request struct {
	Mode        *uint8 `json:"mode"`
	Calibration *uint8 `json:"calibration,omitempty"`
}

// BitChange is one irreversible 1 -> 0 transition.
type BitChange struct {
	Bit  int `json:"bit"`
	From int `json:"from"`
	To   int `json:"to"`
}

// FieldConflict explains why a field cannot be burned to the target.
type FieldConflict struct {
	Field        string `json:"field"` // data or parity
	Old          int    `json:"old"`
	Desired      int    `json:"desired"`
	ConflictBits []int  `json:"conflictBits"`
	Explanation  string `json:"explanation"`
}

// SkippedBank records a lower-priority bank that could not be used.
type SkippedBank struct {
	Index     int             `json:"index"`
	Reason    string          `json:"reason"`
	Conflicts []FieldConflict `json:"conflicts"`
}

// Target is the fully expanded target word.
type Target struct {
	Mode        uint8  `json:"mode"`
	Calibration uint8  `json:"calibration"`
	Data        uint16 `json:"data"`
	Parity      uint8  `json:"parity"`
}

// Step is one incremental action. Only write steps modify the image.
type Step struct {
	Index  int         `json:"index"`
	Kind   string      `json:"kind"`
	Bank   int         `json:"bank"`
	Field  string      `json:"field,omitempty"`
	Old    int         `json:"old"`
	New    int         `json:"new"`
	Burns  []BitChange `json:"burns"`
	Writes bool        `json:"writes"`
	Label  string      `json:"label"`
}

// Audit proves whether the plan itself touched the image.
type Audit struct {
	ImageDigestBefore string `json:"imageDigestBefore"`
	ImageDigestAfter  string `json:"imageDigestAfter"`
	WritesIssued      int    `json:"writesIssued"`
	NoWrites          bool   `json:"noWrites"`
}

// Result is the complete plan returned to the caller and persisted into a
// session so the UI can explain every decision.
type Result struct {
	PlanID         string        `json:"planId"`
	Status         string        `json:"status"`
	Message        string        `json:"message"`
	Digest         string        `json:"digest"`
	ActiveBank     int           `json:"activeBank"`
	ActiveData     uint16        `json:"activeData"`
	ActiveParity   uint8         `json:"activeParity"`
	ActiveParityOK bool          `json:"activeParityOk"`
	Target         Target        `json:"target"`
	SelectedBank   int           `json:"selectedBank"`
	Skipped        []SkippedBank `json:"skipped"`
	Steps          []Step        `json:"steps"`
	PlannedWrites  int           `json:"plannedWrites"`
	Audit          Audit         `json:"audit"`
}

// Build constructs a plan. It is deterministic for a given image and request.
func Build(img model.Image, req Request) Result {
	digest := img.Digest()
	res := Result{
		Digest:       digest,
		SelectedBank: -1,
		Skipped:      []SkippedBank{},
		Steps:        []Step{},
		Audit: Audit{
			ImageDigestBefore: digest,
			ImageDigestAfter:  digest,
			WritesIssued:      0,
			NoWrites:          true,
		},
	}
	active := img.ActiveBank()
	res.ActiveBank = active
	if active < 0 {
		res.Status = StatusNoActive
		res.Message = "设备没有已提交的 bank，不能确定当前配置，拒绝写入"
		return res
	}

	activeBank := img.Banks[active]
	res.ActiveData = activeBank.Data
	res.ActiveParity = activeBank.Parity
	res.ActiveParityOK = model.ParityOK(activeBank)
	if !res.ActiveParityOK {
		res.Status = StatusCorrupted
		res.Message = fmt.Sprintf(
			"当前配置 bank %d 的组奇偶损坏：数据 %s 应配奇偶 %s，实际为 %s；拒绝回退到更旧的已提交 bank",
			active, model.DataHex(activeBank.Data), model.ParityHex(model.ComputeParity(activeBank.Data)), model.ParityHex(activeBank.Parity))
		return res
	}

	currentMode := uint8(activeBank.Data & model.ModeMask)
	currentCal := uint8(activeBank.Data >> 8)
	if req.Mode == nil {
		res.Status = StatusInvalidTarget
		res.Message = "缺少目标 mode"
		return res
	}
	targetCal := currentCal
	if req.Calibration != nil {
		targetCal = *req.Calibration
	}
	if *req.Mode != currentMode && targetCal != currentCal {
		res.Status = StatusInvalidTarget
		res.Message = "修改 mode 时必须保留当前 calibration，拒绝以新 calibration 规划"
		res.Target = Target{Mode: *req.Mode, Calibration: targetCal, Data: uint16(targetCal)<<8 | uint16(*req.Mode)}
		return res
	}
	targetData := uint16(targetCal)<<8 | uint16(*req.Mode)
	parity := model.ComputeParity(targetData)
	res.Target = Target{Mode: *req.Mode, Calibration: targetCal, Data: targetData, Parity: parity}

	if targetData == activeBank.Data {
		res.Status = StatusNoop
		res.Message = fmt.Sprintf("目标数据 %s 与当前配置相同，无需写入", model.DataHex(targetData))
		return res
	}

	for i := active + 1; i < model.BankCount; i++ {
		b := img.Banks[i]
		if b.Commit != 1 {
			// Should not occur above the highest committed bank, but never
			// program a bank that is already committed.
			res.Skipped = append(res.Skipped, SkippedBank{
				Index:  i,
				Reason: "already committed",
			})
			continue
		}
		dataOK := model.Burnable(b.Data, targetData)
		parityOK := model.Burnable(uint16(b.Parity), uint16(parity))
		if dataOK && parityOK {
			res.SelectedBank = i
			res.Steps = buildSteps(i, b, res.Target)
			res.PlannedWrites = countWrites(res.Steps)
			res.Status = StatusReady
			res.Message = fmt.Sprintf("选择 bank %d：数据与奇偶均可烧成目标", i)
			res.PlanID = computePlanID(digest, targetData, i)
			return res
		}
		skipped := SkippedBank{Index: i, Reason: "irreversible-bit-conflict", Conflicts: []FieldConflict{}}
		if !dataOK {
			skipped.Conflicts = append(skipped.Conflicts, fieldConflict("data", int(b.Data), int(targetData), model.ConflictBits(b.Data, targetData)))
		}
		if !parityOK {
			skipped.Conflicts = append(skipped.Conflicts, fieldConflict("parity", int(b.Parity), int(parity), model.ConflictBits(uint16(b.Parity), uint16(parity))))
		}
		res.Skipped = append(res.Skipped, skipped)
	}

	res.Status = StatusExhausted
	res.Message = fmt.Sprintf("bank %d 之后没有同时兼容数据与奇偶的未提交 bank，拒绝写入", active)
	return res
}

func buildSteps(bank int, b model.Bank, target Target) []Step {
	steps := make([]Step, 0, 4)
	addWrite := func(kind, field string, old, new int, burns []BitChange, label string) {
		steps = append(steps, Step{
			Index:  len(steps),
			Kind:   kind,
			Bank:   bank,
			Field:  field,
			Old:    old,
			New:    new,
			Burns:  burns,
			Writes: true,
			Label:  label,
		})
	}
	// Data and parity are written before any readback. The commit bit is
	// deliberately last, so an interruption before it leaves the old
	// configuration active and all burned bits visibly present.
	if b.Data != target.Data {
		addWrite(KindWriteData, "data", int(b.Data), int(target.Data),
			burnChanges(b.Data, target.Data, 16),
			fmt.Sprintf("向 bank %d 烧写 data：%s -> %s", bank, model.DataHex(b.Data), model.DataHex(target.Data)))
	}
	if b.Parity != target.Parity {
		addWrite(KindWriteParity, "parity", int(b.Parity), int(target.Parity),
			burnChanges(uint16(b.Parity), uint16(target.Parity), 4),
			fmt.Sprintf("向 bank %d 烧写奇偶：%s -> %s", bank, model.ParityHex(b.Parity), model.ParityHex(target.Parity)))
	}
	steps = append(steps, Step{
		Index:  len(steps),
		Kind:   KindVerify,
		Bank:   bank,
		Burns:  []BitChange{},
		Writes: false,
		Label:  fmt.Sprintf("读回 bank %d 并校验 data=%s parity=%s", bank, model.DataHex(target.Data), model.ParityHex(target.Parity)),
	})
	steps = append(steps, Step{
		Index:  len(steps),
		Kind:   KindWriteCommit,
		Bank:   bank,
		Field:  "commit",
		Old:    1,
		New:    0,
		Burns:  []BitChange{{Bit: 0, From: 1, To: 0}},
		Writes: true,
		Label:  fmt.Sprintf("最后烧写 bank %d 的提交位：1 -> 0", bank),
	})
	return steps
}

func burnChanges(old, desired uint16, bits int) []BitChange {
	out := make([]BitChange, 0, bits)
	for bit := 0; bit < bits; bit++ {
		mask := uint16(1) << bit
		if old&mask != 0 && desired&mask == 0 {
			out = append(out, BitChange{Bit: bit, From: 1, To: 0})
		}
	}
	return out
}

func fieldConflict(field string, old, desired int, bits []int) FieldConflict {
	return FieldConflict{
		Field:        field,
		Old:          old,
		Desired:      desired,
		ConflictBits: bits,
		Explanation: fmt.Sprintf(
			"%s 的位 %v 已经是 0，无法再烧回 1；目标需要这些位为 1，因此该 bank 不可用",
			field, bits),
	}
}

func countWrites(steps []Step) int {
	n := 0
	for _, s := range steps {
		if s.Writes {
			n++
		}
	}
	return n
}

func computePlanID(digest string, target uint16, selected int) string {
	raw := fmt.Sprintf("otp-plan-v1|%s|%04X|%d", digest, target, selected)
	sum := sha256.Sum256([]byte(raw))
	return hex.EncodeToString(sum[:])
}
