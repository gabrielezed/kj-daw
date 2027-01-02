# Project descriptions

A description states how the mix should be. KJ finds the fewest operations that get there ([ADR-059](../decisions/0059-project-descriptions.md)). What the description leaves out stays as it is.

| Entry point | Result |
| --- | --- |
| `kj-headless plan PROJECT DESCRIPTION.json` | Prints the operations |
| `kj-headless plan PROJECT DESCRIPTION.json OUTPUT [--overwrite]` | Also writes the resulting project to a new file; an existing file is refused with `conflict` unless `--overwrite` is passed |
| `project.plan`, MCP `kj_project_plan` | Returns the operations for a base revision |
| `project.apply`, MCP `kj_project_apply` | Commits them as one edit and one undo step |

```json
{
  "groups": [
    {"as": "$drums", "name": "Drums", "gain": -200,
     "inserts": [{"type": "kj.compressor", "parameters": {"threshold": "-18db"}}]}
  ],
  "tracks": [
    {"as": "$kick", "name": "Kick", "output": "$drums"},
    {"name": "Bass", "gain": -300, "pan": 0,
     "instrument": {"type": "kj.poly-synth", "parameters": {"attack": 20}},
     "sends": [{"to": "$drums", "gain": -900}, {"to": "Reverb", "gain": -1200, "pre": true}],
     "inserts": [{"type": "kj.eq"},
                 {"as": "$duck", "type": "kj.compressor", "key": {"source": "$kick", "pre": true}}],
     "automation": [{"insert": "$duck", "parameter": "threshold", "points": [{"tick": 0, "value": "-24db"}]}]},
    {"name": "Old idea", "remove": true}
  ],
  "master": {"gain": -100, "inserts": [{"type": "kj.limiter"}]}
}
```

## Fields

| Entry | Fields |
| --- | --- |
| Group | `as`, `id`, `name`, `gain`, `effectsBypass`, `inserts`, `automation`, `remove` |
| Track | the same, and `parent`, `pan`, `mute`, `solo`, `inverted`, `role`, `output`, `sends` (`to`, `gain`, `pre`, `enabled`, `remove`) or `send` (`to`, `gain`), `instrument` (`type`, `audio`, `parameters`, `label`) |
| Master | `gain`, `effectsBypass`, `inserts`, `automation` |
| Insert | `as`, `id`, `type`, `value`, `bypass`, `parameters`, `key` (`source`, `pre`), `audio` (binding names with an asset, or `null` to clear), `notes` (a track, or `null` for the own one), `label`, `remove` |
| Automation lane | `insert`, `parameter`, `points` with `tick`, `value` and optional `curve` |

- Gains, pan and automation values use the units of the matching operations, such as centi-dB for `gain`. Parameter values are numbers, booleans, the label of a choice, or a number with its unit.
- A reference is an ID (`"4"`), the name of an entity, or a `$name` given with `as` anywhere in the document. `null` removes a parent, output, send, key or instrument.
- The `output` of a track is a group, its own parent or `null` for the master. A track described with a new `parent` plays through it unless `output` says otherwise.
- An entry with `id` means that entity, and a different `name` renames the track. Otherwise the name finds the entity or creates it. Two entities with the same name need the ID.
- An insert without `id` takes the next unclaimed insert of its type, or adds one. `{"type": ..., "remove": true}` removes every insert of the type that no other entry claims.
- Listed inserts take the listed order. Other inserts and all existing tracks keep their place.
- `sends` matches entries by their group and keeps those it does not list. `send` describes a track with one send, `null` for none, and cannot stand beside `sends`.
- A lane holds all its points. An empty list removes the lane.
- `label` says what KJ cannot read in a device and is written after its settings. `null` removes it ([ADR-105](../decisions/0105-device-labels.md)).
- `audio` binds project assets to the instrument, for example `{"sample": "Kick 01"}`.

## Answer

`operations` holds `name`, `fields` and `from`, the place in the description. `names` maps each `$name` to its ID. `untouched` lists the tracks and groups that the description does not mention, and the other inserts of each channel that lists `inserts`. An error names the place, such as `tracks[1].inserts[0].parameters.ratio`, and nothing changes.

## Names in a batch

A KJ-EDIT record may name what it creates. MCP takes the name in `as`.

```text
KJ-EDIT 1
$lead = tracks.add "Lead"
$riff = clips.add $lead "Riff" 0 3840
sources.add-notes $riff 0,480,60,100;480,480,64,100
```

The field's type picks the ID: `$riff` is the source in `sources.add-notes` and the clip in `clips.move`. A list of IDs takes everything the command created. Receipts return `names`.
