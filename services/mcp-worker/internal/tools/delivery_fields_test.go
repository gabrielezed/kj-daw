package tools

import (
	"encoding/json"
	"testing"
)

func TestNumberFieldAndPrefix(t *testing.T) {
	field := obj{
		"name": "targetLufs", "type": "number", "optional": true,
		"minimum": json.Number("-70"), "maximum": json.Number("0"), "prefix": "lufs",
	}
	if !knownField(field) {
		t.Fatal("number should be a known field")
	}
	s := schema(field)
	if s["type"] != "number" || s["minimum"] != json.Number("-70") || s["maximum"] != json.Number("0") {
		t.Fatalf("unexpected number schema: %#v", s)
	}
	if got := fieldPart(field, json.Number("-18.5")); got != "lufs -18.5" {
		t.Fatalf("unexpected prefixed part: %q", got)
	}
	for _, bad := range []any{"-18.5", true, json.Number("abc"), json.Number("1e999"), json.Number("NaN")} {
		if got := encode("number", bad); got != "" {
			t.Fatalf("accepted invalid number %#v as %q", bad, got)
		}
	}
	if got := describeField(field); got != "number (-70..0)" {
		t.Fatalf("unexpected description: %q", got)
	}
}
