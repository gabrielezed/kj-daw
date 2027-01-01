package tools

import (
	"context"
	"encoding/json"
	"errors"
	"maps"
	"os"
	"os/exec"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

// Only the live transport is fake. Run the SDK stdio server in a child
// process so SDK framing, cancellation and tools/list all cross real pipes.
const endpoint = "kj-live-v1-123"

var session = strings.Repeat("a", 64)
var secret = strings.Repeat("b", 64)

type desktop struct {
	mode         string
	pending      bool
	last         string
	generation   int
	catalogReads int
	valueReads   int
	importPolls  int
	scriptPolls  int
	cancelled    bool
}

func fixture(name string) obj {
	data, err := os.ReadFile("testdata/" + name + ".json")
	if err != nil {
		panic(err)
	}
	var out obj
	if json.Unmarshal(data, &out) != nil {
		panic("invalid fixture")
	}
	return out
}

func (d *desktop) Endpoints() []string { return []string{endpoint} }

func (d *desktop) Exchange(ctx context.Context, address string, body []byte) ([]byte, bool, error) {
	words := strings.Fields(string(body))
	if address != endpoint || len(words) < 6 {
		panic("invalid request")
	}
	var out = obj{}
	envelope := obj{"protocol": 1, "id": words[2], "ok": true}
	fail := func(code string) {
		envelope["ok"] = false
		envelope["error"] = obj{"code": code, "message": "From desktop", "detail": 42}
	}
	if words[3] != "session.hello" && !strings.HasPrefix(words[3], "session.request") && (words[4] != session || words[5] != secret) {
		panic("missing binding")
	}
	switch words[3] {
	case "session.hello":
		out = fixture("hello")
		switch d.mode {
		case "legacy":
			delete(out, "methodSchemaVersion")
		case "protocol", "methodSchemaVersion", "apiVersion", "runtimeVersion", "historyVersion", "audioVersion", "routingVersion":
			out[d.mode] = 3
			out["product"] = "9.8.7 (abcdef0)"
		}
	case "session.request-scopes":
		if words[len(words)-1] != "transport.read,transport.control" {
			panic("altered scopes")
		}
		out = obj{"ticket": secret, "approvalSeconds": 60}
	case "session.permissions":
		out = obj{"session": session, "apiVersion": 1, "permissions": []string{"transport.read", "transport.control"}}
	case "runtime.discover":
		out = obj{"runtimeVersion": 1, "methods": []any{
			obj{"name": "transport.play", "fields": []any{}, "sequence": "runtime"},
			obj{"name": "transport.status", "fields": []any{}},
		}}
	case "audio.discover":
		if d.mode == "compat" {
			out = fixture("audio")
			break
		}
		out = obj{"audioVersion": 1, "methods": []any{obj{"name": "audio.discover", "fields": []any{}}}}
	case "transport.play":
		return nil, true, errors.New("lost")
	case "transport.status":
		fail("unauthorized")
		dict(envelope["error"])["reason"] = "revoked"
	case "session.request":
		if d.mode == "legacy" || strings.HasSuffix(d.mode, "Version") || d.mode == "protocol" {
			panic("consent requested despite incompatible hello")
		}
		out = obj{"ticket": secret, "approvalSeconds": 300}
		if d.mode == "window" {
			out["approvalSeconds"] = 0
		}
		d.pending = true
	case "session.describe":
		if d.pending {
			fail("pending")
			d.pending = false
			break
		}
		out = obj{"session": session, "apiVersion": 1, "permissions": []string{"project.read", "project.write"}, "revision": "7", "nested": []any{obj{"credential": secret, "echo": "prefix" + secret}}}
	case "api.discover":
		out = fixture("discovery")
		meta := dict(out["live"])
		if d.mode == "compat" || d.mode == "mismatch" {
			meta["methods"] = append(list(meta["methods"]), list(fixture("selectors")["methods"])...)
		}
		if d.mode == "import" {
			meta["methods"] = append(list(meta["methods"]),
				obj{"name": "assets.import", "permission": "assets.import", "parameters": "baseRevision \"path\" \"name\"", "fields": []any{
					obj{"name": "baseRevision", "type": "revision", "optional": false},
					obj{"name": "path", "type": "string", "optional": false, "maxUtf8Bytes": 512},
					obj{"name": "name", "type": "string", "optional": false, "maxUtf8Bytes": 128},
				}},
				obj{"name": "assets.import-files", "permission": "assets.import", "parameters": "baseRevision", "fields": []any{
					obj{"name": "baseRevision", "type": "revision", "optional": false},
					obj{"name": "files", "type": "batch", "follows": "KJ-IMPORT 1", "minItems": 1, "maxItems": 3, "optional": false},
				}},
				obj{"name": "assets.import-status", "permission": "assets.import", "parameters": "importId", "fields": []any{
					obj{"name": "importId", "type": "digest", "optional": false},
				}},
				obj{"name": "assets.import-cancel", "permission": "assets.import", "parameters": "importId", "fields": []any{
					obj{"name": "importId", "type": "digest", "optional": false},
				}},
			)
		}
		if d.mode == "files" {
			base := obj{"name": "baseRevision", "type": "revision", "optional": false}
			name := obj{"name": "name", "type": "string", "optional": false, "maxUtf8Bytes": 120}
			id := []any{obj{"name": "requestId", "type": "digest", "optional": false}}
			meta["methods"] = append(list(meta["methods"]),
				obj{"name": "project.save", "permission": "project.save", "fields": []any{base}},
				obj{"name": "project.save-as", "permission": "project.save", "fields": []any{base, name}},
				obj{"name": "export.wav", "permission": "audio.export", "fields": []any{base, name,
					obj{"name": "sampleRateHz", "type": "integer", "optional": false, "default": 48000},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "ticks", "section"}, "optional": false},
					obj{"name": "startTick", "type": "tick", "optional": true},
					obj{"name": "endTick", "type": "tick", "optional": true},
					obj{"name": "section", "type": "string", "optional": true},
					obj{"name": "sampleFormat", "type": "enum", "enum": []any{"pcm16", "pcm24", "float32"}, "optional": true},
					obj{"name": "dither", "type": "flag", "optional": true},
					obj{"name": "tail", "type": "enum", "enum": []any{"auto", "full", "trim", "cut"}, "optional": true},
					obj{"name": "silenceDb", "type": "integer", "minimum": -96, "maximum": -48, "optional": true},
					obj{"name": "solo", "type": "flag", "optional": true},
					obj{"name": "fileFormat", "type": "enum", "enum": []any{"wav", "flac", "ogg", "mp3"}, "optional": true},
					obj{"name": "quality", "type": "integer", "minimum": 0, "maximum": 10, "optional": true},
					obj{"name": "bitrateKbps", "type": "integer", "minimum": 128, "maximum": 320, "optional": true},
				}},
				obj{"name": "export.tracks", "permission": "audio.export", "fields": []any{base, name,
					obj{"name": "sampleRateHz", "type": "integer", "optional": false, "default": 48000},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "ticks", "section"}, "optional": false},
					obj{"name": "startTick", "type": "tick", "optional": true},
					obj{"name": "endTick", "type": "tick", "optional": true},
					obj{"name": "section", "type": "string", "optional": true},
					obj{"name": "effects", "type": "enum", "enum": []any{"before", "after", "both"}, "optional": false, "default": "after"},
					obj{"name": "channels", "type": "ids", "optional": true, "maxItems": 200},
					obj{"name": "sampleFormat", "type": "enum", "enum": []any{"pcm16", "pcm24", "float32"}, "optional": true},
					obj{"name": "dither", "type": "flag", "optional": true},
					obj{"name": "tail", "type": "enum", "enum": []any{"auto", "full", "trim", "cut"}, "optional": true},
					obj{"name": "silenceDb", "type": "integer", "minimum": -96, "maximum": -48, "optional": true},
					obj{"name": "fileFormat", "type": "enum", "enum": []any{"wav", "flac", "ogg", "mp3"}, "optional": true},
					obj{"name": "quality", "type": "integer", "minimum": 0, "maximum": 10, "optional": true},
					obj{"name": "bitrateKbps", "type": "integer", "minimum": 128, "maximum": 320, "optional": true},
				}},
				obj{"name": "export.versions", "permission": "audio.export", "fields": []any{base, name,
					obj{"name": "sampleRateHz", "type": "integer", "optional": false, "default": 48000},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "ticks", "section"}, "optional": false},
					obj{"name": "startTick", "type": "tick", "optional": true},
					obj{"name": "endTick", "type": "tick", "optional": true},
					obj{"name": "section", "type": "string", "optional": true},
					obj{"name": "variants", "type": "ids", "optional": true, "maxItems": 64},
					obj{"name": "sampleFormat", "type": "enum", "enum": []any{"pcm16", "pcm24", "float32"}, "optional": true},
					obj{"name": "dither", "type": "flag", "optional": true},
					obj{"name": "tail", "type": "enum", "enum": []any{"auto", "full", "trim", "cut"}, "optional": true},
					obj{"name": "silenceDb", "type": "integer", "minimum": -96, "maximum": -48, "optional": true},
					obj{"name": "fileFormat", "type": "enum", "enum": []any{"wav", "flac", "ogg", "mp3"}, "optional": true},
					obj{"name": "quality", "type": "integer", "minimum": 0, "maximum": 10, "optional": true},
					obj{"name": "bitrateKbps", "type": "integer", "minimum": 128, "maximum": 320, "optional": true},
				}},
				obj{"name": "analysis.tracks", "permission": "audio.analyze", "sequence": "audio", "fields": []any{base,
					obj{"name": "sampleRateHz", "type": "integer", "optional": false, "default": 48000},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "ticks", "section"}, "optional": false},
					obj{"name": "startTick", "type": "tick", "optional": true},
					obj{"name": "endTick", "type": "tick", "optional": true},
					obj{"name": "section", "type": "string", "optional": true},
					obj{"name": "barsPerSection", "type": "integer", "optional": false, "default": 0},
					obj{"name": "analyzers", "type": "csv", "optional": false, "default": []any{"loudness", "bands"}},
					obj{"name": "mixOnly", "type": "flag", "optional": true},
					obj{"name": "tracks", "type": "ids", "optional": true},
				}},
				obj{"name": "analysis.asset", "permission": "audio.analyze", "sequence": "audio", "fields": []any{base,
					obj{"name": "assetId", "type": "id", "optional": false},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "frames"}, "optional": false},
					obj{"name": "startFrame", "type": "integer", "optional": true},
					obj{"name": "endFrame", "type": "integer", "optional": true},
					obj{"name": "summary", "type": "flag", "optional": true},
					obj{"name": "phraseOffset", "type": "integer", "optional": true},
					obj{"name": "cuts", "type": "flag", "optional": true},
					obj{"name": "cutOffset", "type": "integer", "optional": true},
				}},
				obj{"name": "analysis.fit", "permission": "audio.analyze", "sequence": "audio", "fields": []any{base,
					obj{"name": "regionId", "type": "id", "optional": false},
					obj{"name": "milliBpm", "type": "integer", "optional": false, "default": 0},
					obj{"name": "tracks", "type": "ids", "optional": true},
				}},
				obj{"name": "analysis.fit-candidates", "permission": "audio.analyze", "sequence": "audio", "fields": []any{base,
					obj{"name": "positionTicks", "type": "tick", "optional": false},
					obj{"name": "milliBpm", "type": "integer", "optional": false, "default": 0},
					obj{"name": "assets", "type": "ids", "optional": false, "minItems": 1, "maxItems": 16},
					obj{"name": "tracks", "type": "ids", "optional": true},
				}},
				obj{"name": "bounce.submit", "permission": "audio.render", "sequence": "audio", "fields": []any{base,
					obj{"name": "channelId", "type": "id", "optional": false},
					obj{"name": "name", "type": "string", "optional": false, "default": "", "maxUtf8Bytes": 128},
					obj{"name": "sampleRateHz", "type": "integer", "optional": false, "default": 48000},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "ticks", "section"}, "optional": false},
					obj{"name": "startTick", "type": "tick", "optional": true},
					obj{"name": "endTick", "type": "tick", "optional": true},
					obj{"name": "section", "type": "string", "optional": true},
					obj{"name": "items", "type": "ids", "optional": true},
					obj{"name": "beforeEffects", "type": "flag", "optional": true},
					obj{"name": "cutTail", "type": "flag", "optional": true},
					obj{"name": "assetOnly", "type": "flag", "optional": true},
					obj{"name": "muteOriginal", "type": "flag", "optional": true},
					obj{"name": "keepVariant", "type": "id", "optional": true, "minimum": "0", "maximum": "9007199254740991"},
				}},
				obj{"name": "script.run", "permission": "project.read", "sequence": "write", "fields": []any{base,
					obj{"name": "mode", "type": "enum", "enum": []any{"check", "read", "preview", "commit"}, "default": "preview"},
					obj{"name": "seed", "type": "integer", "optional": true}, obj{"name": "step", "type": "string", "optional": true},
					obj{"name": "save", "type": "string", "optional": true}, obj{"name": "saved", "type": "string", "optional": true},
					obj{"name": "source", "type": "string", "maxUtf8Bytes": 65536}, obj{"name": "args", "type": "string", "maxUtf8Bytes": 65536, "optional": true}}},
				obj{"name": "script.status", "permission": "authorized", "fields": []any{obj{"name": "runId", "type": "digest"}}},
				obj{"name": "script.commit", "permission": "project.write", "sequence": "write", "fields": []any{obj{"name": "runId", "type": "digest"}}},
				obj{"name": "script.release", "permission": "authorized", "fields": []any{obj{"name": "runId", "type": "digest"}}},
				obj{"name": "bounce.status", "permission": "audio.render", "fields": []any{obj{"name": "jobId", "type": "digest", "optional": false}}},
				obj{"name": "files.status", "permission": "authorized", "fields": id},
				obj{"name": "files.cancel", "permission": "authorized", "fields": id},
			)
		}
		if d.mode == "describe" {
			meta["methods"] = append(list(meta["methods"]), obj{"name": "devices.describe", "queryKind": "device_type", "fields": []any{
				obj{"name": "revision", "type": "revision", "optional": false},
				obj{"name": "type", "type": "string", "optional": false},
				obj{"name": "offset", "type": "offset", "default": 0, "optional": false},
				obj{"name": "limit", "type": "limit", "minimum": 1, "maximum": 128, "default": 128, "optional": false},
				obj{"name": "filter", "type": "string", "optional": true},
			}})
		}
		if d.mode == "values" {
			meta["methods"] = append(list(meta["methods"]),
				obj{"name": "devices.value-for-text", "queryKind": "device_value_for_text", "fields": []any{
					obj{"name": "revision", "type": "revision", "optional": false},
					obj{"name": "channelId", "type": "id", "optional": false},
					obj{"name": "slotId", "type": "id", "default": "0", "optional": false},
					obj{"name": "parameter", "type": "string", "optional": false},
					obj{"name": "text", "type": "string", "optional": false},
				}},
				obj{"name": "tracks.notes-outside-key", "queryKind": "notes_outside_key", "fields": []any{
					obj{"name": "revision", "type": "revision", "optional": false},
					obj{"name": "trackId", "type": "id", "optional": false},
					obj{"name": "key", "type": "string", "optional": false},
					obj{"name": "scale", "type": "enum", "enum": []any{"major", "minor", "harmonic-minor"}, "optional": false},
					obj{"name": "offset", "type": "offset", "default": 0, "optional": false},
					obj{"name": "limit", "type": "limit", "minimum": 1, "maximum": 128, "default": 128, "optional": false},
				}},
				obj{"name": "tracks.notes-key", "queryKind": "notes_key", "fields": []any{
					obj{"name": "revision", "type": "revision", "optional": false},
					obj{"name": "range", "type": "enum", "enum": []any{"full", "ticks", "section"}, "default": "full", "optional": false},
					obj{"name": "startTick", "type": "tick", "optional": true},
					obj{"name": "endTick", "type": "tick", "optional": true},
					obj{"name": "section", "type": "string", "optional": true},
					obj{"name": "tracks", "type": "ids", "minItems": 1, "maxItems": 64, "optional": true},
				}},
			)
		}
		if d.mode == "incompatible" {
			meta["routingVersion"] = 2
		}
		if d.generation > 0 {
			meta["methods"] = append(list(meta["methods"]), obj{"name": "future.inspect", "fields": []any{}})
		}
		d.generation++
	case "api.discover-future":
		out = obj{"apiVersion": 1, "live": obj{"protocol": 1, "methodSchemaVersion": 1}, "commands": []any{obj{"name": "future.change", "fields": []any{obj{"name": "z", "type": "i32"}, obj{"name": "a", "type": "string"}}}}}
		d.catalogReads++
		out["instrumentTypes"] = []any{obj{"id": d.catalogReads}}
	case "history.discover":
		out = obj{"historyVersion": 2, "operations": []any{obj{"name": "context", "mutation": false, "requiresToken": false, "fieldSchema": []any{}}}}
	case "devices.value-for-text":
		d.valueReads++
		out = obj{"revision": "7", "state": "pending"}
		if !strings.HasSuffix(strings.TrimSpace(string(body)), `7 3 5 "p12" "120 Hz"`) {
			fail("format")
		} else if d.valueReads == 3 {
			out = obj{"revision": "7", "state": "ready", "parameter": "p12", "argument": "f:0.5", "text": "120 Hz"}
		} else if d.valueReads > 3 {
			fail("invalid")
		}
	case "assets.import":
		rest := strings.TrimSpace(strings.SplitN(string(body), " "+secret+" ", 2)[1])
		switch {
		case strings.Contains(rest, `"no-scope"`):
			fail("permission")
		case strings.Contains(rest, `"missing"`):
			fail("missing")
		case strings.Contains(rest, `"bad-format"`):
			fail("format")
		case strings.Contains(rest, `"oversized"`):
			fail("limit")
		case strings.Contains(rest, `"dir"`):
			fail("invalid")
		default:
			d.last = rest
			d.importPolls = 0
			out = obj{"state": "pending", "importId": session, "approvalSeconds": 60, "format": "WAV", "bytes": 48044}
		}
	case "assets.import-files":
		if !strings.HasSuffix(string(body), " 7\nKJ-IMPORT 1\n\"C:\\\\Kit\\\\kick.wav\" \"Kick\"\n\"C:\\\\Kit\\\\snare.wav\" \"Snare \\\"tight\\\"\"\n") {
			fail("format")
			break
		}
		d.last, d.importPolls = "files", 0
		out = obj{"state": "pending", "importId": session, "approvalSeconds": 300}
	case "assets.import-status":
		if len(words) != 7 || words[6] != session {
			fail("format")
			break
		}
		d.importPolls++
		if d.importPolls == 1 {
			out = obj{"state": "pending", "importId": session}
			break
		}
		if strings.Contains(d.last, `"wait"`) {
			out = obj{"state": "pending", "importId": session}
			break
		}
		switch {
		case d.last == "files":
			out = obj{"state": "completed", "revision": "8", "changed": true, "createdAssets": []string{"1", "2"}, "assets": []any{obj{"assetId": "1"}, obj{"assetId": "2"}}}
		case strings.Contains(d.last, `"deny"`):
			fail("import_denied")
		case strings.Contains(d.last, `"timeout"`):
			fail("timeout")
		default:
			out = obj{
				"state": "completed", "assetId": "1", "name": "Kick", "sampleRateHz": 48000,
				"channels": 1, "frames": 24000, "digest": session, "bytes": 48044,
				"mediaType": "audio/wav", "revision": "8", "changed": true, "createdAssets": []string{"1"},
			}
		}
	case "assets.import-cancel":
		d.cancelled = true
		out = obj{"cancelled": true}
	case "project.save":
		out = obj{"state": "completed", "revision": "7", "fileName": "Song.kj"}
	case "script.run":
		d.last, d.scriptPolls = string(body), 0
		out = obj{"runId": session, "state": "running"}
	case "script.status":
		if d.scriptPolls++; d.scriptPolls == 1 {
			fail("busy") // Another client holds the pipe for a moment.
			break
		}
		_, sent, _ := strings.Cut(d.last, session+" "+secret+" ")
		out = obj{"runId": words[6], "state": "finished", "result": sent}
	case "script.commit":
		out = obj{"runId": words[6], "state": "committed", "revision": "8", "changed": true}
	case "script.release":
		out = obj{"released": true}
	case "analysis.tracks", "analysis.asset", "analysis.fit", "analysis.fit-candidates", "bounce.submit", "bounce.status":
		out = obj{"id": session, "state": "queued", "record": strings.TrimSpace(strings.SplitN(string(body), " "+secret+" ", 2)[1])}
	case "project.save-as", "export.wav", "export.tracks", "export.versions":
		d.last, d.importPolls = strings.TrimSpace(strings.SplitN(string(body), " "+secret+" ", 2)[1]), 0
		out = obj{"state": "pending", "requestId": session, "approvalSeconds": 300}
	case "files.status":
		d.importPolls++
		switch {
		case len(words) != 7 || words[6] != session:
			fail("format")
		case d.importPolls == 1:
			out = obj{"state": "pending", "requestId": session}
		case strings.Contains(d.last, `"deny"`):
			fail("save_denied")
		case strings.Contains(d.last, " 48000 ") && d.importPolls == 2:
			out = obj{"state": "running", "requestId": session, "record": d.last}
		default:
			out = obj{"state": "completed", "requestId": session, "record": d.last}
		}
	case "files.cancel":
		out = obj{"cancelled": len(words) == 7 && words[6] == session}
	case "devices.query":
		if strings.Join(words[6:], " ") != `7 3 0 "inspect" "none"` {
			fail("format")
		}
		out = obj{"revision": "7", "operation": "inspect", "results": obj{}}
		if d.mode == "mismatch" {
			out["operation"] = "other"
		}
	case "tracks.notes-outside-key", "tracks.notes-key":
		out = obj{"revision": "7", "record": strings.TrimSpace(strings.SplitN(string(body), " "+secret+" ", 2)[1])}
	case "history.snapshot":
		if strings.Join(words[6:], " ") != "clips.list "+session+" 7 9 0 128" {
			fail("format")
		}
		out = obj{"revision": "7", "checkpoint": session}
	case "devices.describe":
		// Echo the request, so the test sees what the worker asked for.
		if words[7] == `"kj.none"` {
			fail("missing")
			break
		}
		out = obj{"revision": "7", "device": obj{"id": "kj.keys", "role": "instrument", "asked": strings.Join(words[6:], " "),
			"parameters": []any{obj{"id": "tune", "description": "Pitch"}}}, "total": 300, "offset": 128, "nextOffset": 256}
	case "render.submit":
		if strings.Contains(string(body), " section ") || strings.Contains(string(body), " tracks ") {
			out = obj{"record": strings.Join(words[6:], " ")}
			break
		}
		if d.last != "" || !strings.HasSuffix(string(body), " checkpoint-candidate-stereo 7 48000 ticks 2 4 "+session+"\nKJ-EDIT 1\nfuture.change -3 \"hi\"\n") {
			fail("format")
			break
		}
		d.last = string(body)
		return nil, true, errors.New("lost")
	case "analysis.submit":
		if strings.Contains(string(body), " section ") {
			out = obj{"record": strings.Join(words[6:], " ")}
			break
		}
		if strings.Join(words[6:], " ") != session+" 0 frames 5 15 analyzers a,b bars events compare "+session {
			fail("format")
		}
	case "render.list", "render.describe", "analysis.result":
		if words[3] == "render.list" && len(words) != 6 || words[3] != "render.list" && (len(words) != 7 || words[6] != session) {
			fail("format")
		}
		out = obj{"method": words[3]}
	case "history.invoke":
		if strings.Join(words[6:], " ") != "context 7" {
			fail("format")
		}
		out = obj{"revision": "7"}
	case "tracks.list":
		if d.mode == "parallel" {
			time.Sleep(5 * time.Millisecond)
		}
		if d.mode == "busy" {
			os.WriteFile(os.Getenv("KJ_TEST_MARKER"), nil, 0600)
			<-ctx.Done()
			return nil, true, ctx.Err()
		}
		if strings.Join(words[6:], " ") != "7 0 128" {
			fail("conflict")
		}
		out = fixture("query")
	case "future.inspect":
		out = obj{"fresh": true}
	case "transaction.preview", "transaction.commit":
		if !strings.HasSuffix(string(body), " 7\nKJ-EDIT 1\nfuture.change -3 \"hi\"\n") {
			fail("format")
			break
		}
		if words[3] == "transaction.commit" && d.mode == "parallel" {
			if d.last != "" {
				fail("conflict")
				break
			}
			d.last = string(body)
			out = obj{"changed": true, "created": []string{}, "revision": "8"}
			break
		}
		if words[3] == "transaction.commit" {
			if d.last == "" {
				d.last = string(body)
				if d.mode == "malformed" {
					break
				}
				return nil, true, errors.New("lost")
			}
			if d.last != string(body) {
				fail("duplicate_request")
				break
			}
		}
		out = obj{"changed": true, "created": []string{}, "revision": "8"}
	case "session.disconnect":
		out = obj{"disconnected": true}
	default:
		fail("method")
	}
	if envelope["ok"] == true {
		envelope["result"] = out
	}
	data, err := json.Marshal(envelope)
	return data, true, err
}

func TestStdioChild(t *testing.T) {
	if scenario := os.Getenv("KJ_TEST_SCENARIO"); scenario != "" {
		if Run(context.Background(), &desktop{mode: scenario}) != nil {
			os.Exit(1)
		}
		os.Exit(0)
	}
}

type peer struct {
	*testing.T
	cs     *mcp.ClientSession
	marker string
}

func start(t *testing.T, scenario string) *peer {
	marker := t.TempDir() + "/entered"
	cmd := exec.Command(os.Args[0], "-test.run=^TestStdioChild$")
	cmd.Env = append(os.Environ(), "KJ_TEST_SCENARIO="+scenario, "KJ_TEST_MARKER="+marker)
	client := mcp.NewClient(&mcp.Implementation{Name: "fixture", Version: "1"}, nil)
	cs, err := client.Connect(t.Context(), &mcp.CommandTransport{Command: cmd}, nil)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { cs.Close() })
	return &peer{t, cs, marker}
}

func (p *peer) call(name string, a obj, want string) obj {
	p.Helper()
	ctx, cancel := context.WithTimeout(p.Context(), 5*time.Second)
	defer cancel()
	r, err := p.cs.CallTool(ctx, &mcp.CallToolParams{Name: "kj_" + name, Arguments: a})
	if err != nil {
		p.Fatal(err)
	}
	raw, _ := json.Marshal(r)
	if strings.Contains(string(raw), secret) {
		p.Fatal("credential exposed")
	}
	out := dict(r.StructuredContent)
	if out == nil || r.IsError != (want != "") || get(dict(out["error"]), "code") != want {
		p.Fatalf("%s: expected %q, got %s", name, want, raw)
	}
	return out
}

func (p *peer) tools() map[string]*mcp.Tool {
	r, err := p.cs.ListTools(p.Context(), nil)
	if err != nil {
		p.Fatal(err)
	}
	tools := map[string]*mcp.Tool{}
	for _, tool := range r.Tools {
		tools[tool.Name] = tool
	}
	return tools
}

func (p *peer) pair() {
	if p.call("connect", obj{"endpoint": endpoint}, "")["state"] != "pending" || p.call("session_status", obj{}, "")["state"] != "pending" {
		p.Fatal("approval gating")
	}
}

func (p *peer) authorize() {
	p.pair()
	if p.call("session_status", obj{}, "")["state"] != "authorized" {
		p.Fatal("approval")
	}
}

func TestGeneration(t *testing.T) {
	p := start(t, "normal")
	first := p.tools()
	if len(first) < 30 || first["kj_query"] == nil || first["kj_commit_transaction"] == nil {
		t.Fatal("the full list is missing before approval")
	}
	p.call("connect", obj{"endpoint": "//peer/pipe/kj-live-v1-123"}, "arguments")
	p.authorize()
	tools := p.tools()
	if tools["kj_query"] == nil || tools["kj_future_inspect"] != nil {
		t.Fatal("discovery")
	}
	props := dict(dict(tools["kj_query"].InputSchema)["properties"])
	if dict(props["limit"])["maximum"] != float64(128) {
		t.Fatal("missing bound")
	}
	p.call("history", obj{"session": session, "action": "context", "base": "7"}, "")
	p.call("query", obj{"session": session, "kind": "tracks", "base": "7"}, "")
	e := dict(p.call("query", obj{"session": session, "kind": "tracks", "base": "6"}, "conflict")["error"])
	if e["message"] != "From desktop" || e["detail"] != json.Number("42") {
		t.Fatalf("desktop error altered: %#v %T", e, e["detail"])
	}
	p.call("session_status", obj{"refresh": true}, "")
	p.call("future_inspect", obj{"session": session}, "")
	p.call("disconnect", obj{}, "")
	if after := p.tools(); len(after) != len(first) || after["kj_future_inspect"] != nil {
		t.Fatal("stale tools")
	}
}

// #155: the client below never lists tools again, and learns from each error what to do next.
func TestToolsListedOnce(t *testing.T) {
	p := start(t, "files")
	listed := p.tools()
	for _, name := range []string{"kj_discover_operations", "kj_query", "kj_preview_transaction", "kj_commit_transaction", "kj_render_audio", "kj_export_wav"} {
		if listed[name] == nil || !slices.Contains(list(dict(listed[name].InputSchema)["required"]), any("session")) && name != "kj_discover_operations" {
			t.Fatalf("%s is not listed with its arguments", name)
		}
	}
	read := obj{"session": session, "kind": "tracks", "base": "7"}
	says := func(code, hint string) {
		t.Helper()
		if message := get(dict(p.call("query", read, code)["error"]), "message"); !strings.Contains(message, hint) {
			t.Fatalf("%q does not mention %s", message, hint)
		}
	}
	says("session", "kj_connect")
	p.call("connect", obj{"endpoint": endpoint}, "")
	says("pending", "kj_session_status")
	p.call("query", read, "")
	p.call("project_save", obj{"session": session, "base": "7"}, "")
	// Offered by the shipped list, but not by this older desktop.
	if message := get(dict(p.call("project_plan", obj{"session": session, "base": "7"}, "method")["error"]), "message"); !strings.Contains(message, "another version") {
		t.Fatalf("unhelpful message: %s", message)
	}
}

func TestNegotiation(t *testing.T) {
	// An independently rebuilt worker still accepts the unchanged v1 fixture.
	start(t, "normal").authorize()
	for _, field := range []string{"legacy", "protocol", "methodSchemaVersion", "apiVersion", "runtimeVersion", "historyVersion", "audioVersion", "routingVersion"} {
		t.Run(field, func(t *testing.T) {
			peer := start(t, field)
			response := peer.call("connect", obj{"endpoint": endpoint}, "version")
			// #187: both builds are named, or KJ is said not to report its own.
			message, desktop := get(dict(response["error"]), "message"), "KJ is 9.8.7 (abcdef0)"
			if field == "legacy" {
				desktop = "KJ is a version that it does not report"
			}
			for _, part := range []string{desktop, "kj-mcp is " + live.Build(), "close this client completely"} {
				if !strings.Contains(message, part) {
					t.Fatalf("%q does not say %q", message, part)
				}
			}
			if peer.call("session_status", obj{}, "")["state"] != "disconnected" {
				t.Fatal("missing incompatibility diagnostic or residual binding")
			}
		})
	}
	p := start(t, "incompatible")
	p.pair()
	p.call("session_status", obj{}, "version")
	if dict(p.call("query", obj{"session": session, "kind": "tracks", "base": "7"}, "session")["error"]) == nil {
		t.Fatal("incompatible methods published")
	}
}

func TestApprovalWindowComesFromTheDesktop(t *testing.T) {
	p := start(t, "normal")
	if got := p.call("connect", obj{"endpoint": endpoint}, ""); got["approvalSeconds"] != json.Number("300") {
		t.Fatalf("worker altered the approval window: %#v", got)
	}
	// Withdrawing a pending request lets the next one start at once.
	if got := p.call("disconnect", obj{}, ""); got["desktopGrantRevoked"] != true {
		t.Fatalf("pending request was not withdrawn: %#v", got)
	}
	p.call("connect", obj{"endpoint": endpoint}, "")
	start(t, "window").call("connect", obj{"endpoint": endpoint}, "response")
}

func TestScopedPairingAndLoss(t *testing.T) {
	p := start(t, "scoped")
	p.call("connect", obj{"endpoint": endpoint, "scopes": []string{"transport.read", "transport.control"}}, "")
	p.call("session_status", obj{}, "")
	refused := dict(p.call("commit_transaction", obj{"session": session, "base": "7", "operations": []any{}}, "permission")["error"])
	details := dict(refused["details"])
	if !slices.Contains(list(details["required"]), any("project.write")) || len(list(details["granted"])) != 2 {
		t.Fatalf("the missing scope is not named: %#v", refused)
	}
	p.call("transport_control", obj{"action": "play", "session": session}, "runtime_uncertain")
	e := dict(p.call("transport_status", obj{"session": session}, "unauthorized")["error"])
	if e["reason"] != "revoked" || p.call("session_status", obj{}, "")["state"] != "revoked" {
		t.Fatal("revocation")
	}
}

func TestRecovery(t *testing.T) {
	for _, scenario := range []string{"lost", "malformed", "discard"} {
		p := start(t, scenario)
		p.authorize()
		edit := obj{"session": session, "base": "7", "operations": []any{obj{"name": "future.change", "fields": obj{"a": "hi", "z": -3}}}}
		p.call("preview_transaction", edit, "")
		p.call("commit_transaction", edit, "uncertain")
		p.call("undo", obj{"session": session, "base": "7"}, "uncertain")
		retry := obj{"session": session, "action": "retry"}
		p.call("resolve_write", retry, "uncertain")
		if p.call("session_status", obj{}, "")["uncertainWrite"] != true {
			t.Fatal("lost receipt")
		}
		if scenario == "discard" {
			p.call("resolve_write", obj{"session": session, "action": "discard"}, "")
			p.call("resolve_write", retry, "uncertain")
		} else if p.call("resolve_write", retry, "")["revision"] != "8" {
			t.Fatal("retry")
		}
		if p.call("session_status", obj{}, "")["uncertainWrite"] != false {
			t.Fatal("not resolved")
		}
	}
}

func TestBusyAndCancellation(t *testing.T) {
	p := start(t, "busy")
	p.authorize()
	ctx, cancel := context.WithTimeout(t.Context(), 5*time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() {
		_, err := p.cs.CallTool(ctx, &mcp.CallToolParams{Name: "kj_query", Arguments: obj{"session": session, "kind": "tracks", "base": "7"}})
		done <- err
	}()
	for {
		if _, err := os.Stat(p.marker); err == nil {
			break
		}
		select {
		case <-ctx.Done():
			t.Fatal("query not dispatched")
		case <-time.After(5 * time.Millisecond):
		}
	}
	// #188: a second call waits. Cancelled there, it leaves without reaching KJ, and the first one is not disturbed.
	hurry, stop := context.WithTimeout(t.Context(), 200*time.Millisecond)
	defer stop()
	if _, err := p.cs.CallTool(hurry, &mcp.CallToolParams{Name: "kj_session_status", Arguments: obj{}}); err == nil {
		t.Fatal("a second call did not wait")
	}
	select {
	case <-done:
		t.Fatal("the waiting call ended the running one")
	default:
	}
	cancel()
	if <-done == nil {
		t.Fatal("not cancelled")
	}
	p.call("session_status", obj{}, "")
}

func (p *peer) parallel(name string, args []obj) []obj {
	p.Helper()
	replies := make([]obj, len(args))
	var wait sync.WaitGroup
	for i, a := range args {
		wait.Go(func() {
			ctx, cancel := context.WithTimeout(p.Context(), 20*time.Second)
			defer cancel()
			if r, err := p.cs.CallTool(ctx, &mcp.CallToolParams{Name: "kj_" + name, Arguments: a}); err == nil {
				replies[i] = dict(r.StructuredContent)
			}
		})
	}
	wait.Wait()
	return replies
}

func TestParallelCalls(t *testing.T) {
	p := start(t, "parallel")
	p.authorize()
	reads := slices.Repeat([]obj{{"session": session, "kind": "tracks", "base": "7"}}, 16)
	for i, reply := range p.parallel("query", reads) {
		if reply["items"] == nil || reply["error"] != nil {
			t.Fatalf("read %d of 16 failed: %#v", i, reply)
		}
	}
	edit := obj{"session": session, "base": "7", "operations": []any{obj{"name": "future.change", "fields": obj{"a": "hi", "z": -3}}}}
	codes := []string{}
	for _, reply := range p.parallel("commit_transaction", []obj{edit, edit}) {
		codes = append(codes, get(dict(reply["error"]), "code"))
	}
	slices.Sort(codes)
	if !slices.Equal(codes, []string{"", "conflict"}) {
		t.Fatalf("two commits on one base gave %q", codes)
	}
}

func TestDisconnectDoesNotWaitForTheMusician(t *testing.T) {
	p := start(t, "import")
	p.authorize()
	done := make(chan string, 1)
	go func() {
		r, err := p.cs.CallTool(t.Context(), &mcp.CallToolParams{Name: "kj_assets_import", Arguments: obj{"session": session, "base": "7", "path": `C:\Kit\slow.wav`, "name": "wait"}})
		if err != nil {
			done <- err.Error()
			return
		}
		done <- get(dict(dict(r.StructuredContent)["error"]), "code")
	}()
	time.Sleep(300 * time.Millisecond) // The request is now with the musician, who does not answer.
	began := time.Now()
	if p.call("disconnect", obj{}, "")["desktopGrantRevoked"] != true || time.Since(began) > 2*time.Second {
		t.Fatal("the disconnect waited for the import")
	}
	if code := <-done; code != "session" {
		t.Fatalf("the import ended with %q", code)
	}
}

func TestQueue(t *testing.T) {
	var q queue
	enter := func(ctx context.Context, patience time.Duration) live.Error { return q.enter(ctx, false, patience) }
	waiting := func(n int) {
		t.Helper()
		for until := time.Now().Add(5 * time.Second); ; time.Sleep(time.Millisecond) {
			q.mu.Lock()
			count := len(q.waiting)
			q.mu.Unlock()
			if count == n {
				return
			}
			if time.Now().After(until) {
				t.Fatalf("%d calls wait, expected %d", count, n)
			}
		}
	}
	if enter(t.Context(), time.Minute) != nil {
		t.Fatal("a free queue refused a call")
	}
	leave := leaving(q.running(t.Context()))
	order := make(chan int, queueCapacity+1)
	for i := range queueCapacity {
		go func() {
			if enter(t.Context(), time.Minute) == nil {
				order <- i
				q.exit()
			}
		}()
		waiting(i + 1)
	}
	e := enter(t.Context(), time.Minute)
	if e.Code() != "busy" || dict(e["details"])["maximumWaiting"] != queueCapacity || !strings.Contains(get(obj(e), "message"), "at most 32") {
		t.Fatalf("a full queue answered %#v", e)
	}
	select {
	case <-leave:
		t.Fatal("the running call was asked to stop")
	default:
	}
	go func() {
		if q.enter(t.Context(), true, time.Minute) == nil {
			order <- -1
			q.exit()
		}
	}()
	waiting(queueCapacity + 1)
	<-leave
	q.exit()
	for want := -1; want < queueCapacity; want++ {
		if got := <-order; got != want {
			t.Fatalf("turn of %d, expected %d", got, want)
		}
	}
	if enter(t.Context(), time.Minute) != nil {
		t.Fatal("the emptied queue refused a call")
	}
	if e := enter(t.Context(), 10*time.Millisecond); e.Code() != "busy" {
		t.Fatalf("a long wait answered %#v", e)
	}
	ctx, cancel := context.WithCancel(t.Context())
	cancel()
	if e := enter(ctx, time.Minute); e.Code() != "timeout" {
		t.Fatalf("a cancelled wait answered %#v", e)
	}
	waiting(0)
	q.exit()
	if enter(t.Context(), time.Minute) != nil {
		t.Fatal("the queue lost its turn")
	}
}

func TestV1Selectors(t *testing.T) {
	p := start(t, "compat")
	p.authorize()
	p.call("history", obj{"session": session, "fields": obj{}}, "")
	p.call("history", obj{"session": session, "action": "unknown", "base": "7"}, "method")
	p.call("query", obj{"session": session, "kind": "clips", "base": "7", "parent": "9", "checkpoint": session}, "")
	p.call("query", obj{"session": session, "kind": "device_operation", "base": "7", "offset": 0, "limit": 128,
		"channel": "3", "operation": "inspect", "arguments": "none"}, "")
	p.call("render_audio", obj{"session": session, "base": "7", "profile": "production-stereo", "checkpoint": session,
		"tick_range": obj{"start": 2, "end": 4}, "operations": []any{obj{"name": "future.change", "fields": obj{"a": "hi", "z": -3}}}}, "audio_uncertain")
	for _, test := range []struct{ kind, action, method string }{{"render", "list", "render.list"}, {"render", "result", "render.describe"}, {"analysis", "result", "analysis.result"}} {
		a := obj{"kind": test.kind, "action": test.action, "session": session}
		if test.action != "list" {
			a["job_id"] = session
		}
		if p.call("audio_job", a, "")["method"] != test.method {
			t.Fatal("wrong job selector")
		}
	}
	p.call("audio_job", obj{"session": session, "kind": "render", "action": "list", "job_id": session}, "arguments")
	p.call("analyze_audio", obj{"session": session, "render_id": session, "frame_range": obj{"start": 5, "end": 15},
		"analyzers": []string{"a", "b"}, "bars": true, "events": true, "compare_render_id": session}, "")
	p.call("analyze_audio", obj{"session": session, "render_id": session, "events": true}, "arguments")
}

func TestBatchBound(t *testing.T) {
	p := start(t, "normal")
	p.authorize()
	edits := []any{}
	for range 65 {
		edits = append(edits, obj{"name": "future.change", "fields": obj{"a": "hi", "z": -3}})
	}
	p.call("preview_transaction", obj{"session": session, "base": "7", "operations": edits}, "arguments")
	p.call("preview_transaction", obj{"session": session, "base": "7", "operations": edits[:1]}, "")
}

func TestMismatchedDeviceReply(t *testing.T) {
	p := start(t, "mismatch")
	p.authorize()
	p.call("query", obj{"session": session, "kind": "device_operation", "base": "7",
		"channel": "3", "operation": "inspect", "arguments": "none"}, "response")
}

func TestExplicitProfileRefresh(t *testing.T) {
	p := start(t, "normal")
	p.authorize()
	for _, want := range []json.Number{"2", "3"} {
		got := p.call("discover_operations", obj{"session": session, "future": true, "detail": "full"}, "")
		if dict(list(got["instrumentTypes"])[0])["id"] != want {
			t.Fatal("stale profile within an authorized grant")
		}
	}
}

func TestSingleOperationOmitsDeviceCatalog(t *testing.T) {
	p := start(t, "normal")
	p.authorize()
	full := p.call("discover_operations", obj{"session": session, "future": true, "detail": "full"}, "")
	if full["instrumentTypes"] == nil || !slices.Contains(list(full["sections"]), any("instrumentTypes")) {
		t.Fatalf("listing lost the device catalog: %v", full)
	}
	one := p.call("discover_operations", obj{"session": session, "operation": "future.change"}, "")
	if one["instrumentTypes"] != nil || one["effectTypes"] != nil {
		t.Fatalf("one operation returned the device catalog: %v", one)
	}
	if got := list(one["operations"]); len(got) != 1 || get(dict(got[0]), "name") != "future.change" {
		t.Fatalf("unexpected operations: %v", one["operations"])
	}
	if sections := list(one["sections"]); len(sections) != 2 || sections[0] != "operations" || sections[1] != "limits" {
		t.Fatalf("unexpected sections: %v", sections)
	}
}

func TestAssetImportWorkflow(t *testing.T) {
	p := start(t, "import")
	p.authorize()
	// Pre-confirmation rejections return desktop error codes verbatim without polling.
	for _, tc := range []struct{ name, want string }{
		{"no-scope", "permission"},
		{"missing", "missing"},
		{"bad-format", "format"},
		{"oversized", "limit"},
		{"dir", "invalid"},
	} {
		p.call("assets_import", obj{"session": session, "base": "7", "path": `C:\Samples\kick.wav`, "name": tc.name}, tc.want)
	}
	// Musician denial returns import_denied without invalidating the session grant.
	p.call("assets_import", obj{"session": session, "base": "7", "path": `C:\Samples\kick.wav`, "name": "deny"}, "import_denied")
	if p.call("session_status", obj{}, "")["state"] != "authorized" {
		t.Fatal("import denial invalidated session grant")
	}
	// Confirmation timeout returns timeout and preserves the session grant.
	p.call("assets_import", obj{"session": session, "base": "7", "path": `C:\Samples\kick.wav`, "name": "timeout"}, "timeout")
	// Approval polls through pending and returns asset metadata and new revision.
	got := p.call("assets_import", obj{"session": session, "base": "7", "path": `C:\Samples\kick.wav`, "name": "Kick"}, "")
	if got["assetId"] != "1" || got["revision"] != "8" || got["sampleRateHz"] != json.Number("48000") || got["channels"] != json.Number("1") || got["frames"] != json.Number("24000") || got["digest"] != session {
		t.Fatalf("unexpected import receipt: %#v", got)
	}
}

// #118: several files travel as one request and one confirmation.
func TestAssetImportFiles(t *testing.T) {
	p := start(t, "import")
	p.authorize()
	kick, snare := obj{"path": `C:\Kit\kick.wav`, "name": "Kick"}, obj{"path": `C:\Kit\snare.wav`, "name": `Snare "tight"`}
	got := p.call("assets_import_files", obj{"session": session, "base": "7", "files": []any{kick, snare}}, "")
	if len(list(got["assets"])) != 2 || got["revision"] != "8" {
		t.Fatalf("unexpected import receipt: %#v", got)
	}
	for _, files := range [][]any{{}, {kick, snare, kick, snare}, {kick, obj{"path": "x"}}, {kick, obj{"path": "x", "name": "y", "more": 1}}, {"x"}} {
		out := p.call("assets_import_files", obj{"session": session, "base": "7", "files": files}, "arguments")
		if len(files) == 2 && !strings.Contains(get(dict(out["error"]), "message"), "file 1") {
			t.Fatalf("the refused file is not named: %#v", out)
		}
	}
}

func TestActionableArgumentErrors(t *testing.T) {
	p := start(t, "normal")
	p.authorize()
	// Batch: wrong type on field inside batch includes zero-based command index.
	out := p.call("preview_transaction", obj{
		"session": session,
		"base":    "7",
		"operations": []any{
			obj{"name": "tracks.add", "fields": obj{"name": "Bass"}},
			obj{"name": "future.change", "fields": obj{"z": "not-an-int", "a": "hi"}},
		},
	}, "arguments")
	errObj := dict(out["error"])
	details := dict(errObj["details"])
	msg := get(errObj, "message")
	if details["command"] != json.Number("1") || details["operation"] != "future.change" || details["field"] != "z" ||
		details["received"] != `"not-an-int"` || get(details, "expected") == "" {
		t.Fatalf("unexpected batch wrong-type details: %#v", errObj)
	}
	if !strings.Contains(msg, "command 1") || !strings.Contains(msg, "future.change") || !strings.Contains(msg, "z") {
		t.Fatalf("unexpected batch wrong-type message: %q", msg)
	}

	// Batch: unknown operation keeps code "method" and includes command index.
	out = p.call("preview_transaction", obj{
		"session": session,
		"base":    "7",
		"operations": []any{
			obj{"name": "future.missing", "fields": obj{}},
		},
	}, "method")
	errObj = dict(out["error"])
	details = dict(errObj["details"])
	if details["command"] != json.Number("0") || details["operation"] != "future.missing" || details["field"] != "name" {
		t.Fatalf("unexpected unknown-operation details: %#v", errObj)
	}

	// Non-batch: wrong type on base omits command index.
	out = p.call("query", obj{"session": session, "kind": "tracks", "base": 7}, "arguments")
	errObj = dict(out["error"])
	details = dict(errObj["details"])
	if _, hasCmd := details["command"]; hasCmd || details["operation"] != "tracks.list" || details["field"] != "base" || details["received"] != "the number 7" || details["hint"] != `send the string "7"` {
		t.Fatalf("unexpected non-batch details: %#v", errObj)
	}

	// Non-batch: unknown tool field omits command index.
	out = p.call("query", obj{"session": session, "kind": "tracks", "base": "7", "bogus": 1}, "arguments")
	errObj = dict(out["error"])
	details = dict(errObj["details"])
	if _, hasCmd := details["command"]; hasCmd || details["field"] != "bogus" || details["received"] != "the number 1" {
		t.Fatalf("unexpected unknown-field details: %#v", errObj)
	}

	// Sensitive unknown fields (such as ticket) must never echo their value.
	out = p.call("connect", obj{"endpoint": "remote", "ticket": "sensitive-marker"}, "arguments")
	raw, _ := json.Marshal(out)
	if strings.Contains(string(raw), "sensitive-marker") {
		t.Fatalf("sensitive field value echoed in error: %s", raw)
	}
	errObj = dict(out["error"])
	details = dict(errObj["details"])
	if details["field"] != "ticket" || details["received"] != "[redacted]" {
		t.Fatalf("unexpected redacted details: %#v", errObj)
	}
}

// ADR-051: a save completes after one confirmation. An export returns once it runs and is then polled.
func TestSaveAndExportWorkflow(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	args := func(more obj) obj {
		out := obj{"session": session, "base": "7"}
		maps.Copy(out, more)
		return out
	}
	if got := p.call("project_save", args(nil), ""); got["fileName"] != "Song.kj" {
		t.Fatalf("unexpected save receipt: %#v", got)
	}
	if got := p.call("project_save_as", args(obj{"name": `Glass "Amen"`}), ""); got["state"] != "completed" || got["record"] != `7 "Glass \"Amen\""` {
		t.Fatalf("unexpected save-as receipt: %#v", got)
	}
	p.call("project_save_as", args(obj{"name": "deny"}), "save_denied")
	p.call("project_save_as", args(nil), "arguments")

	for _, tc := range []struct {
		more   obj
		record string
	}{
		{obj{"name": "Mix"}, `7 "Mix" 48000 full`},
		{obj{"name": "Mix", "tick_range": obj{"start": 960, "end": 1920}}, `7 "Mix" 48000 ticks 960 1920`},
		{obj{"name": "Mix", "section": "Drop A"}, `7 "Mix" 48000 section "Drop A"`},
		{obj{"name": "Mix", "sample_format": "pcm24", "dither": true, "tail": "trim", "silence_db": -70}, `7 "Mix" 48000 full pcm24 dither trim -70`},
		{obj{"name": "Mix", "section": "Drop A", "dither": false, "tail": "full"}, `7 "Mix" 48000 section "Drop A" full`},
	} {
		if got := p.call("export_wav", args(tc.more), ""); got["state"] != "running" || got["record"] != tc.record {
			t.Fatalf("unexpected export state: %#v", got)
		}
		if got := p.call("files_status", obj{"session": session, "request_id": session}, ""); got["state"] != "completed" {
			t.Fatalf("unexpected export result: %#v", got)
		}
	}
	p.call("export_wav", args(obj{"name": "Mix", "section": "Drop A", "tick_range": obj{"start": 0, "end": 1}}), "arguments")
	p.call("export_wav", args(obj{"name": "Mix", "tick_range": obj{"start": 0}}), "arguments")
	p.call("export_wav", args(obj{"name": "Mix", "dither": "yes"}), "arguments")

	// ADR-074: separate tracks take where to capture and which channels before the options they share with a mix.
	for _, tc := range []struct {
		more   obj
		record string
	}{
		{nil, `7 "Stems" 48000 full after`},
		{obj{"section": "Drop A", "effects": "both", "channels": []any{3, 5}}, `7 "Stems" 48000 section "Drop A" both 3,5`},
		{obj{"effects": "before", "channels": []any{3}, "sample_format": "pcm24", "dither": true, "tail": "cut"}, `7 "Stems" 48000 full before 3 pcm24 dither cut`},
	} {
		more := obj{"name": "Stems"}
		maps.Copy(more, tc.more)
		if got := p.call("export_tracks", args(more), ""); got["state"] != "running" || got["record"] != tc.record {
			t.Fatalf("unexpected track export state: %#v", got)
		}
	}
	p.call("export_tracks", args(obj{"name": "Stems", "channels": []any{"Kick"}}), "arguments")

	// ADR-131: whole mixes of several variants, where zero is Original.
	for _, tc := range []struct {
		more   obj
		record string
	}{
		{nil, `7 "Mixes" 48000 full`},
		{obj{"variants": []any{0, 12}, "sample_format": "pcm24", "tail": "trim", "silence_db": -72}, `7 "Mixes" 48000 full 0,12 pcm24 trim -72`},
		{obj{"section": "Drop A", "variants": []any{12}, "file_format": "mp3", "bitrate_kbps": 320}, `7 "Mixes" 48000 section "Drop A" 12 mp3 320`},
	} {
		more := obj{"name": "Mixes"}
		maps.Copy(more, tc.more)
		if got := p.call("export_versions", args(more), ""); got["state"] != "running" || got["record"] != tc.record {
			t.Fatalf("unexpected version export state: %#v", got)
		}
	}
	p.call("export_versions", args(obj{"name": "Mixes", "variants": []any{"Vocal Up"}}), "arguments")
	if got := p.call("files_cancel", obj{"session": session, "request_id": session}, ""); got["cancelled"] != true {
		t.Fatalf("unexpected cancel receipt: %#v", got)
	}
}

func TestTrackTable(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	for _, tc := range []struct {
		more   obj
		record string
	}{
		{nil, `7 48000 full 0 loudness,bands`},
		{obj{"tick_range": obj{"start": 960, "end": 1920}, "bars_per_section": 4}, `7 48000 ticks 960 1920 4 loudness,bands`},
		{obj{"section": "Drop A", "analyzers": []any{"loudness"}, "tracks": []any{3, 5}}, `7 48000 section "Drop A" 0 loudness 3,5`},
		{obj{"mix_only": true}, `7 48000 full 0 loudness,bands mixOnly`},
	} {
		args := obj{"session": session, "base": "7"}
		maps.Copy(args, tc.more)
		if got := p.call("analyze_tracks", args, ""); got["record"] != tc.record {
			t.Fatalf("unexpected table request: %#v", got)
		}
	}
}

func TestAssetAnalysis(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	args := obj{"session": session, "base": "7", "asset_id": "3"}
	if got := p.call("analyze_asset", args, ""); got["record"] != "7 3 full" {
		t.Fatalf("unexpected asset request: %#v", got)
	}
	args["frame_range"] = obj{"start": 4800, "end": 96000}
	if got := p.call("analyze_asset", args, ""); got["record"] != "7 3 frames 4800 96000" {
		t.Fatalf("unexpected asset range: %#v", got)
	}
	args["summary"], args["phrase_offset"] = true, 128
	if got := p.call("analyze_asset", args, ""); got["record"] != "7 3 frames 4800 96000 summary 128" {
		t.Fatalf("unexpected asset summary: %#v", got)
	}
	args["cuts"], args["cut_offset"] = true, 256
	if got := p.call("analyze_asset", args, ""); got["record"] != "7 3 frames 4800 96000 summary 128 cuts 256" {
		t.Fatalf("unexpected asset summary+cuts: %#v", got)
	}
	delete(args, "summary")
	delete(args, "phrase_offset")
	if got := p.call("analyze_asset", args, ""); got["record"] != "7 3 frames 4800 96000 cuts 256" {
		t.Fatalf("unexpected asset cuts: %#v", got)
	}
	delete(args, "cuts")
	p.call("analyze_asset", args, "arguments")
	delete(args, "cut_offset")
	args["phrase_offset"] = 128
	p.call("analyze_asset", args, "arguments")
	delete(args, "phrase_offset")
	args["frame_range"] = obj{"start": 4800}
	p.call("analyze_asset", args, "arguments")
	delete(args, "frame_range")
	args["tick_range"] = obj{"start": 0, "end": 960}
	p.call("analyze_asset", args, "arguments")
	p.call("analyze_asset", obj{"session": session, "base": "7"}, "arguments")
}

func TestAnalyzeFit(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	args := obj{"session": session, "base": "7", "region_id": "12"}
	if got := p.call("analyze_fit", args, ""); got["record"] != "7 12 0" {
		t.Fatalf("unexpected fit request: %#v", got)
	}
	args["milli_bpm"], args["tracks"] = 92000, []any{3, 4}
	if got := p.call("analyze_fit", args, ""); got["record"] != "7 12 92000 3,4" {
		t.Fatalf("unexpected fit over chosen tracks: %#v", got)
	}
	p.call("analyze_fit", obj{"session": session, "base": "7"}, "arguments")
}

func TestRenderToAudio(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	for _, tc := range []struct {
		more   obj
		record string
	}{
		{obj{"channel": "3"}, `7 3 "" 48000 full`},
		{obj{"channel": "0", "section": "Drop A", "asset_only": true}, `7 0 "" 48000 section "Drop A" assetOnly`},
		{obj{"channel": "0", "asset_only": true, "keep_variant": "0"}, `7 0 "" 48000 full assetOnly 0`},
		{obj{"channel": "3", "name": "Bass print", "sample_rate_hz": 44100, "tick_range": obj{"start": 0, "end": 1920}, "items": []any{4, 6},
			"before_effects": true, "cut_tail": true, "asset_only": false, "mute_original": true},
			`7 3 "Bass print" 44100 ticks 0 1920 4,6 beforeEffects cutTail muteOriginal`},
	} {
		args := obj{"session": session, "base": "7"}
		maps.Copy(args, tc.more)
		if got := p.call("render_to_audio", args, ""); got["record"] != tc.record {
			t.Fatalf("unexpected render request: %#v", got)
		}
	}
	p.call("render_to_audio", obj{"session": session, "base": "7"}, "arguments")
	if got := p.call("audio_job", obj{"session": session, "kind": "bounce", "action": "status", "job_id": session}, ""); got["record"] != session {
		t.Fatalf("unexpected job request: %#v", got)
	}
}

func TestSectionRange(t *testing.T) {
	p := start(t, "compat")
	p.authorize()
	got := p.call("render_audio", obj{"session": session, "base": "7", "profile": "production-stereo", "checkpoint": session,
		"section": "Drop A", "operations": []any{obj{"name": "future.change", "fields": obj{"z": -3, "a": "hi"}}}}, "")
	if got["record"] == nil || !strings.HasPrefix(get(got, "record"), `checkpoint-candidate-stereo 7 48000 section "Drop A" `+session) {
		t.Fatalf("unexpected section render: %#v", got)
	}
	got = p.call("analyze_audio", obj{"session": session, "render_id": session, "section": "Drop A"}, "")
	if get(got, "record") != session+` 0 section "Drop A"` {
		t.Fatalf("unexpected section analysis: %#v", got)
	}
	p.call("analyze_audio", obj{"session": session, "render_id": session, "section": "Drop A",
		"frame_range": obj{"start": 0, "end": 1}}, "arguments")
}

func TestRunScript(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	run := obj{"session": session, "base": "7", "source": "return 'però'\n"}
	if got := p.call("run_script", run, ""); got["state"] != "finished" || got["result"] != "7 preview -\nKJ-SCRIPT 1\n15 0\nreturn 'però'\n" {
		t.Fatalf("unexpected script request: %#v", got)
	}
	maps.Copy(run, obj{"mode": "commit", "seed": 5, "step": "Hats", "args": obj{"density": 0.5}})
	if got := p.call("run_script", run, ""); got["result"] != "7 commit 5 \"Hats\"\nKJ-SCRIPT 1\n15 15\nreturn 'però'\n{\"density\":0.5}" {
		t.Fatalf("unexpected script options: %#v", got)
	}
	// Kept only when asked, and called by name afterwards.
	if got := p.call("run_script", obj{"session": session, "base": "7", "source": "return 1", "save": "Hat maker"}, ""); got["result"] != "7 preview - \"Script\" save \"Hat maker\"\nKJ-SCRIPT 1\n8 0\nreturn 1" {
		t.Fatalf("unexpected saving run: %#v", got)
	}
	if got := p.call("run_script", obj{"session": session, "base": "7", "saved": "Hat maker", "seed": 9, "step": "More hats"}, ""); got["result"] != "7 preview 9 \"More hats\" saved \"Hat maker\"\nKJ-SCRIPT 1\n0 0\n" {
		t.Fatalf("unexpected run of a saved script: %#v", got)
	}
	if got := p.call("run_script", obj{"session": session, "run_id": session, "action": "commit"}, ""); got["state"] != "committed" || got["revision"] != "8" {
		t.Fatalf("unexpected commit of a run: %#v", got)
	}
	if got := p.call("run_script", obj{"session": session, "run_id": session, "action": "release"}, ""); got["released"] != true {
		t.Fatalf("unexpected release: %#v", got)
	}
	for _, wrong := range []obj{
		{"base": "7"}, {"source": "return 1"}, {"base": "7", "source": "return 1", "mode": "publish"}, {"base": "7", "source": "return 1", "args": "x"},
		{"action": "commit"}, {"run_id": session, "source": "return 1"}, {"run_id": session, "action": "pause"},
		{"base": "7", "source": "return 1", "saved": "Hat maker"}, {"base": "7", "saved": ""}, {"run_id": session, "save": "Hat maker"},
	} {
		wrong["session"] = session
		p.call("run_script", wrong, "arguments")
	}
	p.call("run_script", obj{"session": session, "base": "7", "source": strings.Repeat("-", 65537)}, "limit")
}

func TestLuaCall(t *testing.T) {
	got := luaCall(obj{"name": "audio-regions.set-fades", "fields": []any{obj{"name": "region", "type": "audioRegionId"},
		obj{"name": "end", "type": "tick", "minimum": json.Number("0")}, obj{"name": "notes", "type": "noteList"}}})
	if got != `kj.audio_regions.set_fades{ region = region, ["end"] = 0, notes = { { 0, 480, 60, 100 } } }` {
		t.Fatal(got)
	}
}

func TestNotesOutsideKey(t *testing.T) {
	p := start(t, "values")
	p.authorize()
	args := obj{"session": session, "kind": "notes_outside_key", "base": "7", "parent": "3", "key": "F#", "scale": "minor"}
	if got := p.call("query", args, ""); got["record"] != `7 3 "F#" minor 0 128` {
		t.Fatalf("unexpected notes_outside_key request: %#v", got)
	}
	args["offset"], args["limit"] = 10, 25
	if got := p.call("query", args, ""); got["record"] != `7 3 "F#" minor 10 25` {
		t.Fatalf("unexpected paged notes_outside_key request: %#v", got)
	}
}

func TestNotesKey(t *testing.T) {
	p := start(t, "values")
	p.authorize()
	if got := p.call("query", obj{"session": session, "kind": "notes_key", "base": "7"}, ""); got["record"] != `7 full` {
		t.Fatalf("unexpected full notes_key request: %#v", got)
	}
	if got := p.call("query", obj{"session": session, "kind": "notes_key", "base": "7", "range": "section", "section": "Drop A"}, ""); got["record"] != `7 section "Drop A"` {
		t.Fatalf("unexpected section notes_key request: %#v", got)
	}
	if got := p.call("query", obj{"session": session, "kind": "notes_key", "base": "7", "range": "ticks", "start_tick": 0, "end_tick": 3840, "tracks": []any{1, 2}}, ""); got["record"] != `7 ticks 0 3840 1,2` {
		t.Fatalf("unexpected ticks notes_key request: %#v", got)
	}
}

func TestAnalyzeFitCandidates(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	got := p.call("analyze_fit_candidates", obj{
		"session":        session,
		"base":           "7",
		"position_ticks": 3840,
		"assets":         []any{10, 11, 12, 13, 14},
		"tracks":         []any{2, 3},
	}, "")
	if got["record"] != "7 3840 0 10,11,12,13,14 2,3" {
		t.Fatalf("unexpected fit-candidates record: %#v", got["record"])
	}
	gotBpm := p.call("analyze_fit_candidates", obj{
		"session":        session,
		"base":           "7",
		"position_ticks": 0,
		"milli_bpm":      128000,
		"assets":         []any{10, 11},
	}, "")
	if gotBpm["record"] != "7 0 128000 10,11" {
		t.Fatalf("unexpected fit-candidates bpm record: %#v", gotBpm["record"])
	}
	p.call("analyze_fit_candidates", obj{"session": session, "base": "7", "position_ticks": 0, "assets": []any{}}, "arguments")
}

func TestRenderAudioTracks(t *testing.T) {
	p := start(t, "compat")
	p.authorize()
	got := p.call("render_audio", obj{
		"session": session, "base": "7", "profile": "production-stereo",
		"tracks": []any{2, 5},
	}, "")
	if get(got, "record") != "revision-stereo 7 48000 full tracks 2,5" {
		t.Fatalf("unexpected tracks render record: %#v", got)
	}
	got = p.call("render_audio", obj{
		"session": session, "base": "7", "profile": "production-stereo",
		"section": "Drop A", "checkpoint": session, "tracks": []any{1, 4},
	}, "")
	if get(got, "record") != `checkpoint-revision-stereo 7 48000 section "Drop A" `+session+" tracks 1,4" {
		t.Fatalf("unexpected checkpoint+tracks render record: %#v", got)
	}
}

func TestExportFileFormats(t *testing.T) {
	p := start(t, "files")
	p.authorize()
	if got := p.call("export_wav", obj{"session": session, "base": "7", "name": "Master", "sample_format": "pcm24", "dither": true, "file_format": "flac"}, ""); got["record"] != `7 "Master" 48000 full pcm24 dither flac` {
		t.Fatalf("unexpected flac export wire: %#v", got)
	}
	if got := p.call("export_wav", obj{"session": session, "base": "7", "name": "Share", "tail": "trim", "file_format": "ogg", "quality": 8}, ""); got["record"] != `7 "Share" 48000 full trim ogg 8` {
		t.Fatalf("unexpected ogg export wire: %#v", got)
	}
	if got := p.call("export_wav", obj{"session": session, "base": "7", "name": "Release", "sample_rate_hz": 44100, "file_format": "mp3", "bitrate_kbps": 320}, ""); got["record"] != `7 "Release" 44100 full mp3 320` {
		t.Fatalf("unexpected mp3 export wire: %#v", got)
	}
	if got := p.call("export_tracks", obj{"session": session, "base": "7", "name": "Stems", "effects": "both", "channels": []any{1, 2}, "file_format": "ogg", "quality": 7}, ""); got["record"] != `7 "Stems" 48000 full both 1,2 ogg 7` {
		t.Fatalf("unexpected ogg tracks export wire: %#v", got)
	}
	if got := p.call("export_tracks", obj{"session": session, "base": "7", "name": "Stems MP3", "effects": "after", "channels": []any{1, 2}, "file_format": "mp3", "bitrate_kbps": 256}, ""); got["record"] != `7 "Stems MP3" 48000 full after 1,2 mp3 256` {
		t.Fatalf("unexpected mp3 tracks export wire: %#v", got)
	}
}
