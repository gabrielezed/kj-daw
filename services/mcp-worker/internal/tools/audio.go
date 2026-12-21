package tools

import (
	"context"
	"slices"
	"strings"

	"github.com/gabrielezed/kj-daw/services/mcp-worker/internal/live"
)

// The two v1 submission records pack several MCP arguments into a source
// token or a tagged range. Take their types, limits and defaults from KJ.
func (c *catalog) submission(method obj) *definition {
	d := &definition{description: "Submit a temporary audio job. Poll kj_audio_job. " + get(method, "parameters"), props: obj{}}
	fields := map[string]obj{}
	for _, raw := range list(method["fields"]) {
		f := dict(raw)
		key := argument(f, false)
		fields[key] = f
		switch key {
		case "source":
			d.props["profile"] = enum(c.audio["renderProfiles"])
		case "range":
			continue
		case "start_tick", "start_frame", "end_tick", "end_frame":
			bound, unit, _ := strings.Cut(key, "_")
			key = unit + "_range"
			if d.props[key] == nil {
				d.props[key] = object(obj{}, "start", "end")
			}
			dict(dict(d.props[key])["properties"])[bound] = schema(f)
		default:
			d.props[key] = schema(f)
			if f["optional"] != true && f["default"] == nil {
				d.required = append(d.required, key)
			}
		}
	}
	d.run = func(ctx context.Context, a obj) (obj, live.Error) {
		var records []string
		var parts []string
		value := func(key string) string {
			f := fields[key]
			v := a[key]
			if v == nil {
				v = f["default"]
			}
			return encode(get(f, "type"), v)
		}
		unit := "frame"
		if fields["source"] != nil {
			unit = "tick"
			source := "revision"
			if a["operations"] != nil {
				var e live.Error
				records, e = c.batch(fields["operations"], a["operations"])
				if e != nil {
					return nil, e
				}
				source = "candidate"
			}
			if a["profile"] != nil && !slices.Contains(list(c.audio["renderProfiles"]), a["profile"]) {
				return nil, bad()
			}
			if a["profile"] == "production-stereo" {
				source += "-stereo"
			}
			if a["checkpoint"] != nil {
				source = "checkpoint-" + source
			}
			if !slices.Contains(list(fields["source"]["enum"]), any(source)) {
				return nil, bad()
			}
			parts = append(parts, source, value("base"), value("sample_rate_hz"))
		} else {
			parts = append(parts, value("render_id"), value("waveform_bins"))
		}
		if r := a[unit+"_range"]; r != nil {
			bounds := dict(r)
			if len(bounds) != 2 {
				return nil, bad()
			}
			parts = append(parts, unit+"s", numeric(bounds["start"]), numeric(bounds["end"]))
		} else {
			parts = append(parts, "full")
		}
		if a["checkpoint"] != nil {
			parts = append(parts, value("checkpoint"))
		}
		if _, ok := a["bars"].(bool); !ok && a["bars"] != nil {
			return nil, bad()
		}
		if a["analyzers"] != nil {
			parts = append(parts, "analyzers", value("analyzers"))
			if a["bars"] == true {
				parts = append(parts, "bars")
			}
			if a["compare_render_id"] != nil {
				parts = append(parts, "compare", value("compare_render_id"))
			}
			if a["stems"] != nil {
				parts = append(parts, "stems", value("stems"))
			}
		} else if a["bars"] == true || a["compare_render_id"] != nil || a["stems"] != nil {
			return nil, bad()
		}
		if slices.Contains(parts, "") {
			return nil, bad()
		}
		return c.client.Call(ctx, c.client.Session(), get(method, "name"), strings.Join(parts, " "), records, get(method, "sequence"))
	}
	return d
}
