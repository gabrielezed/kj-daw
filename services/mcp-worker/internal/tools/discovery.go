package tools

import (
	"context"
	"encoding/json"
	"fmt"
	"regexp"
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
		return live.Version()
	}
	for _, raw := range list(data["methods"]) {
		m := dict(raw)
		name := get(m, "name")
		if !identifier.MatchString(name) || list(m["fields"]) == nil {
			return live.Version()
		}
		for _, f := range list(m["fields"]) {
			if get(dict(f), "name") == "" || !knownField(dict(f)) {
				return live.Version()
			}
		}
		switch get(m, "sequence") {
		case "", "write", "runtime", "audio":
		default:
			return live.Version()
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
		return live.Version()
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
			return live.Version()
		}
		for _, raw := range list(op["fields"]) {
			if !knownField(dict(raw)) {
				return live.Version()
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
			if data["historyVersion"] != json.Number("1") {
				return live.Version()
			}
			for _, raw := range list(data["operations"]) {
				op := dict(raw)
				if list(op["fieldSchema"]) == nil {
					return live.Version()
				}
				for _, f := range list(op["fieldSchema"]) {
					if !knownField(dict(f)) {
						return live.Version()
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
			return live.Version()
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
			types = append(types, obj{"id": device["id"], "name": device["name"],
				"role": strings.TrimSuffix(section, "Types")})
		}
	}
	return types
}

// Name what a listing leaves out and which profile flags return it (#75).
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

// Without options, list the most complete profile's operations and device types by name. A profile flag selects
// that profile's operations and full device catalog, and names what it leaves out.
func (c *catalog) discover(ctx context.Context, a obj) (obj, live.Error) {
	profile, selected := "", false
	for _, key := range c.order {
		if !selected && len(list(c.profiles[key]["commands"])) >= len(list(c.profiles[profile]["commands"])) {
			profile = key // The most complete profile is the default.
		}
		if a[key] == true {
			profile, selected = key, true
		}
	}
	// Explicit profile requests refresh their installed catalog within the grant.
	if profile != "" && a[profile] == true {
		if e := c.profile(ctx, "api.discover-"+profile); e != nil {
			return nil, e
		}
	}
	data := c.profiles[profile]
	names := []any{}
	keys := []string{"apiVersion", "ticksPerQuarter", "maxRecordBytes", "effectTypes", "instrumentTypes"}
	if name := get(a, "operation"); name != "" {
		op := c.commands[name]
		if op == nil {
			return nil, live.Fail("method")
		}
		names = append(names, describeOperation(op))
		// #95: one operation's schema stays bounded however many providers are registered.
		// The device catalog is read with the devices query or a profile listing.
		keys = keys[:3]
	} else {
		for _, op := range list(data["commands"]) {
			names = append(names, get(dict(op), "name"))
		}
		if !selected {
			keys = keys[:3]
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
	if get(a, "operation") == "" {
		if !selected {
			if types := deviceTypes(data); len(types) > 0 {
				out["deviceTypes"] = types
				sections = append(sections, "deviceTypes")
			}
		}
		c.markOmitted(out)
	}
	out["sections"] = sections
	return out, nil
}
