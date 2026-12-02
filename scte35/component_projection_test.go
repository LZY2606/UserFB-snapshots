/*
MIT License

Copyright 2016 Comcast Cable Communications Management, LLC

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/

package scte35

import (
	"bytes"
	"errors"
	"testing"

	"github.com/Comcast/gots/v3"
	"github.com/Comcast/gots/v3/psi"
	"github.com/Comcast/gots/v3/task_support/taskcheck"
)

// TestComponentProjection exercises the component-tag projection used when a
// condensed program drops a component (for example a commentary track) and
// renumbers the remaining component tags. It builds legal plaintext
// splice_insert/time_signal sections, projects them through a source->output
// tag mapping, and checks the rewritten command, descriptors and re-read
// bytes (including length, CRC and pts_adjustment consistency).
func TestComponentProjection(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		checkMainProjection(c)
		checkCancelOnlyProjection(c)
		checkNoCommandComponentsAvailable(c)
		checkMappingConflict(c)
		checkUnknownDescriptorPreserved(c)
		checkTimeSignalBareForward(c)
	})
}

// ---------------------------------------------------------------------------
// Independent legal-signal wire builders. They assemble sections directly
// from the SCTE-35 layout and stamp a CRC-32 produced by the library, so the
// fixtures are legal inputs independent of the projection write path.
// ---------------------------------------------------------------------------

type projCompTime struct {
	tag byte
	pts gots.PTS
}

type projCompOffset struct {
	tag    byte
	offset gots.PTS
}

type projWireBuilder struct {
	ptsAdjustment gots.PTS
	tier          uint16
	commandType   SpliceCommandType
	commandBody   []byte
	descriptors   [][]byte
}

// buildProjWire returns a pointer-field-prefixed, CRC-valid SCTE-35 section
// in the same shape accepted by NewSCTE35 (and by a TS payload).
func buildProjWire(b projWireBuilder) []byte {
	descriptorBytes := bytes.Join(b.descriptors, nil)
	descriptorLoopLength := len(descriptorBytes)
	commandLength := len(b.commandBody)
	// 11 bytes of fixed section prefix through splice_command_type plus the
	// 2-byte descriptor_loop_length field.
	sectionLength := 13 + commandLength + descriptorLoopLength + int(psi.CrcLen)

	section := make([]byte, 0, sectionLength)
	section = append(section, 0x00) // protocol_version
	// encrypted_packet=0, encryption_algorithm=0 and the top bit of
	// pts_adjustment live in this byte.
	section = append(section, byte(b.ptsAdjustment>>32)&0x01)
	adjustment := b.ptsAdjustment & 0x01ffffffff
	section = append(section, byte(adjustment>>24))
	section = append(section, byte(adjustment>>16))
	section = append(section, byte(adjustment>>8))
	section = append(section, byte(adjustment))
	section = append(section, 0x00) // cw_index
	section = append(section, byte(b.tier>>4))
	section = append(section, byte(b.tier<<4)|byte(commandLength>>8)&0x0F)
	section = append(section, byte(commandLength))
	section = append(section, byte(b.commandType))
	section = append(section, b.commandBody...)
	section = append(section, byte(descriptorLoopLength>>8), byte(descriptorLoopLength))
	section = append(section, descriptorBytes...)

	header := []byte{0xFC, 0x30 | byte(sectionLength>>8)&0x03, byte(sectionLength)}
	covered := append(append(make([]byte, 0, len(header)+len(section)), header...), section...)
	wire := append([]byte{0x00}, covered...) // pointer_field = 0
	wire = append(wire, gots.ComputeCRC(covered)...)
	return wire
}

// projBreakDurationBytes encodes a break_duration() 40-bit duration with the
// reserved marker bits and optional auto_return flag.
func projBreakDurationBytes(duration gots.PTS, autoReturn bool) []byte {
	out := make([]byte, 5)
	out[0] = 0x7E // reserved bits
	if autoReturn {
		out[0] |= 0x80
	}
	out[0] |= byte(duration>>32) & 0x01
	out[1] = byte(duration >> 24)
	out[2] = byte(duration >> 16)
	out[3] = byte(duration >> 8)
	out[4] = byte(duration)
	return out
}

// projComponentInsertBody builds a non-cancel, component-level
// splice_insert command body (program_splice_flag=0, splice_immediate_flag=0)
// with one splice_time per component.
func projComponentInsertBody(eventID uint32, outOfNetwork bool, duration gots.PTS, autoReturn bool, components []projCompTime, uniqueProgramID uint16, availNum, availsExpected byte) []byte {
	body := make([]byte, 0, 6+len(components)*6+5)
	body = append(body, byte(eventID>>24), byte(eventID>>16), byte(eventID>>8), byte(eventID))
	body = append(body, 0x7F) // splice_event_cancel_indicator=0 + reserved
	flags := byte(0x0F)       // reserved low nibble
	if outOfNetwork {
		flags |= 0x80
	}
	if duration != 0 {
		flags |= 0x20 // duration_flag
	}
	body = append(body, flags)
	body = append(body, byte(len(components))) // component_count
	for _, component := range components {
		body = append(body, component.tag)
		body = append(body, spliceTimeBytes(true, component.pts)...)
	}
	if duration != 0 {
		body = append(body, projBreakDurationBytes(duration, autoReturn)...)
	}
	body = append(body, byte(uniqueProgramID>>8), byte(uniqueProgramID), availNum, availsExpected)
	return body
}

// projCancelInsertBody builds a canceled splice_insert command: event id
// followed by the cancel/reserved byte; no further fields exist.
func projCancelInsertBody(eventID uint32) []byte {
	return []byte{
		byte(eventID >> 24), byte(eventID >> 16), byte(eventID >> 8), byte(eventID),
		0xFF, // cancel indicator set, reserved bits all one
	}
}

// projProgramInsertBody builds a non-cancel, program-level splice_insert
// command with a program splice_time.
func projProgramInsertBody(eventID uint32, outOfNetwork bool, programPTS gots.PTS, uniqueProgramID uint16, availNum, availsExpected byte) []byte {
	body := make([]byte, 0, 15)
	body = append(body, byte(eventID>>24), byte(eventID>>16), byte(eventID>>8), byte(eventID))
	body = append(body, 0x7F)  // not canceled
	flags := byte(0x0F | 0x40) // reserved + program_splice_flag
	if outOfNetwork {
		flags |= 0x80
	}
	body = append(body, flags)
	body = append(body, spliceTimeBytes(true, programPTS)...)
	body = append(body, byte(uniqueProgramID>>8), byte(uniqueProgramID), availNum, availsExpected)
	return body
}

// projSegDescriptorTLV wraps a segmentation descriptor content (after the
// tag/length bytes) into a complete descriptor TLV. cancelByte is the
// segmentation_event_cancel_indicator/reserved byte following event id;
// eventData is the remainder starting with the program/duration/restriction
// flags byte.
func projSegDescriptorTLV(eventID uint32, cancelByte byte, eventData []byte) []byte {
	content := make([]byte, 0, 10+len(eventData))
	content = append(content, "CUEI"...)
	content = append(content, byte(eventID>>24), byte(eventID>>16), byte(eventID>>8), byte(eventID))
	content = append(content, cancelByte)
	content = append(content, eventData...)
	return append([]byte{segDescTag, byte(len(content))}, content...)
}

// projComponentDescriptorEventData builds the event data of a component-level
// segmentation descriptor (program_segmentation_flag=0) with component
// offsets, optional duration and a plain UPID.
func projComponentDescriptorEventData(restrictionFlags byte, offsets []projCompOffset, duration gots.PTS, upidType SegUPIDType, upid []byte, typeID SegDescType, segmentNumber, segmentsExpected byte) []byte {
	data := make([]byte, 0, 2+len(offsets)*6+5+2+len(upid)+3)
	flags := restrictionFlags // bit7 program flag stays 0
	if duration != 0 {
		flags |= 0x40 // segmentation_duration_flag
	}
	data = append(data, flags)
	data = append(data, byte(len(offsets))) // component_count
	for _, offset := range offsets {
		data = append(data, offset.tag)
		timeBytes := spliceTimeBytes(true, offset.offset) // marker 0xFE + 40-bit value
		data = append(data, timeBytes...)
	}
	if duration != 0 {
		data = append(data, byte(duration>>32), byte(duration>>24), byte(duration>>16), byte(duration>>8), byte(duration))
	}
	data = append(data, byte(upidType), byte(len(upid)))
	data = append(data, upid...)
	data = append(data, byte(typeID), segmentNumber, segmentsExpected)
	return data
}

// projProgramDescriptorEventData builds the event data of a program-level
// segmentation descriptor (no component loop).
func projProgramDescriptorEventData(upidType SegUPIDType, upid []byte, typeID SegDescType, segmentNumber, segmentsExpected byte) []byte {
	data := []byte{0x80 | 0x20 | 0x1F} // program flag, delivery not restricted, reserved
	data = append(data, byte(upidType), byte(len(upid)))
	data = append(data, upid...)
	data = append(data, byte(typeID), segmentNumber, segmentsExpected)
	return data
}

// projMIDEntry is one UPID inside a multiple-UPID (MID) segmentation UPID.
type projMIDEntry struct {
	upidType SegUPIDType
	upid     []byte
}

// projComponentDescriptorMIDEventData builds component-level descriptor event
// data whose UPID is a MID containing the supplied entries.
func projComponentDescriptorMIDEventData(offsets []projCompOffset, mid []projMIDEntry, typeID SegDescType, segmentNumber, segmentsExpected byte) []byte {
	midLength := 0
	for _, entry := range mid {
		midLength += 2 + len(entry.upid)
	}
	data := make([]byte, 0, 2+len(offsets)*6+2+midLength+3)
	data = append(data, 0x1F) // component flag unset; restricted delivery bits
	data = append(data, byte(len(offsets)))
	for _, offset := range offsets {
		data = append(data, offset.tag)
		data = append(data, spliceTimeBytes(true, offset.offset)...)
	}
	data = append(data, byte(SegUPIDMID), byte(midLength))
	for _, entry := range mid {
		data = append(data, byte(entry.upidType), byte(len(entry.upid)))
		data = append(data, entry.upid...)
	}
	data = append(data, byte(typeID), segmentNumber, segmentsExpected)
	return data
}

// projCheckSectionIntegrity verifies the declared section_length and the
// CRC-32 trailing bytes of a section starting at table_id 0xFC.
func projCheckSectionIntegrity(c *taskcheck.C, section []byte, label string) {
	c.Check(len(section) >= 7, "%s: section 过短 (%d 字节)", label, len(section))
	if len(section) < 7 {
		return
	}
	declaredLength := int(uint16(section[1]&0x03)<<8 | uint16(section[2]))
	c.Check(len(section) == 3+declaredLength, "%s: section_length=%d 与实际 %d 字节不一致", label, declaredLength, len(section))
	storedCRC := section[len(section)-4:]
	computedCRC := gots.ComputeCRC(section[:len(section)-4])
	c.Check(bytes.Equal(storedCRC, computedCRC), "%s: CRC_32 不一致: 存储 %X 计算 %X", label, storedCRC, computedCRC)
}

// projReparse parses a pointer-prefixed projected wire section and records
// any parse failure as a content check.
func projReparse(c *taskcheck.C, wire []byte, label string) SCTE35 {
	signal, err := NewSCTE35(wire)
	c.Check(err == nil, "%s: 重新读回失败: %v", label, err)
	return signal
}

// ---------------------------------------------------------------------------
// Scenario 1: the required two-component legal signal with distinct times,
// one component retained (renumbered) and one deleted, checked in the command,
// the descriptor and the re-read bytes.
// ---------------------------------------------------------------------------

const (
	projKeepSourceTag byte = 0x11
	projDropSourceTag byte = 0x22
	projKeepOutputTag byte = 0x01

	projMainEventID        uint32 = 0x41424344
	projT1                        = gots.PTS(9_000_000)  // 100 s at 90 kHz
	projT2                        = gots.PTS(18_000_000) // 200 s at 90 kHz, distinct
	projO1                        = gots.PTS(0x00010000)
	projO2                        = gots.PTS(0x00020000)
	projCommandDuration           = gots.PTS(900_000) // 10 s
	projDescriptorDuration        = gots.PTS(450_000) // 5 s
	projAdjustment                = gots.PTS(0x00012345)
)

func checkMainProjection(c *taskcheck.C) {
	commandBody := projComponentInsertBody(
		projMainEventID, true, projCommandDuration, true,
		[]projCompTime{{projKeepSourceTag, projT1}, {projDropSourceTag, projT2}},
		0x0102, 0x03, 0x04)

	componentEventData := projComponentDescriptorEventData(
		0x1F, // restricted delivery with web/blackout/archive/device bits
		[]projCompOffset{{projKeepSourceTag, projO1}, {projDropSourceTag, projO2}},
		projDescriptorDuration, SegUPIDUserDefined, []byte("COMP-UPID-001"),
		SegDescProviderAdvertisementStart, 0x01, 0x02)
	componentDescriptor := projSegDescriptorTLV(projMainEventID, 0x7F, componentEventData)

	programDescriptor := projSegDescriptorTLV(
		0x0000000A, 0x7F,
		projProgramDescriptorEventData(SegUPIDNotUsed, nil, SegDescProgramStart, 0x01, 0x01))

	wire := buildProjWire(projWireBuilder{
		ptsAdjustment: projAdjustment,
		tier:          0xFFF,
		commandType:   SpliceInsert,
		commandBody:   commandBody,
		descriptors:   [][]byte{componentDescriptor, programDescriptor},
	})
	wireBefore := append([]byte(nil), wire...)

	input, err := NewSCTE35(wire)
	c.Check(err == nil, "主场景: 手工组装的合法信令应可解析: %v", err)
	if input == nil {
		return
	}
	inputInsert := input.CommandInfo().(SpliceInsertCommand)
	c.Check(len(inputInsert.Components()) == 2, "主场景前置: 输入命令应有两个组件, got %d", len(inputInsert.Components()))
	c.Check(inputInsert.Components()[0].PTS() != inputInsert.Components()[1].PTS(), "主场景前置: 两个组件时间必须不同")

	mapping, err := NewComponentTagMapping(map[byte]byte{projKeepSourceTag: projKeepOutputTag})
	c.Check(err == nil, "主场景: 映射构造失败: %v", err)

	// Object-level projection on the parsed input must leave it untouched.
	objectProjection, err := ProjectSCTE35(input, mapping)
	c.Check(err == nil, "主场景: ProjectSCTE35 返回错误: %v", err)
	c.Check(objectProjection != nil && objectProjection.Forward && objectProjection.Signal != nil,
		"主场景: 含保留组件的 section 应返回重写信令并标记转发")

	// Byte-level entry produces the wire-shaped result used for re-reading.
	projection, err := ProjectComponentSection(wire, mapping)
	c.Check(err == nil, "主场景: ProjectComponentSection 返回错误: %v", err)
	if projection == nil || !projection.Forward || projection.Signal == nil {
		c.Check(false, "主场景: 投影结果应可转发且包含 Signal")
		return
	}

	// --- rewritten command object ---
	c.Check(projection.Signal.Command() == SpliceInsert, "命令: 重写后仍应为 SpliceInsert")
	outputInsert, ok := projection.Signal.CommandInfo().(SpliceInsertCommand)
	c.Check(ok, "命令: CommandInfo 应实现 SpliceInsertCommand")
	if ok {
		c.Check(!outputInsert.IsEventCanceled(), "命令: 不应变成取消消息")
		c.Check(!outputInsert.IsProgramSplice(), "命令: 仍为组件级 splice_insert")
		c.Check(outputInsert.IsOut(), "命令: out_of_network_indicator 应保留")
		c.Check(outputInsert.EventID() == projMainEventID, "命令: splice_event_id 应保留")
		c.Check(outputInsert.HasDuration() && outputInsert.Duration() == projCommandDuration,
			"命令: break_duration 应保留 (want %d, got %d)", projCommandDuration, outputInsert.Duration())
		c.Check(outputInsert.IsAutoReturn(), "命令: auto_return 应保留")
		c.Check(outputInsert.UniqueProgramId() == 0x0102 &&
			outputInsert.AvailNum() == 0x03 && outputInsert.AvailsExpected() == 0x04,
			"命令: unique_program_id/avail_num/avails_expected 应保留")

		components := outputInsert.Components()
		c.Check(len(components) == 1, "命令: 筛选后应只剩一个组件, got %d", len(components))
		if len(components) == 1 {
			c.Check(components[0].ComponentTag() == projKeepOutputTag,
				"命令: 保留组件 tag 应重编号为 0x%02x, got 0x%02x", projKeepOutputTag, components[0].ComponentTag())
			c.Check(components[0].HasPTS() && components[0].PTS() == projT1,
				"命令: 保留组件的原始 splice_time 必须不变 (want %d, got %d)", projT1, components[0].PTS())
		}
	}

	// --- rewritten descriptor objects ---
	descriptors := projection.Signal.Descriptors()
	c.Check(len(descriptors) == 2, "描述符: 组件描述符投影后与节目级描述符都应保留, got %d", len(descriptors))
	if len(descriptors) == 2 {
		componentDescOut := descriptors[0]
		c.Check(componentDescOut.TypeID() == SegDescProviderAdvertisementStart,
			"描述符: segmentation_type_id 应保留 0x30, got 0x%02x", componentDescOut.TypeID())
		c.Check(componentDescOut.EventID() == projMainEventID, "描述符: event id 应保留")
		c.Check(componentDescOut.HasDuration() && componentDescOut.Duration() == projDescriptorDuration,
			"描述符: segmentation_duration 应保留 (want %d, got %d)", projDescriptorDuration, componentDescOut.Duration())
		c.Check(componentDescOut.UPIDType() == SegUPIDUserDefined &&
			bytes.Equal(componentDescOut.UPID(), []byte("COMP-UPID-001")),
			"描述符: 已识别 UPID 类型与字节应保留")
		offsets := componentDescOut.Components()
		c.Check(len(offsets) == 1, "描述符: 组件 offset 应只剩一条, got %d", len(offsets))
		if len(offsets) == 1 {
			c.Check(offsets[0].ComponentTag() == projKeepOutputTag,
				"描述符: 保留 offset 的 tag 应重编号为 0x%02x, got 0x%02x", projKeepOutputTag, offsets[0].ComponentTag())
			c.Check(offsets[0].PTSOffset() == projO1,
				"描述符: 保留 offset 的 pts_offset 必须不变 (want %d, got %d)", projO1, offsets[0].PTSOffset())
		}

		programDescOut := descriptors[1]
		c.Check(programDescOut.HasProgramSegmentation(), "描述符: 节目级描述符应保持 program_segmentation_flag")
		c.Check(programDescOut.TypeID() == SegDescProgramStart && programDescOut.EventID() == 0x0000000A,
			"描述符: 节目级描述符类型/event id 应保持原语义")
	}

	// --- rewritten bytes: length, CRC, pts_adjustment and key sequences ---
	projCheckSectionIntegrity(c, projection.SectionBytes, "主场景输出")
	c.Check(projection.Signal.PTS() == projAdjustment,
		"字节: 组件级命令无命令级 PTS, 调整后 PTS 应等于原 pts_adjustment (want %d, got %d)",
		projAdjustment, projection.Signal.PTS())
	adjustmentField := uint40(projection.SectionBytes[4:9]) & 0x01ffffffff
	c.Check(adjustmentField == projAdjustment,
		"字节: pts_adjustment 字段应与输出内容一致 (want 0x%x, got 0x%x)", projAdjustment, adjustmentField)

	keptCommandSequence := append([]byte{projKeepOutputTag}, spliceTimeBytes(true, projT1)...)
	droppedCommandSequence := append([]byte{projDropSourceTag}, spliceTimeBytes(true, projT2)...)
	c.Check(bytes.Contains(projection.SectionBytes, keptCommandSequence),
		"字节: 应包含重编号 tag 与保留组件原 splice_time 的序列 %X", keptCommandSequence)
	c.Check(!bytes.Contains(projection.SectionBytes, droppedCommandSequence),
		"字节: 不应再包含已删组件 tag 0x%02x 与其 splice_time 序列 %X", projDropSourceTag, droppedCommandSequence)

	keptOffsetSequence := (&componentOffset{componentTag: projKeepOutputTag, ptsOffset: projO1}).data()
	droppedOffsetSequence := (&componentOffset{componentTag: projDropSourceTag, ptsOffset: projO2}).data()
	c.Check(bytes.Contains(projection.SectionBytes, keptOffsetSequence),
		"字节: 应包含重编号 descriptor offset 序列 %X", keptOffsetSequence)
	c.Check(!bytes.Contains(projection.SectionBytes, droppedOffsetSequence),
		"字节: 不应包含已删 descriptor offset 序列 %X", droppedOffsetSequence)
	c.Check(bytes.Contains(projection.SectionBytes, programDescriptor),
		"字节: 节目级描述符原始 TLV 应逐字节保留")

	// --- re-read the produced wire bytes and check again ---
	c.Check(projection.WireBytes != nil && projection.WireBytes[0] == 0x00 &&
		len(projection.WireBytes) > 1 && projection.WireBytes[1] == 0xFC,
		"回读: WireBytes 应为指针字段 + 0xFC 起始的完整 section")
	projCheckSectionIntegrity(c, projection.WireBytes[1:], "主场景回读线节")
	reread := projReparse(c, projection.WireBytes, "主场景回读")
	if reread != nil {
		c.Check(reread.Command() == SpliceInsert, "回读: 命令类型应为 SpliceInsert")
		rereadInsert, ok := reread.CommandInfo().(SpliceInsertCommand)
		c.Check(ok, "回读: 命令断言为 SpliceInsertCommand")
		if ok {
			rereadComponents := rereadInsert.Components()
			c.Check(len(rereadComponents) == 1, "回读命令: 应读到 1 个组件, got %d", len(rereadComponents))
			if len(rereadComponents) == 1 {
				c.Check(rereadComponents[0].ComponentTag() == projKeepOutputTag, "回读命令: tag 应为 0x%02x", projKeepOutputTag)
				c.Check(rereadComponents[0].PTS() == projT1, "回读命令: 组件 splice_time 应为 %d", projT1)
			}
		}
		rereadDescriptors := reread.Descriptors()
		c.Check(len(rereadDescriptors) == 2, "回读: 应读到 2 条描述符, got %d", len(rereadDescriptors))
		if len(rereadDescriptors) == 2 {
			rereadComponentDesc := rereadDescriptors[0]
			rereadOffsets := rereadComponentDesc.Components()
			c.Check(len(rereadOffsets) == 1 &&
				rereadOffsets[0].ComponentTag() == projKeepOutputTag &&
				rereadOffsets[0].PTSOffset() == projO1,
				"回读描述符: tag/pts_offset 投影正确")
			c.Check(bytes.Equal(rereadComponentDesc.UPID(), []byte("COMP-UPID-001")), "回读描述符: UPID 保留")
		}
	}

	// --- the input object and bytes must carry no local projection edits ---
	inputInsertAfter := input.CommandInfo().(SpliceInsertCommand)
	c.Check(len(inputInsertAfter.Components()) == 2, "输入对象不变: 原命令仍应有 2 个组件")
	if len(inputInsertAfter.Components()) == 2 {
		c.Check(inputInsertAfter.Components()[0].ComponentTag() == projKeepSourceTag &&
			inputInsertAfter.Components()[0].PTS() == projT1, "输入对象不变: 保留源组件未被改写")
		c.Check(inputInsertAfter.Components()[1].ComponentTag() == projDropSourceTag &&
			inputInsertAfter.Components()[1].PTS() == projT2, "输入对象不变: 删除源组件未被改写")
	}
	if len(input.Descriptors()) == 2 {
		originalOffsets := input.Descriptors()[0].Components()
		c.Check(len(originalOffsets) == 2 &&
			originalOffsets[0].ComponentTag() == projKeepSourceTag && originalOffsets[0].PTSOffset() == projO1 &&
			originalOffsets[1].ComponentTag() == projDropSourceTag && originalOffsets[1].PTSOffset() == projO2,
			"输入对象不变: 原描述符组件 offset 未被改写")
	}
	c.Check(bytes.Equal(wire, wireBefore), "输入字节不变: 投影调用后原始字节切片未被修改")
	c.Check(bytes.Equal(input.Data(), wire[1:]), "输入对象不变: Data() 仍返回原始 section 字节")
}

// ---------------------------------------------------------------------------
// Scenario 2: a section containing only a cancel message is forwarded with
// its original semantics and canonical bytes.
// ---------------------------------------------------------------------------

func checkCancelOnlyProjection(c *taskcheck.C) {
	const cancelEventID uint32 = 0x00000077
	wire := buildProjWire(projWireBuilder{
		ptsAdjustment: 0,
		tier:          0xFFF,
		commandType:   SpliceInsert,
		commandBody:   projCancelInsertBody(cancelEventID),
	})

	before, err := NewSCTE35(wire)
	c.Check(err == nil, "取消场景: 输入解析失败: %v", err)
	if before == nil {
		return
	}
	beforeInsert := before.CommandInfo().(SpliceInsertCommand)
	c.Check(beforeInsert.IsEventCanceled(), "取消场景前置: 输入应为取消 splice_insert")

	mapping, err := NewComponentTagMapping(map[byte]byte{0x01: 0x02})
	c.Check(err == nil, "取消场景: 映射构造失败: %v", err)

	projection, err := ProjectComponentSection(wire, mapping)
	c.Check(err == nil, "取消场景: 投影返回错误: %v", err)
	if projection == nil {
		return
	}
	c.Check(projection.Forward, "取消场景: 取消消息不参与组件筛选, 必须转发")
	projCheckSectionIntegrity(c, projection.SectionBytes, "取消场景输出")
	c.Check(bytes.Equal(projection.SectionBytes, wire[1:]),
		"取消场景: 纯取消 section 重编后应与合法输入逐字节一致 (长度/CRC 随之一致)")
	c.Check(bytes.Equal(projection.WireBytes, wire), "取消场景: 线字节应与输入一致")

	reread := projReparse(c, projection.WireBytes, "取消场景回读")
	if reread != nil {
		rereadInsert, ok := reread.CommandInfo().(SpliceInsertCommand)
		c.Check(ok && rereadInsert.IsEventCanceled(), "取消场景回读: 仍为取消 splice_insert")
		c.Check(rereadInsert.EventID() == cancelEventID, "取消场景回读: event id 保留")
		c.Check(len(reread.Descriptors()) == 0, "取消场景回读: 应无描述符")
	}
	c.Check(before.CommandInfo().(SpliceInsertCommand).IsEventCanceled(), "取消场景: 输入对象未被投影改动")
}

// ---------------------------------------------------------------------------
// Scenario 3: a component-level splice_insert whose tags are all absent from
// the mapping yields an explicit do-not-forward result for the whole section.
// ---------------------------------------------------------------------------

func checkNoCommandComponentsAvailable(c *taskcheck.C) {
	wire := buildProjWire(projWireBuilder{
		ptsAdjustment: 0x00000001,
		tier:          0x000,
		commandType:   SpliceInsert,
		commandBody: projComponentInsertBody(0x00000055, false, 0, false,
			[]projCompTime{{0x31, gots.PTS(1_000_000)}, {0x32, gots.PTS(2_000_000)}},
			0, 0, 0),
		descriptors: [][]byte{projSegDescriptorTLV(0x00000055, 0x7F,
			projComponentDescriptorEventData(0x1F, []projCompOffset{{0x31, 0x1000}}, 0,
				SegUPIDNotUsed, nil, SegDescProviderAdvertisementStart, 0, 0))},
	})

	input, err := NewSCTE35(wire)
	c.Check(err == nil, "无命令组件场景: 输入解析失败: %v", err)
	if input == nil {
		return
	}
	c.Check(len(input.CommandInfo().(SpliceInsertCommand).Components()) == 2,
		"无命令组件场景前置: 输入命令含两个组件")

	// Non-empty, conflict-free mapping that retains only unrelated tags.
	mapping, err := NewComponentTagMapping(map[byte]byte{0x40: 0x01})
	c.Check(err == nil, "无命令组件场景: 映射构造失败: %v", err)

	projection, err := ProjectComponentSection(wire, mapping)
	c.Check(err == nil, "无命令组件场景: 投影返回错误: %v", err)
	c.Check(projection != nil && !projection.Forward,
		"无命令组件场景: 命令组件全部被删时必须明确表示 section 不应转发")
	c.Check(projection != nil && projection.Signal == nil, "无命令组件场景: 丢弃时不应返回重写信令对象")
	c.Check(projection != nil && len(projection.SectionBytes) == 0 && len(projection.WireBytes) == 0,
		"无命令组件场景: 丢弃时不应产生输出字节")

	objectProjection, err := ProjectSCTE35(input, mapping)
	c.Check(err == nil, "无命令组件场景: ProjectSCTE35 返回错误: %v", err)
	c.Check(objectProjection != nil && !objectProjection.Forward && objectProjection.Signal == nil,
		"无命令组件场景: 对象入口同样报告整节丢弃")
	c.Check(len(input.CommandInfo().(SpliceInsertCommand).Components()) == 2,
		"无命令组件场景: 被投影的输入对象仍保留两个组件")

	// An empty mapping is the extreme case and must also drop the section,
	// with no nil/zero-value ambiguity in lookup semantics.
	emptyMapping, err := NewComponentTagMapping(nil)
	c.Check(err == nil, "无命令组件场景: 空映射构造失败: %v", err)
	emptyProjection, err := ProjectComponentSection(wire, emptyMapping)
	c.Check(err == nil, "无命令组件场景: 空映射投影错误: %v", err)
	c.Check(emptyProjection != nil && !emptyProjection.Forward, "无命令组件场景: 空映射下整节应省略")
}

// ---------------------------------------------------------------------------
// Scenario 4: mapping validation rejects two source tags compressed onto one
// output tag, and output tag 0x00 stays unambiguous.
// ---------------------------------------------------------------------------

func checkMappingConflict(c *taskcheck.C) {
	conflicting, err := NewComponentTagMapping(map[byte]byte{0x10: 0x01, 0x20: 0x01})
	c.Check(err != nil, "映射冲突: 两个源 tag 映射到同一出口 tag 必须返回错误")
	c.Check(errors.Is(err, ErrComponentTagMappingConflict),
		"映射冲突: 错误应可通过 errors.Is 匹配 ErrComponentTagMappingConflict, got %v", err)
	c.Check(conflicting.Len() == 0, "映射冲突: 构造失败应返回零值映射")

	zeroOutput, err := NewComponentTagMapping(map[byte]byte{0x0A: 0x00})
	c.Check(err == nil, "映射零值: 出口 tag 0x00 是合法值, 不应报错: %v", err)
	destination, retained := zeroOutput.Map(0x0A)
	c.Check(retained && destination == 0x00,
		"映射零值歧义: 源 0x0A 应显式映射到出口 0x00 (retained=true, dst=0x00), got dst=0x%02x retained=%v",
		destination, retained)
	_, unmapped := zeroOutput.Map(0x0B)
	c.Check(!unmapped, "映射零值歧义: 未登记源 0x0B 必须显式表示已删除 (retained=false)")

	valid, err := NewComponentTagMapping(map[byte]byte{0x01: 0x10, 0x02: 0x20})
	c.Check(err == nil && valid.Len() == 2, "映射冲突: 双射映射应构造成功 (len=%d, err=%v)", valid.Len(), err)
}

// ---------------------------------------------------------------------------
// Scenario 5: an input carrying an unknown (non-segmentation) descriptor keeps
// its raw bytes through projection and re-read, alongside a projected known
// component descriptor and an untouched program-level command.
// ---------------------------------------------------------------------------

func checkUnknownDescriptorPreserved(c *taskcheck.C) {
	const programPTS = gots.PTS(3_000_000)
	midEntries := []projMIDEntry{
		{SegUPIDADI, []byte("BLACKOUT:mid-component")},
		{SegUPADSINFO, []byte("comcast:linear:licenserotation")},
	}
	midDescriptor := projSegDescriptorTLV(0x0000000B, 0x7F,
		projComponentDescriptorMIDEventData(
			[]projCompOffset{{0x71, gots.PTS(0x12345)}}, midEntries,
			SegDescProviderAdvertisementStart, 0, 0))
	unknownTLV := []byte{0x80, 0x06, 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x11}
	wire := buildProjWire(projWireBuilder{
		ptsAdjustment: 0,
		tier:          0xFFF,
		commandType:   SpliceInsert,
		commandBody:   projProgramInsertBody(0x0000000B, true, programPTS, 0, 0, 0),
		descriptors: [][]byte{
			unknownTLV, // unknown private descriptor TLV
			midDescriptor,
		},
	})

	input, err := NewSCTE35(wire)
	c.Check(err == nil, "未知描述符场景: 输入解析失败: %v", err)
	if input == nil {
		return
	}
	c.Check(bytes.Equal(input.(*scte35).otherDescriptorBytes, unknownTLV),
		"未知描述符: 解析路径应保存未知描述符原始 TLV")

	mapping, err := NewComponentTagMapping(map[byte]byte{0x71: 0x07})
	c.Check(err == nil, "未知描述符场景: 映射构造失败: %v", err)

	projection, err := ProjectComponentSection(wire, mapping)
	c.Check(err == nil, "未知描述符场景: 投影错误: %v", err)
	if projection == nil || !projection.Forward {
		c.Check(false, "未知描述符场景: 节目级命令 section 必须转发")
		return
	}
	projCheckSectionIntegrity(c, projection.SectionBytes, "未知描述符场景输出")

	c.Check(bytes.Equal(projection.Signal.(*scte35).otherDescriptorBytes, unknownTLV),
		"未知描述符: 投影对象中未知描述符字节应原样保留")
	c.Check(bytes.Contains(projection.SectionBytes, unknownTLV), "未知描述符: 重编字节应包含未知 TLV")
	c.Check(len(projection.Signal.Descriptors()) == 1,
		"未知描述符: 未知 tag 不应出现在 SegmentationDescriptors 列表中, got %d", len(projection.Signal.Descriptors()))
	if len(projection.Signal.Descriptors()) == 1 {
		projectedMIDDesc := projection.Signal.Descriptors()[0]
		c.Check(projectedMIDDesc.UPIDType() == SegUPIDMID, "MID: 投影后 UPID 类型仍应为 MID(0x0d), got 0x%02x", projectedMIDDesc.UPIDType())
		mid := projectedMIDDesc.MID()
		c.Check(len(mid) == len(midEntries), "MID: 多个 UPID 条目数应保留 (want %d got %d)", len(midEntries), len(mid))
		if len(mid) == len(midEntries) {
			for i, entry := range midEntries {
				c.Check(mid[i].UPIDType() == entry.upidType && bytes.Equal(mid[i].UPID(), entry.upid),
					"MID: 第 %d 个 UPID 类型/字节应保留 (type=0x%02x upid=%q)", i, entry.upidType, entry.upid)
			}
		}
	}

	reread := projReparse(c, projection.WireBytes, "未知描述符场景回读")
	if reread != nil {
		c.Check(bytes.Equal(reread.(*scte35).otherDescriptorBytes, unknownTLV),
			"未知描述符: 重新读回后原始 TLV 完全一致")
		descriptors := reread.Descriptors()
		c.Check(len(descriptors) == 1, "未知描述符回读: 应只有一条分段描述符, got %d", len(descriptors))
		if len(descriptors) == 1 {
			offsets := descriptors[0].Components()
			c.Check(len(offsets) == 1 && offsets[0].ComponentTag() == 0x07 && offsets[0].PTSOffset() == gots.PTS(0x12345),
				"未知描述符回读: 同一份映射仍重写已知组件描述符")
			rereadMID := descriptors[0].MID()
			c.Check(len(rereadMID) == len(midEntries), "MID 回读: 应读到 %d 个 UPID, got %d", len(midEntries), len(rereadMID))
			if len(rereadMID) == len(midEntries) {
				c.Check(rereadMID[0].UPIDType() == SegUPIDADI && string(rereadMID[0].UPID()) == "BLACKOUT:mid-component",
					"MID 回读: 第一个 ADI UPID 保留")
				c.Check(rereadMID[1].UPIDType() == SegUPADSINFO && string(rereadMID[1].UPID()) == "comcast:linear:licenserotation",
					"MID 回读: 第二个 SpliceInfo UPID 保留")
			}
		}
		programInsert, ok := reread.CommandInfo().(SpliceInsertCommand)
		c.Check(ok && programInsert.IsProgramSplice() && programInsert.PTS() == programPTS,
			"未知描述符回读: 节目级 splice_insert 与其 splice_time 保持原语义")
	}
	c.Check(bytes.Equal(input.(*scte35).otherDescriptorBytes, unknownTLV),
		"未知描述符场景: 输入对象的未知描述符字节未被改动")
}

// ---------------------------------------------------------------------------
// Scenario 6: time_signal is always forwarded as a bare command even when its
// last component-level descriptor is removed; surviving descriptors (including
// program-level ones) are projected/kept by the same rules.
// ---------------------------------------------------------------------------

func checkTimeSignalBareForward(c *taskcheck.C) {
	const commandPTS = gots.PTS(0x00089544) // 560452
	const adjustment = gots.PTS(0x0002E520) // 189728; adjusted total = 0xB7264
	timeCommandBody := spliceTimeBytes(true, commandPTS)

	// 6a: time_signal with a two-component descriptor; one tag is remapped,
	// the other deleted, so the descriptor survives with one offset.
	twoComponentDescriptor := projSegDescriptorTLV(0x00000002, 0x7F,
		projComponentDescriptorEventData(0x1F,
			[]projCompOffset{{0x61, 0x1000}, {0x62, 0x2000}}, 0,
			SegUPIDNotUsed, nil, SegDescProviderPOStart, 0, 0))
	wirePartial := buildProjWire(projWireBuilder{
		ptsAdjustment: adjustment,
		tier:          0xFFF,
		commandType:   TimeSignal,
		commandBody:   timeCommandBody,
		descriptors:   [][]byte{twoComponentDescriptor},
	})
	mappingPartial, err := NewComponentTagMapping(map[byte]byte{0x61: 0x06})
	c.Check(err == nil, "time_signal 6a: 映射构造失败: %v", err)
	partial, err := ProjectComponentSection(wirePartial, mappingPartial)
	c.Check(err == nil && partial != nil && partial.Forward, "time_signal 6a: 部分投影应转发")
	if partial != nil {
		projCheckSectionIntegrity(c, partial.SectionBytes, "time_signal 6a 输出")
		adjustmentField := uint40(partial.SectionBytes[4:9]) & 0x01ffffffff
		c.Check(adjustmentField == adjustment, "time_signal 6a: pts_adjustment 字段一致 (want 0x%x got 0x%x)", adjustment, adjustmentField)
		reread := projReparse(c, partial.WireBytes, "time_signal 6a 回读")
		if reread != nil {
			c.Check(reread.Command() == TimeSignal, "time_signal 6a 回读: 命令仍为 TimeSignal")
			c.Check(reread.CommandInfo().PTS() == commandPTS, "time_signal 6a 回读: 命令 pts_time 保留")
			c.Check(reread.PTS() == commandPTS.Add(adjustment),
				"time_signal 6a 回读: 加 adjustment 后的总 PTS 一致 (want %d got %d)", commandPTS.Add(adjustment), reread.PTS())
			descriptors := reread.Descriptors()
			c.Check(len(descriptors) == 1 && len(descriptors[0].Components()) == 1 &&
				descriptors[0].Components()[0].ComponentTag() == 0x06 &&
				descriptors[0].Components()[0].PTSOffset() == gots.PTS(0x1000),
				"time_signal 6a 回读: 描述符按同份映射筛选并重编 tag")
		}
	}

	// 6b: the sole component descriptor references only deleted tags, while a
	// program-level descriptor also rides the section. The component
	// descriptor is omitted by itself and the bare time_signal plus the
	// program descriptor are forwarded.
	soleComponentDescriptor := projSegDescriptorTLV(0x00000003, 0x7F,
		projComponentDescriptorEventData(0x1F,
			[]projCompOffset{{0x62, 0x2000}}, 0,
			SegUPIDUserDefined, []byte("LAST-COMP-UPID"), SegDescProviderAdvertisementEnd, 0x01, 0x01))
	programDescriptor := projSegDescriptorTLV(0x00000004, 0x7F,
		projProgramDescriptorEventData(SegUPIDNotUsed, nil, SegDescProgramEnd, 0x00, 0x00))
	wireBare := buildProjWire(projWireBuilder{
		ptsAdjustment: adjustment,
		tier:          0xFFF,
		commandType:   TimeSignal,
		commandBody:   timeCommandBody,
		descriptors:   [][]byte{soleComponentDescriptor, programDescriptor},
	})
	mappingBare, err := NewComponentTagMapping(map[byte]byte{0x99: 0x01}) // 0x62 is not mapped
	c.Check(err == nil, "time_signal 6b: 映射构造失败: %v", err)
	bare, err := ProjectComponentSection(wireBare, mappingBare)
	c.Check(err == nil, "time_signal 6b: 投影错误: %v", err)
	c.Check(bare != nil && bare.Forward,
		"time_signal 6b: 即使最后一条组件描述符被删, 裸 time_signal 仍必须转发")
	if bare == nil {
		return
	}
	projCheckSectionIntegrity(c, bare.SectionBytes, "time_signal 6b 输出")
	c.Check(bytes.Contains(bare.SectionBytes, programDescriptor), "time_signal 6b: 节目级描述符应保留")
	c.Check(!bytes.Contains(bare.SectionBytes, soleComponentDescriptor),
		"time_signal 6b: 无剩余组件的组件级描述符应仅省略该条")

	commandMarker := append([]byte{byte(TimeSignal)}, timeCommandBody...)
	commandIndex := bytes.Index(bare.SectionBytes, commandMarker)
	c.Check(commandIndex >= 0, "time_signal 6b 字节: 应能定位 time_signal 命令")
	if commandIndex >= 0 {
		loopLengthOffset := commandIndex + len(commandMarker)
		loopLength := int(uint16(bare.SectionBytes[loopLengthOffset])<<8 |
			uint16(bare.SectionBytes[loopLengthOffset+1]))
		c.Check(loopLength == len(programDescriptor),
			"time_signal 6b 字节: descriptor_loop_length=%d 应等于保留描述符长度 %d", loopLength, len(programDescriptor))
	}

	reread := projReparse(c, bare.WireBytes, "time_signal 6b 回读")
	if reread != nil {
		c.Check(reread.Command() == TimeSignal, "time_signal 6b 回读: 仍为 TimeSignal")
		c.Check(reread.HasPTS() && reread.CommandInfo().PTS() == commandPTS,
			"time_signal 6b 回读: 保留的裸命令 pts_time 不变")
		c.Check(reread.PTS() == commandPTS.Add(adjustment),
			"time_signal 6b 回读: pts_adjustment 与命令时间合成的总 PTS 一致 (want %d got %d)",
			commandPTS.Add(adjustment), reread.PTS())
		descriptors := reread.Descriptors()
		c.Check(len(descriptors) == 1, "time_signal 6b 回读: 应只剩一条描述符, got %d", len(descriptors))
		if len(descriptors) == 1 {
			c.Check(descriptors[0].HasProgramSegmentation() &&
				descriptors[0].TypeID() == SegDescProgramEnd &&
				descriptors[0].EventID() == 0x00000004,
				"time_signal 6b 回读: 保留的是节目级 ProgramEnd 描述符")
		}
	}
}
