package interp

// TokenKind 标识词法单元的种类。
type TokenKind int

const (
	TEOF TokenKind = iota
	TIdent
	TInt
	TLParen
	TRParen
	TComma
	TLBrace
	TRBrace
	TSemicolon
	TPlus
	TMinus
	TStar
	TSlash
	TPercent
	TLt
	TGt
	TLe
	TGe
	TEq
	TNe
	TAssign
	TBang
)

// Token 是一个带源码位置的词法单元。
type Token struct {
	Kind TokenKind
	Text string
	Pos  Position
}

func (t Token) String() string {
	if t.Text != "" {
		return t.Text
	}
	return t.Kind.String()
}

func (k TokenKind) String() string {
	if int(k) >= 0 && int(k) < len(kindNames) {
		return kindNames[k]
	}
	return "token?"
}

var kindNames = [...]string{
	TEOF: "文件结束", TIdent: "标识符", TInt: "整数",
	TLParen: "(", TRParen: ")", TComma: ",", TLBrace: "{", TRBrace: "}", TSemicolon: ";",
	TPlus: "+", TMinus: "-", TStar: "*", TSlash: "/", TPercent: "%",
	TLt: "<", TGt: ">", TLe: "<=", TGe: ">=", TEq: "==", TNe: "!=",
	TAssign: "=", TBang: "!",
}
