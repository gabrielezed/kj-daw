package tools

import (
	"encoding/json"
	"fmt"
	"maps"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"unicode"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

// The grammars that can follow a request header: records, or one JSON document.
const (
	editBatch    = "KJ-EDIT 1"
	importBatch  = "KJ-IMPORT 1"
	planDocument = "KJ-PLAN 1"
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
		return f["follows"] == editBatch || f["follows"] == importBatch
	case "document":
		return f["follows"] == planDocument
	case "id", "revision", "integer", "number", "offset", "limit", "tick", "string", "digest", "target", "enum", "csv", "ids", "keys", "object", "flag", "text", "u32", "i32", "u64", "automationPoints", "noteList":
		return true
	default:
		return strings.HasSuffix(t, "Id") || strings.HasSuffix(t, "Ids")
	}
}

func schema(f obj) obj {
	kind := get(f, "type")
	s := str()
	switch kind {
	case "integer", "offset", "limit", "tick", "u32", "i32", "u64":
		s = typ("integer")
	case "number":
		s = typ("number")
	case "batch":
		if f["follows"] == importBatch {
			s = obj{"type": "array", "items": object(obj{"path": str(), "name": str()}, "path", "name"), "description": "Absolute local audio files and the asset name for each. One musician confirmation covers the whole list."}
			break
		}
		props := obj{"name": str(), "fields": typ("object")}
		s = obj{"type": "array", "items": object(props, "name", "fields"), "description": "Ordered KJ-EDIT operations. Discover each name for field types, units and bounds."}
		if pattern := get(f, "namePattern"); pattern != "" {
			props["as"] = obj{"type": "string", "pattern": pattern, "description": "Names what this operation creates. ID fields of later operations take the name, such as {\"track\": \"$lead\"}."}
		}
	case "document":
		s = descriptionSchema()
	case "flag":
		s = typ("boolean")
	case "csv":
		s = obj{"type": "array", "items": str(), "minItems": 1}
	case "ids":
		s = obj{"type": "array", "items": typ("integer"), "minItems": 1}
	case "keys":
		s = obj{"type": "array", "items": obj{"type": "string", "pattern": f["itemPattern"]}}
	case "automationPoints":
		s = obj{
			"type": "array",
			"items": object(obj{
				"tick":  obj{"type": "integer", "minimum": 0, "maximum": 1000000000, "description": "project tick"},
				"value": obj{"type": []any{"integer", "string"}, "description": "automation value, or a number with the parameter's unit such as \"200hz\" or \"-6db\""},
				"curve": obj{"type": "integer", "minimum": -100, "maximum": 100, "description": "shape of the segment after this point: 0 or absent is straight, positive starts slowly, negative starts fast"},
			}, "tick", "value"),
			"description": "Ordered {tick, value, curve} automation points.",
		}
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
				if s["type"] != "integer" && s["type"] != "number" {
					continue
				}
				if bound, ok := value.(string); ok {
					value = json.Number(bound)
				}
			}
			s[key] = value
		}
	}
	if v := f["maxUtf8Bytes"]; v != nil && kind == "string" {
		s["maxLength"] = v
	}
	return s
}

// descriptionSchema outlines the project description. KJ checks it and names the place of a mistake.
func descriptionSchema() obj {
	list := func(items obj, about string) obj {
		return obj{"type": "array", "items": items, "description": about}
	}
	automation := list(object(obj{
		"parameter": str(),
		"insert":    obj{"type": "string", "description": "insert of this channel by ID, type or $name; omit for the channel and its instrument"},
		"points":    schema(obj{"type": "automationPoints"}),
	}, "parameter", "points"), "Complete lanes. No points removes a lane.")
	inserts := list(object(obj{
		"as": str(), "id": str(), "type": str(),
		"value":      obj{"type": "integer", "description": "only for effects with a single value"},
		"bypass":     typ("boolean"),
		"parameters": obj{"type": "object", "description": "parameter ID to value, or to a number with its unit such as \"-18db\""},
		"key":        obj{"type": []any{"object", "null"}, "description": "{\"source\": track or group, \"pre\": boolean}, or null to remove the sidechain"},
		"notes":      obj{"type": []any{"string", "null"}, "description": "track whose notes play the effect, or null for its own track"},
		"remove":     typ("boolean"),
	}), "Matched by id, or by type in chain order. Listed inserts take this order. Others stay.")
	bypass := obj{"type": "boolean", "description": "bypass the whole effect chain; every insert keeps its own bypass"}
	entry := func(more obj) obj {
		props := obj{"as": str(), "id": str(), "name": str(), "gain": typ("integer"), "effectsBypass": bypass, "inserts": inserts, "automation": automation, "remove": typ("boolean")}
		for key, value := range more {
			props[key] = value
		}
		return object(props)
	}
	reference := func(what string) obj {
		return obj{"type": []any{"string", "null"}, "description": what + " by ID, name or $name, null for none"}
	}
	s := object(obj{
		"groups": list(entry(nil), "Matched by id or name, created when the name is new."),
		"tracks": list(entry(obj{
			"parent": reference("track"), "output": reference("group or parent track"),
			"pan": typ("integer"), "mute": typ("boolean"), "solo": typ("boolean"),
			"role": obj{"type": "string", "enum": []any{"none", "instrument", "take", "microphone", "direct", "room"}},
			"recording": object(obj{
				"input": typ("integer"), "channels": typ("integer"), "armed": typ("boolean"), "monitor": typ("boolean"),
			}),
			"inverted": obj{"type": "boolean", "description": "invert the polarity before the inserts"},
			"send":     obj{"type": []any{"object", "null"}, "description": "{\"to\": group, \"gain\": centi-dB}: the only send of the track, null for none. Use sends for several"},
			"sends": list(object(obj{
				"to": obj{"type": "string", "description": "group by ID, name or $name"}, "gain": typ("integer"), "remove": typ("boolean"),
				"pre":     obj{"type": "boolean", "description": "take the signal before the fader, pan and their automation"},
				"enabled": typ("boolean"),
			}, "to"), "Up to 8, matched by group. Others stay. Not together with send."),
			"instrument": obj{"type": []any{"object", "null"}, "description": "{\"type\", \"audio\": {binding: asset}, \"parameters\": {id: value}}, null for audio only"},
		}), "Matched by id or name, created when the name is new."),
		"master": object(obj{"gain": typ("integer"), "effectsBypass": bypass, "inserts": inserts, "automation": automation}),
	})
	s["description"] = "The state you want, in the units of the operations. What you leave out stays as it is. Only an entry with \"remove\": true deletes."
	return s
}

// jsonExample is a valid argument for the types whose JSON shape differs from the
// KJ-EDIT record encoding. It is nil for types sent exactly as the desktop describes them.
func jsonExample(kind string) any {
	switch {
	case kind == "noteList":
		return []any{[]any{0, 480, 60, 100}, []any{480, 480, 64, 90}}
	case kind == "automationPoints":
		return []any{obj{"tick": 0, "value": 0}, obj{"tick": 960, "value": -600}}
	case strings.HasSuffix(kind, "Ids"):
		return []any{"5", "6"}
	}
	return nil
}

// describeOperation replaces record encodings with the JSON this worker accepts (#114).
// The catalog keeps the desktop description, so callers receive a copy.
func (c *catalog) describeOperation(op obj) obj {
	out := maps.Clone(op)
	fields := make([]any, 0, len(list(op["fields"])))
	for _, raw := range list(op["fields"]) {
		f := dict(raw)
		if example := jsonExample(get(f, "type")); example != nil {
			f = maps.Clone(f)
			f["encoding"] = "JSON " + describeField(f) + "; the operation must still fit maxRecordBytes"
			if f["type"] == "noteList" && c.continuation(get(op, "name")) != "" {
				f["encoding"] = "JSON " + describeField(f) + "; a list longer than maxItems or maxRecordBytes is split into several commands of the same batch, unless the operation has a name in \"as\""
			}
			f["example"] = example
		}
		fields = append(fields, f)
	}
	out["fields"] = fields
	if c.methods["script.run"] != nil {
		out["lua"] = luaCall(op)
	}
	return out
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
var decimal = regexp.MustCompile("^-?(0|[1-9][0-9]*)(\\.[0-9]+)?([eE][+-]?[0-9]+)?$")
var unsigned = regexp.MustCompile("^(0|[1-9][0-9]*)$")
var word = regexp.MustCompile("^[a-zA-Z0-9_.-]+$")

// A number with its unit, as the desktop reads it in an automation value.
var quantity = regexp.MustCompile(`^-?([0-9]+\.?[0-9]*|\.[0-9]+)[A-Za-z%:][A-Za-z0-9%]{0,15}$`)

// The name an operation gives to what it creates.
var batchName = regexp.MustCompile(`^\$[A-Za-z0-9_-]{1,32}$`)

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
	case kind == "text":
		// Several lines in one quoted record field: KJ reads the escapes.
		if _, ok := value.(string); !ok || strings.ContainsFunc(s, func(r rune) bool { return unicode.IsControl(r) && !strings.ContainsRune("\n\r\t", r) }) {
			return ""
		}
		return encode("string", strings.NewReplacer("\\", `\\`, "\n", `\n`, "\r", `\r`, "\t", `\t`).Replace(s))
	case kind == "id" || kind == "revision" || strings.HasSuffix(kind, "Id"):
		// Operation fields also take a name that an earlier operation of the batch gave.
		if unsigned.MatchString(s) || strings.HasSuffix(kind, "Id") && batchName.MatchString(s) {
			return s
		}
	case kind == "document":
		if dict(value) == nil {
			return ""
		}
		raw, err := json.Marshal(value)
		if err != nil {
			return ""
		}
		return string(raw)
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
	case (kind == "channelIds" || kind == "trackIds") && value == "all":
		return "all"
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
				if text, ok := point["value"].(string); ok && quantity.MatchString(text) {
					v = text
				}
				size := 2
				part = tick + ":" + v
				if bend, ok := point["curve"]; ok {
					size = 3
					if numeric(bend) == "" {
						return ""
					}
					part += "~" + numeric(bend)
				}
				if len(point) != size || tick == "" || v == "" {
					return ""
				}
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
				part = encode("itemId", item)
			}
			if part == "" {
				return ""
			}
			parts = append(parts, part)
		}
		return strings.Join(parts, ",")
	case kind == "integer" || kind == "tick" || kind == "offset" || kind == "limit" || kind == "u32" || kind == "i32" || kind == "u64":
		return numeric(value)
	case kind == "number":
		if n, ok := value.(json.Number); ok && decimal.MatchString(n.String()) {
			if _, err := strconv.ParseFloat(n.String(), 64); err == nil {
				return n.String()
			}
		}
	}
	return ""
}

// A field's record words, including an optional leading keyword the live method declares.
func fieldPart(f obj, value any) string {
	part := encode(get(f, "type"), value)
	if part == "" {
		return ""
	}
	if prefix := get(f, "prefix"); prefix != "" {
		if !word.MatchString(prefix) {
			return ""
		}
		return prefix + " " + part
	}
	return part
}

const maxReceivedLen = 80

func truncate(s string) string {
	if len(s) <= maxReceivedLen {
		return s
	}
	const ellipsis = "..."
	limit := maxReceivedLen - len(ellipsis)
	end := 0
	for i := range s {
		if i > limit {
			break
		}
		end = i
	}
	return s[:end] + ellipsis
}

func formatReceived(value any) string {
	// Name the type: a bare 1 reads like the string "1" once it is inside details (#157).
	if n, ok := value.(json.Number); ok {
		return truncate("the number " + n.String())
	}
	raw, err := json.Marshal(value)
	if err != nil {
		return truncate(fmt.Sprintf("%v", value))
	}
	return truncate(string(raw))
}

func sensitiveField(field string) bool {
	return strings.EqualFold(field, "ticket") || strings.EqualFold(field, "credential") ||
		strings.EqualFold(field, "secret") || strings.EqualFold(field, "password") ||
		strings.EqualFold(field, "authorization")
}

func argError(code string, command *int, operation, field, received, expected, reason string) live.Error {
	details := obj{}
	if command != nil {
		details["command"] = *command
	}
	if operation != "" {
		details["operation"] = operation
	}
	if field != "" {
		details["field"] = field
	}
	if received != "" {
		if sensitiveField(field) {
			received = "[redacted]"
		} else {
			received = truncate(received)
		}
		details["received"] = received
	}
	if expected != "" {
		details["expected"] = expected
	}
	var msg strings.Builder
	if command != nil {
		msg.WriteString("command ")
		msg.WriteString(strconv.Itoa(*command))
		if operation != "" {
			msg.WriteString(" (")
			msg.WriteString(operation)
			msg.WriteByte(')')
		}
		msg.WriteString(": ")
	} else if operation != "" {
		msg.WriteString(operation)
		msg.WriteString(": ")
	}
	msg.WriteString(reason)
	if expected != "" {
		msg.WriteString("; expected ")
		msg.WriteString(expected)
	}
	if received != "" {
		msg.WriteString(", got ")
		msg.WriteString(received)
	}
	return live.Error{
		"code":    code,
		"message": msg.String(),
		"details": details,
	}
}

// idHint says how to send an ID that arrived as a JSON number.
func idHint(kind string, value any) string {
	hint := func(n json.Number) string {
		if !unsigned.MatchString(string(n)) {
			return ""
		}
		if exact, err := strconv.ParseUint(string(n), 10, 64); err != nil || exact > 1<<53-1 {
			return "send the exact decimal string, because a number this large may already be rounded"
		}
		return fmt.Sprintf("send the string %q", string(n))
	}
	if strings.HasSuffix(kind, "Ids") {
		for i, item := range list(value) {
			if n, ok := item.(json.Number); ok {
				if text := hint(n); text != "" {
					return fmt.Sprintf("item %d is the number %s, %s", i, n, text)
				}
			}
		}
		return ""
	}
	if n, ok := value.(json.Number); ok && (kind == "id" || kind == "revision" || strings.HasSuffix(kind, "Id")) {
		return hint(n)
	}
	return ""
}

// valueError refuses a value whose JSON shape does not match its discovered field.
func valueError(command *int, operation, name string, f obj, value any) live.Error {
	e := argError("arguments", command, operation, name, formatReceived(value), describeField(f),
		fmt.Sprintf("invalid value for field %q", name))
	if hint := idHint(get(f, "type"), value); hint != "" {
		dict(e["details"])["hint"] = hint
		e["message"] = get(obj(e), "message") + "; " + hint
	}
	return e
}

func describeField(f obj) string {
	kind := get(f, "type")
	switch {
	case kind == "string":
		if enc := get(f, "encoding"); enc != "" {
			return "string (" + enc + ")"
		}
		return "string without control characters"
	case kind == "id" || kind == "revision" || strings.HasSuffix(kind, "Id"):
		return `decimal ` + kind + ` string (e.g. "1")`
	case kind == "enum":
		if vals := list(f["enum"]); len(vals) > 0 {
			names := make([]string, 0, len(vals))
			for _, v := range vals {
				if s, ok := v.(string); ok {
					names = append(names, s)
				}
			}
			if len(names) > 0 {
				return "one of: " + strings.Join(names, ", ")
			}
		}
		return "enum string"
	case kind == "document":
		return `object with "groups", "tracks" and "master"`
	case kind == "digest":
		return "digest string"
	case kind == "target":
		return "target string"
	case kind == "flag":
		return "boolean"
	case kind == "noteList":
		return "array of [start, duration, pitch, velocity] integer 4-tuples"
	case kind == "automationPoints":
		return `array of {"tick": <integer>, "value": <integer or a number with its unit, such as "200hz">, "curve": <optional integer (-100..100)>} objects`
	case kind == "csv":
		return "array of strings"
	case kind == "ids":
		return "array of integers"
	case kind == "keys":
		return "array of key strings"
	case kind == "channelIds":
		return `"all" or array of decimal channelId strings, "0" for the master`
	case kind == "trackIds":
		return `"all" or array of decimal trackId strings, "0" for the row of patterns`
	case strings.HasSuffix(kind, "Ids"):
		return "array of decimal " + strings.TrimSuffix(kind, "s") + " strings"
	case kind == "integer" || kind == "tick" || kind == "offset" || kind == "limit" || kind == "u32" || kind == "i32" || kind == "u64":
		minVal, hasMin := f["minimum"]
		maxVal, hasMax := f["maximum"]
		if hasMin && hasMax {
			return fmt.Sprintf("integer (%v..%v)", minVal, maxVal)
		}
		return "integer"
	case kind == "number":
		minVal, hasMin := f["minimum"]
		maxVal, hasMax := f["maximum"]
		if hasMin && hasMax {
			return fmt.Sprintf("number (%v..%v)", minVal, maxVal)
		}
		return "number"
	case kind == "batch" && f["follows"] == importBatch:
		return fmt.Sprintf(`non-empty array of at most %v {"path", "name"} files`, f["maxItems"])
	case kind == "batch":
		if max, ok := f["maxItems"]; ok {
			return fmt.Sprintf(`non-empty array of at most %v {"name", "fields"} operations`, max)
		}
		return `non-empty array of {"name", "fields"} operations`
	default:
		if kind != "" {
			return kind
		}
		return "valid value"
	}
}

func describeSchema(raw any) string {
	s := dict(raw)
	if s == nil {
		return "valid value"
	}
	if vals := list(s["enum"]); len(vals) > 0 {
		names := make([]string, 0, len(vals))
		for _, v := range vals {
			if strVal, ok := v.(string); ok {
				names = append(names, strVal)
			}
		}
		if len(names) > 0 {
			return "one of: " + strings.Join(names, ", ")
		}
	}
	if desc := get(s, "description"); desc != "" {
		return desc
	}
	if t := get(s, "type"); t != "" {
		return t
	}
	return "valid value"
}

// Words that different operations use for one thing. A read and a write may disagree, as output and destination do.
var synonyms = [][]string{
	{"output", "destination", "target"},
	{"gain", "level", "volume"},
	{"name", "title", "label"},
	{"length", "duration"},
	{"parameter", "param", "control"},
	{"pitch", "key", "note"},
	{"polarity", "inverted", "phase"},
}

// plain drops what only separates or qualifies the words of a name: trackId, track_id and track are one field.
func plain(name string) string {
	name = strings.ToLower(strings.NewReplacer("_", "", "-", "", ".", "").Replace(name))
	if stem := strings.TrimSuffix(name, "id"); stem != "" {
		return stem
	}
	return name
}

// counterpart returns the known field that an unknown one most likely means, or nothing when none or several do.
func counterpart(key string, names []string) string {
	alike := func(a, b string) bool {
		for _, group := range synonyms {
			if slices.Contains(group, a) && slices.Contains(group, b) {
				return true
			}
		}
		return false
	}
	for _, same := range []func(a, b string) bool{func(a, b string) bool { return a == b }, alike} {
		found := ""
		for _, name := range names {
			if !same(plain(key), plain(name)) {
				continue
			}
			if found != "" {
				return ""
			}
			found = name
		}
		if found != "" {
			return found
		}
	}
	return ""
}

func unknownField(key string, names []string) string {
	reason := fmt.Sprintf("unknown field %q", key)
	if name := counterpart(key, names); name != "" {
		reason += fmt.Sprintf(", here it is called %q", name)
	}
	return reason
}

func ordered(operation string, command *int, fields []any, values obj) ([]string, live.Error) {
	known := make(map[string]bool, len(fields))
	names := make([]string, 0, len(fields))
	for _, item := range fields {
		name := get(dict(item), "name")
		known[name] = true
		names = append(names, name)
	}
	// An operation's optional fields come last (ADR-097). What follows the last given one is left out, and a gap before
	// it takes the published default, because a record holds its values in order.
	count := len(fields)
	for count > 0 && dict(fields[count-1])["required"] == false && values[get(dict(fields[count-1]), "name")] == nil {
		count--
	}
	var parts []string
	for _, item := range fields[:count] {
		f := dict(item)
		name := get(f, "name")
		raw, exists := values[name]
		if raw == nil && f["required"] == false {
			raw = f["default"]
		}
		if raw == nil {
			received := ""
			if exists {
				received = "null"
			}
			reason := fmt.Sprintf("missing required field %q", name)
			for _, key := range slices.Sorted(maps.Keys(values)) {
				if !known[key] && counterpart(key, names) == name {
					reason += fmt.Sprintf(", and %q is not a field of this operation: send it as %q", key, name)
					break
				}
			}
			return nil, argError("arguments", command, operation, name, received, describeField(f), reason)
		}
		value := fieldPart(f, raw)
		if value == "" {
			return nil, valueError(command, operation, name, f, raw)
		}
		parts = append(parts, value)
	}
	unknown := make([]string, 0, len(values))
	for key := range values {
		if !known[key] {
			unknown = append(unknown, key)
		}
	}
	slices.Sort(unknown)
	if len(unknown) > 0 {
		key := unknown[0]
		expected := "no fields"
		if len(names) > 0 {
			expected = "only fields: " + strings.Join(names, ", ")
		}
		return nil, argError("arguments", command, operation, key, formatReceived(values[key]), expected,
			unknownField(key, names))
	}
	return parts, nil
}

// batch encodes the caller's operations as records. sources tells which operation each record after the signature
// came from, because a long note list becomes several records.
func (c *catalog) batch(operation, field string, f obj, value any) ([]string, []source, live.Error) {
	if !knownField(f) {
		return nil, nil, argError("arguments", nil, operation, field, formatReceived(value), describeField(f),
			"unsupported batch grammar")
	}
	items, ok := value.([]any)
	if !ok || len(items) == 0 {
		return nil, nil, argError("arguments", nil, operation, field, formatReceived(value), describeField(f),
			fmt.Sprintf("invalid value for field %q", field))
	}
	noun := "commands"
	if f["follows"] == importBatch {
		noun = "files"
	}
	if max, ok := f["maxItems"].(json.Number); ok {
		n, err := max.Int64()
		if err != nil || int64(len(items)) > n {
			return nil, nil, argError("arguments", nil, operation, field,
				fmt.Sprintf("%d %s", len(items), noun),
				fmt.Sprintf("1..%d %s", n, noun),
				fmt.Sprintf("too many %s in field %q", noun, field))
		}
	}
	if f["follows"] == importBatch {
		records, e := importRecords(operation, items)
		return records, nil, e
	}
	records, sources := []string{editBatch}, []source{}
	for i, item := range items {
		idx := i
		entry := dict(item)
		if entry == nil {
			return nil, nil, argError("arguments", &idx, operation, field, formatReceived(item),
				`object with "name" and "fields"`, "invalid batch command entry")
		}
		rawName, hasName := entry["name"]
		name, ok := rawName.(string)
		if !hasName || !ok || name == "" {
			received := ""
			if hasName {
				received = formatReceived(rawName)
			}
			return nil, nil, argError("arguments", &idx, "", "name", received,
				"a discovered operation name", `missing or invalid field "name"`)
		}
		op := c.commands[name]
		if op == nil {
			return nil, nil, argError("method", &idx, name, "name", formatReceived(name),
				"a discovered operation name", "unknown operation")
		}
		extra := []string{}
		for key := range entry {
			if key != "name" && key != "fields" && (key != "as" || f["namePattern"] == nil) {
				extra = append(extra, key)
			}
		}
		if len(extra) > 0 {
			slices.Sort(extra)
			key := extra[0]
			return nil, nil, argError("arguments", &idx, name, key, formatReceived(entry[key]),
				`only "name" and "fields"`, fmt.Sprintf("unknown field %q", key))
		}
		rawFields, hasFields := entry["fields"]
		fieldValues := dict(rawFields)
		if !hasFields || fieldValues == nil {
			received := ""
			if hasFields {
				received = formatReceived(rawFields)
			}
			return nil, nil, argError("arguments", &idx, name, "fields", received,
				"object mapping field names to values", `missing or invalid field "fields"`)
		}
		parts, e := ordered(name, &idx, list(op["fields"]), fieldValues)
		if e != nil {
			return nil, nil, e
		}
		alias := ""
		if as := entry["as"]; as != nil {
			alias, _ = as.(string)
			if !batchName.MatchString(alias) {
				return nil, nil, argError("arguments", &idx, name, "as", formatReceived(as),
					`"$" and 1 to 32 letters, digits, - or _`, `invalid value for field "as"`)
			}
		}
		split, firsts, e := c.fit(idx, alias, op, parts)
		if e != nil {
			return nil, nil, e
		}
		for i, record := range split {
			records, sources = append(records, record), append(sources, source{idx, name, firsts[i]})
		}
	}
	if max, ok := f["maxItems"].(json.Number); ok {
		if n, err := max.Int64(); err == nil && int64(len(sources)) > n {
			return nil, nil, argError("limit", nil, operation, field, fmt.Sprintf("%d commands", len(sources)),
				fmt.Sprintf("at most %d commands", n), "too many commands once long note lists are split; send the notes in several transactions")
		}
	}
	return records, sources, nil
}

// importRecords quotes each file for KJ, which alone validates and opens it (ADR-046).
func importRecords(operation string, items []any) ([]string, live.Error) {
	fields := []any{obj{"name": "path", "type": "string"}, obj{"name": "name", "type": "string"}}
	records := []string{importBatch}
	for i, item := range items {
		parts, e := ordered(fmt.Sprintf("%s file %d", operation, i), nil, fields, dict(item))
		if e != nil {
			return nil, e
		}
		records = append(records, strings.Join(parts, " "))
	}
	return records, nil
}
