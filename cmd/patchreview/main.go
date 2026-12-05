// Command patchreview is a local offline patch-review tool.
//
//	patchreview analyze --base base.conf --work work.conf --patch patch.json
//	patchreview apply   --base ... --work ... --patch ... [--choose 0=3] [--state-dir D]
//	patchreview undo    --work work.conf [--state-dir D]
//	patchreview serve   [-addr 127.0.0.1:8787] [-root .] [-state-dir .patchreview-state]
//
// The analyze/apply/undo subcommands are the scriptable core used by
// test/checks.mjs; serve hosts the browser review UI. Both use the same
// internal/patch implementation and the Go standard library only.
package main

import (
	"encoding/json"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"strconv"
	"strings"

	"patchreview/internal/patch"
	"patchreview/internal/server"
)

func main() {
	log.SetPrefix("patchreview: ")
	log.SetFlags(log.LstdFlags | log.Lmicroseconds)
	if len(os.Args) < 2 {
		printUsage()
		os.Exit(2)
	}
	cmd := os.Args[1]
	args := os.Args[2:]
	var err error
	switch cmd {
	case "analyze":
		err = runAnalyze(args)
	case "apply":
		err = runApply(args)
	case "undo":
		err = runUndo(args)
	case "serve":
		err = runServe(args)
	case "help", "-h", "--help":
		printUsage()
	default:
		fmt.Fprintf(os.Stderr, "未知子命令 %q\n\n", cmd)
		printUsage()
		os.Exit(2)
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "错误:", err)
		os.Exit(2)
	}
}

func printUsage() {
	fmt.Fprint(os.Stderr, `补丁审阅器 patchreview（纯 Go 标准库，离线运行）

用法:
  patchreview analyze --base <基线文件> --work <工作副本> --patch <补丁文件> \
      [--choose <块序号>=<候选起始行>]... [--choices-json '{"0":3}']
      输出完整审阅计划 JSON：LCS 映射、候选位置、歧义、重叠、预览行号。

  patchreview apply --base ... --work ... --patch ... \
      [--choose ...] [--choices-json ...] [--state-dir <备份目录>]
      校验通过后先备份原始工作副本，再原子写入；重叠/歧义/未匹配时不写盘。
      退出码: 0 成功; 3 歧义待选; 4 区间重叠; 5 无法定位; 2 用法/IO 错误。

  patchreview undo --work <工作副本> [--state-dir <备份目录>]
      用首次 apply 前的逐字节备份原子恢复。

  patchreview serve [-addr 127.0.0.1:8787] [-root <工作区目录>] \
      [-state-dir <备份目录>]
      启动浏览器审阅应用，打开 http://<addr>/ 。

补丁格式（材料中的简化行补丁）:
  JSON: {"hunks":[[2,"旧行","新行"], [[5,7],["旧1","旧2"],["新1"]]]}
  文本: @@ 2 @@ 换行 -旧行 换行 +新行（多块用多个 @@）
`)
}

// choiceFlag accumulates repeated --choose hunkIndex=candidateStart pairs.
type choiceFlag struct{ m patch.ChoiceMap }

func (f *choiceFlag) String() string {
	if f.m == nil {
		return ""
	}
	parts := make([]string, 0, len(f.m))
	for k, v := range f.m {
		parts = append(parts, strconv.Itoa(k)+"="+strconv.Itoa(v))
	}
	return strings.Join(parts, ",")
}

func (f *choiceFlag) Set(s string) error {
	idx, start, ok := strings.Cut(s, "=")
	if !ok {
		return fmt.Errorf("--choose 格式应为 块序号=候选起始行，得到 %q", s)
	}
	i, err := strconv.Atoi(strings.TrimSpace(idx))
	if err != nil || i < 0 {
		return fmt.Errorf("--choose 块序号必须是非负整数: %q", idx)
	}
	st, err := strconv.Atoi(strings.TrimSpace(start))
	if err != nil || st < 1 {
		return fmt.Errorf("--choose 候选行号必须是 >=1 的整数: %q", start)
	}
	if f.m == nil {
		f.m = patch.ChoiceMap{}
	}
	f.m[i] = st
	return nil
}

func commonFlags(fs *flag.FlagSet, req *patch.ApplyRequest, cf *choiceFlag, choicesJSON *string, stateDir *string) {
	fs.StringVar(&req.BasePath, "base", "", "基线文件路径（必需）")
	fs.StringVar(&req.WorkPath, "work", "", "工作副本路径（必需）")
	fs.StringVar(&req.PatchPath, "patch", "", "简化行补丁文件路径（必需）")
	fs.Var(cf, "choose", "用户选择的候选位置，格式 块序号(从0开始)=工作副本起始行；可重复")
	fs.StringVar(choicesJSON, "choices-json", "", `选择映射 JSON，例如 {"0":3}`)
	fs.StringVar(stateDir, "state-dir", "", "撤销备份目录（默认 $TMPDIR/patchreview-state）")
}

func parseChoices(cf *choiceFlag, choicesJSON string) (patch.ChoiceMap, error) {
	choices := patch.ChoiceMap{}
	for k, v := range cf.m {
		choices[k] = v
	}
	if strings.TrimSpace(choicesJSON) != "" {
		var m patch.ChoiceMap
		if err := json.Unmarshal([]byte(choicesJSON), &m); err != nil {
			return nil, fmt.Errorf("--choices-json 解析失败: %w", err)
		}
		for k, v := range m {
			choices[k] = v
		}
	}
	return choices, nil
}

func printJSON(v any) error {
	enc := json.NewEncoder(os.Stdout)
	enc.SetIndent("", "  ")
	return enc.Encode(v)
}

func runAnalyze(args []string) error {
	fs := flag.NewFlagSet("analyze", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	var req patch.ApplyRequest
	var cf choiceFlag
	var choicesJSON, stateDir string
	commonFlags(fs, &req, &cf, &choicesJSON, &stateDir)
	if err := fs.Parse(args); err != nil {
		return err
	}
	if req.BasePath == "" || req.WorkPath == "" || req.PatchPath == "" {
		return fmt.Errorf("analyze 需要 --base、--work、--patch")
	}
	choices, err := parseChoices(&cf, choicesJSON)
	if err != nil {
		return err
	}
	req.Choices = choices
	req.StateDir = stateDir
	plan, err := patch.Analyze(req)
	if err != nil {
		return err
	}
	return printJSON(plan)
}

func runApply(args []string) error {
	fs := flag.NewFlagSet("apply", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	var req patch.ApplyRequest
	var cf choiceFlag
	var choicesJSON, stateDir string
	commonFlags(fs, &req, &cf, &choicesJSON, &stateDir)
	if err := fs.Parse(args); err != nil {
		return err
	}
	if req.BasePath == "" || req.WorkPath == "" || req.PatchPath == "" {
		return fmt.Errorf("apply 需要 --base、--work、--patch")
	}
	choices, err := parseChoices(&cf, choicesJSON)
	if err != nil {
		return err
	}
	req.Choices = choices
	req.StateDir = stateDir
	rec, err := patch.Apply(req)
	if err != nil {
		return err
	}
	if err := printJSON(rec); err != nil {
		return err
	}
	if !rec.OK {
		switch rec.Code {
		case "overlap":
			os.Exit(4)
		case "ambiguous":
			os.Exit(3)
		case "unmatched":
			os.Exit(5)
		default:
			os.Exit(2)
		}
	}
	return nil
}

func runUndo(args []string) error {
	fs := flag.NewFlagSet("undo", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	work := fs.String("work", "", "工作副本路径（必需）")
	stateDir := fs.String("state-dir", "", "撤销备份目录")
	if err := fs.Parse(args); err != nil {
		return err
	}
	if *work == "" {
		return fmt.Errorf("undo 需要 --work")
	}
	rec, err := patch.Undo(*work, *stateDir)
	if err != nil {
		return err
	}
	if err := printJSON(rec); err != nil {
		return err
	}
	if !rec.OK {
		os.Exit(6)
	}
	return nil
}

func runServe(args []string) error {
	fs := flag.NewFlagSet("serve", flag.ContinueOnError)
	fs.SetOutput(os.Stderr)
	addr := fs.String("addr", "127.0.0.1:8787", "监听地址")
	root := fs.String("root", ".", "工作区根目录（相对路径文件以此为基准）")
	stateDir := fs.String("state-dir", ".patchreview-state", "撤销备份与清单目录")
	if err := fs.Parse(args); err != nil {
		return err
	}
	srv := server.New(*root, *stateDir)
	log.Printf("补丁审阅应用启动: http://%s/  (root=%s state=%s)", *addr, srv.Root, srv.StateDir)
	log.Printf("按 Ctrl+C 停止；全部功能离线运行，不访问网络")
	httpSrv := &http.Server{Addr: *addr, Handler: srv.Handler()}
	if err := httpSrv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
		return err
	}
	return nil
}
