package live

import (
	"encoding/json"
	"strings"
	"testing"
)

func TestCorrelatedError(t *testing.T) {
	ticket := strings.Repeat("b", 64)
	reply := []byte(`{"protocol":1,"id":"42","ok":false,"error":{"code":"unauthorized","reason":"denied","message":"no ` + ticket + `","ticket":"` + ticket + `"}}`)
	_, e := (&Client{}).decode(reply, "42", ticket)
	if e.Code() != "unauthorized" || e["reason"] != "denied" || e["message"] != "no [redacted]" || e["ticket"] != nil {
		t.Fatal("wrong error envelope or credential exposure")
	}
	for _, data := range [][]byte{reply, []byte("{"), []byte(`{"ok":true}`), {0xff}} {
		if _, e := (&Client{}).decode(data, "43", ticket); e.Code() != "response" {
			t.Fatal("accepted corrupt or uncorrelated response")
		}
	}
}

func TestRecordLimits(t *testing.T) {
	c := Client{}
	for _, line := range []string{"x\ny", "x\r", "x\x00", strings.Repeat("a", 1025)} {
		if _, e := c.call(t.Context(), "transaction.preview", "-", "-", "7", []string{line}, ""); e.Code() != "limit" {
			t.Fatal("invalid record reached pipe")
		}
	}
}

// #227: a refusal names the limit, the size, the maximum and the record.
func TestLimitsSayWhatWasTooLong(t *testing.T) {
	named := func(e Error, limit, actual, maximum string) Object {
		t.Helper()
		details, _ := e["details"].(Object)
		message, _ := e["message"].(string)
		if e.Code() != "limit" || details["limit"] != limit || details["actual"] != actual || details["maximum"] != maximum ||
			!strings.Contains(message, actual) || !strings.Contains(message, maximum) {
			t.Fatalf("unhelpful limit: %#v", e)
		}
		return details
	}
	call := func(records ...string) Error {
		_, e := (&Client{}).call(t.Context(), "transaction.preview", "-", "-", "7", records, "")
		return e
	}
	if named(call("KJ-EDIT 1", "short", strings.Repeat("a", 1500)), "recordBytes", "1500", "1024")["command"] != json.Number("1") {
		t.Fatal("the command is not named")
	}
	if named(call("KJ-IMPORT 1", strings.Repeat("a", 1025)), "recordBytes", "1025", "1024")["file"] != json.Number("0") {
		t.Fatal("the file is not named")
	}
	many := []string{"KJ-EDIT 1"}
	for range 80 {
		many = append(many, strings.Repeat("a", 1000))
	}
	named(call(many...), "requestBytes", "80128", "71680")
	c := Client{session: "s", ticket: "t"}
	_, e := c.Script(t.Context(), "s", "0 preview -", strings.Repeat("a", 140000), "")
	named(e, "requestBytes", "140060", "139264")
}

func TestDocumentLimits(t *testing.T) {
	long := `{"tracks":[{"name":"` + strings.Repeat("a", 2000) + `"}]}`
	for _, records := range [][]string{{"KJ-EDIT 1", long}, {"KJ-PLAN 1", "{}", long}, {"KJ-PLAN 1", long + "\n"}, {"KJ-PLAN 1", strings.Repeat("a", 71*1024)}} {
		c := Client{}
		if _, e := c.call(t.Context(), "project.plan", "-", "-", "7", records, ""); e.Code() != "limit" {
			t.Fatal("invalid document reached pipe")
		}
	}
}

func TestScriptBody(t *testing.T) {
	// Counts are bytes, and nothing is escaped or added.
	if got := scriptBody("print('città')\n", `{"a":1}`); got != "KJ-SCRIPT 1\n16 7\nprint('città')\n{\"a\":1}" {
		t.Fatalf("wrong script body %q", got)
	}
	c := Client{session: "s", ticket: "t"}
	if _, e := c.Script(t.Context(), "s", "0 preview -", strings.Repeat("a", 137*1024), ""); e.Code() != "limit" {
		t.Fatal("oversized script reached pipe")
	}
}

func TestExactRevision(t *testing.T) {
	if !validRevision("18446744073709551614") || validRevision("18446744073709551616") || validRevision("01") {
		t.Fatal("revision must be an exact unsigned decimal string")
	}
}

func TestBuildsAreComparedByCommit(t *testing.T) {
	for _, c := range []struct {
		a, b string
		want bool
	}{
		{"0.1.0 (abcdef0)", "0.1.0 (abcdef0)", false},
		{"0.1.0 (abcdef0)", "0.1.0 (abcdef012)", false},
		{"0.1.0 (abcdef0)", "0.1.0 (1234567)", true},
		{"0.1.0 (abcdef0)", "0.2.0 (abcdef0)", true},
		{"0.1.0 (unknown)", "0.1.0 (1234567)", false},
	} {
		if got := differ(c.a, c.b); got != c.want {
			t.Errorf("differ(%q, %q) = %v", c.a, c.b, got)
		}
	}
}

func TestStatusNamesBothBuilds(t *testing.T) {
	status := Object{}
	(&Client{product: "9.8.7 (abcdef0)"}).describeBuilds(status)
	if status["workerBuild"] != Build() || status["desktopBuild"] != "9.8.7 (abcdef0)" || status["buildWarning"] == nil || status["workerPid"] == nil {
		t.Fatalf("different builds are not reported: %#v", status)
	}
	status = Object{}
	(&Client{product: Build()}).describeBuilds(status)
	if status["buildWarning"] != nil {
		t.Fatalf("equal builds raise a warning: %#v", status)
	}
}

// ADR-099: a write that KJ confirmed briefly is as certain as one with every ID, and a reply of another shape is not.
func TestReceiptShapes(t *testing.T) {
	for name, c := range map[string]struct {
		result Object
		valid  bool
	}{
		"full":           {Object{"revision": "4", "changed": true, "created": []any{"7"}}, true},
		"short":          {Object{"revision": "4", "changed": true, "objects": Object{"audioItems": []any{"7", "8"}}, "noteCount": "0"}, true},
		"short, nothing": {Object{"revision": "4", "changed": false, "objects": Object{}}, true},
		"neither":        {Object{"revision": "4", "changed": true}, false},
		"bad object":     {Object{"revision": "4", "changed": true, "objects": []any{"7"}}, false},
		"bad ID":         {Object{"revision": "4", "changed": true, "objects": Object{"tracks": []any{"0"}}}, false},
		"no revision":    {Object{"changed": true, "objects": Object{}}, false},
	} {
		if receipt(c.result) != c.valid {
			t.Errorf("%s: receipt is not %v", name, c.valid)
		}
	}
}
