// Package tools translates SDK calls using the authorized desktop's discovery. The list of tools ships with the worker.
package tools

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"slices"
	"strings"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/pipe"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

type obj = live.Object
type handler func(context.Context, obj) (obj, live.Error)
type worker struct {
	turns     queue
	server    *mcp.Server
	client    live.Client
	current   *catalog
	dynamic   []string
	bootstrap []string
	shipped   map[string]shippedTool
	granted   []any
}

func Run(ctx context.Context, p pipe.Transport) error {
	w := &worker{client: live.Client{Pipe: p}}
	w.server = mcp.NewServer(&mcp.Implementation{Name: "kj-mcp", Version: live.Product}, &mcp.ServerOptions{
		Instructions: "Select an explicit local endpoint. Every tool is listed from the start, but only the session tools work until kj_session_status reports the musician's approval, and each one needs its scope. Discover fields and read one exact revision. Preview before committing only musician-approved edits. Use kj_run_script for loops, many notes and edits computed from existing material, never a second kj-mcp. Inspect status and material before resolving lost writes.",
	})
	w.sessions()
	shipped, e := shippedTools()
	if e != nil {
		return errors.New("the shipped tool list is unreadable")
	}
	w.shipped = shipped
	w.offer()
	w.server.AddReceivingMiddleware(w.admit)
	defer func() {
		if w.turns.enter(context.Background(), true, queuePatience) == nil {
			defer w.turns.exit()
			w.client.Close()
		}
	}()
	return w.server.Run(ctx, &mcp.StdioTransport{MaxLineLength: 512 * 1024})
}

// Some clients call a known tool immediately after consent. Complete the same
// approval poll and version handshake before the SDK looks up that tool.
// Calls take turns, because everything below belongs to the one that runs.
func (w *worker) admit(next mcp.MethodHandler) mcp.MethodHandler {
	return func(ctx context.Context, method string, req mcp.Request) (mcp.Result, error) {
		call, ok := req.(*mcp.CallToolRequest)
		if !ok {
			return next(ctx, method, req)
		}
		if e := w.turns.enter(ctx, call.Params.Name == "kj_disconnect", queuePatience); e != nil {
			return result(nil, e)
		}
		defer w.turns.exit()
		ctx = w.turns.running(ctx)
		defer func() {
			if !w.client.Authorized() {
				w.clear()
			}
		}()
		if w.current == nil && !slices.Contains(w.bootstrap, call.Params.Name) {
			status, e := w.poll(ctx, false)
			if e != nil {
				return result(nil, e)
			}
			if w.current == nil {
				return result(nil, unconnected(get(status, "state")))
			}
		}
		return next(ctx, method, req)
	}
}

func (w *worker) poll(ctx context.Context, refresh bool) (obj, live.Error) {
	status, e := w.client.Status(ctx)
	w.granted = list(status["permissions"])
	if e == nil && status["state"] == "authorized" && (w.current == nil || refresh) {
		e = w.refresh(ctx)
	}
	if e.Code() == "version" {
		w.client.Close()
	}
	return status, e
}

func result(body obj, e live.Error) (*mcp.CallToolResult, error) {
	if e != nil {
		body = obj{"error": obj(e)}
	}
	text, _ := json.Marshal(body)
	return &mcp.CallToolResult{IsError: e != nil, StructuredContent: body, Content: []mcp.Content{&mcp.TextContent{Text: string(text)}}}, nil
}

func (w *worker) tool(name, description string, schema obj, f func(context.Context, json.RawMessage) (obj, live.Error)) {
	w.server.AddTool(&mcp.Tool{Name: name, Description: description, InputSchema: schema}, func(ctx context.Context, r *mcp.CallToolRequest) (*mcp.CallToolResult, error) {
		body, e := f(ctx, r.Params.Arguments)
		return result(body, e)
	})
}

func (w *worker) add(name, description string, properties obj, required []string, f handler) {
	w.tool(name, description, object(properties, required...), func(ctx context.Context, raw json.RawMessage) (obj, live.Error) {
		var args = obj{}
		if len(raw) > 0 {
			d := json.NewDecoder(bytes.NewReader(raw))
			d.UseNumber()
			if d.Decode(&args) != nil || args == nil {
				return nil, argError("arguments", nil, name, "", "",
					"JSON object", "invalid arguments object")
			}
		}
		unknown := []string{}
		for key, value := range args {
			if properties[key] == nil {
				unknown = append(unknown, key)
				continue
			}
			if value == nil {
				delete(args, key)
			}
		}
		if len(unknown) > 0 {
			slices.Sort(unknown)
			allowed := make([]string, 0, len(properties))
			for key := range properties {
				allowed = append(allowed, key)
			}
			slices.Sort(allowed)
			expected := "no fields"
			if len(allowed) > 0 {
				expected = "only fields: " + strings.Join(allowed, ", ")
			}
			key := unknown[0]
			return nil, argError("arguments", nil, name, key, formatReceived(args[key]), expected,
				unknownField(key, allowed))
		}
		for _, key := range required {
			if args[key] == nil {
				return nil, argError("arguments", nil, name, key, "", describeSchema(properties[key]),
					fmt.Sprintf("missing required field %q", key))
			}
		}
		return f(ctx, args)
	})
}

// clear goes back to the shipped list, without what only the last desktop offered.
func (w *worker) clear() {
	if w.current == nil {
		return
	}
	old := w.dynamic
	w.current, w.dynamic = nil, nil
	w.withdraw(old)
	w.offer()
}

func (w *worker) withdraw(names []string) {
	for _, name := range names {
		if _, listed := w.shipped[name]; !listed && !slices.Contains(w.dynamic, name) {
			w.server.RemoveTools(name)
		}
	}
}

func (w *worker) sessions() {
	w.bootstrap = []string{"kj_list_sessions", "kj_connect", "kj_session_status", "kj_disconnect", "kj_resolve_write"}
	w.add("kj_list_sessions", "List local KJ endpoints and PIDs.", obj{}, nil, func(context.Context, obj) (obj, live.Error) { return w.client.List(), nil })
	w.add("kj_connect", "Request consent at an explicit endpoint. Omit scopes for legacy project pairing. Poll kj_session_status.", obj{"endpoint": str(), "scopes": obj{"type": "array", "items": str(), "minItems": 1}}, []string{"endpoint"}, func(ctx context.Context, a obj) (obj, live.Error) {
		return w.client.Connect(ctx, get(a, "endpoint"), a["scopes"])
	})
	w.add("kj_session_status", "Poll approval, revision, permissions and uncertain writes. Set refresh to reload discovery.", obj{"refresh": typ("boolean")}, nil, func(ctx context.Context, a obj) (obj, live.Error) {
		return w.poll(ctx, a["refresh"] == true)
	})
	w.add("kj_disconnect", "Revoke this binding and forget its credentials.", obj{}, nil, func(ctx context.Context, _ obj) (obj, live.Error) { return w.client.Disconnect(ctx) })
	w.add("kj_resolve_write", "Inspect status and state first. Retry can apply an unadmitted write. Discard forgets the receipt.", obj{"session": str(), "action": enum([]string{"discard", "retry"})}, []string{"session", "action"}, func(ctx context.Context, a obj) (obj, live.Error) {
		return w.client.Resolve(ctx, get(a, "session"), get(a, "action"))
	})
}

func (w *worker) publish(c *catalog, defs map[string]*definition) {
	old := w.dynamic
	w.dynamic = nil
	w.current = c
	for name, d := range defs {
		w.dynamic = append(w.dynamic, name)
		d.props["session"] = str()
		w.add(name, d.description, d.props, append(d.required, "session"), func(ctx context.Context, a obj) (obj, live.Error) {
			if w.current != c || get(a, "session") != w.client.Session() {
				return nil, live.Fail("session")
			}
			return d.run(ctx, a)
		})
	}
	w.withdraw(old)
	w.offer()
}
