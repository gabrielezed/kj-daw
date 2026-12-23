package tools

import (
	"context"
	"fmt"
	"testing"
)

func names(values ...string) []any {
	out := []any{}
	for _, name := range values {
		out = append(out, obj{"name": name, "fields": []any{}})
	}
	return out
}

// #75: a listing is complete by name, or says what it leaves out and how to get it.
func TestListingsNameWhatTheyOmit(t *testing.T) {
	keys := obj{"id": "test.keys", "name": "Keys", "parameters": []any{obj{"id": "tune"}}}
	shape := obj{"id": "test.shape", "name": "Shape", "parameters": []any{}}
	c := &catalog{order: []string{"", "timing", "legacy", "routing"}, commands: map[string]obj{}, profiles: map[string]obj{
		"":        {"commands": names("tracks.add")},
		"timing":  {"commands": names("tracks.add")},
		"legacy":  {"commands": names("tracks.add", "old.alias"), "instrumentTypes": []any{keys}},
		"routing": {"commands": names("tracks.add", "inserts.add", "automation.set"), "instrumentTypes": []any{keys}, "effectTypes": []any{shape}},
	}}
	got, e := c.discover(context.Background(), obj{})
	if e != nil {
		t.Fatal(e)
	}
	for key, want := range map[string]string{
		"operations":        "[tracks.add inserts.add automation.set]",
		"omittedOperations": "[old.alias]",
		"omittedSections":   "map[effectTypes:[routing] instrumentTypes:[legacy routing]]",
		"deviceTypes":       "[map[id:test.keys name:Keys parameterCount:1 role:instrument] map[id:test.shape name:Shape parameterCount:0 role:effect]]",
		"sections":          "[operations limits deviceTypes]",
	} {
		if fmt.Sprint(got[key]) != want {
			t.Errorf("default %s: got %v want %s", key, got[key], want)
		}
	}
	if got["instrumentTypes"] != nil || got["effectTypes"] != nil {
		t.Error("the default listing returned full device catalogs")
	}
	partial := obj{"operations": []any{"tracks.add", "old.alias"}, "instrumentTypes": []any{keys}}
	c.markOmitted(partial)
	if fmt.Sprint(partial["omittedOperations"]) != "[inserts.add automation.set]" ||
		fmt.Sprint(partial["omittedSections"]) != "map[effectTypes:[routing]]" {
		t.Errorf("a partial listing hid its omissions: %v", partial)
	}
}
