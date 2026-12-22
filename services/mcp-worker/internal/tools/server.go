// Package tools translates SDK calls using the authorized desktop's discovery.
package tools

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"slices"
	"strings"
	"sync"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/pipe"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

type obj = live.Object
type handler func(context.Context, obj) (obj, live.Error)
type worker struct {
	mu        sync.Mutex
	server    *mcp.Server
	client    live.Client
	current   *catalog
	dynamic   []string
	bootstrap []string
}

func Run(ctx context.Context, p pipe.Transport) error {
	w := &worker{client: live.Client{Pipe: p}}
	w.server = mcp.NewServer(&mcp.Implementation{Name: "kj-mcp", Version: "0.1.0"}, &mcp.ServerOptions{
		Instructions: "Select an explicit local endpoint. Poll kj_session_status for approval, then refresh tools/list. Discover fields and read one exact revision. Preview before committing only musician-approved edits. Inspect status and material before resolving lost writes.",
	})
	w.sessions()
	w.server.AddReceivingMiddleware(w.admit)
	defer func() { w.mu.Lock(); defer w.mu.Unlock(); w.client.Close() }()
	return w.server.Run(ctx, &mcp.StdioTransport{MaxLineLength: 128 * 1024})
}

// Some clients call a known tool immediately after consent. Complete the same
// approval poll and version handshake before the SDK looks up that tool.
func (w *worker) admit(next mcp.MethodHandler) mcp.MethodHandler {
	return func(ctx context.Context, method string, req mcp.Request) (mcp.Result, error) {
		call, ok := req.(*mcp.CallToolRequest)
		if !ok {
			return next(ctx, method, req)
		}
		if !w.mu.TryLock() {
			return result(nil, live.Fail("busy"))
		}
		defer w.mu.Unlock()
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
				code := get(status, "state")
				if code == "disconnected" {
					code = "session"
				}
				return result(nil, live.Fail(code))
			}
		}
		return next(ctx, method, req)
	}
}

func (w *worker) poll(ctx context.Context, refresh bool) (obj, live.Error) {
	status, e := w.client.Status(ctx)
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

func (w *worker) add(name, description string, properties obj, required []string, f handler) {
	if w.current == nil {
		w.bootstrap = append(w.bootstrap, name)
	}
	schema := object(properties, required...)
	w.server.AddTool(&mcp.Tool{Name: name, Description: description, InputSchema: schema}, func(ctx context.Context, r *mcp.CallToolRequest) (*mcp.CallToolResult, error) {
		var args = obj{}
		if len(r.Params.Arguments) > 0 {
			d := json.NewDecoder(bytes.NewReader(r.Params.Arguments))
			d.UseNumber()
			if d.Decode(&args) != nil || args == nil {
				return result(nil, argError("arguments", nil, name, "", truncate(string(r.Params.Arguments)),
					"JSON object", "invalid arguments object"))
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
			return result(nil, argError("arguments", nil, name, key, formatReceived(args[key]), expected,
				fmt.Sprintf("unknown field %q", key)))
		}
		for _, key := range required {
			if args[key] == nil {
				return result(nil, argError("arguments", nil, name, key, "", describeSchema(properties[key]),
					fmt.Sprintf("missing required field %q", key)))
			}
		}
		body, e := f(ctx, args)
		return result(body, e)
	})
}

func (w *worker) clear() {
	if len(w.dynamic) > 0 {
		w.server.RemoveTools(w.dynamic...)
	}
	w.current = nil
	w.dynamic = nil
}

func (w *worker) sessions() {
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
	for _, name := range old {
		if !slices.Contains(w.dynamic, name) {
			w.server.RemoveTools(name)
		}
	}
}
