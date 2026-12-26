package tools

import (
	"context"
	"encoding/json"
	"fmt"
	"maps"
	"slices"
	"strings"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

const devicePage = 128

var detailLevels = []string{"summary", "short", "full"}

// The fields a summary keeps: what is needed to choose a parameter and write a valid value.
var (
	parameterSummary = []string{"id", "label", "type", "unit", "minimum", "maximum", "default", "choices", "automatable"}
	operationSummary = []string{"id", "label", "kind", "invoke"}
)

// shareChoices sends a list of choices that several parameters repeat once, under a name that they refer to (#228).
func shareChoices(parameters []any) ([]any, obj) {
	uses, names, lists := map[string]int{}, map[string]string{}, obj{}
	text := func(raw any) string {
		data, _ := json.Marshal(dict(raw)["choices"])
		return string(data)
	}
	for _, raw := range parameters {
		uses[text(raw)]++
	}
	out := make([]any, 0, len(parameters))
	for _, raw := range parameters {
		key := text(raw)
		if len(list(dict(raw)["choices"])) == 0 || uses[key] < 2 {
			out = append(out, raw)
			continue
		}
		if names[key] == "" {
			names[key] = fmt.Sprintf("choices%d", len(names)+1)
			lists[names[key]] = dict(raw)["choices"]
		}
		shared := maps.Clone(dict(raw))
		delete(shared, "choices")
		shared["choicesFrom"] = names[key]
		out = append(out, shared)
	}
	return out, lists
}

// summarize keeps the named fields of each entry, drops empty ones and collects the names of the others.
func summarize(entries []any, keep []string, omitted map[string]bool) []any {
	out := make([]any, 0, len(entries))
	for _, raw := range entries {
		short := obj{}
		for key, value := range dict(raw) {
			if items, ok := value.([]any); value == "" || ok && len(items) == 0 {
				continue
			}
			if slices.Contains(keep, key) {
				short[key] = value
			} else {
				omitted[key] = true
			}
		}
		out = append(out, short)
	}
	return out
}

// device describes one device type with a page of its parameters, so the reply does not grow with the other loaded
// devices (#157). A summary names the fields it leaves out.
func (c *catalog) device(ctx context.Context, a obj, profile string, selected, full bool) (obj, live.Error) {
	const tool = "kj_discover_operations"
	page := map[string]int{"offset": 0, "limit": devicePage}
	for key, minimum := range map[string]int{"offset": 0, "limit": 1} {
		if a[key] == nil {
			continue
		}
		n, _ := a[key].(json.Number)
		value, err := n.Int64()
		if err != nil || value < int64(minimum) || key == "limit" && value > devicePage || value > 1<<31-1 {
			expected := "integer from 0"
			if key == "limit" {
				expected = fmt.Sprintf("integer (1..%d)", devicePage)
			}
			return nil, argError("arguments", nil, tool, key, formatReceived(a[key]), expected,
				fmt.Sprintf("invalid value for field %q", key))
		}
		page[key] = int(value)
	}
	for _, key := range []string{"device", "parameter"} {
		if text, ok := a[key].(string); a[key] != nil && (!ok || text == "") {
			return nil, argError("arguments", nil, tool, key, formatReceived(a[key]), "non-empty string",
				fmt.Sprintf("invalid value for field %q", key))
		}
	}
	read := c.catalogDevice
	if !selected && c.methods["devices.describe"] != nil {
		read = c.desktopDevice
	}
	reply, e := read(ctx, a, profile, page["offset"], page["limit"])
	if e != nil {
		return nil, e
	}
	device := maps.Clone(dict(reply["device"]))
	if device == nil {
		return nil, live.Fail("response")
	}
	out := obj{"device": device, "total": reply["total"], "offset": reply["offset"], "nextOffset": reply["nextOffset"],
		"detail": "full", "sections": []any{"device"}}
	if full {
		return out, nil
	}
	out["detail"] = "summary"
	omitted := map[string]bool{}
	device["parameters"] = summarize(list(device["parameters"]), parameterSummary, omitted)
	if operations := list(device["operations"]); len(operations) > 0 {
		device["operations"] = summarize(operations, operationSummary, omitted)
	}
	if a["detail"] == "short" {
		out["detail"] = "short"
		var lists obj
		if device["parameters"], lists = shareChoices(list(device["parameters"])); len(lists) > 0 {
			out["choiceLists"] = lists
		}
	}
	if len(omitted) > 0 {
		out["omittedFields"] = slices.Sorted(maps.Keys(omitted))
		out["more"] = `Pass "detail": "full" for the omitted fields.`
	}
	return out, nil
}

// desktopDevice asks the desktop, whose profile listings may leave out the parameters of large devices.
func (c *catalog) desktopDevice(ctx context.Context, a obj, _ string, offset, limit int) (obj, live.Error) {
	status, e := c.read(ctx, "session.describe")
	if e != nil {
		return nil, e
	}
	request := obj{"session": a["session"], "base": status["revision"], "type": a["device"],
		"offset": json.Number(fmt.Sprint(offset)), "limit": json.Number(fmt.Sprint(limit))}
	if a["parameter"] != nil {
		request["filter"] = a["parameter"]
	}
	return c.invoke(ctx, c.methods["devices.describe"], request, true)
}

// catalogDevice pages one entry of a profile's device catalog, read again so that a plug-in loaded since is found.
func (c *catalog) catalogDevice(ctx context.Context, a obj, profile string, offset, limit int) (obj, live.Error) {
	if profile != "" {
		if e := c.profile(ctx, "api.discover-"+profile); e != nil {
			return nil, e
		}
	}
	for _, section := range deviceSections {
		for _, raw := range list(c.profiles[profile][section]) {
			if dict(raw)["id"] != a["device"] {
				continue
			}
			device := maps.Clone(dict(raw))
			device["role"] = strings.TrimSuffix(section, "Types")
			matching := []any{}
			text := strings.ToLower(get(a, "parameter"))
			for _, parameter := range list(device["parameters"]) {
				p := dict(parameter)
				if strings.Contains(strings.ToLower(get(p, "id")), text) || strings.Contains(strings.ToLower(get(p, "label")), text) {
					matching = append(matching, parameter)
				}
			}
			start := min(offset, len(matching))
			end := min(start+limit, len(matching))
			device["parameters"] = matching[start:end]
			var next any
			if end < len(matching) {
				next = end
			}
			return obj{"device": device, "total": len(matching), "offset": offset, "nextOffset": next}, nil
		}
	}
	return nil, argError("missing", nil, "kj_discover_operations", "device", formatReceived(a["device"]),
		"an ID from deviceTypes", "no loaded device has this type; KJ loads a plug-in when a preview or commit first uses it")
}
