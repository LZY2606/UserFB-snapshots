package interp

// lexer 把源码切分为词法单元。数字在语法分析阶段才做范围检查，
// 这里只负责识别字符。
type lexer struct {
	src    string
	line   int
	col    int
	offset int
}

func lex(src string) ([]Token, error) {
	l := &lexer{src: src, line: 1, col: 1}
	var toks []Token
	for {
		l.skipSpaceAndComments()
		if l.offset >= len(l.src) {
			toks = append(toks, Token{Kind: TEOF, Pos: l.pos()})
			return toks, nil
		}
		start := l.pos()
		ch := l.src[l.offset]
		switch {
		case isDigit(ch):
			text := l.while(isDigit)
			toks = append(toks, Token{Kind: TInt, Text: text, Pos: start})
		case isIdentStart(ch):
			text := l.while(isIdentPart)
			toks = append(toks, Token{Kind: TIdent, Text: text, Pos: start})
		default:
			tok, err := l.symbol(start)
			if err != nil {
				return nil, err
			}
			toks = append(toks, tok)
		}
	}
}

func (l *lexer) symbol(start Position) (Token, error) {
	// 先取当前字符再前进，避免在源码末尾前进后越界读取。
	ch := l.src[l.offset]
	one := func(k TokenKind) Token {
		l.advance()
		return Token{Kind: k, Text: string(ch), Pos: start}
	}
	switch ch {
	case '(':
		return one(TLParen), nil
	case ')':
		return one(TRParen), nil
	case ',':
		return one(TComma), nil
	case '{':
		return one(TLBrace), nil
	case '}':
		return one(TRBrace), nil
	case ';':
		return one(TSemicolon), nil
	case '+':
		return one(TPlus), nil
	case '-':
		return one(TMinus), nil
	case '*':
		return one(TStar), nil
	case '/':
		return one(TSlash), nil
	case '%':
		return one(TPercent), nil
	case '<':
		l.advance()
		if l.match('=') {
			return Token{Kind: TLe, Text: "<=", Pos: start}, nil
		}
		return Token{Kind: TLt, Text: "<", Pos: start}, nil
	case '>':
		l.advance()
		if l.match('=') {
			return Token{Kind: TGe, Text: ">=", Pos: start}, nil
		}
		return Token{Kind: TGt, Text: ">", Pos: start}, nil
	case '=':
		l.advance()
		if l.match('=') {
			return Token{Kind: TEq, Text: "==", Pos: start}, nil
		}
		return Token{Kind: TAssign, Text: "=", Pos: start}, nil
	case '!':
		l.advance()
		if l.match('=') {
			return Token{Kind: TNe, Text: "!=", Pos: start}, nil
		}
		return Token{Kind: TBang, Text: "!", Pos: start}, nil
	default:
		return Token{}, errorAt(start, "无法识别的字符 %q", string(ch))
	}
}

func (l *lexer) skipSpaceAndComments() {
	for l.offset < len(l.src) {
		ch := l.src[l.offset]
		if ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' {
			l.advance()
			continue
		}
		// 行注释 //...
		if ch == '/' && l.offset+1 < len(l.src) && l.src[l.offset+1] == '/' {
			for l.offset < len(l.src) && l.src[l.offset] != '\n' {
				l.advance()
			}
			continue
		}
		return
	}
}

func (l *lexer) while(pred func(byte) bool) string {
	start := l.offset
	for l.offset < len(l.src) && pred(l.src[l.offset]) {
		l.advance()
	}
	return l.src[start:l.offset]
}

func (l *lexer) match(ch byte) bool {
	if l.offset < len(l.src) && l.src[l.offset] == ch {
		l.advance()
		return true
	}
	return false
}

func (l *lexer) advance() {
	if l.offset < len(l.src) && l.src[l.offset] == '\n' {
		l.line++
		l.col = 1
	} else {
		l.col++
	}
	l.offset++
}

func (l *lexer) pos() Position {
	return Position{Line: l.line, Column: l.col, Offset: l.offset}
}

func isDigit(ch byte) bool { return ch >= '0' && ch <= '9' }
func isIdentStart(ch byte) bool {
	return ch == '_' || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
}
func isIdentPart(ch byte) bool { return isIdentStart(ch) || isDigit(ch) }
