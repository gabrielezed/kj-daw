package tools

import (
	"encoding/json"
	"strings"
	"testing"
	"unicode/utf8"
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
		{"text", "return \"a\\n\"\n\treturn 1", `"return \"a\\\\n\"\\n\\treturn 1"`},
		{"text", "a\x00", ""},
		{"text", "", `""`},
		{"noteIds", []any{"5", large}, "5," + large},
		{"noteIds", []any{"05"}, ""},
		{"noteIds", []any{5}, ""},
		{"audioRegionIds", []any{"7", "7"}, "7,7"}, // KJ decides whether duplicates are legal.
		{"channelIds", "all", "all"},
		{"channelIds", []any{"0", "7"}, "0,7"},
		{"channelIds", "master", ""},
		{"trackIds", "all", "all"},
		{"trackIds", []any{"0", "7"}, "0,7"},
		{"trackIds", "patterns", ""},
		{"automationPoints", []any{}, "none"},
		{"automationPoints", []any{obj{"value": json.Number("-4"), "tick": json.Number("8")}}, "8:-4"},
		{"automationPoints", []any{obj{"tick": json.Number("8")}}, ""},
		{"automationPoints", []any{obj{"tick": json.Number("8"), "value": json.Number("5"), "curve": json.Number("-40")}}, "8:5~-40"},
		{"automationPoints", []any{obj{"tick": json.Number("8"), "value": "200hz", "curve": "x"}}, ""},
		{"automationPoints", []any{obj{"tick": json.Number("0"), "value": "200hz"}, obj{"tick": json.Number("8"), "value": "-6.5dB"}}, "0:200hz,8:-6.5dB"},
		{"automationPoints", []any{obj{"tick": json.Number("0"), "value": "4:1"}}, "0:4:1"},
		{"automationPoints", []any{obj{"tick": json.Number("0"), "value": "1hz,8:2"}}, ""},
		{"automationPoints", []any{obj{"tick": json.Number("0"), "value": "loud"}}, ""},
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

func TestAutomationPointsSchema(t *testing.T) {
	f := obj{"name": "points", "type": "automationPoints", "minItems": json.Number("0"), "maxItems": json.Number("128")}
	if !knownField(f) {
		t.Fatal("automationPoints should be a known field")
	}
	s := schema(f)
	if s["type"] != "array" || s["minItems"] != json.Number("0") || s["maxItems"] != json.Number("128") {
		t.Fatalf("unexpected automationPoints schema: %#v", s)
	}
	items := dict(s["items"])
	props := dict(items["properties"])
	if items["type"] != "object" || items["additionalProperties"] != false ||
		dict(props["tick"])["type"] != "integer" || len(list(dict(props["value"])["type"])) != 2 {
		t.Fatalf("unexpected automationPoints item schema: %#v", items)
	}
	req, _ := items["required"].([]string)
	if len(req) != 2 || req[0] != "tick" || req[1] != "value" {
		t.Fatalf("unexpected automationPoints required fields: %#v", items["required"])
	}
}

func TestTruncateReceived(t *testing.T) {
	long := strings.Repeat("a", 120)
	got := truncate(long)
	if len(got) != 80 || !strings.HasSuffix(got, "...") {
		t.Fatalf("unexpected truncation: len=%d got=%q", len(got), got)
	}
	utf8Long := strings.Repeat("é", 50)
	gotUTF8 := truncate(utf8Long)
	if len(gotUTF8) > 80 || !utf8.ValidString(gotUTF8) || !strings.HasSuffix(gotUTF8, "...") {
		t.Fatalf("unexpected UTF-8 truncation: len=%d got=%q", len(gotUTF8), gotUTF8)
	}
}

func TestActionableBatchErrors(t *testing.T) {
	c := &catalog{
		commands: map[string]obj{
			"automation.set": {
				"name": "automation.set",
				"fields": []any{
					obj{"name": "channel", "type": "channelId"},
					obj{"name": "slot", "type": "slotId"},
					obj{"name": "parameter", "type": "string"},
					obj{"name": "points", "type": "automationPoints"},
				},
			},
			"clips.move": {
				"name": "clips.move",
				"fields": []any{
					obj{"name": "clip", "type": "clipId"},
					obj{"name": "track", "type": "trackId"},
					obj{"name": "start", "type": "tick", "minimum": json.Number("0"), "maximum": json.Number("1000000000")},
				},
			},
		},
	}
	batchField := obj{"name": "operations", "type": "batch", "follows": "KJ-EDIT 1", "maxItems": json.Number("2")}

	t.Run("automation.set string points", func(t *testing.T) {
		_, _, e := c.batch("transaction.preview", "operations", batchField, []any{
			obj{"name": "clips.move", "fields": obj{"clip": "2", "track": "1", "start": json.Number("0")}},
			obj{"name": "automation.set", "fields": obj{"channel": "1", "slot": "0", "parameter": "gain", "points": "0:400000,3840:500000"}},
		})
		if e == nil || e.Code() != "arguments" {
			t.Fatalf("expected arguments error, got %#v", e)
		}
		d := dict(e["details"])
		msg, _ := e["message"].(string)
		if d["command"] != 1 || d["operation"] != "automation.set" || d["field"] != "points" ||
			d["received"] != `"0:400000,3840:500000"` || !strings.Contains(get(d, "expected"), `"tick"`) || !strings.Contains(get(d, "expected"), `"value"`) {
			t.Fatalf("unexpected details: %#v", d)
		}
		for _, want := range []string{"command 1", "automation.set", "points", "0:400000,3840:500000", "tick"} {
			if !strings.Contains(msg, want) {
				t.Fatalf("message %q missing %q", msg, want)
			}
		}
	})

	t.Run("clips.move missing track", func(t *testing.T) {
		_, _, e := c.batch("render.submit", "operations", batchField, []any{
			obj{"name": "clips.move", "fields": obj{"clip": "2", "start": json.Number("960")}},
		})
		if e == nil || e.Code() != "arguments" {
			t.Fatalf("expected arguments error, got %#v", e)
		}
		d := dict(e["details"])
		msg, _ := e["message"].(string)
		if d["command"] != 0 || d["operation"] != "clips.move" || d["field"] != "track" || !strings.Contains(get(d, "expected"), "trackId") {
			t.Fatalf("unexpected details: %#v", d)
		}
		for _, want := range []string{"command 0", "clips.move", "track", "trackId"} {
			if !strings.Contains(msg, want) {
				t.Fatalf("message %q missing %q", msg, want)
			}
		}
	})

	t.Run("unknown field", func(t *testing.T) {
		_, _, e := c.batch("transaction.preview", "operations", batchField, []any{
			obj{"name": "clips.move", "fields": obj{"clip": "2", "track": "1", "start": json.Number("0"), "extra": "bogus"}},
		})
		if e == nil || e.Code() != "arguments" {
			t.Fatalf("expected arguments error, got %#v", e)
		}
		d := dict(e["details"])
		if d["command"] != 0 || d["operation"] != "clips.move" || d["field"] != "extra" || d["received"] != `"bogus"` || !strings.Contains(get(d, "expected"), "track") {
			t.Fatalf("unexpected details: %#v", d)
		}
	})

	t.Run("too many commands", func(t *testing.T) {
		valid := obj{"name": "clips.move", "fields": obj{"clip": "2", "track": "1", "start": json.Number("0")}}
		_, _, e := c.batch("transaction.preview", "operations", batchField, []any{valid, valid, valid})
		if e == nil || e.Code() != "arguments" {
			t.Fatalf("expected arguments error, got %#v", e)
		}
		d := dict(e["details"])
		if _, hasCmd := d["command"]; hasCmd || d["operation"] != "transaction.preview" || d["field"] != "operations" || d["received"] != "3 commands" || d["expected"] != "1..2 commands" {
			t.Fatalf("unexpected details: %#v", d)
		}
	})

	t.Run("unknown operation keeps method code", func(t *testing.T) {
		_, _, e := c.batch("transaction.preview", "operations", batchField, []any{
			obj{"name": "clips.move", "fields": obj{"clip": "2", "track": "1", "start": json.Number("0")}},
			obj{"name": "clips.teleport", "fields": obj{}},
		})
		if e == nil || e.Code() != "method" {
			t.Fatalf("expected method error, got %#v", e)
		}
		d := dict(e["details"])
		msg, _ := e["message"].(string)
		if d["command"] != 1 || d["operation"] != "clips.teleport" || d["field"] != "name" || d["received"] != `"clips.teleport"` {
			t.Fatalf("unexpected details: %#v", d)
		}
		if !strings.Contains(msg, "command 1") || !strings.Contains(msg, "clips.teleport") {
			t.Fatalf("unexpected message: %q", msg)
		}
	})

	t.Run("outside batch omits command", func(t *testing.T) {
		_, e := ordered("checkpoint", nil, []any{obj{"name": "name", "type": "string"}}, obj{"name": json.Number("42")})
		if e == nil || e.Code() != "arguments" {
			t.Fatalf("expected arguments error, got %#v", e)
		}
		d := dict(e["details"])
		if _, hasCmd := d["command"]; hasCmd || d["operation"] != "checkpoint" || d["field"] != "name" || d["received"] != "the number 42" {
			t.Fatalf("unexpected details: %#v", d)
		}
	})
}

// #114: every example that discovery publishes must be a valid argument.
func TestDescribedExamplesAreAccepted(t *testing.T) {
	kinds := map[string]string{"notes": "noteList", "points": "automationPoints", "ids": "noteIds", "regions": "audioRegionIds"}
	for name, kind := range kinds {
		source := obj{"name": "test.edit", "fields": []any{obj{"name": name, "type": kind, "minItems": json.Number("1"),
			"maxItems": json.Number("128"), "encoding": "record encoding", "example": "0,480,60,100"}}}
		described := (&catalog{}).describeOperation(source)
		field := dict(list(described["fields"])[0])
		if strings.Contains(get(field, "encoding"), "record encoding") || field["minItems"] == nil {
			t.Fatalf("%s: unexpected description %#v", kind, field)
		}
		if get(dict(list(source["fields"])[0]), "encoding") != "record encoding" {
			t.Fatal("describing an operation changed the catalog")
		}
		// Send the example as a client would: serialized and decoded with exact numbers.
		data, err := json.Marshal(field["example"])
		if err != nil {
			t.Fatal(err)
		}
		var example any
		decoder := json.NewDecoder(strings.NewReader(string(data)))
		decoder.UseNumber()
		if err := decoder.Decode(&example); err != nil {
			t.Fatal(err)
		}
		c := &catalog{commands: map[string]obj{"test.edit": source}}
		batch := obj{"name": "operations", "type": "batch", "follows": "KJ-EDIT 1", "maxItems": json.Number("2")}
		if _, _, e := c.batch("transaction.preview", "operations", batch,
			[]any{obj{"name": "test.edit", "fields": obj{name: example}}}); e != nil {
			t.Fatalf("%s: the published example was rejected: %#v", kind, e)
		}
	}
	plain := (&catalog{}).describeOperation(obj{"name": "x", "fields": []any{obj{"name": "value", "type": "string", "encoding": "b:0|b:1"}}})
	if get(dict(list(plain["fields"])[0]), "encoding") != "b:0|b:1" {
		t.Fatal("a string encoding was replaced")
	}
}

func TestNamedOperations(t *testing.T) {
	c := &catalog{commands: map[string]obj{
		"tracks.add": {"name": "tracks.add", "fields": []any{obj{"name": "name", "type": "string"}}},
		"notes.move": {"name": "notes.move", "fields": []any{obj{"name": "track", "type": "trackId"}, obj{"name": "notes", "type": "noteIds"}}},
	}}
	field := obj{"name": "operations", "type": "batch", "follows": "KJ-EDIT 1", "namePattern": "^x$"}
	named := []any{
		obj{"name": "tracks.add", "as": "$lead", "fields": obj{"name": "Lead"}},
		obj{"name": "notes.move", "fields": obj{"track": "$lead", "notes": []any{"4", "$notes"}}},
	}
	records, _, e := c.batch("transaction.preview", "operations", field, named)
	if e != nil || len(records) != 3 || records[1] != `$lead = tracks.add "Lead"` || records[2] != "notes.move $lead 4,$notes" {
		t.Fatalf("unexpected records: %#v %#v", records, e)
	}
	for _, as := range []any{"lead", "$", "$a b", json.Number("4")} {
		_, _, e := c.batch("transaction.preview", "operations", field, []any{obj{"name": "tracks.add", "as": as, "fields": obj{"name": "Lead"}}})
		if e == nil || dict(e["details"])["field"] != "as" {
			t.Fatalf("accepted name %#v: %#v", as, e)
		}
	}
	// A desktop that does not announce names receives none.
	delete(field, "namePattern")
	if _, _, e := c.batch("transaction.preview", "operations", field, named); e == nil || dict(e["details"])["field"] != "as" {
		t.Fatalf("unexpected result: %#v", e)
	}
	if encode("id", "$lead") != "" || encode("revision", "$lead") != "" {
		t.Fatal("a request field took a name")
	}
}

func TestProjectDescription(t *testing.T) {
	field := obj{"name": "description", "type": "document", "follows": "KJ-PLAN 1", "maxUtf8Bytes": json.Number("65536")}
	if !knownField(field) || schema(field)["type"] != "object" || schema(field)["maxLength"] != nil {
		t.Fatalf("unexpected schema: %#v", schema(field))
	}
	text := encode("document", obj{"tracks": []any{obj{"name": "Lead\n", "gain": json.Number("-300")}}})
	if text != `{"tracks":[{"gain":-300,"name":"Lead\n"}]}` {
		t.Fatalf("unexpected document: %s", text)
	}
	if encode("document", "text") != "" {
		t.Fatal("accepted a description that is not an object")
	}
}

func TestMethodWithAnUnknownBodyIsNotOffered(t *testing.T) {
	c := &catalog{methods: map[string]obj{
		"future.run":  {"name": "future.run", "permission": "project.read", "fields": []any{obj{"name": "source", "type": "string", "follows": "KJ-FUTURE 1"}}},
		"future.stop": {"name": "future.stop", "permission": "project.read", "fields": []any{obj{"name": "runId", "type": "digest"}}},
	}}
	defs := c.definitions()
	if defs["kj_future_run"] != nil || defs["kj_future_stop"] == nil {
		t.Fatalf("a tool that cannot work is offered, or a plain one is missing: %v", defs)
	}
}

// #227: an unknown field is answered with the name that the operation uses.
func TestUnknownFieldNamesItsCounterpart(t *testing.T) {
	for _, c := range []struct {
		key  string
		want string
	}{{"output", "destination"}, {"track_id", "trackId"}, {"track", "trackId"}, {"volume", "gain"}, {"colour", ""}, {"tick", ""}} {
		if got := counterpart(c.key, []string{"trackId", "destination", "gain", "startTick", "endTick"}); got != c.want {
			t.Errorf("counterpart of %q is %q, expected %q", c.key, got, c.want)
		}
	}
	if got := counterpart("track", []string{"trackId", "track-id"}); got != "" {
		t.Errorf("an ambiguous field was named %q", got)
	}
	fields := []any{obj{"name": "trackId", "type": "id"}, obj{"name": "destination", "type": "id"}}
	_, e := ordered("routing.output", nil, fields, obj{"trackId": "3", "output": "9"})
	if message := get(obj(e), "message"); e.Code() != "arguments" || dict(e["details"])["field"] != "destination" || !strings.Contains(message, `send it as "destination"`) {
		t.Fatalf("unhelpful message: %#v", e)
	}
	_, e = ordered("routing.output", nil, fields, obj{"trackId": "3", "destination": "9", "output": "9"})
	if message := get(obj(e), "message"); !strings.Contains(message, `unknown field "output", here it is called "destination"`) {
		t.Fatalf("unhelpful message: %s", message)
	}
}

// ADR-097: optional fields come last. A record leaves out the ones after the last value and fills a gap before it.
func TestOptionalOperationFields(t *testing.T) {
	optional := func(name string, value int) obj {
		return obj{"name": name, "type": "integer", "required": false, "default": number(value)}
	}
	fields := []any{obj{"name": "track", "type": "trackId", "required": true}, optional("snap", 0), optional("stretch", 1000000), optional("pitch", 0)}
	for _, tc := range []struct {
		values obj
		want   string
	}{
		{obj{"track": "1"}, "1"},
		{obj{"track": "1", "snap": number(5)}, "1 5"},
		{obj{"track": "1", "pitch": number(-3)}, "1 0 1000000 -3"},
		{obj{"track": "1", "snap": nil, "stretch": number(7)}, "1 0 7"},
	} {
		got, e := ordered("audio-regions.place", nil, fields, tc.values)
		if e != nil || strings.Join(got, " ") != tc.want {
			t.Fatalf("%v gave %v %v", tc.values, got, e)
		}
	}
	if _, e := ordered("audio-regions.place", nil, fields, obj{"snap": number(5)}); e == nil {
		t.Fatal("accepted a record without its required field")
	}
	if _, e := ordered("audio-regions.place", nil, fields, obj{"track": "1", "tilt": number(5)}); e == nil || dict(e["details"])["field"] != "tilt" {
		t.Fatalf("accepted an unknown field: %v", e)
	}
}
