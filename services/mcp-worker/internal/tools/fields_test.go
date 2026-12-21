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
		{"noteList", []any{}, "none"},
		{"noteList", []any{
			[]any{json.Number("0"), json.Number("480"), json.Number("60"), json.Number("100")},
			[]any{json.Number("480"), json.Number("240"), json.Number("64"), json.Number("90")},
		}, "0,480,60,100;480,240,64,90"},
		{"noteList", []any{[]any{json.Number("0"), json.Number("480"), json.Number("60")}}, ""},
		{"noteList", []any{[]any{json.Number("0"), json.Number("480"), "60", json.Number("100")}}, ""},
		{"noteList", "0,480,60,100", ""},
	} {
		if got := encode(test.kind, test.value); got != test.want {
			t.Errorf("%s got %q want %q", test.kind, got, test.want)
		}
	}
}

func TestNoteListSchema(t *testing.T) {
	f := obj{"name": "notes", "type": "noteList", "minItems": json.Number("1"), "maxItems": json.Number("128")}
	if !knownField(f) {
		t.Fatal("noteList should be a known field")
	}
	s := schema(f)
	if s["type"] != "array" || s["minItems"] != json.Number("1") || s["maxItems"] != json.Number("128") {
		t.Fatalf("unexpected noteList schema: %#v", s)
	}
	items := dict(s["items"])
	if items["type"] != "array" || items["minItems"] != 4 || items["maxItems"] != 4 || len(list(items["prefixItems"])) != 4 {
		t.Fatalf("unexpected noteList tuple schema: %#v", items)
	}
}

