package main

import (
	"errors"
	"fmt"
	"strings"

	"github.com/BurntSushi/toml"
)

func main() {
	input := "label='fixture-label'\nmode=[\n"
	var config map[string]any
	_, err := toml.Decode(input, &config)
	var parse toml.ParseError
	if !errors.As(err, &parse) || parse.Position.Line != 2 ||
		!strings.Contains(parse.ErrorWithPosition(), "fixture-label") {
		panic(fmt.Sprint(err))
	}
	fmt.Println("TOML parse diagnostic carries the benign preceding line")
}
