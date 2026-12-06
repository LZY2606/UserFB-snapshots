// Package demos holds the bundled layouts used by the editor and the checks.
// They are plain data so the browser and the Go service see the same table.
package demos

import (
	"encoding/json"
	"fmt"

	"layoutlab/internal/layout"
)

// Accent is the acute / circumflex / diaeresis demo. Prefix states carry a
// fallback so an unmatched ordinary key prints the standalone mark and then
// replays the key at the root.
func Accent() *layout.Layout {
	return &layout.Layout{
		Schema:    1,
		ID:        "demo-accents",
		Name:      "重音演示 (Accents)",
		RootState: "root",
		Keys: []layout.Key{
			{ID: "a", Base: "a", Shift: "A", Kind: "letter"},
			{ID: "e", Base: "e", Shift: "E", Kind: "letter"},
			{ID: "i", Base: "i", Shift: "I", Kind: "letter"},
			{ID: "o", Base: "o", Shift: "O", Kind: "letter"},
			{ID: "u", Base: "u", Shift: "U", Kind: "letter"},
			{ID: "x", Base: "x", Shift: "X", Kind: "letter"},
			{ID: "acute", Base: "´", Shift: "´", Kind: "dead"},
			{ID: "grave", Base: "`", Shift: "`", Kind: "dead"},
			{ID: "circumflex", Base: "ˆ", Shift: "ˆ", Kind: "dead"},
			{ID: "diaeresis", Base: "¨", Shift: "¨", Kind: "dead"},
			{ID: "space", Base: " ", Shift: " ", Kind: "letter"},
		},
		States: []layout.State{
			{
				ID: "root", Name: "Root", Kind: layout.KindRoot,
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "e"},
					{Key: "i", Layer: layout.LayerBase, To: "root", Output: "i"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "o"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "u"},
					{Key: "x", Layer: layout.LayerBase, To: "root", Output: "x"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "A"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "E"},
					{Key: "i", Layer: layout.LayerShift, To: "root", Output: "I"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "O"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "U"},
					{Key: "x", Layer: layout.LayerShift, To: "root", Output: "X"},
					{Key: "space", Layer: layout.LayerBase, To: "root", Output: " "},
					{Key: "space", Layer: layout.LayerShift, To: "root", Output: " "},
					{Key: "acute", Layer: layout.LayerBase, To: "acute", Output: ""},
					{Key: "acute", Layer: layout.LayerShift, To: "acute", Output: ""},
					{Key: "grave", Layer: layout.LayerBase, To: "grave", Output: ""},
					{Key: "grave", Layer: layout.LayerShift, To: "grave", Output: ""},
					{Key: "circumflex", Layer: layout.LayerBase, To: "circumflex", Output: ""},
					{Key: "circumflex", Layer: layout.LayerShift, To: "circumflex", Output: ""},
					{Key: "diaeresis", Layer: layout.LayerBase, To: "diaeresis", Output: ""},
					{Key: "diaeresis", Layer: layout.LayerShift, To: "diaeresis", Output: ""},
				},
			},
			{
				ID: "acute", Name: "Acute", Kind: layout.KindPrefix, Fallback: "´",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "á"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "é"},
					{Key: "i", Layer: layout.LayerBase, To: "root", Output: "í"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ó"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ú"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "Á"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "É"},
					{Key: "i", Layer: layout.LayerShift, To: "root", Output: "Í"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ó"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ú"},
					{Key: "acute", Layer: layout.LayerBase, To: "acute", Output: ""},
					{Key: "acute", Layer: layout.LayerShift, To: "acute", Output: ""},
				},
			},
			{
				ID: "grave", Name: "Grave", Kind: layout.KindPrefix, Fallback: "`",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "à"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "è"},
					{Key: "i", Layer: layout.LayerBase, To: "root", Output: "ì"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ò"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ù"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "À"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "È"},
					{Key: "i", Layer: layout.LayerShift, To: "root", Output: "Ì"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ò"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ù"},
					{Key: "grave", Layer: layout.LayerBase, To: "grave", Output: ""},
					{Key: "grave", Layer: layout.LayerShift, To: "grave", Output: ""},
				},
			},
			{
				ID: "circumflex", Name: "Circumflex", Kind: layout.KindPrefix, Fallback: "ˆ",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "â"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "ê"},
					{Key: "i", Layer: layout.LayerBase, To: "root", Output: "î"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ô"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "û"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "Â"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "Ê"},
					{Key: "i", Layer: layout.LayerShift, To: "root", Output: "Î"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ô"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Û"},
					{Key: "circumflex", Layer: layout.LayerBase, To: "circumflex", Output: ""},
					{Key: "circumflex", Layer: layout.LayerShift, To: "circumflex", Output: ""},
				},
			},
			{
				ID: "diaeresis", Name: "Diaeresis", Kind: layout.KindPrefix, Fallback: "¨",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "ä"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "ë"},
					{Key: "i", Layer: layout.LayerBase, To: "root", Output: "ï"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ö"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ü"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "Ä"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "Ë"},
					{Key: "i", Layer: layout.LayerShift, To: "root", Output: "Ï"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ö"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ü"},
					{Key: "diaeresis", Layer: layout.LayerBase, To: "diaeresis", Output: ""},
					{Key: "diaeresis", Layer: layout.LayerShift, To: "diaeresis", Output: ""},
				},
			},
		},
	}
}

// Double is the two-level prefix demo: grave then acute composes a stacked
// accent. It exercises candidate preview, Backspace retreat and unmatched-key
// fallback across two pending levels.
func Double() *layout.Layout {
	return &layout.Layout{
		Schema:    1,
		ID:        "demo-double",
		Name:      "双前缀演示 (Double prefix)",
		RootState: "root",
		Keys: []layout.Key{
			{ID: "a", Base: "a", Shift: "A", Kind: "letter"},
			{ID: "e", Base: "e", Shift: "E", Kind: "letter"},
			{ID: "o", Base: "o", Shift: "O", Kind: "letter"},
			{ID: "u", Base: "u", Shift: "U", Kind: "letter"},
			{ID: "x", Base: "x", Shift: "X", Kind: "letter"},
			{ID: "acute", Base: "´", Shift: "´", Kind: "dead"},
			{ID: "grave", Base: "`", Shift: "`", Kind: "dead"},
			{ID: "space", Base: " ", Shift: " ", Kind: "letter"},
		},
		States: []layout.State{
			{
				ID: "root", Name: "Root", Kind: layout.KindRoot,
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "e"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "o"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "u"},
					{Key: "x", Layer: layout.LayerBase, To: "root", Output: "x"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "A"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "E"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "O"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "U"},
					{Key: "x", Layer: layout.LayerShift, To: "root", Output: "X"},
					{Key: "space", Layer: layout.LayerBase, To: "root", Output: " "},
					{Key: "space", Layer: layout.LayerShift, To: "root", Output: " "},
					{Key: "acute", Layer: layout.LayerBase, To: "acute", Output: ""},
					{Key: "acute", Layer: layout.LayerShift, To: "acute", Output: ""},
					{Key: "grave", Layer: layout.LayerBase, To: "grave", Output: ""},
					{Key: "grave", Layer: layout.LayerShift, To: "grave", Output: ""},
				},
			},
			{
				ID: "acute", Name: "Acute", Kind: layout.KindPrefix, Fallback: "´",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "á"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "é"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ó"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ú"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "Á"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "É"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ó"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ú"},
					{Key: "grave", Layer: layout.LayerBase, To: "acute-grave", Output: ""},
					{Key: "grave", Layer: layout.LayerShift, To: "acute-grave", Output: ""},
					{Key: "acute", Layer: layout.LayerBase, To: "double", Output: ""},
					{Key: "acute", Layer: layout.LayerShift, To: "double", Output: ""},
				},
			},
			{
				ID: "grave", Name: "Grave", Kind: layout.KindPrefix, Fallback: "`",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "à"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "è"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ò"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ù"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "À"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "È"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ò"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ù"},
					{Key: "acute", Layer: layout.LayerBase, To: "grave-acute", Output: ""},
					{Key: "acute", Layer: layout.LayerShift, To: "grave-acute", Output: ""},
				},
			},
			{
				ID: "acute-grave", Name: "Acute then Grave", Kind: layout.KindPrefix, Fallback: "`",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "á̀"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "é̀"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ó̀"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ú̀"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "Á́̀"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "É́̀"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ó́̀"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ú́̀"},
				},
			},
			{
				ID: "double", Name: "Double Acute", Kind: layout.KindPrefix, Fallback: "´",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "a̋"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "e̋"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ő"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ű"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "A̋"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "E̋"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ő"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ű"},
				},
			},
			{
				ID: "grave-acute", Name: "Grave then Acute", Kind: layout.KindPrefix, Fallback: "´",
				Edges: []layout.Edge{
					{Key: "a", Layer: layout.LayerBase, To: "root", Output: "à́"},
					{Key: "e", Layer: layout.LayerBase, To: "root", Output: "è́"},
					{Key: "o", Layer: layout.LayerBase, To: "root", Output: "ò́"},
					{Key: "u", Layer: layout.LayerBase, To: "root", Output: "ù́"},
					{Key: "a", Layer: layout.LayerShift, To: "root", Output: "À́"},
					{Key: "e", Layer: layout.LayerShift, To: "root", Output: "È́"},
					{Key: "o", Layer: layout.LayerShift, To: "root", Output: "Ò́"},
					{Key: "u", Layer: layout.LayerShift, To: "root", Output: "Ù́"},
				},
			},
		},
	}
}

// All returns the bundled layouts keyed by id.
func All() map[string]*layout.Layout {
	return map[string]*layout.Layout{
		Accent().ID: Accent(),
		Double().ID: Double(),
	}
}

// JSON returns indented JSON for a layout.
func JSON(l *layout.Layout) string {
	b, err := json.MarshalIndent(l, "", "  ")
	if err != nil {
		panic(fmt.Sprintf("demo json: %v", err))
	}
	return string(b) + "\n"
}

// Ordered returns the bundled layouts in display order.
func Ordered() []*layout.Layout { return []*layout.Layout{Accent(), Double()} }

// Lookup finds a bundled layout by id.
func Lookup(id string) (*layout.Layout, bool) {
	for _, l := range Ordered() {
		if l.ID == id {
			return l, true
		}
	}
	return nil, false
}
