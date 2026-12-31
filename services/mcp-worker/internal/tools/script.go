package tools

import (
	"context"
	"encoding/json"
	"fmt"
	"maps"
	"slices"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

var (
	scriptPollInterval = 40 * time.Millisecond
	scriptPatience     = 10 * time.Second
)

const scriptAbout = `Run one Lua 5.5 program on a private copy of the open project, then preview or commit everything it did as one undo step. Prefer it to transactions for more than about 20 notes, for any loop, and for edits computed from existing material. Example:

local bar = 4 * kj.ppq
local track = kj.tracks.add{ name = "Hats" }
local clip = kj.clips.add{ track = track, name = "Hats A", start = 0, length = 4 * bar }
local notes = {}
for step = 0, 63 do
  notes[#notes + 1] = { step * bar // 16, 90, 42, math.random(60, 100) }
end
kj.midi.add_notes{ clip = clip, notes = notes }
return { track = track, notes = #notes }

Every operation is a function of kj with "_" for "-": audio-regions.set-fades is kj.audio_regions.set_fades. It takes one table with the fields of kj_discover_operations and returns the main created ID, then a receipt. kj.query.KIND{...} returns the complete list of a kj_query kind, including what the script has changed. Also: kj.args, kj.tick(bar, beat), kj.position(tick), kj.random(seed), kj.check(), kj.progress(fraction, text), print.
The script can hear its own work: kj.render{ start = 0, ["end"] = bar } or { section = "Drop" } returns a render, kj.analyze{ render = id, compare = other } measures it, kj.analyze{} measures the whole music now, and kj.analyze_tracks{} every track and group. Measures are fields such as result.whole["loudness.integrated"], nil in silence. At most 16 renders in a run; needs audio.render and audio.analyze.
By default the program is not kept. Set save to a name only for a generator, randomizer or tool that the musician will use again, never for a one-off edit: it then travels with the project and links to what it made. Run it again with saved instead of source, with other args or seed when wanted. require("Name") loads a saved script as a module. No files, network or clock. An error changes nothing and reports the line.
Preview is the default. The reply waits up to 10 seconds, then returns state running with a runId. Follow or finish it with run_id and action: status, commit (publishes the preview exactly as it ran), cancel or release. Render a finished preview with kj_render_audio and run_id. A run on a changed project gets conflict: read the changes and run it again.`

// scriptTool folds the methods of a script run into one tool (SCRIPT-001).
func (c *catalog) scriptTool(run obj) *definition {
	fields := map[string]obj{}
	for _, item := range list(run["fields"]) {
		f := dict(item)
		fields[argument(f, false)] = f
	}
	actions := []any{"status", "commit", "cancel", "release"}
	source, args, seed, step := str(), typ("object"), schema(fields["seed"]), schema(fields["step"])
	source["description"] = "the Lua program, at most 64 KiB"
	args["description"] = "values the program reads as kj.args"
	seed["description"] = "of math.random. The report returns the one that was used"
	step["description"] = `name of the undo step and of the run in the KJ footer. Default: "Script"`
	props := obj{}
	for name, about := range map[string]string{
		"save":  "keep the program in the project under this name, for one that will be used again. Omit it for a one-off script. It replaces a saved script with this name",
		"saved": "name of a saved script to run instead of source, from kj_query kind scripts. Its args and seed hold unless given",
	} {
		if fields[name] != nil { // An older desktop keeps no scripts.
			props[name] = schema(fields[name])
			dict(props[name])["description"] = about
		}
	}
	mode := schema(fields["mode"])
	mode["description"] = "check only compiles. read refuses operations. commit publishes at once when the program succeeds"
	runID, action := str(), enum(actions)
	runID["description"] = "an earlier run, with action instead of source and base"
	d := &definition{description: scriptAbout, props: obj{
		"base": schema(fields["base"]), "source": source, "args": args, "seed": seed, "step": step, "mode": mode, "run_id": runID, "action": action,
	}}
	maps.Copy(d.props, props)
	d.run = func(ctx context.Context, a obj) (obj, live.Error) {
		if a["run_id"] != nil || a["action"] != nil {
			return c.followScript(ctx, a, actions)
		}
		header, body, input, e := scriptRequest(fields, a)
		if e != nil {
			return nil, e
		}
		out, e := c.client.Script(ctx, get(a, "session"), header, body, input)
		if e != nil {
			return nil, e
		}
		return c.awaitScript(ctx, get(a, "session"), out)
	}
	return d
}

func scriptRequest(fields map[string]obj, a obj) (header, source, args string, e live.Error) {
	const name = "script.run"
	parts := []string{}
	for _, key := range []string{"base", "mode", "seed", "step"} {
		f, value := fields[key], a[key]
		if value == nil {
			value = f["default"]
		}
		if value == nil {
			switch key {
			case "base":
				return "", "", "", argError("arguments", nil, name, key, "", describeField(f), `missing required field "base"`)
			case "seed":
				parts = append(parts, "-")
			}
			continue
		}
		part := encode(get(f, "type"), value)
		if part == "" || key == "mode" && !slices.Contains(list(f["enum"]), value) {
			return "", "", "", valueError(nil, name, key, f, value)
		}
		parts = append(parts, part)
	}
	saving := false
	for _, key := range []string{"save", "saved"} {
		if a[key] == nil || fields[key] == nil {
			continue
		}
		part := encode("string", a[key])
		if part == "" || part == `""` {
			return "", "", "", valueError(nil, name, key, fields[key], a[key])
		}
		if !saving && a["step"] == nil && fields["step"]["default"] == nil {
			parts = append(parts, `"Script"`) // Fields in order: the names follow the step.
		}
		saving = true
		parts = append(parts, key, part)
	}
	source, _ = a["source"].(string)
	if a["saved"] != nil && fields["saved"] != nil {
		if a["source"] != nil {
			return "", "", "", argError("arguments", nil, name, "source", formatReceived(a["source"]), "omitted with saved", "run a saved script or a new one, not both")
		}
	} else if source == "" || !utf8.ValidString(source) || strings.ContainsRune(source, 0) {
		return "", "", "", argError("arguments", nil, name, "source", formatReceived(a["source"]), "the text of a Lua program", `missing or invalid field "source"`)
	}
	if a["args"] != nil {
		if dict(a["args"]) == nil {
			return "", "", "", argError("arguments", nil, name, "args", formatReceived(a["args"]), "a JSON object", `invalid value for field "args"`)
		}
		raw, err := json.Marshal(a["args"])
		if err != nil {
			return "", "", "", bad()
		}
		args = string(raw)
	}
	for key, text := range map[string]string{"source": source, "args": args} {
		if most, ok := fields[key]["maxUtf8Bytes"].(json.Number); ok {
			if n, err := most.Int64(); err == nil && int64(len(text)) > n {
				return "", "", "", argError("limit", nil, name, key, fmt.Sprintf("%d bytes", len(text)), fmt.Sprintf("at most %d bytes", n), fmt.Sprintf("field %q is too long", key))
			}
		}
	}
	return strings.Join(parts, " "), source, args, nil
}

func (c *catalog) followScript(ctx context.Context, a obj, actions []any) (obj, live.Error) {
	const name = "kj_run_script"
	id := encode("digest", a["run_id"])
	if id == "" {
		return nil, argError("arguments", nil, name, "run_id", formatReceived(a["run_id"]), "the runId of an earlier run", `missing or invalid field "run_id"`)
	}
	action := get(a, "action")
	if a["action"] == nil {
		action = "status"
	}
	if !slices.Contains(actions, any(action)) || c.methods["script."+action] == nil {
		return nil, argError("arguments", nil, name, "action", formatReceived(a["action"]), "one of: status, commit, cancel, release", "unknown action")
	}
	for _, key := range []string{"base", "source", "args", "seed", "mode", "step", "save", "saved"} {
		if a[key] != nil {
			return nil, argError("arguments", nil, name, key, formatReceived(a[key]), "omitted with run_id", "an earlier run keeps its program and options")
		}
	}
	session := get(a, "session")
	out, e := c.client.Call(ctx, session, "script."+action, id, nil, get(c.methods["script."+action], "sequence"))
	if e != nil || action == "release" {
		return out, e
	}
	return c.awaitScript(ctx, session, out)
}

// awaitScript waits a while for a run to end. The run goes on when the caller stops waiting.
func (c *catalog) awaitScript(ctx context.Context, session string, out obj) (obj, live.Error) {
	limit := time.Now().Add(scriptPatience)
	ticker := time.NewTicker(scriptPollInterval)
	defer ticker.Stop()
	for get(out, "state") == "running" && time.Now().Before(limit) {
		select {
		case <-ctx.Done():
			return nil, live.Fail("timeout")
		case <-leaving(ctx):
			return out, nil
		case <-ticker.C:
			next, e := c.client.Call(ctx, session, "script.status", get(out, "runId"), nil, "")
			switch e.Code() {
			case "":
				out = next
			case "busy", "timeout", "unavailable":
				// Another client holds the pipe for a moment. The run is known, so keep asking.
			default:
				return nil, e
			}
		}
	}
	return out, nil
}

// luaCall shows an operation as a script calls it.
func luaCall(op obj) string {
	parts := []string{}
	for _, raw := range list(op["fields"]) {
		f := dict(raw)
		if f["optional"] == true || f["required"] == false {
			continue
		}
		name := get(f, "name")
		if name == "end" { // A keyword.
			name = `["end"]`
		}
		parts = append(parts, name+" = "+luaValue(f))
	}
	name := "kj." + strings.ReplaceAll(get(op, "name"), "-", "_")
	if len(parts) == 0 {
		return name + "{}"
	}
	return name + "{ " + strings.Join(parts, ", ") + " }"
}

func luaValue(f obj) string {
	kind, name := get(f, "type"), get(f, "name")
	switch {
	case kind == "noteList":
		return "{ { 0, 480, 60, 100 } }"
	case kind == "automationPoints":
		return "{ { tick = 0, value = 0 } }"
	case strings.HasSuffix(kind, "Ids"):
		return "{ " + name + " }"
	case strings.HasSuffix(kind, "Id") || kind == "id":
		return name // A variable that holds the ID.
	case kind == "string":
		return `"..."`
	case f["minimum"] != nil:
		return fmt.Sprint(f["minimum"])
	default:
		return "0"
	}
}
