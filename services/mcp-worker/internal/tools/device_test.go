package tools

import (
	"encoding/json"
	"fmt"
	"slices"
	"strings"
	"testing"
)

// largeCatalog offers one device with 1,000 parameters next to a small one.
func largeCatalog() *catalog {
	many := []any{}
	for i := range 1000 {
		many = append(many, obj{"id": fmt.Sprintf("p%d", i), "label": fmt.Sprintf("Macro %d", i), "type": "continuous", "unit": "", "choices": []any{}, "description": "Long text"})
	}
	small := obj{"id": "test.small", "name": "Small", "parameters": []any{
		obj{"id": "tune", "label": "Pitch", "type": "integer", "minimum": -12, "maximum": 12, "default": 0, "description": "Semitones", "activeWhen": []any{obj{"parameter": "mode"}}},
		obj{"id": "mode", "label": "Mode", "type": "choice", "choices": []any{obj{"value": 0, "label": "One"}}},
	}, "operations": []any{obj{"id": "match", "label": "Match", "kind": "mutation", "invoke": "devices.invoke", "arguments": []any{obj{"id": "x"}}}}}
	// The empty profile name is read from the cache, so no desktop is needed.
	return &catalog{order: []string{""}, commands: map[string]obj{}, methods: map[string]obj{}, profiles: map[string]obj{
		"": {"commands": names("tracks.add"), "instrumentTypes": []any{obj{"id": "test.large", "name": "Large", "parameters": many}, small}, "effectTypes": []any{}},
	}}
}

func number(n int) json.Number { return json.Number(fmt.Sprint(n)) }

// #157: one device is read alone, however large the others are.
func TestOneDeviceIsReadAlone(t *testing.T) {
	c := largeCatalog()
	got, e := c.discover(t.Context(), obj{"device": "test.small"})
	if e != nil {
		t.Fatal(e)
	}
	raw, _ := json.Marshal(got)
	if len(raw) > 1200 || strings.Contains(string(raw), "Macro") {
		t.Fatalf("the reply grew with another device: %d bytes", len(raw))
	}
	device := dict(got["device"])
	pitch := dict(list(device["parameters"])[0])
	if device["role"] != "instrument" || got["total"] != 2 || got["nextOffset"] != nil || pitch["description"] != nil || pitch["maximum"] != 12 {
		t.Fatalf("unexpected summary: %s", raw)
	}
	if fmt.Sprint(got["omittedFields"]) != "[activeWhen arguments description]" {
		t.Fatalf("the summary hides what it leaves out: %v", got["omittedFields"])
	}
	got, e = c.discover(t.Context(), obj{"device": "test.small", "detail": "full"})
	pitch = dict(list(dict(got["device"])["parameters"])[0])
	if e != nil || pitch["description"] != "Semitones" || pitch["activeWhen"] == nil || got["omittedFields"] != nil {
		t.Fatalf("full detail is incomplete: %v %v", got, e)
	}
	if source := dict(list(c.profiles[""]["instrumentTypes"])[1]); source["role"] != nil || len(list(source["parameters"])) != 2 {
		t.Fatal("reading a device changed the catalog")
	}
}

func TestDeviceParametersPageAndFilter(t *testing.T) {
	c := largeCatalog()
	seen, pages := 0, 0
	for next := any(0); next != nil; pages++ {
		got, e := c.discover(t.Context(), obj{"device": "test.large", "offset": number(next.(int))})
		if e != nil {
			t.Fatal(e)
		}
		seen, next = seen+len(list(dict(got["device"])["parameters"])), got["nextOffset"]
	}
	if seen != 1000 || pages != 8 {
		t.Fatalf("read %d parameters in %d pages", seen, pages)
	}
	got, e := c.discover(t.Context(), obj{"device": "test.large", "parameter": "MACRO 99", "limit": number(4), "offset": number(8)})
	page := list(dict(got["device"])["parameters"])
	if e != nil || got["total"] != 11 || len(page) != 3 || dict(page[0])["id"] != "p997" {
		t.Fatalf("unexpected filter result: %v %v", got, e)
	}
	got, e = c.discover(t.Context(), obj{"device": "test.large", "offset": number(5000)})
	if e != nil || got["nextOffset"] != nil || len(list(dict(got["device"])["parameters"])) != 0 {
		t.Fatalf("unexpected page past the end: %v %v", got, e)
	}
}

func TestDiscoveryDetail(t *testing.T) {
	c := largeCatalog()
	short, _ := c.discover(t.Context(), obj{})
	raw, _ := json.Marshal(short)
	if len(raw) > 1500 || short["instrumentTypes"] != nil || !strings.Contains(get(short, "more"), `"device"`) {
		t.Fatalf("unexpected listing: %s", raw)
	}
	full, _ := c.discover(t.Context(), obj{"detail": "full"})
	if len(list(full["instrumentTypes"])) != 2 || full["deviceTypes"] != nil || !slices.Contains(list(full["sections"]), any("instrumentTypes")) {
		t.Fatal("full detail lost the device catalog")
	}
	for _, test := range []struct {
		args        obj
		code, field string
	}{
		{obj{"detail": "everything"}, "arguments", "detail"},
		{obj{"parameter": "tune"}, "arguments", "parameter"},
		{obj{"offset": number(1)}, "arguments", "offset"},
		{obj{"device": "test.small", "operation": "tracks.add"}, "arguments", "operation"},
		{obj{"device": "test.small", "limit": number(129)}, "arguments", "limit"},
		{obj{"device": "test.small", "offset": number(-1)}, "arguments", "offset"},
		{obj{"device": number(4)}, "arguments", "device"},
		{obj{"device": "test.none"}, "missing", "device"},
	} {
		if _, e := c.discover(t.Context(), test.args); e.Code() != test.code || dict(e["details"])["field"] != test.field {
			t.Errorf("%v: %v", test.args, e)
		}
	}
}

// A desktop with devices.describe answers for one device itself, at the current revision.
func TestDesktopDescribesOneDevice(t *testing.T) {
	p := start(t, "describe")
	p.authorize()
	got := p.call("discover_operations", obj{"session": session, "device": "kj.keys", "parameter": "tu ne", "offset": 128}, "")
	device := dict(got["device"])
	if device["asked"] != `7 "kj.keys" 128 128 "tu ne"` || got["nextOffset"] != json.Number("256") || dict(list(device["parameters"])[0])["description"] != nil {
		t.Fatalf("unexpected reply: %v", got)
	}
	got = p.call("discover_operations", obj{"session": session, "device": "kj.keys", "detail": "full"}, "")
	device = dict(got["device"])
	if device["asked"] != `7 "kj.keys" 0 128` || dict(list(device["parameters"])[0])["description"] != "Pitch" {
		t.Fatalf("unexpected reply: %v", got)
	}
	p.call("discover_operations", obj{"session": session, "device": "kj.none"}, "missing")
}

// ADR-078: KJ answers at once while a plug-in still prepares its values, and the worker asks again.
func TestValuesOfAPluginArriveAfterPolling(t *testing.T) {
	p := start(t, "values")
	p.authorize()
	read := obj{"session": session, "kind": "device_value_for_text", "base": "7", "channel": "3", "slot": "5", "parameter": "p12", "text": "120 Hz"}
	if got := p.call("query", read, ""); got["argument"] != "f:0.5" || got["text"] != "120 Hz" {
		t.Fatalf("unexpected reply: %v", got)
	}
	p.call("query", read, "invalid")
}

// #228: a list of choices that parameters share is sent once, and only when asked for.
func TestShortDetailSharesChoices(t *testing.T) {
	sources := []any{}
	for i := range 30 {
		sources = append(sources, obj{"value": i, "label": fmt.Sprintf("Modulation source %d", i)})
	}
	parameters := []any{obj{"id": "tune", "label": "Pitch", "type": "integer"},
		obj{"id": "mode", "label": "Mode", "type": "choice", "choices": []any{obj{"value": 0, "label": "One"}}}}
	for i := range 16 {
		parameters = append(parameters, obj{"id": fmt.Sprintf("source%d", i), "label": "Source", "type": "choice", "choices": sources})
	}
	c := &catalog{order: []string{""}, profiles: map[string]obj{"": {"instrumentTypes": []any{obj{"id": "test.matrix", "name": "Matrix", "parameters": parameters}}}}}
	summary, e := c.discover(t.Context(), obj{"device": "test.matrix"})
	if e != nil || summary["choiceLists"] != nil {
		t.Fatalf("the summary changed: %v", e)
	}
	short, e := c.discover(t.Context(), obj{"device": "test.matrix", "detail": "short"})
	if e != nil || short["detail"] != "short" || len(list(dict(short["choiceLists"])["choices1"])) != 30 {
		t.Fatalf("unexpected short reply: %v %v", short, e)
	}
	rows := list(dict(short["device"])["parameters"])
	if dict(rows[1])["choices"] == nil || dict(rows[2])["choices"] != nil || dict(rows[17])["choicesFrom"] != "choices1" {
		t.Fatalf("unexpected parameters: %v", rows)
	}
	before, _ := json.Marshal(summary)
	after, _ := json.Marshal(short)
	if len(after)*4 > len(before) {
		t.Fatalf("%d bytes became %d", len(before), len(after))
	}
}
