package tools

import (
	"context"
	"fmt"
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
		default:
			d.add(key, f)
		}
	}
	if d.props["run_id"] != nil {
		dict(d.props["run_id"])["description"] = "a finished preview of kj_run_script, instead of operations"
	}
	if d.props["tracks"] != nil {
		dict(d.props["tracks"])["description"] = "hear only these tracks (with their parents, groups, sends and sidechain keys), without changing the project"
	}
	d.run = func(ctx context.Context, a obj) (obj, live.Error) {
		opName := get(method, "name")
		var records []string
		var sources []source
		var parts []string
		encodeField := func(key string) (string, live.Error) {
			f := fields[key]
			v := a[key]
			if v == nil {
				v = f["default"]
			}
			if v == nil {
				return "", argError("arguments", nil, opName, key, "", describeField(f),
					fmt.Sprintf("missing required field %q", key))
			}
			encoded := encode(get(f, "type"), v)
			if encoded == "" {
				return "", valueError(nil, opName, key, f, v)
			}
			return encoded, nil
		}
		unit := "frame"
		if fields["source"] != nil {
			unit = "tick"
			kind := "revision"
			if a["operations"] != nil {
				var e live.Error
				records, sources, e = c.batch(opName, "operations", fields["operations"], a["operations"])
				if e != nil {
					return nil, e
				}
				kind = "candidate"
			}
			if a["profile"] != nil && !slices.Contains(list(c.audio["renderProfiles"]), a["profile"]) {
				return nil, argError("arguments", nil, opName, "profile", formatReceived(a["profile"]),
					describeSchema(d.props["profile"]), `invalid value for field "profile"`)
			}
			if a["run_id"] != nil {
				if a["operations"] != nil || a["checkpoint"] != nil {
					return nil, argError("arguments", nil, opName, "run_id", formatReceived(a["run_id"]),
						`omitted with "operations" or "checkpoint"`, "choose one source")
				}
				kind = "run"
			}
			if a["profile"] == "production-stereo" {
				kind += "-stereo"
			}
			if a["checkpoint"] != nil {
				kind = "checkpoint-" + kind
			}
			if !slices.Contains(list(fields["source"]["enum"]), any(kind)) {
				return nil, argError("arguments", nil, opName, "profile", formatReceived(kind),
					describeField(fields["source"]), "unsupported render source combination")
			}
			base, e := encodeField("base")
			if e != nil {
				return nil, e
			}
			rate, e := encodeField("sample_rate_hz")
			if e != nil {
				return nil, e
			}
			parts = append(parts, kind, base, rate)
		} else {
			renderID, e := encodeField("render_id")
			if e != nil {
				return nil, e
			}
			bins, e := encodeField("waveform_bins")
			if e != nil {
				return nil, e
			}
			parts = append(parts, renderID, bins)
		}
		bounds, e := rangeParts(opName, unit, fields, a)
		if e != nil {
			return nil, e
		}
		parts = append(parts, bounds...)
		if a["checkpoint"] != nil {
			checkpoint, e := encodeField("checkpoint")
			if e != nil {
				return nil, e
			}
			parts = append(parts, checkpoint)
		}
		if a["run_id"] != nil {
			run, e := encodeField("run_id")
			if e != nil {
				return nil, e
			}
			parts = append(parts, run)
		}
		if a["tracks"] != nil {
			tracks, e := encodeField("tracks")
			if e != nil {
				return nil, e
			}
			parts = append(parts, "tracks", tracks)
		}
		for _, flag := range []string{"bars", "events"} {
			if _, ok := a[flag].(bool); !ok && a[flag] != nil {
				return nil, argError("arguments", nil, opName, flag, formatReceived(a[flag]),
					"boolean", fmt.Sprintf("invalid value for field %q", flag))
			}
		}
		if a["analyzers"] != nil {
			analyzers, e := encodeField("analyzers")
			if e != nil {
				return nil, e
			}
			parts = append(parts, "analyzers", analyzers)
			if a["bars"] == true {
				parts = append(parts, "bars")
			}
			if a["events"] == true {
				parts = append(parts, "events")
			}
			if a["compare_render_id"] != nil {
				compareID, e := encodeField("compare_render_id")
				if e != nil {
					return nil, e
				}
				parts = append(parts, "compare", compareID)
			}
			if a["stems"] != nil {
				stems, e := encodeField("stems")
				if e != nil {
					return nil, e
				}
				parts = append(parts, "stems", stems)
			}
		} else {
			for _, dependent := range []string{"bars", "events", "compare_render_id", "stems"} {
				if value := a[dependent]; value != nil && value != false {
					return nil, argError("arguments", nil, opName, dependent, formatReceived(a[dependent]),
						`requires "analyzers" to be set`, fmt.Sprintf("field %q requires \"analyzers\"", dependent))
				}
			}
		}
		out, e := c.client.Call(ctx, c.client.Session(), opName, strings.Join(parts, " "), records, get(method, "sequence"))
		return out, atSource(e, sources)
	}
	return d
}

// rangeParts encodes the shared range record: full, a unit range or a named section (ADR-052).
func rangeParts(opName, unit string, fields map[string]obj, a obj) ([]string, live.Error) {
	rangeKey := unit + "_range"
	if a["section"] != nil {
		if a[rangeKey] != nil {
			return nil, argError("arguments", nil, opName, "section", formatReceived(a["section"]),
				fmt.Sprintf("either %q or \"section\"", rangeKey), "choose one range")
		}
		section := encode("string", a["section"])
		if section == "" || fields["section"] == nil {
			return nil, argError("arguments", nil, opName, "section", formatReceived(a["section"]),
				"the name of a section from kj_query kind=markers", `invalid value for field "section"`)
		}
		return []string{"section", section}, nil
	}
	if r := a[rangeKey]; r != nil {
		bounds := dict(r)
		if bounds == nil {
			return nil, argError("arguments", nil, opName, rangeKey, formatReceived(r),
				`object with integer "start" and "end"`, fmt.Sprintf("invalid value for field %q", rangeKey))
		}
		extra := []string{}
		for key := range bounds {
			if key != "start" && key != "end" {
				extra = append(extra, key)
			}
		}
		if len(extra) > 0 {
			slices.Sort(extra)
			return nil, argError("arguments", nil, opName, rangeKey+"."+extra[0], formatReceived(bounds[extra[0]]),
				`only "start" and "end"`, fmt.Sprintf("unknown field %q", extra[0]))
		}
		start, end := numeric(bounds["start"]), numeric(bounds["end"])
		if start == "" {
			return nil, argError("arguments", nil, opName, rangeKey+".start", formatReceived(bounds["start"]),
				"integer", `missing or invalid field "start"`)
		}
		if end == "" {
			return nil, argError("arguments", nil, opName, rangeKey+".end", formatReceived(bounds["end"]),
				"integer", `missing or invalid field "end"`)
		}
		return []string{unit + "s", start, end}, nil
	}
	return []string{"full"}, nil
}

// add publishes one record field as an argument. The tagged range becomes one object and a section name.
func (d *definition) add(key string, f obj) {
	switch key {
	case "range":
	case "start_tick", "start_frame", "end_tick", "end_frame":
		bound, unit, _ := strings.Cut(key, "_")
		key = unit + "_range"
		if d.props[key] == nil {
			d.props[key] = object(obj{}, "start", "end")
		}
		dict(dict(d.props[key])["properties"])[bound] = schema(f)
	case "section":
		s := schema(f)
		s["description"] = "Name of a section from kj_query kind=markers, instead of an explicit range"
		d.props[key] = s
	default:
		d.props[key] = schema(f)
		if f["optional"] != true && f["default"] == nil {
			d.required = append(d.required, key)
		}
	}
}
