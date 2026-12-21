package tools

import (
	"encoding/json"
	"regexp"
	"strings"
	"unicode"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

func typ(t string) obj { return obj{"type": t} }

func str() obj { return typ("string") }

func enum(values any) obj { return obj{"type": "string", "enum": values} }

func object(props obj, required ...string) obj {
	s := obj{"type": "object", "properties": props, "additionalProperties": false}
	if len(required) > 0 {
		s["required"] = required
	}
	return s
}

func knownField(f obj) bool {
	t := get(f, "type")
	switch t {
	case "batch":
		return f["follows"] == "KJ-EDIT 1"
	case "id", "revision", "integer", "offset", "limit", "tick", "string", "digest", "target", "enum", "csv", "ids", "keys", "object", "flag", "u32", "i32", "automationPoints", "noteList":
		return true
	default:
		return strings.HasSuffix(t, "Id") || strings.HasSuffix(t, "Ids")
	}
}

func schema(f obj) obj {
	kind := get(f, "type")
	s := str()
	switch kind {
	case "integer", "offset", "limit", "tick", "u32", "i32":
		s = typ("integer")
	case "batch":
		s = obj{"type": "array", "items": object(obj{"name": str(), "fields": typ("object")}, "name", "fields"), "description": "Ordered KJ-EDIT operations. Discover each name for field types, units and bounds."}
	case "flag":
		s = typ("boolean")
	case "csv":
		s = obj{"type": "array", "items": str(), "minItems": 1}
	case "ids":
		s = obj{"type": "array", "items": typ("integer"), "minItems": 1}
	case "keys":
		s = obj{"type": "array", "items": obj{"type": "string", "pattern": f["itemPattern"]}}
	case "noteList":
		s = obj{
			"type": "array",
			"items": obj{
				"type":     "array",
				"items":    typ("integer"),
				"minItems": 4,
				"maxItems": 4,
				"prefixItems": []any{
					obj{"type": "integer", "minimum": 0, "maximum": 1000000000, "description": "start tick"},
					obj{"type": "integer", "minimum": 1, "maximum": 1000000000, "description": "duration ticks"},
					obj{"type": "integer", "minimum": 0, "maximum": 127, "description": "MIDI pitch"},
					obj{"type": "integer", "minimum": 1, "maximum": 127, "description": "MIDI velocity"},
				},
			},
			"description": "Ordered [start, duration, pitch, velocity] 4-tuples.",
		}
	case "revision", "id":
		s["pattern"] = "^(0|[1-9][0-9]*)$"
	}
	for _, key := range []string{"minimum", "maximum", "enum", "pattern", "default", "minItems", "maxItems"} {
		if value, ok := f[key]; ok {
			if key == "minimum" || key == "maximum" {
				if s["type"] != "integer" {
					continue
				}
				if bound, ok := value.(string); ok {
					value = json.Number(bound)
				}
			}
			s[key] = value
		}
	}
	if v := f["maxUtf8Bytes"]; v != nil {
		s["maxLength"] = v
	}
	return s
}

func argument(f obj, query bool) string {
	name := get(f, "name")
	if query && f["type"] == "id" && name != "channelId" && name != "slotId" {
		return "parent"
	}
	switch name {
	case "revision", "baseRevision":
		return "base"
	case "channelId":
		return "channel"
	case "slotId":
		return "slot"
	case "checkpointId":
		return "checkpoint"
	}
	var out strings.Builder
	for _, r := range name {
		if unicode.IsUpper(r) {
			out.WriteByte('_')
		}
		out.WriteRune(unicode.ToLower(r))
	}
	return out.String()
}

var integer = regexp.MustCompile("^-?(0|[1-9][0-9]*)$")
var unsigned = regexp.MustCompile("^(0|[1-9][0-9]*)$")
var word = regexp.MustCompile("^[a-zA-Z0-9_.-]+$")
var keyToken = regexp.MustCompile("^[A-Za-z0-9:/._-]+$")

func numeric(value any) string {
	n, _ := value.(json.Number)
	if !integer.MatchString(string(n)) {
		return ""
	}
	return string(n)
}

// Encode only the record grammar. The desktop validates domain bounds and permissions.
func encode(kind string, value any) string {
	s, _ := value.(string)
	switch {
	case kind == "string":
		if _, ok := value.(string); !ok || strings.IndexFunc(s, unicode.IsControl) >= 0 {
			return ""
		}
		return "\"" + strings.NewReplacer("\\", "\\\\", "\"", "\\\"").Replace(s) + "\""
	case kind == "id" || kind == "revision" || strings.HasSuffix(kind, "Id"):
		if unsigned.MatchString(s) {
			return s
		}
	case kind == "digest" || kind == "target" || kind == "enum":
		if word.MatchString(s) {
			return s
		}
	case kind == "noteList":
		items, ok := value.([]any)
		if !ok {
			return ""
		}
		if len(items) == 0 {
			return "none"
		}
		parts := make([]string, 0, len(items))
		for _, item := range items {
			tuple, ok := item.([]any)
			if !ok || len(tuple) != 4 {
				return ""
			}
			start, duration, pitch, velocity := numeric(tuple[0]), numeric(tuple[1]), numeric(tuple[2]), numeric(tuple[3])
			if start == "" || duration == "" || pitch == "" || velocity == "" {
				return ""
			}
			parts = append(parts, start+","+duration+","+pitch+","+velocity)
		}
		return strings.Join(parts, ";")
	case kind == "automationPoints" || kind == "csv" || kind == "ids" || kind == "keys" || strings.HasSuffix(kind, "Ids"):
		items, ok := value.([]any)
		if !ok {
			return ""
		}
		if len(items) == 0 && kind == "automationPoints" {
			return "none"
		}
		if len(items) == 0 && kind == "keys" {
			return "-"
		}
		parts := []string{}
		for _, item := range items {
			var part string
			switch kind {
			case "automationPoints":
				point := dict(item)
				tick, v := numeric(point["tick"]), numeric(point["value"])
				if len(point) != 2 || tick == "" || v == "" {
					return ""
				}
				part = tick + ":" + v
			case "csv":
				part = encode("enum", item)
			case "ids":
				part = numeric(item)
			case "keys":
				part, _ = item.(string)
				if !keyToken.MatchString(part) {
					return ""
				}
			default:
				part = encode("id", item)
			}
			if part == "" {
				return ""
			}
			parts = append(parts, part)
		}
		return strings.Join(parts, ",")
	case kind == "integer" || kind == "tick" || kind == "offset" || kind == "limit" || kind == "u32" || kind == "i32":
		return numeric(value)
	}
	return ""
}

func ordered(fields []any, values obj) ([]string, live.Error) {
	if len(fields) != len(values) {
		return nil, bad()
	}
	var parts []string
	for _, item := range fields {
		f := dict(item)
		value := encode(get(f, "type"), values[get(f, "name")])
		if value == "" {
			return nil, bad()
		}
		parts = append(parts, value)
	}
	return parts, nil
}

func (c *catalog) batch(f obj, value any) ([]string, live.Error) {
	items := list(value)
	if len(items) == 0 || f["follows"] != "KJ-EDIT 1" {
		return nil, bad()
	}
	if max, ok := f["maxItems"].(json.Number); ok {
		n, err := max.Int64()
		if err != nil || int64(len(items)) > n {
			return nil, bad()
		}
	}
	var records []string
	for _, item := range items {
		entry := dict(item)
		name := get(entry, "name")
		op := c.commands[name]
		if op == nil {
			return nil, live.Fail("method")
		}
		if len(entry) != 2 || dict(entry["fields"]) == nil {
			return nil, bad()
		}
		parts, e := ordered(list(op["fields"]), dict(entry["fields"]))
		if e != nil {
			return nil, e
		}
		records = append(records, strings.Join(append([]string{name}, parts...), " "))
	}
	return records, nil
}
