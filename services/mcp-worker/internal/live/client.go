// Package live owns one binding. The stdio dispatcher serializes access.
package live

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"regexp"
	"runtime/debug"
	"strconv"
	"strings"
	"time"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/pipe"
)

type Object = map[string]any
type Error Object

func (e Error) Code() string { s, _ := e["code"].(string); return s }

func Fail(code string) Error { return Error{"code": code, "message": "KJ worker: " + code} }

// tooLarge names the limit, its value and what was sent. The caller adds where in the request it was.
func tooLarge(what, limit string, actual, maximum int) Error {
	return Error{"code": "limit", "message": fmt.Sprintf("%s is too long: %d bytes, at most %d. Nothing was sent", what, actual, maximum),
		"details": Object{"limit": limit, "actual": strconv.Itoa(actual), "maximum": strconv.Itoa(maximum)}}
}

func spent() Error {
	return Error{"code": "limit", "message": "This kj-mcp has used every request ID. Restart it",
		"details": Object{"limit": "requestIds", "actual": strconv.FormatUint(^uint64(0), 10), "maximum": strconv.FormatUint(^uint64(0), 10)}}
}

// occupied says why a request did not go through now, and when to ask again. No wait helps a second connection.
func occupied(message string, wait int) Error {
	e := Error{"code": "busy", "message": message}
	if wait > 0 {
		e["details"] = Object{"retryAfterSeconds": wait}
	}
	return e
}

// Product is the KJ version this worker ships with. A test compares it with the build.
const Product = "0.1.0-alpha.6"

// Build names this worker as the desktop names itself in session.hello: the version and the short commit.
func Build() string {
	commit := "unknown"
	if info, ok := debug.ReadBuildInfo(); ok {
		for _, s := range info.Settings {
			if s.Key == "vcs.revision" && len(s.Value) >= 7 {
				commit = s.Value[:7]
			}
		}
	}
	return Product + " (" + commit + ")"
}

// Version reports two builds that do not fit. Neither side can tell which one is older, but after an update it is
// usually a client that still runs the kj-mcp it started before.
func (c *Client) Version() Error {
	desktop := c.product
	if desktop == "" {
		desktop = "a version that it does not report"
	}
	return Error{"code": "version", "message": "This kj-mcp and the open KJ do not fit together. kj-mcp is " + Build() + " and KJ is " + desktop +
		". Nothing was changed. If KJ was updated, close this client completely, also from the notification area, and open it again so that it starts the new kj-mcp. If that does not help, use the kj-mcp that came with this KJ.",
		"details": Object{"worker": Build(), "desktop": desktop}}
}

// describeBuilds names both builds in a status, and says so when they are not from the same package. That is allowed,
// because the protocol decides what works, but an old kj-mcp lacks the newer tools and nothing else would show it.
func (c *Client) describeBuilds(status Object) {
	worker := Build()
	status["workerBuild"], status["workerPid"] = worker, os.Getpid()
	if c.product == "" {
		return
	}
	status["desktopBuild"] = c.product
	if differ(worker, c.product) {
		status["buildWarning"] = "This kj-mcp and the open KJ are different builds, so some tools may be missing or outdated. Tell the musician. After an update of KJ, close this client completely and open it again, and check that its configuration has a single kj entry, for the kj-mcp beside KJ.exe."
	}
}

// differ compares the names that Build gives. A build that does not know its commit is never reported.
func differ(a, b string) bool {
	versionA, commitA, _ := strings.Cut(strings.TrimSuffix(a, ")"), " (")
	versionB, commitB, _ := strings.Cut(strings.TrimSuffix(b, ")"), " (")
	if versionA != versionB {
		return true
	}
	if len(commitA) < 7 || len(commitB) < 7 || commitA == "unknown" || commitB == "unknown" {
		return false
	}
	return commitA[:7] != commitB[:7]
}

var digest = regexp.MustCompile("^[0-9a-f]{64}$")
var scopeName = regexp.MustCompile("^[a-z][a-z.-]*$")
var decimal = regexp.MustCompile("^(0|[1-9][0-9]*)$")

type pending struct {
	id        string
	body      []byte
	inspected bool
}

type Client struct {
	Pipe                             pipe.Transport
	endpoint, session, ticket, state string
	id                               uint64
	project                          bool
	audioVersion                     any
	product                          string // The build of the desktop, once it said hello.
	uncertain                        *pending
}

func (c *Client) Authorized() bool { return c.state == "authorized" && c.ticket != "" }

func (c *Client) List() Object {
	endpoints := []Object{}
	for _, name := range c.Pipe.Endpoints() {
		if pid := pipe.PID(name); pid != 0 {
			endpoints = append(endpoints, Object{"endpoint": name, "pid": pid})
		}
	}
	return Object{"endpoints": endpoints}
}

// HistoryVersion is the version of the history methods. Since 2, select and open keep the session.
const HistoryVersion = json.Number("2")

// Protocol 1 has a single version for each implemented extension.
func Compatible(o Object) bool {
	for key, value := range o {
		version := json.Number("1")
		if key == "historyVersion" {
			version = HistoryVersion
		}
		if (key == "protocol" || strings.HasSuffix(key, "Version")) && value != version {
			return false
		}
	}
	return true
}

func argFail(operation, field, received, expected, reason string) Error {
	if len(received) > 80 {
		limit := 77
		end := 0
		for i := range received {
			if i > limit {
				break
			}
			end = i
		}
		received = received[:end] + "..."
	}
	details := Object{"operation": operation, "field": field, "expected": expected}
	msg := operation + ": " + reason + "; expected " + expected
	if received != "" {
		details["received"] = received
		msg += ", got " + received
	}
	return Error{"code": "arguments", "message": msg, "details": details}
}

func (c *Client) Connect(ctx context.Context, endpoint string, scopes any) (Object, Error) {
	if c.ticket != "" {
		return nil, occupied("This kj-mcp already holds a connection or a request for one. Read kj_session_status, or use kj_disconnect before connecting again", 0)
	}
	if pipe.PID(endpoint) == 0 {
		return nil, argFail("kj_connect", "endpoint", fmt.Sprintf("%q", endpoint), "local KJ endpoint name (e.g. kj-live-v1-<pid>)", `invalid value for field "endpoint"`)
	}
	project := scopes == nil
	method, fields := "session.request", "\"KJ MCP adapter\""
	if scopes != nil {
		list, ok := scopes.([]any)
		if !ok || len(list) == 0 {
			raw, _ := json.Marshal(scopes)
			return nil, argFail("kj_connect", "scopes", string(raw), "non-empty array of scope names", `invalid value for field "scopes"`)
		}
		names := []string{}
		for _, item := range list {
			name, _ := item.(string)
			if !scopeName.MatchString(name) {
				raw, _ := json.Marshal(item)
				return nil, argFail("kj_connect", "scopes", string(raw), "scope names matching ^[a-z][a-z.-]*$", `invalid scope in field "scopes"`)
			}
			names = append(names, name)
			project = project || name == "project.read"
		}
		method = "session.request-scopes"
		fields += " " + strings.Join(names, ",")
	}
	*c = Client{Pipe: c.Pipe, id: c.id, endpoint: endpoint, project: project}
	hello, e := c.call(ctx, "session.hello", "-", "-", "", nil, "")
	if e != nil {
		return nil, e
	}
	c.product, _ = hello["product"].(string)
	if len(c.product) > 64 {
		c.product = ""
	}
	if !Compatible(hello) || hello["protocol"] == nil || hello["apiVersion"] == nil || hello["methodSchemaVersion"] == nil {
		return nil, c.Version()
	}
	session, _ := hello["session"].(string)
	if hello["endpoint"] != endpoint || !digest.MatchString(session) {
		return nil, Fail("response")
	}
	reply, e := c.call(ctx, method, session, "-", fields, nil, "")
	if e != nil {
		return nil, e
	}
	ticket, _ := reply["ticket"].(string)
	// The desktop owns the approval window and reports it.
	window, _ := reply["approvalSeconds"].(json.Number)
	if seconds, err := window.Int64(); err != nil || seconds < 1 || !digest.MatchString(ticket) {
		return nil, Fail("response")
	}
	c.session, c.ticket, c.state = session, ticket, "pending"
	c.audioVersion = hello["audioVersion"]
	return Object{"state": c.state, "endpoint": endpoint, "session": session, "approvalSeconds": reply["approvalSeconds"]}, nil
}

func (c *Client) Status(ctx context.Context) (Object, Error) {
	if c.session == "" {
		return Object{"state": "disconnected"}, nil
	}
	status := Object{"session": c.session, "endpoint": c.endpoint, "state": c.state}
	if c.ticket == "" {
		return status, nil
	}
	method := "session.permissions"
	if c.project {
		method = "session.describe"
	}
	result, e := c.Call(ctx, c.session, method, "", nil, "")
	if e != nil {
		if c.ticket == "" || e.Code() == "pending" || e.Code() == "unavailable" {
			status["state"] = e.Code()
			if c.ticket == "" {
				status["state"] = c.state
			}
			return status, nil
		}
		return nil, e
	}
	permissions, _ := result["permissions"].([]any)
	if result["session"] != c.session || len(permissions) == 0 || c.project && !validRevision(result["revision"]) {
		return nil, Fail("response")
	}
	if result["apiVersion"] != json.Number("1") || !Compatible(result) {
		return nil, c.Version()
	}
	c.state = "authorized"
	result["audioVersion"] = c.audioVersion
	result["state"], result["endpoint"], result["uncertainWrite"] = c.state, c.endpoint, c.uncertain != nil
	c.describeBuilds(result)
	if c.uncertain != nil {
		c.uncertain.inspected = true
	}
	return result, nil
}

func (c *Client) Project() bool { return c.project }

func (c *Client) Session() string { return c.session }

func (c *Client) Disconnect(ctx context.Context) (Object, Error) {
	defer func() { *c = Client{Pipe: c.Pipe, id: c.id} }()
	revoked := false
	if c.ticket != "" {
		_, e := c.Call(ctx, c.session, "session.disconnect", "", nil, "")
		revoked = e == nil
		if e != nil && c.ticket != "" {
			switch e.Code() {
			case "pending", "unavailable", "timeout", "busy":
			default:
				return nil, e
			}
		}
	}
	return Object{"state": "disconnected", "desktopGrantRevoked": revoked}, nil
}

func (c *Client) Close() {
	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	c.Disconnect(ctx)
}

func (c *Client) Call(ctx context.Context, session, method, fields string, records []string, sequence string) (Object, Error) {
	if c.ticket == "" || session != c.session {
		return nil, Fail("session")
	}
	if sequence == "write" && c.uncertain != nil {
		return nil, Fail("uncertain")
	}
	return c.call(ctx, method, session, c.ticket, fields, records, sequence)
}

// maxRecords bounds every request but a script.
const maxRecords = 70 * 1024

// maxLine bounds each line of a request but the description of a project.
const maxLine = 1024

func scriptBody(source, args string) string {
	return fmt.Sprintf("KJ-SCRIPT 1\n%d %d\n%s%s", len(source), len(args), source, args)
}

// Script starts a run. Its source and JSON arguments follow the header as they are, after their byte counts.
func (c *Client) Script(ctx context.Context, session, fields, source, args string) (Object, Error) {
	if c.ticket == "" || session != c.session {
		return nil, Fail("session")
	}
	if c.uncertain != nil {
		return nil, Fail("uncertain")
	}
	if c.id == ^uint64(0) {
		return nil, spent()
	}
	c.id++
	id := strconv.FormatUint(c.id, 10)
	body := fmt.Sprintf("KJ-LIVE 1 %s script.run %s %s %s\n%s", id, session, c.ticket, fields, scriptBody(source, args))
	if len(body) > pipe.MaxRequest {
		return nil, tooLarge("The script with its arguments", "requestBytes", len(body), pipe.MaxRequest)
	}
	return c.send(ctx, &pending{id: id, body: []byte(body)}, "write")
}

func (c *Client) call(ctx context.Context, method, session, ticket, fields string, records []string, sequence string) (Object, Error) {
	if c.id == ^uint64(0) {
		return nil, spent()
	}
	c.id++
	id := strconv.FormatUint(c.id, 10)
	header := fmt.Sprintf("KJ-LIVE 1 %s %s %s %s", id, method, session, ticket)
	if fields != "" {
		header += " " + fields
	}
	lines := []string{header}
	if len(records) > 0 {
		lines = append(lines, records...) // The signature of the batch grammar comes first.
	}
	for i, line := range lines {
		// A project description is one JSON line after its signature, bounded by the request alone.
		document := i == 2 && lines[1] == "KJ-PLAN 1"
		var e Error
		what, item := "the request line", "command"
		if i >= 2 {
			if lines[1] == "KJ-IMPORT 1" {
				item = "file"
			}
			what = fmt.Sprintf("%s %d: the record", item, i-2)
		}
		if strings.ContainsAny(line, "\r\n\x00") {
			e = Error{"code": "limit", "message": what + " holds a line break or a null character, which no field may contain. Nothing was sent",
				"details": Object{"limit": "recordCharacters"}}
		} else if len(line) > maxLine && !document {
			e = tooLarge(what, "recordBytes", len(line), maxLine)
		} else {
			continue
		}
		if i >= 2 {
			e["details"].(Object)[item] = json.Number(strconv.Itoa(i - 2))
		}
		return nil, e
	}
	body := []byte(strings.Join(lines, "\n") + "\n")
	if len(body) > maxRecords {
		return nil, tooLarge("The request", "requestBytes", len(body), maxRecords)
	}
	return c.send(ctx, &pending{id: id, body: body}, sequence)
}

func (c *Client) Resolve(ctx context.Context, session, action string) (Object, Error) {
	if session != c.session || c.ticket == "" {
		return nil, Fail("session")
	}
	if c.uncertain == nil || !c.uncertain.inspected {
		return nil, Fail("uncertain")
	}
	switch action {
	case "discard":
		c.uncertain = nil
		return Object{"discarded": true}, nil
	case "retry":
		return c.send(ctx, c.uncertain, "write")
	}
	return nil, argFail("kj_resolve_write", "action", fmt.Sprintf("%q", action), "one of: discard, retry", `invalid value for field "action"`)
}

func (c *Client) send(ctx context.Context, p *pending, sequence string) (Object, Error) {
	data, sent, err := c.Pipe.Exchange(ctx, c.endpoint, p.body)
	var result Object
	var e Error
	if err != nil {
		switch {
		case errors.Is(err, pipe.ErrBusy):
			e = occupied("Another client is using the connection to KJ. Nothing was sent. Try again in a moment", 1)
		case errors.Is(err, pipe.ErrFrame):
			e = Fail("response")
		case errors.Is(err, context.DeadlineExceeded):
			e = Fail("timeout")
		default:
			e = Fail("unavailable")
		}
	} else {
		result, e = c.decode(data, p.id, c.ticket)
		if e == nil && sequence == "write" && !receipt(result) {
			e = Fail("response")
		}
	}
	code := e.Code()
	if c.ticket != "" && (code == "unauthorized" || code == "session" || code == "revoked" || code == "expired" || code == "denied") {
		c.state = code
		if r, _ := e["reason"].(string); r == "revoked" || r == "expired" || r == "denied" {
			c.state = r
		}
		c.ticket, c.uncertain = "", nil
		return nil, e
	}
	lost := sent && (err != nil || code == "timeout" || code == "response" || code == "internal" || code == "version" || ctx.Err() != nil)
	switch sequence {
	case "write":
		if lost || c.uncertain == p && (code == "busy" || code == "unavailable" || ctx.Err() != nil) {
			p.inspected = false
			c.uncertain = p
			return nil, Fail("uncertain")
		}
		c.uncertain = nil
	case "runtime", "audio":
		if lost {
			return nil, Fail(sequence + "_uncertain")
		}
	}
	return result, e
}

func validRevision(value any) bool {
	s, _ := value.(string)
	_, err := strconv.ParseUint(s, 10, 64)
	return decimal.MatchString(s) && err == nil
}

func receipt(o Object) bool {
	if run, ok := o["runId"].(string); ok { // The state of a script, which lists created IDs by kind.
		state, _ := o["state"].(string)
		return digest.MatchString(run) && state != ""
	}
	if _, ok := o["changed"].(bool); !ok || !validRevision(o["revision"]) {
		return false
	}
	if objects, exists := o["objects"]; exists { // A short reply lists the created IDs by kind (ADR-099).
		kinds, ok := objects.(map[string]any)
		if !ok {
			return false
		}
		for _, ids := range kinds {
			if !createdIDs(ids) {
				return false
			}
		}
		return true
	}
	for _, key := range []string{"created", "createdSources", "createdTiming", "createdAssets"} {
		if ids, exists := o[key]; (exists || key == "created") && !createdIDs(ids) {
			return false
		}
	}
	return true
}

func createdIDs(value any) bool {
	list, ok := value.([]any)
	if !ok {
		return false
	}
	for _, id := range list {
		if !validRevision(id) || id == "0" {
			return false
		}
	}
	return true
}

func (c *Client) decode(data []byte, id, ticket string) (Object, Error) {
	var reply struct {
		Protocol int
		ID       string
		OK       *bool
		Result   Object
		Error    Object
	}
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.UseNumber()
	if !json.Valid(data) || decoder.Decode(&reply) != nil || reply.ID != id || reply.OK == nil {
		return nil, Fail("response")
	}
	if reply.Protocol != 1 {
		return nil, c.Version()
	}
	if *reply.OK && reply.Result != nil {
		if ticket != "" {
			redact(reply.Result, ticket)
		}
		return reply.Result, nil
	}
	if !*reply.OK && Error(reply.Error).Code() != "" {
		if ticket == "" {
			ticket, _ = reply.Error["ticket"].(string)
		}
		redact(reply.Error, ticket)
		return nil, Error(reply.Error)
	}
	return nil, Fail("response")
}

func redact(value any, ticket string) any {
	switch v := value.(type) {
	case Object:
		for key, item := range v {
			if strings.EqualFold(key, "ticket") || strings.EqualFold(key, "credential") || ticket != "" && strings.Contains(key, ticket) {
				delete(v, key)
			} else {
				v[key] = redact(item, ticket)
			}
		}
	case []any:
		for i, item := range v {
			v[i] = redact(item, ticket)
		}
	case string:
		if ticket != "" {
			return strings.ReplaceAll(v, ticket, "[redacted]")
		}
	}
	return value
}
