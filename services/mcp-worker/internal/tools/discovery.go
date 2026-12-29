package tools

import (
	"context"
	"encoding/json"
	"fmt"
	"regexp"
	"slices"
	"strings"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

type catalog struct {
	client   *live.Client
	methods  map[string]obj
	profiles map[string]obj
	order    []string
	commands map[string]obj
	history  obj
	audio    obj
}

var deviceSections = []string{"instrumentTypes", "effectTypes"}

var identifier = regexp.MustCompile("^[a-z][a-z0-9.-]*$")

func get(o obj, key string) string { s, _ := o[key].(string); return s }

func dict(v any) obj { m, _ := v.(obj); return m }

func list(v any) []any { a, _ := v.([]any); return a }

func bad() live.Error { return live.Fail("arguments") }

func (c *catalog) read(ctx context.Context, name string) (obj, live.Error) {
	return c.client.Call(ctx, c.client.Session(), name, "", nil, "")
}

func (c *catalog) methodsFrom(data obj) live.Error {
	if !live.Compatible(data) || len(list(data["methods"])) == 0 {
		return c.client.Version()
	}
	for _, raw := range list(data["methods"]) {
		m := dict(raw)
		name := get(m, "name")
		if !identifier.MatchString(name) || list(m["fields"]) == nil {
			return c.client.Version()
		}
		for _, f := range list(m["fields"]) {
			if get(dict(f), "name") == "" || !knownField(dict(f)) {
				return c.client.Version()
			}
		}
		switch get(m, "sequence") {
		case "", "write", "runtime", "audio":
		default:
			return c.client.Version()
		}
		c.methods[name] = m
	}
	return nil
}

func (c *catalog) profile(ctx context.Context, name string) live.Error {
	data, e := c.read(ctx, name)
	if e != nil {
		return e
	}
	meta := dict(data["live"])
	if data["apiVersion"] != json.Number("1") || meta["protocol"] != json.Number("1") || meta["methodSchemaVersion"] != json.Number("1") || !live.Compatible(meta) {
		return c.client.Version()
	}
	if name == "api.discover" || name == "api.discover-routing" {
		if e := c.methodsFrom(meta); e != nil {
			return e
		}
	}
	profile := strings.TrimPrefix(name, "api.discover")
	profile = strings.TrimPrefix(profile, "-")
	for _, item := range list(data["commands"]) {
		op := dict(item)
		key := get(op, "name")
		if !identifier.MatchString(key) || list(op["fields"]) == nil {
			return c.client.Version()
		}
		for _, raw := range list(op["fields"]) {
			if !knownField(dict(raw)) {
				return c.client.Version()
			}
		}
	}
	// Publish only a fully decoded profile. A refresh can remove commands
	// as well as add them, so rebuild the union in discovery order.
	if c.profiles[profile] == nil {
		c.order = append(c.order, profile)
	}
	c.profiles[profile] = data
	clear(c.commands)
	for _, name := range c.order {
		for _, item := range list(c.profiles[name]["commands"]) {
			op := dict(item)
			c.commands[get(op, "name")] = op
		}
	}
	return nil
}

func (w *worker) refresh(ctx context.Context) live.Error {
	c := &catalog{client: &w.client, methods: map[string]obj{}, profiles: map[string]obj{}, commands: map[string]obj{}}
	if w.client.Project() {
		if e := c.profile(ctx, "api.discover"); e != nil {
			return e
		}
		for _, item := range list(dict(c.profiles[""]["live"])["methods"]) {
			name := get(dict(item), "name")
			if strings.HasPrefix(name, "api.discover-") {
				if e := c.profile(ctx, name); e != nil {
					return e
				}
			}
		}
		if c.methods["history.discover"] != nil {
			data, e := c.read(ctx, "history.discover")
			if e != nil {
				return e
			}
			if data["historyVersion"] != live.HistoryVersion {
				return w.client.Version()
			}
			for _, raw := range list(data["operations"]) {
				op := dict(raw)
				if list(op["fieldSchema"]) == nil {
					return w.client.Version()
				}
				for _, f := range list(op["fieldSchema"]) {
					if !knownField(dict(f)) {
						return w.client.Version()
					}
				}
			}
			c.history = data
		}
	} else {
		data, e := c.read(ctx, "runtime.discover")
		if e != nil {
			return e
		}
		if e = c.methodsFrom(data); e != nil {
			return e
		}
	}
	if !w.client.Project() || c.methods["audio.discover"] != nil {
		data, e := c.read(ctx, "audio.discover")
		if e != nil {
			return e
		}
		if e = c.methodsFrom(data); e != nil {
			return e
		}
		c.audio = data
	}
	defs := c.definitions()
	for _, name := range w.bootstrap {
		if defs[name] != nil {
			return w.client.Version()
		}
	}
	w.publish(c, defs)
	return nil
}

// List a profile's device types by ID and name, without their parameters.
func deviceTypes(data obj) []any {
	types := []any{}
	for _, section := range deviceSections {
		for _, raw := range list(data[section]) {
			device := dict(raw)
			count := device["parameterCount"]
			if count == nil {
				count = len(list(device["parameters"]))
			}
			types = append(types, obj{"id": device["id"], "name": device["name"],
				"role": strings.TrimSuffix(section, "Types"), "parameterCount": count})
		}
	}
	return types
}

// Name what a listing leaves out and which profile flags return it (#75), for device catalogs with detail full.
func (c *catalog) markOmitted(out obj) {
	listed := map[string]bool{}
	for _, name := range list(out["operations"]) {
		listed[fmt.Sprint(name)] = true
	}
	operations, sections := []any{}, obj{}
	seen := map[string]bool{}
	for _, profile := range c.order {
		for _, raw := range list(c.profiles[profile]["commands"]) {
			name := get(dict(raw), "name")
			if !listed[name] && !seen[name] {
				seen[name] = true
				operations = append(operations, name)
			}
		}
		for _, section := range deviceSections {
			if _, here := out[section]; here || profile == "" || c.profiles[profile][section] == nil {
				continue
			}
			sections[section] = append(list(sections[section]), profile)
		}
	}
	if len(operations) > 0 {
		out["omittedOperations"] = operations
	}
	if len(sections) > 0 {
		out["omittedSections"] = sections
	}
}

// discoveryOptions declares the arguments of kj_discover_operations. Each profile the desktop offers is a flag.
func (c *catalog) discoveryOptions() obj {
	props := obj{
		"operation": obj{"type": "string", "description": "one operation name, for its fields"},
		"device":    obj{"type": "string", "description": "one device type ID from deviceTypes, or from kj_query kind plugins once loaded, for its parameters and operations"},
		"parameter": obj{"type": "string", "description": "with device: only parameters whose ID or label contains this text"},
		"offset":    obj{"type": "integer", "minimum": 0, "description": "with device: first parameter, from nextOffset"},
		"limit":     obj{"type": "integer", "minimum": 1, "maximum": devicePage, "description": "with device: parameters per page"},
		"detail": obj{"type": "string", "enum": detailLevels, "default": "summary",
			"description": "short sends a list of choices that several parameters share once, in choiceLists, and each names it in choicesFrom. full adds descriptions, conditions and constraints to a device, and complete device catalogs to a listing, which can be very large with plug-ins loaded"},
	}
	for name := range c.profiles {
		if name != "" {
			props[name] = typ("boolean")
		}
	}
	return props
}

// Without options, list the most complete profile's operations and device types by name. A profile flag selects
// another profile. Everything longer is read one operation or device at a time, or asked for with detail full.
func (c *catalog) discover(ctx context.Context, a obj) (obj, live.Error) {
	const tool = "kj_discover_operations"
	if detail := a["detail"]; detail != nil && !slices.Contains(detailLevels, fmt.Sprint(detail)) {
		return nil, argError("arguments", nil, tool, "detail", formatReceived(detail),
			"one of: "+strings.Join(detailLevels, ", "), `invalid value for field "detail"`)
	}
	full := a["detail"] == "full"
	if a["device"] == nil {
		for _, key := range []string{"parameter", "offset", "limit"} {
			if a[key] != nil {
				return nil, argError("arguments", nil, tool, key, formatReceived(a[key]),
					`"device" with a device type ID`, fmt.Sprintf("field %q reads the parameters of one device", key))
			}
		}
	} else if a["operation"] != nil {
		return nil, argError("arguments", nil, tool, "operation", formatReceived(a["operation"]),
			`either "operation" or "device"`, "one call describes one operation or one device")
	}
	profile, selected := "", false
	for _, key := range c.order {
		if !selected && len(list(c.profiles[key]["commands"])) >= len(list(c.profiles[profile]["commands"])) {
			profile = key // The most complete profile is the default.
		}
		if a[key] == true {
			profile, selected = key, true
		}
	}
	if a["device"] != nil {
		return c.device(ctx, a, profile, selected, full)
	}
	// Explicit profile requests refresh their installed catalog within the grant.
	if selected && profile != "" {
		if e := c.profile(ctx, "api.discover-"+profile); e != nil {
			return nil, e
		}
	}
	data := c.profiles[profile]
	names := []any{}
	keys := []string{"apiVersion", "ticksPerQuarter", "maxRecordBytes"}
	name := get(a, "operation")
	if name != "" {
		op := c.commands[name]
		if op == nil {
			return nil, live.Fail("method")
		}
		names = append(names, c.describeOperation(op))
	} else {
		for _, op := range list(data["commands"]) {
			names = append(names, get(dict(op), "name"))
		}
		// #95: one operation's schema stays bounded however many providers are registered.
		if full {
			keys = append(keys, "effectTypes", "instrumentTypes")
		}
	}
	meta := dict(data["live"])
	out := obj{"operations": names, "maxBatch": meta["maxBatch"], "maxCreated": meta["maxCreated"]}
	sections := []any{"operations", "limits"}
	for _, key := range keys {
		if v, ok := data[key]; ok {
			out[key] = v
			if strings.HasSuffix(key, "Types") {
				sections = append(sections, key)
			}
		}
	}
	// Say what the response holds, so a client knows nothing was dropped silently.
	if name == "" {
		if types := deviceTypes(data); !full && len(types) > 0 {
			out["deviceTypes"] = types
			sections = append(sections, "deviceTypes")
		}
		c.markOmitted(out)
		out["more"] = `Pass "operation" with one name for its fields, or "device" with one ID from deviceTypes for its parameters.`
	}
	out["sections"] = sections
	return out, nil
}
