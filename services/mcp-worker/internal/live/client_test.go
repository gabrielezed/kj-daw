package live

import (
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
