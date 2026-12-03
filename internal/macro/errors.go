// Package macro 实现文档宏的限定指令解释器。
//
// 宏语言只有四条顶层指令：
//
//	set(field, value)            设置当前文档字段
//	read(field)                  读取当前文档字段（也可作为表达式内嵌）
//	write(relativePath, bytes)    写入工作区相对路径（仅新文件）
//	attach(id)                   引用已授予的附件（也可作为表达式内嵌）
//
// 表达式仅支持字面量、read/attach 纯读取调用、括号与 "+" 字符串拼接，
// 没有循环、条件、导入、求值或任何系统/网络能力。解释过程是一次确定性的
// 静态展开：每条指令恰好产生一个计划项，预览与（未来的）执行都只消费
// 这次展开得到的具体操作，不会再次解释宏源码。
package macro

import "fmt"

// ParseError 表示宏源码的语法错误，Line/Col 从 1 开始。
type ParseError struct {
	Line int
	Col  int
	Msg  string
}

func (e *ParseError) Error() string {
	return fmt.Sprintf("宏语法错误（第 %d 行第 %d 列）：%s", e.Line, e.Col, e.Msg)
}

// Issue 是一条可展示、可机器判定的策略/运行时问题。
type Issue struct {
	Line    int    `json:"line"`
	Code    string `json:"code"`
	Message string `json:"message"`
	Path    string `json:"path,omitempty"`
}

// Reject 表示宏在预览阶段被策略或权限拒绝（不会产生计划）。
type Reject struct {
	Issues []Issue `json:"issues"`
}

func (e *Reject) Error() string {
	if len(e.Issues) == 0 {
		return "宏被拒绝"
	}
	return e.Issues[0].Message
}

// NewReject 构造一个拒绝结果。
func NewReject(issues ...Issue) *Reject {
	return &Reject{Issues: issues}
}

func issue(line int, code, msg string) Issue {
	return Issue{Line: line, Code: code, Message: msg}
}

// 策略问题码（同时作为 HTTP API 的 code 来源之一）。
const (
	CodeFieldNotPermitted    = "FIELD_NOT_PERMITTED"
	CodeFieldNotFound        = "FIELD_NOT_FOUND"
	CodeAttachmentNotGranted = "ATTACHMENT_NOT_GRANTED"
	CodeAttachmentReadFailed = "ATTACHMENT_READ_FAILED"
	CodePathEmpty            = "PATH_EMPTY"
	CodePathAbsolute         = "PATH_ABSOLUTE"
	CodePathEscape           = "PATH_ESCAPE"
	CodeSymlinkForbidden     = "SYMLINK_FORBIDDEN"
	CodePathTargetExists     = "PATH_TARGET_EXISTS"
	CodeOutputOverwritesDoc  = "OUTPUT_OVERWRITES_SOURCE"
	CodePathInvalid          = "PATH_INVALID"
	CodeContentNotEncodable  = "CONTENT_NOT_ENCODABLE"
)
