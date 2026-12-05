package main

import (
	"fmt"
	"strings"
)

// validateDocuments 检查两份文档自身的块 ID 非空且在各自文档内唯一。
func validateDocuments(docs ...Document) []string {
	var errs []string
	for _, d := range docs {
		if strings.TrimSpace(d.ID) == "" {
			errs = append(errs, "存在缺少 id 的文档")
			continue
		}
		seen := make(map[string]bool, len(d.Blocks))
		for i, b := range d.Blocks {
			if strings.TrimSpace(b.ID) == "" {
				errs = append(errs, fmt.Sprintf("文档 %s 第 %d 个块缺少 id", d.ID, i+1))
				continue
			}
			if seen[b.ID] {
				errs = append(errs, fmt.Sprintf("文档 %s 块 id 重复：%s", d.ID, b.ID))
			}
			seen[b.ID] = true
		}
	}
	return errs
}

// validateMapping 校验人工块对应表，规则与 web/engine.mjs 的 validateMapping 一致：
//  1. 组 id 唯一；每组左右不得同时为空；
//  2. 引用的块必须存在于对应文档；
//  3. 同一块在同一侧不得被多个组共享；
//  4. 按 groups 顺序拼接每侧块 id，其文档位置必须严格递增（顺序不能交叉）。
func validateMapping(docs map[string]Document, m Mapping) []string {
	var errs []string
	if len(m.Groups) == 0 {
		errs = append(errs, "对应表没有任何组")
	}

	positions := map[string]map[string]int{}
	for docID, d := range docs {
		pos := make(map[string]int, len(d.Blocks))
		for i, b := range d.Blocks {
			pos[b.ID] = i
		}
		positions[docID] = pos
	}

	groupIDs := make(map[string]bool)
	used := map[string]map[string]bool{
		"left":  {},
		"right": {},
	}

	for gi, g := range m.Groups {
		gid := g.ID
		if gid == "" {
			gid = fmt.Sprintf("#%d", gi+1)
			errs = append(errs, fmt.Sprintf("第 %d 组缺少 id", gi+1))
		} else if groupIDs[gid] {
			errs = append(errs, fmt.Sprintf("组 id 重复：%s", gid))
		}
		groupIDs[gid] = true

		if len(g.Left) == 0 && len(g.Right) == 0 {
			errs = append(errs, fmt.Sprintf("组 %s 左右两侧同时为空", gid))
		}

		sides := []struct {
			name  string
			docID string
			ids   []string
		}{
			{"left", "original", g.Left},
			{"right", "rewrite", g.Right},
		}
		for _, side := range sides {
			pos := positions[side.docID]
			prev := -1
			for _, bid := range side.ids {
				if strings.TrimSpace(bid) == "" {
					errs = append(errs, fmt.Sprintf("组 %s %s 侧含空块 id", gid, side.name))
					continue
				}
				p, ok := pos[bid]
				if !ok {
					errs = append(errs, fmt.Sprintf("组 %s 引用了%s中不存在的块：%s",
						gid, sideLabel(side.name), bid))
					continue
				}
				if used[side.name][bid] {
					errs = append(errs, fmt.Sprintf("块 %s 在%s被多个组共享", bid, sideLabel(side.name)))
				}
				used[side.name][bid] = true
				if p <= prev {
					errs = append(errs, fmt.Sprintf("组 %s 的 %s 侧块顺序与文档顺序不一致：%s（位置 %d ≤ %d）",
						gid, side.name, bid, p, prev))
				}
				prev = p
			}
		}
	}

	// 跨组非交叉：整侧按组序拼接后位置必须严格递增。
	for _, side := range []struct{ name, docID string }{{"left", "original"}, {"right", "rewrite"}} {
		pos := positions[side.docID]
		prev := -1
		for _, g := range m.Groups {
			ids := g.Left
			if side.name == "right" {
				ids = g.Right
			}
			for _, bid := range ids {
				p, ok := pos[bid]
				if !ok {
					continue // 未知 id 已在上面报错
				}
				if p <= prev {
					errs = append(errs, fmt.Sprintf("对应组顺序在%s交叉：块 %s（文档位置 %d）晚于更靠后的组序",
						sideLabel(side.name), bid, p))
				}
				prev = p
			}
		}
	}

	return errs
}

func sideLabel(side string) string {
	if side == "left" {
		return "原文"
	}
	return "改写版"
}
