package tools

import (
	"encoding/json"
	"testing"
)

func TestV1Records(t *testing.T) {
	large := "9007199254740991"
	for _, test := range []struct {
		kind  string
		value any
		want  string
	}{
		{"string", `Café "A" \`, `"Café \"A\" \\"`},
		{"string", "title\nmore", ""},
		{"string", "title\x00", ""},
		{"noteIds", []any{"5", large}, "5," + large},
		{"noteIds", []any{"05"}, ""},
		{"noteIds", []any{5}, ""},
		{"audioRegionIds", []any{"7", "7"}, "7,7"}, // KJ decides whether duplicates are legal.
		{"automationPoints", []any{}, "none"},
		{"automationPoints", []any{obj{"value": json.Number("-4"), "tick": json.Number("8")}}, "8:-4"},
		{"automationPoints", []any{obj{"tick": json.Number("8")}}, ""},
		{"keys", []any{}, "-"},
		{"keys", []any{"track:7", "clip:4"}, "track:7,clip:4"},
		{"keys", []any{"track:7,clip:4"}, ""},
	} {
		if got := encode(test.kind, test.value); got != test.want {
			t.Errorf("%s got %q want %q", test.kind, got, test.want)
		}
	}
}
