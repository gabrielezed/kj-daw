package tools

import (
	"encoding/json"
	"fmt"
	"strings"
	"testing"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

func noteCatalog() *catalog {
	notes := func(name, owner string) obj {
		return obj{"name": name, "fields": []any{obj{"name": owner, "type": owner + "Id"},
			obj{"name": "notes", "type": "noteList", "maxItems": json.Number("128")}}}
	}
	return &catalog{commands: map[string]obj{
		"midi.add-notes": notes("midi.add-notes", "clip"), "midi.replace-notes": notes("midi.replace-notes", "clip"),
		"lone.replace-notes": notes("lone.replace-notes", "clip"),
		"tracks.add":         {"name": "tracks.add", "fields": []any{obj{"name": "name", "type": "string"}}},
		"automation.set": {"name": "automation.set", "fields": []any{obj{"name": "channel", "type": "channelId"},
			obj{"name": "points", "type": "automationPoints", "maxItems": json.Number("128")}}},
	}}
}

var editField = obj{"name": "operations", "type": "batch", "follows": "KJ-EDIT 1", "maxItems": json.Number("64"), "namePattern": "^x$"}

// Late in a long song every note takes about 25 bytes.
func longNotes(count int) ([]any, []string) {
	list, encoded := []any{}, []string{}
	for i := range count {
		start := fmt.Sprint(900000000 + i*240)
		list = append(list, []any{json.Number(start), json.Number("100000"), json.Number("100"), json.Number("127")})
		encoded = append(encoded, start+",100000,100,127")
	}
	return list, encoded
}

func operation(name string, fields obj) obj { return obj{"name": name, "fields": fields} }

// #157: 128 notes with large ticks travel in one request.
func TestLongNoteListsAreSplit(t *testing.T) {
	for _, test := range []struct {
		name  string
		count int
	}{{"midi.add-notes", 128}, {"midi.replace-notes", 128}, {"midi.add-notes", 300}, {"midi.replace-notes", 1}} {
		notes, want := longNotes(test.count)
		records, sources, e := noteCatalog().batch("transaction.preview", "operations", editField, []any{
			operation("tracks.add", obj{"name": "A"}), operation(test.name, obj{"clip": "3", "notes": notes}), operation("tracks.add", obj{"name": "B"})})
		if e != nil {
			t.Fatal(e)
		}
		got := []string{}
		for i, record := range records[2 : len(records)-1] {
			name := test.name
			if i > 0 {
				name = "midi.add-notes"
			}
			list, ok := strings.CutPrefix(record, name+" 3 ")
			if !ok || len(record) > 1024 || strings.Count(list, ";") >= 128 {
				t.Fatalf("unexpected record of %d bytes: %.60s", len(record), record)
			}
			if sources[i+1].first != len(got) {
				t.Fatalf("record %d starts at note %d instead of %d", i, sources[i+1].first, len(got))
			}
			got = append(got, strings.Split(list, ";")...)
		}
		if strings.Join(got, ";") != strings.Join(want, ";") {
			t.Fatal("notes were lost, repeated or reordered")
		}
		if last := sources[len(sources)-1]; len(sources) != len(records)-1 || last != (source{2, "tracks.add", 0}) || sources[1] != (source{1, test.name, 0}) {
			t.Fatalf("unexpected sources: %v", sources)
		}
	}
}

func TestRecordsThatCannotBeSplitSayWhatFits(t *testing.T) {
	c := noteCatalog()
	notes, _ := longNotes(128)
	points := []any{}
	for i := range 128 {
		points = append(points, obj{"tick": number(900000000 + i), "value": number(500000)})
	}
	named := operation("midi.add-notes", obj{"clip": "3", "notes": notes})
	named["as"] = "$riff"
	for _, test := range []struct {
		entry obj
		field string
	}{
		{operation("automation.set", obj{"channel": "1", "points": points}), "points"},
		{operation("lone.replace-notes", obj{"clip": "3", "notes": notes}), "notes"},
		{named, "notes"},
	} {
		_, _, e := c.batch("transaction.preview", "operations", editField, []any{operation("tracks.add", obj{"name": "A"}), test.entry})
		details := dict(e["details"])
		count, _ := details["itemsThatFit"].(int)
		if e.Code() != "limit" || details["command"] != 1 || details["field"] != test.field || details["items"] != 128 || details["maxBytes"] != 1024 ||
			count < 20 || !strings.Contains(get(obj(e), "message"), fmt.Sprintf("the first %d of 128 items", count)) {
			t.Fatalf("unexpected error: %v", e)
		}
		// The number is exact: that many are accepted and one more is not.
		for extra, accepted := range map[int]bool{0: true, 1: false} {
			fields := dict(test.entry["fields"])
			all := fields[test.field]
			fields[test.field] = list(all)[:count+extra]
			_, _, e := c.batch("transaction.preview", "operations", editField, []any{test.entry})
			fields[test.field] = all
			if (e == nil) != accepted {
				t.Fatalf("%d items: %v", count+extra, e)
			}
		}
	}
	_, _, e := c.batch("transaction.preview", "operations", editField, []any{operation("tracks.add", obj{"name": strings.Repeat("a", 1100)})})
	if e.Code() != "limit" || dict(e["details"])["received"] != "1113 bytes" {
		t.Fatalf("unexpected error: %v", e)
	}
	many, _ := longNotes(4000)
	_, _, e = c.batch("transaction.preview", "operations", editField, []any{operation("midi.add-notes", obj{"clip": "3", "notes": many})})
	if e.Code() != "limit" || dict(e["details"])["expected"] != "at most 64 commands" {
		t.Fatalf("unexpected error: %v", e)
	}
}

// The desktop counts records. The caller reads the index of the operation it sent.
func TestDesktopErrorsPointAtTheCallersOperation(t *testing.T) {
	sources := []source{{0, "midi.replace-notes", 0}, {0, "midi.replace-notes", 40}, {1, "tracks.add", 0}}
	for _, test := range []struct {
		message, operation, want string
		record                   int
		index                    int
	}{
		{"command 1 (midi.add-notes): Too many notes", "midi.add-notes", "command 0 (midi.replace-notes): Too many notes", 1, 0},
		// #187: the index counts in the list the caller sent, not in the piece.
		{"command 1 (midi.add-notes): Note at index 1: start or duration out of range", "midi.add-notes",
			"command 0 (midi.replace-notes): Note at index 41: start or duration out of range", 1, 0},
		{"command 0 (midi.replace-notes): Note at index 1: bad", "midi.replace-notes", "command 0 (midi.replace-notes): Note at index 1: bad", 0, 0},
		{"command 2 (tracks.add): Bad name", "tracks.add", "command 1 (tracks.add): Bad name", 2, 1},
		{"command 2: Bad", "", "command 1: Bad", 2, 1},
	} {
		details := obj{"command": number(test.record)}
		if test.operation != "" {
			details["operation"] = test.operation
		}
		e := atSource(live.Error{"code": "invalid", "message": test.message, "details": details}, sources)
		if e["message"] != test.want || details["command"] != test.index || test.operation != "" && details["operation"] != sources[test.record].name {
			t.Errorf("unexpected error: %v", e)
		}
	}
	if e := atSource(live.Error{"code": "conflict", "message": "Stale"}, sources); e["message"] != "Stale" {
		t.Errorf("unexpected error: %v", e)
	}
}

// #157: an ID sent as a number is refused with its type and the string to send.
func TestNumericIDsNameTheirType(t *testing.T) {
	for _, test := range []struct {
		kind  string
		value any
		want  string
	}{
		{"trackId", json.Number("1"), `got the number 1; send the string "1"`},
		{"noteIds", []any{"4", json.Number("5")}, `item 1 is the number 5, send the string "5"`},
		{"trackId", json.Number("9007199254740993"), "may already be rounded"},
		{"trackId", json.Number("1.5"), "got the number 1.5"},
		{"trackId", "x", `got "x"`},
	} {
		_, e := ordered("notes.test", nil, []any{obj{"name": "id", "type": test.kind}}, obj{"id": test.value})
		if e.Code() != "arguments" || !strings.HasSuffix(get(obj(e), "message"), test.want) {
			t.Errorf("%v: %v", test.value, e["message"])
		}
	}
}
