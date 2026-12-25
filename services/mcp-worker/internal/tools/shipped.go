package tools

import (
	"bytes"
	"context"
	_ "embed"
	"encoding/json"
	"maps"
	"os"
	"slices"
	"strconv"
	"strings"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

// The live methods of the desktop this worker was built with (ADR-071). A client that lists tools only once sees
// all of them before approval. After approval the connected desktop's own discovery replaces what it offers.
//
//go:embed shipped.json
var shippedMethods []byte

type shippedTool struct {
	*definition
	permissions []string // Any of them offers the tool.
}

func shippedTools() (map[string]shippedTool, live.Error) {
	var data obj
	d := json.NewDecoder(bytes.NewReader(shippedMethods))
	d.UseNumber()
	if d.Decode(&data) != nil {
		return nil, live.Fail("response")
	}
	c := &catalog{client: &live.Client{}, methods: map[string]obj{}, profiles: map[string]obj{}, history: obj{"operations": data["history"]}, audio: data}
	if e := c.methodsFrom(data); e != nil {
		return nil, e
	}
	for name := range c.methods {
		if profile, ok := strings.CutPrefix(name, "api.discover"); ok {
			c.profiles[strings.TrimPrefix(profile, "-")] = obj{}
		}
	}
	tools := map[string]shippedTool{}
	for name, d := range c.definitions() {
		tools[name] = shippedTool{definition: d}
	}
	// A tool can stand for several methods. Ask for the tools of each one alone.
	for name, m := range c.methods {
		alone := &catalog{methods: map[string]obj{name: m}, history: c.history, audio: data}
		if name == "api.discover" {
			alone.profiles = c.profiles
		}
		for tool := range alone.definitions() {
			entry := tools[tool]
			if permission := get(m, "permission"); permission != "" && !slices.Contains(entry.permissions, permission) {
				entry.permissions = append(entry.permissions, permission)
				slices.Sort(entry.permissions)
				tools[tool] = entry
			}
		}
	}
	return tools, nil
}

// offer lists the shipped tools that the connected desktop, if any, does not offer to this client. They only explain
// what is missing and never reach KJ.
func (w *worker) offer() {
	for name, tool := range w.shipped {
		if slices.Contains(w.dynamic, name) {
			continue
		}
		props := maps.Clone(tool.props)
		props["session"] = str()
		w.tool(name, tool.description, object(props, append(slices.Clone(tool.required), "session")...),
			func(context.Context, json.RawMessage) (obj, live.Error) { return nil, w.missing(name, tool) })
	}
}

func (w *worker) missing(name string, tool shippedTool) live.Error {
	for _, permission := range tool.permissions {
		if permission == "authorized" || slices.Contains(w.granted, any(permission)) {
			return live.Error{"code": "method", "message": "The connected KJ does not offer " + name +
				". This kj-mcp (" + live.Build() + ") was built for another version of KJ. Nothing was changed. After an update, close this client completely and open it again."}
		}
	}
	return live.Error{"code": "permission", "message": name + " needs a permission that this connection does not have: " +
		strings.Join(tool.permissions, " or ") + ". Nothing was changed. To ask the musician for it, call kj_disconnect, then kj_connect with every scope you need.",
		"details": obj{"required": tool.permissions, "granted": w.granted}}
}

// unconnected explains why a tool cannot run yet. Codes stay those of the connection state.
func unconnected(state string) live.Error {
	const again = " Nothing was changed. Call kj_connect to ask the musician again."
	message := ""
	switch state {
	case "disconnected":
		state, message = "session", "This kj-mcp (process "+strconv.Itoa(os.Getpid())+") is not connected to KJ. Nothing was changed. If kj_session_status says otherwise, the client runs two kj-mcp and its configuration has an entry too many. Otherwise call kj_list_sessions, then kj_connect, and poll kj_session_status until the musician has approved in KJ."
	case "pending":
		message = "The musician has not approved the connection in KJ yet. Nothing was changed. Poll kj_session_status until its state is authorized."
	case "denied":
		message = "The musician denied the connection." + again
	case "revoked":
		message = "The musician ended the connection in KJ." + again
	case "expired":
		message = "The connection has expired." + again
	case "session":
		message = "KJ opened another project or closed this one, which ended the connection." + again
	default:
		return live.Fail(state)
	}
	return live.Error{"code": state, "message": message}
}
