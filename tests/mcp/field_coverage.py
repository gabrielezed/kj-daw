"""API-012: every persistent project field must be readable through public live reads.

`compare` walks the saved project text, record by record, and checks each stored value against the pages an
MCP client reads at the same revision. A record type or a field count that this table does not know fails, so
a new persistent field cannot ship without a public read or a stated exemption.
"""

import math
import re
import shlex

# Stored values that are deliberately not public, with the reason.
EXEMPT = {
    "project.next-ids": "identity allocators; clients receive created IDs in receipts",
    "assets.next-id": "identity allocator; clients receive created asset IDs in receipts",
    "device-blob": "opaque provider checkpoint; its size is public as opaqueBytes, its content is provider-owned",
    "tag.marks": "fingerprints of the settings that a label describes; `current` and `changed` give what they mean",
}

PAGED = ("assets", "tempos", "meters", "sources", "resources", "routing", "patterns", "pattern_placements", "automation",
         "markers", "relations", "variants", "variant_parts", "variant_sounds", "scripts")


async def collect(tool, base, status):
    """Read every public page of the project at one revision; `status` is the kj_session_status reply."""

    async def pages(kind, parent=None):
        items, offset = [], 0
        while offset is not None:
            extra = {"parent": parent} if parent is not None else {}
            page = await tool("query", kind=kind, base=base, offset=offset, limit=128, **extra)
            assert page["revision"] == base, page
            items += page["items"]
            offset = page["nextOffset"]
        return items

    reads = {kind: await pages(kind) for kind in PAGED}
    reads["status"] = status
    reads["source_notes"] = {row["id"]: await pages("source_notes", row["id"]) for row in reads["sources"]}
    reads["source_controls"] = {row["id"]: await pages("source_controls", row["id"]) for row in reads["sources"]}
    reads["ordinary_clips"] = {row["id"]: await pages("ordinary_clips", row["id"]) for row in reads["resources"]}
    reads["pattern_lanes"] = {row["id"]: await pages("pattern_lanes", row["id"]) for row in reads["patterns"]}
    reads["variant_content"] = {row["id"]: await pages("variant_content", row["id"]) for row in reads["variant_parts"]}
    reads["variant_sound_content"] = {row["id"]: await pages("variant_sound_content", row["id"]) for row in reads["variant_sounds"]}
    reads["script_text"] = {row["id"]: await pages("script_text", row["id"]) for row in reads["scripts"]}
    return reads


def plain_text(piece):
    """Undo the escapes of a line, which a record adds to a saved script."""
    return re.sub(r"\\(.)", lambda found: {"n": "\n", "r": "\r", "t": "\t"}.get(found[1], found[1]), piece)


def parameter_value(encoded):
    kind, _, text = encoded.partition(":")
    return {"b": lambda: text == "1", "i": lambda: int(text), "f": lambda: float(text)}[kind]()


def same(stored, read):
    if isinstance(stored, float) or isinstance(read, float):
        return not isinstance(read, bool) and math.isclose(float(stored), float(read), rel_tol=1e-9, abs_tol=1e-12)
    return stored == read


def compare(text, reads):
    """Return a list of mismatches between the stored records and the public reads."""
    problems = []
    by_id = lambda rows: {str(row["id"]): row for row in rows}
    assets, tempos, meters = by_id(reads["assets"]), by_id(reads["tempos"]), by_id(reads["meters"])
    sources, resources, patterns = by_id(reads["sources"]), by_id(reads["resources"]), by_id(reads["patterns"])
    scripts, texts, script = by_id(reads["scripts"]), {}, None
    channels = {(row["kind"], str(row["id"])): row for row in reads["routing"]}
    placements, markers, relations = by_id(reads["pattern_placements"]), by_id(reads["markers"]), by_id(reads["relations"])
    lane_slot = lambda row: "asleep " + row["asleep"] if "asleep" in row else str(row.get("slotId", "0"))
    lanes = {(str(row["channelId"]), lane_slot(row), row["parameter"]): row for row in reads["automation"]}
    variants, parts, sounds = by_id(reads["variants"]), by_id(reads["variant_parts"]), by_id(reads["variant_sounds"])
    source_notes, source_controls, clips = reads["source_notes"], reads["source_controls"], reads["ordinary_clips"]
    counts = {}

    def check(where, stored, read):
        if not same(stored, read):
            problems.append(f"{where}: stored {stored!r}, read {read!r}")

    def arity(fields, expected, record):
        if len(fields) != expected:
            problems.append(f"{record} has {len(fields)} fields, the coverage table expects {expected}")
            return False
        return True

    def lanes_of(rows):
        found = {}
        for row in rows:
            key = ("version", lane_slot(row), row["parameter"])
            found.setdefault(key, {"parameter": row["parameter"], "points": []})["points"].append(row)
        return found

    source = channel = device = lane = pattern = tagged = part = sound = version = None
    waiting_bypass = {}
    bypassed, seen_parts, seen_sounds = set(), 0, 0
    for line in text.splitlines():
        if not line or line.startswith("KJ-PROJECT"):
            continue
        record, *fields = shlex.split(line, posix=True)
        if version is None:
            counts[record] = counts.get(record, 0) + 1
        where = f"{record} {' '.join(fields[:1])}"
        if record == "project" and arity(fields, 5, record):
            check(where + " name", fields[0], reads["status"]["storedName"])
            check(where + " master gain", int(fields[4]), channels[("master", "0")]["gain"])
        elif record == "assets" and arity(fields, 3, record):
            check(where + " count", int(fields[2]), len(assets))
        elif record == "audio-asset" and (len(fields) == 11 or arity(fields, 8, record)):
            row = assets.get(fields[0], {})
            for key, value in zip(("name", "digest", "mediaType", "bytes", "sampleRateHz", "channels", "frames"),
                                  (fields[1], fields[2], fields[3], *map(int, fields[4:8]))):
                check(f"{where} {key}", value, row.get(key))
            tempo = dict(zip(("milliBpm", "firstBeatFrame", "beatsPerBar"), map(int, fields[8:]))) or None
            check(where + " tempo", tempo, row.get("tempo", "absent"))
        elif record == "tempo" and (len(fields) == 4 or arity(fields, 3, record)):
            row = tempos.get(fields[0], {})
            check(where + " start", int(fields[1]), row.get("start"))
            check(where + " milliBpm", int(fields[2]), row.get("milliBpm"))
            check(where + " ramp", len(fields) == 4 and fields[3] == "1", row.get("ramp"))
        elif record == "meter" and arity(fields, 4, record):
            row = meters.get(fields[0], {})
            for key, value in zip(("start", "numerator", "denominator"), map(int, fields[1:])):
                check(f"{where} {key}", value, row.get(key))
        elif record == "marker" and arity(fields, 4, record):
            row = markers.get(fields[0], {})
            check(where + " name", fields[1], row.get("name"))
            check(where + " start", int(fields[2]), row.get("start"))
            check(where + " length", int(fields[3]), row.get("length"))
        elif record == "script" and arity(fields, 8, record):
            row = scripts.get(fields[0], {})
            texts[fields[0]] = {"arguments": "", "source": ""}
            script = fields[0]
            for key, value in zip(("name", "runtime", "seed", "first", "end", "firstSource", "endSource"), fields[1:]):
                check(f"{where} {key}", value, row.get(key))
        elif record in ("script-arguments", "script-source") and arity(fields, 1, record):
            texts[script][record.removeprefix("script-")] += plain_text(fields[0])
        elif record == "relation" and arity(fields, 16 if len(fields) > 7 else 7, record):
            row = relations.get(fields[0], {})
            for key, value in zip(("kind", "from", "to", "state", "author", "note"), fields[1:7]):
                check(f"{where} {key}", value, row.get(key))
            measured = row.get("measured") or {}
            check(where + " measured", len(fields) > 7, bool(measured))
            for key, value in zip(("from", "to", "delayUs", "inverted", "strength", "clarity", "start", "frames", "version"), fields[7:]):
                stored = value == "1" if key == "inverted" else value if key in ("from", "to", "start", "frames") else int(value)
                check(f"{where} measured {key}", stored, measured.get(key))
        elif record == "midi-output" and arity(fields, 6, record):
            row = resources.get(channel[1], {})
            keys = ("midiOutput", "midiOutputName", "midiOutputChannel", "bankMsb", "bankLsb", "program")
            for key, value in zip(keys, (*fields[:2], *map(int, fields[2:]))):
                check(f"{where} {key}", value, row.get(key))
        elif record == "midi-input" and arity(fields, 3, record):
            row = resources.get(channel[1], {})
            for key, value in zip(("midiInput", "midiName", "midiChannel"), (fields[0], fields[1], int(fields[2]))):
                check(f"{where} {key}", value, row.get(key))
        elif record == "role" and arity(fields, 1, record):
            check(where, fields[0], resources.get(channel[1], {}).get("role"))
        elif record == "input" and arity(fields, 4, record):
            row = resources.get(channel[1], {}).get("recording", {})
            for key, value in zip(("input", "channels"), map(int, fields[:2])):
                check(f"{where} {key}", value, row.get(key))
            for key, value in zip(("armed", "monitor"), fields[2:]):
                check(f"{where} {key}", value == "1", row.get(key))
        elif record == "source" and arity(fields, 3, record):
            source = fields[0]
            row = sources.get(source, {})
            check(where + " name", fields[1], row.get("name"))
            check(where + " length", int(fields[2]), row.get("length"))
        elif record == "note" and arity(fields, 5, record):
            row = by_id(source_notes.get(source, [])).get(fields[0], {})
            for key, value in zip(("start", "duration", "pitch", "velocity"), map(int, fields[1:])):
                check(f"{where} {key}", value, row.get(key))
        elif record == "control" and arity(fields, 1, record):
            check(where + " listed", True, fields[0] in sources.get(source, {}).get("controls", []))
            lane = {"points": iter([row for row in source_controls.get(source, []) if row["control"] == fields[0]])}
        elif record == "track" and arity(fields, 11 if len(fields) > 10 else 10, record):
            channel = ("track", fields[0])
            row = resources.get(fields[0], {})
            mixer, device = row.get("mixer", {}), row.get("instrument", {})
            check(where + " name", fields[1], row.get("name"))
            for key, value in zip(("gain", "pan"), map(int, fields[2:4])):
                check(f"{where} {key}", value, mixer.get(key))
            for key, value in zip(("mute", "solo"), fields[4:6]):
                check(f"{where} {key}", value == "1", mixer.get(key))
            check(where + " inverted", fields[10:] == ["1"], mixer.get("inverted"))
            check(where + " device type", fields[6], device.get("deviceType"))
            check(where + " opaque bytes", int(fields[9]), device.get("opaqueBytes"))
            # Reads report the effective state: an older stored schema is read migrated to the current one.
            if device.get("schema") != int(fields[7]):
                if not isinstance(device.get("schema"), int) or device["schema"] < int(fields[7]):
                    problems.append(f"{where} schema: stored {fields[7]}, read {device.get('schema')!r}")
                device = {"migrated": True, "audioBindings": device.get("audioBindings", {})}
        elif record == "parameter" and arity(fields, 2, record):
            if (device or {}).get("migrated"):
                continue
            check(f"{where} value", parameter_value(fields[1]), (device or {}).get("parameters", {}).get(fields[0]))
        elif record == "device-blob":
            pass  # EXEMPT["device-blob"]
        elif record == "audio-binding" and arity(fields, 2, record):
            check(where + " asset", fields[1], (device or {}).get("audioBindings", {}).get(fields[0]))
        elif record == "lane" and arity(fields, 1, record):
            check(where + " parent", fields[0], channels.get(channel, {}).get("parent"))
        elif record == "region" and len(fields) >= 15 and arity(
                fields, max(15 + 3 * int(fields[14]), min(len(fields), 18 + 3 * int(fields[14]))), record):
            row = by_id(channels.get(channel, {}).get("regions", [])).get(fields[0], {})
            names = ("asset", "start", "offsetFrames", "frames", "fadeIn", "fadeOut", "gain", "muted", "reversed",
                     "colour", "group", "takeGain", "take")
            for key, value in zip(names, fields[1:14]):
                read = row.get(key)
                stored = value == "1" if isinstance(read, bool) else value if key == "asset" else int(value)
                check(f"{where} {key}", str(stored) if key in ("offsetFrames", "frames") else stored,
                      str(read) if key in ("offsetFrames", "frames") else read)
            rest = fields[15 + 3 * int(fields[14]):] or ["1000000", "0"]
            check(where + " stretch and pitch", [int(value) for value in rest[:2]], [row.get("stretch"), row.get("pitch")])
            check(where + " snap", rest[2] if len(rest) > 2 else "0", row.get("snapFrames"))
            takes = row.get("takes", [])
            check(where + " take count", int(fields[14]), len(takes))
            for index, take in enumerate(takes[:int(fields[14])]):
                asset, offset, gain = fields[15 + 3 * index:18 + 3 * index]
                check(f"{where} take {index}", (asset, offset, int(gain)),
                      (take["asset"], str(take["offsetFrames"]), take["gain"]))
        elif record == "route" and arity(fields, 1, record):
            check(where + " output", fields[0], channels.get(channel, {}).get("output"))
        elif record == "send" and arity(fields, 5, record):
            row = by_id(channels.get(channel, {}).get("sends", [])).get(fields[0], {})
            for key, value in (("destination", fields[1]), ("gain", int(fields[2])), ("pre", fields[3] == "1"),
                               ("enabled", fields[4] == "1")):
                check(f"{where} {key}", value, row.get(key))
        elif record == "insert" and arity(fields, 8 if len(fields) > 7 else 7 if len(fields) > 5 else 5, record):
            row = by_id(channels.get(channel, {}).get("inserts", [])).get(fields[0], {})
            check(where + " type", fields[1], row.get("type"))
            check(where + " value", int(fields[2]), row.get("value"))
            check(where + " bypass", fields[3] == "1", row.get("bypass"))
            if len(fields) > 7:
                check(where + " notes", {"source": fields[7]}, row.get("notes"))
            if len(fields) > 5 and fields[5] != "0":
                check(where + " key", {"source": fields[5], "pre": fields[6] == "1"}, row.get("key"))
            check(where + " kind", "processor" if fields[4] == "1" else "kernel", row.get("kind"))
            device, tagged = row.get("device"), row
        elif record == "insert-device" and arity(fields, 4, record):
            check(where + " device type", fields[0], (device or {}).get("deviceType"))
            check(where + " schema", int(fields[1]), (device or {}).get("schema"))
            check(where + " opaque bytes", int(fields[3]), (device or {}).get("opaqueBytes"))
        elif record == "insert-audio" and arity(fields, 2, record):
            check(where + " asset", fields[1], (device or {}).get("audioBindings", {}).get(fields[0]))
        elif record in ("insert-label", "insert-preset", "instrument-label", "instrument-preset") and arity(fields, 3, record):
            owner, kind = record.split("-")
            tag = (tagged if owner == "insert" else resources.get(channel[1], {}).get("instrument", {})).get(kind, {})
            check(where + " text", fields[0], tag.get("text" if kind == "label" else "name"))
            # EXEMPT["tag.marks"]: zero marks are never current.
            check(where + " current", True, tag.get("current") in ((False,) if fields[1:] == ["0", "0"] else (True, False)))
        elif record == "clip" and arity(fields, 5, record):
            row = by_id(clips.get(channel[1] if channel else "", [])).get(fields[0], {})
            check(where + " name", fields[1], row.get("name"))
            check(where + " start", int(fields[2]), row.get("start"))
            check(where + " length", int(fields[3]), row.get("length"))
            check(where + " source", fields[4], row.get("sourceId"))
        elif record == "automation" and arity(fields, 2, record):
            lane = lanes.get((channel[1] if channel[0] != "master" else "0", fields[0], fields[1]), {})
            check(where + " lane", fields[1], lane.get("parameter"))
            lane = {"points": iter(lane.get("points", []))}
        elif record == "asleep" and arity(fields, 2, record):
            lane = lanes.get((channel[1], "asleep " + fields[0], fields[1]), {})
            check(where + " lane", fields[1], lane.get("parameter"))
            lane = {"points": iter(lane.get("points", []))}
        elif record == "point" and arity(fields, 3 if len(fields) == 3 else 2, record):
            read = next(lane["points"], {}) if lane else {}
            check(where + " point", (fields[0], int(fields[1]), int(fields[2]) if len(fields) == 3 else 0),
                  (str(read.get("tick")), read.get("value"), read.get("curve")))
        elif record == "group" and arity(fields, 3, record):
            channel = ("group", fields[0])
            row = channels.get(channel, {})
            check(where + " name", fields[1], row.get("name"))
            check(where + " gain", int(fields[2]), row.get("gain"))
        elif record == "master" and arity(fields, 0, record):
            channel = ("master", "0")
        elif record == "effects-bypass" and sound and version is not None:
            waiting_bypass[(sound, version)] = (True, mixer.get("effectsBypass"))
        elif record == "effects-bypass" and arity(fields, 0, record):
            bypassed.add(channel)
        elif record == "pattern" and arity(fields, 3, record):
            pattern = fields[0]
            row = patterns.get(pattern, {})
            check(where + " name", fields[1], row.get("name"))
            check(where + " length", int(fields[2]), row.get("length"))
        elif record == "pattern-lane" and arity(fields, 4, record):
            row = by_id(reads["pattern_lanes"].get(pattern, [])).get(fields[0], {})
            check(where + " name", fields[1], row.get("name"))
            check(where + " track", fields[2], row.get("trackId"))
            check(where + " source", fields[3], row.get("sourceId"))
        elif record == "pattern-placement" and arity(fields, 3, record):
            row = placements.get(fields[0], {})
            check(where + " pattern", fields[1], row.get("patternId"))
            check(where + " start", int(fields[2]), row.get("start"))
        elif record == "part-variant" and arity(fields, 4, record):
            row = variants.get(fields[0], {})
            for key, value in zip(("name", "colour", "away"), (fields[1], int(fields[2]), fields[3] == "1")):
                check(f"{where} {key}", value, row.get(key))
        elif record == "part" and arity(fields, 5, record):
            part, version = fields[0], None
            seen_parts += 1
            row = parts.get(part, {})
            for key, value in zip(("trackId", "start", "length", "playing"), (fields[1], int(fields[2]), int(fields[3]), fields[4])):
                check(f"{where} {key}", value, row.get(key))
        elif record == "part-version" and arity(fields, 1, record):
            # The records of a version that waits read like those of a track, from the content rows of its part.
            version = fields[0]
            rows = [row for row in reads["variant_content"].get(part, []) if row["variant"] == version]
            check(where + " listed", True, version in [row["variant"] for row in parts.get(part, {}).get("versions", [])])
            of = lambda kind: [row for row in rows if row["kind"] == kind]
            owned = lambda kind: {row["id"]: [item for item in of(kind) if item["sourceId"] == row["id"]] for row in of("source")}
            source_notes, source_controls = owned("note"), owned("control")
            sources = {row["id"]: {**row, "controls": [item["control"] for item in source_controls[row["id"]]]} for row in of("source")}
            channel = ("track", "version")
            clips = {"version": of("clip")}
            channels = {**channels, channel: {"regions": of("audioItem"), "effectsBypass": False}}
            lanes = lanes_of(of("automation"))
        elif record == "sound" and arity(fields, 3, record):
            sound, version = fields[0], None
            seen_sounds += 1
            row = sounds.get(sound, {})
            for key, value in zip(("channelId", "playing"), fields[1:]):
                check(f"{where} {key}", value, row.get(key))
        elif record == "sound-version" and arity(fields, 1, record):
            # The same for the records of a sound that waits.
            version = fields[0]
            sound_rows = lambda variant: [{key: value for key, value in row.items() if key != "variant"}
                                          for row in reads["variant_sound_content"].get(sound, []) if row["variant"] == variant]
            rows = sound_rows(version)
            check(where + " listed", True, version in [row["variant"] for row in sounds.get(sound, {}).get("versions", [])])
            of = lambda kind, variant=None: [row for row in (rows if variant is None else sound_rows(variant)) if row["kind"] == kind]
            mixer, instrument = next(iter(of("mixer")), {}), next(iter(of("instrument")), {})
            channel = ("track", "version")
            channels = {**channels, channel: {"sends": of("send"), "inserts": [{**row, "kind": row["effectKind"]} for row in of("insert")]}}
            resources = {**resources, "version": {"instrument": instrument}}
            lanes = lanes_of(of("automation"))
            waiting_bypass[(sound, version)] = (False, mixer.get("effectsBypass"))
        elif record == "sound-mixer" and arity(fields, 4, record):
            stored = (int(fields[0]), int(fields[1]), fields[2] == "1", fields[3])
            check(where, stored, (mixer.get("gain"), mixer.get("pan", 0), mixer.get("inverted", False), mixer.get("output", "0")))
        elif record == "sound-instrument" and arity(fields, 4, record):
            device = instrument.get("device", {"deviceType": "", "schema": 0, "opaqueBytes": 0})
            check(where, (fields[0], int(fields[1]), int(fields[3])), (device.get("deviceType"), device.get("schema"), device.get("opaqueBytes")))
        elif record == "same-instrument" and arity(fields, 1, record):
            check(where, of("instrument", fields[0]), of("instrument"))
        elif record == "same-insert" and arity(fields, 2, record):
            only = lambda rows: [row for row in rows if row["id"] == fields[0]]
            check(where, True, bool(only(of("insert"))) and only(of("insert", fields[1])) == only(of("insert")))
        elif record == "same-automation" and arity(fields, 3, record):
            only = lambda rows: [row for row in rows if [row["slotId"], row["parameter"]] == fields[:2]]
            check(where, True, bool(only(of("automation"))) and only(of("automation", fields[2])) == only(of("automation")))
        elif record == "kept-audio" and arity(fields, 3, record):
            check(where, {"variant": fields[0], "time": int(fields[2])},
                  next((row for row in assets.get(fields[1], {}).get("kept", []) if str(row["variant"]) == fields[0]), None))
        elif record == "end":
            break
        elif record not in ("project", "assets", "audio-asset", "tempo", "meter", "marker", "relation", "script", "script-arguments", "script-source", "role", "input", "midi-input", "midi-output", "source", "note", "control", "track",
                            "parameter", "audio-binding", "lane", "region", "route", "send", "insert", "insert-device", "insert-audio", "effects-bypass",
                            "clip", "automation", "point", "group", "master", "pattern", "pattern-lane",
                            "pattern-placement", "part-variant", "part", "part-version", "asleep", "sound", "sound-version", "sound-mixer",
                            "sound-instrument", "same-instrument", "same-insert", "same-automation"):
            problems.append(f"persistent record {record!r} has no public-read mapping")
    channels.pop(("track", "version"), None)
    resources.pop("version", None)
    for (owner, variant), (stored, read) in waiting_bypass.items():
        check(f"sound {owner} version {variant} effects bypass", stored, read)
    for key, row in channels.items():
        check(f"{' '.join(key)} effects bypass", key in bypassed, row.get("effectsBypass"))
    # Every stored entity is read, and the reads hold no entity the file lacks.
    for record, rows in (("audio-asset", assets), ("tempo", tempos), ("meter", meters), ("marker", markers), ("relation", relations), ("script", scripts), ("source", by_id(reads["sources"])),
                         ("track", resources), ("pattern", patterns), ("pattern-placement", placements),
                         ("part-variant", variants)):
        if counts.get(record, 0) != len(rows):
            problems.append(f"{counts.get(record, 0)} {record} records but {len(rows)} public rows")
    for owner, stored in texts.items():
        for part, text in stored.items():
            check(f"script {owner} {part}", text, "".join(row["text"] for row in reads["script_text"].get(owner, []) if row["part"] == part))
    if seen_parts != len(parts):
        problems.append(f"{seen_parts} part records but {len(parts)} public rows")
    if seen_sounds != len(sounds):
        problems.append(f"{seen_sounds} sound records but {len(sounds)} public rows")
    return problems
