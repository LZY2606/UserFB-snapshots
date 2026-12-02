package audit

import (
	"fmt"
	"html"
	"io"
	"strings"
)

// Query identifies one option lookup for the page's source section.
type Query struct {
	Alias string
	Key   string
}

// HTMLPage renders a self-contained, offline compliance page for the
// snapshot: the Include relationship graph (source edges first), the
// one-byte-per-leaf binding with digests, preserved zero-match rules,
// and option sources resolved solely from this snapshot. The output
// contains no external links, scripts or stylesheets.
func (s *Snapshot) HTMLPage(queries ...Query) string {
	var b strings.Builder
	s.WriteHTMLPage(&b, queries...)
	return b.String()
}

// WriteHTMLPage writes the page to w.
func (s *Snapshot) WriteHTMLPage(w io.Writer, queries ...Query) {
	fmt.Fprintf(w, `<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>SSH 配置合规快照</title>
<style>
:root { color-scheme: light dark; }
body { font: 14px/1.5 -apple-system, "Segoe UI", Roboto, "PingFang SC", "Microsoft YaHei", sans-serif; margin: 0; padding: 24px; }
h1 { font-size: 20px; margin: 0 0 4px; }
h2 { font-size: 16px; margin: 28px 0 8px; border-bottom: 1px solid #8884; padding-bottom: 4px; }
.meta { color: #666; margin-bottom: 16px; }
table { border-collapse: collapse; width: 100%%; margin: 8px 0; }
th, td { border: 1px solid #8884; padding: 6px 8px; text-align: left; vertical-align: top; }
th { background: #8882; }
code, .mono { font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; font-size: 12.5px; }
.dim { color: #777; }
.tag { display: inline-block; padding: 1px 7px; border-radius: 10px; background: #8882; font-size: 12px; }
.empty { color: #a33; }
.ok { color: #1a7f37; }
.src { background: #8881; border-left: 3px solid #2b6cb0; padding: 8px 12px; margin: 8px 0; }
footer { margin-top: 32px; color: #777; font-size: 12px; }
</style>
</head>
<body>
<h1>SSH 配置离线合规页面</h1>
<div class="meta">主配置规范名：<code>%s</code> ｜ 叶子 %d ｜ Include 来源边 %d ｜ 逻辑规则 %d（零匹配 %d）｜ 读取字节调用 %d ｜ MatchSet 调用 %d</div>
`, esc(s.MainName), len(s.Leaves), len(s.Edges), len(s.Rules), len(s.ZeroMatchRules()), s.FileReads, s.RuleCalls)

	// Section 1: Include relationships.
	fmt.Fprintf(w, "<h2>1. 已审核配置的 Include 关系（来源边）</h2>\n")
	fmt.Fprintf(w, "<table><thead><tr><th>#</th><th>来源文件</th><th>行</th><th>Include 规则</th><th>令牌序</th><th>匹配序</th><th>指向叶子</th><th>叶子读取序</th><th>叶子摘要</th></tr></thead><tbody>\n")
	for _, e := range s.Edges {
		sha := ""
		seq := -1
		if leaf, ok := s.Leaves[e.Child]; ok {
			sha = shortSHA(leaf.SHA256)
			seq = leaf.ReadSeq
		}
		fmt.Fprintf(w, "<tr><td>%d</td><td class=\"mono\">%s</td><td>%d</td><td class=\"mono\">%s</td><td>%d</td><td>%d</td><td class=\"mono\">%s</td><td>%d</td><td class=\"mono\">%s</td></tr>\n",
			e.ID, esc(e.Parent), e.Line, esc(e.Rule), e.TokenIndex, e.MatchIndex, esc(e.Child), seq, esc(sha))
	}
	fmt.Fprintf(w, "</tbody></table>\n")

	// Section 2: leaf byte/digest bindings.
	fmt.Fprintf(w, "<h2>2. 叶子字节与摘要绑定（每个规范名仅一份）</h2>\n")
	fmt.Fprintf(w, "<table><thead><tr><th>读取序</th><th>规范逻辑名</th><th>深度</th><th>字节数</th><th>SHA-256</th><th>来源边数</th></tr></thead><tbody>\n")
	for _, name := range s.LeafOrder {
		lf := s.Leaves[name]
		fmt.Fprintf(w, "<tr><td>%d</td><td class=\"mono\">%s</td><td>%d</td><td>%d</td><td class=\"mono\">%s</td><td>%d</td></tr>\n",
			lf.ReadSeq, esc(lf.Name), lf.Depth, lf.Size, esc(lf.SHA256), len(s.EdgesTo(name)))
	}
	fmt.Fprintf(w, "</tbody></table>\n")

	// Section 3: zero-match rules and their Include lines.
	zr := s.ZeroMatchRules()
	fmt.Fprintf(w, "<h2>3. 零匹配规则及其 Include 行（保存范围内）</h2>\n")
	if len(zr) == 0 {
		fmt.Fprintf(w, "<p class=\"dim\">无零匹配规则。</p>\n")
	} else {
		fmt.Fprintf(w, "<table><thead><tr><th>规则</th><th>所在文件</th><th>Include 行</th><th>列</th><th>状态</th></tr></thead><tbody>\n")
		for _, r := range zr {
			fmt.Fprintf(w, "<tr><td class=\"mono\">%s</td><td class=\"mono\">%s</td><td>%d</td><td>%d</td><td><span class=\"tag empty\">零匹配</span> Include 行已保留</td></tr>\n",
				esc(r.Rule), esc(r.Parent), r.Line, r.Column)
		}
		fmt.Fprintf(w, "</tbody></table>\n")
	}

	// Section 4: option sources from the same snapshot.
	fmt.Fprintf(w, "<h2>4. 选项来源（同一审核快照，first-value 与文件顺序）</h2>\n")
	if len(queries) == 0 {
		fmt.Fprintf(w, "<p class=\"dim\">未指定查询；调用 Snapshot.Resolve(alias, key) 或 ResolveAll 后可在此渲染来源。</p>\n")
	}
	for _, q := range queries {
		src, err := s.Resolve(q.Alias, q.Key)
		if err != nil {
			fmt.Fprintf(w, "<div class=\"src\">查询 <code>%s</code> / <code>%s</code> 解析失败：%s</div>\n", esc(q.Alias), esc(q.Key), esc(err.Error()))
			continue
		}
		if !src.Found {
			fmt.Fprintf(w, "<div class=\"src\">查询主机 <code>%s</code> 的选项 <code>%s</code>：<span class=\"dim\">快照内无匹配值</span></div>\n",
				esc(q.Alias), esc(q.Key))
			continue
		}
		path := strings.Join(src.Path, " → ")
		hops := make([]string, 0, len(src.Hops))
		for _, h := range src.Hops {
			hops = append(hops, fmt.Sprintf("%s:%d %s→%s", h.Parent, h.Line, h.Rule, h.Child))
		}
		fmt.Fprintf(w, "<div class=\"src\">查询主机 <code>%s</code> 的选项 <code>%s</code>：值 <strong>%s</strong><br>"+
			"来源叶子 <code>%s</code> 第 %d 行（键原文 <code>%s</code>，读取序 %d）<br>"+
			"叶子链：<code>%s</code><br>"+
			"Include 路径：<code>%s</code></div>\n",
			esc(q.Alias), esc(q.Key), esc(src.Value),
			esc(src.Leaf), src.Line, esc(src.KeyText), src.ReadSeq,
			esc(path), esc(strings.Join(hops, " ｜ ")))
	}

	fmt.Fprintf(w, `<footer>本页面由 audit 包从调用方只读加载接口确认的快照生成；选项值使用 github.com/kevinburke/ssh_config 的 first-value 规则与快照记录的字节顺序求出，`+
		`生成报告过程中不重新打开文件、不读取默认 ssh 目录、不启动 ssh 或连接目标。</footer>
</body>
</html>
`)
}

func esc(s string) string { return html.EscapeString(s) }

func shortSHA(full string) string {
	if len(full) <= 12 {
		return full
	}
	return full[:12]
}
