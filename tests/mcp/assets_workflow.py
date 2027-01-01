"""Verify resource discovery and sample production through a real desktop and MCP SDK client."""

import argparse
import asyncio
import json
import math
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from field_coverage import collect, compare
from live_workflow import desktop, invoke, marker, op, step


async def refusals(tool, track, source, base):
    """#187: an error names the command that caused it, its field and what is in the way."""
    async def refused(*operations):
        error = (await tool("preview_transaction", base=base, error="invalid", operations=list(operations)))["error"]
        return error["message"], error["details"]

    # KJ receives the list in pieces. The index is the one of the list sent here.
    notes = [[i * 10, 10, 60, 100] for i in range(200)]
    notes[150] = [3840, 10, 60, 100]
    message, details = await refused(op("tracks.add", name="A"), op("sources.add-notes", source=source, notes=notes))
    assert "Note at index 150:" in message, message
    assert (details["command"], details["operation"], details["field"]) == (1, "sources.add-notes", "notes"), details

    message, details = await refused(
        {**op("groups.add", name="Refused bus"), "as": "$bus"},
        op("routing.output", track=track, destination="$bus"),
        op("groups.remove", group="$bus"))
    assert "Refused bus" in message and f"track {track} " in message, message
    assert (details["command"], details["operation"], details["field"]) == (2, "groups.remove", "group"), details

    message, details = await refused(op("meter.add-point", start=3841, numerator=4, denominator=4))
    assert "at tick 3841 (bar lines at " in message, message
    assert (details["command"], details["operation"], details["field"]) == (0, "meter.add-point", "start"), details


async def pages(tool, kind, base):
    items, offset = [], 0
    while offset is not None:
        page = await tool("query", kind=kind, base=base, offset=offset, limit=50)
        items += page["items"]
        offset = page["nextOffset"]
    return items


def close(left, right):
    if isinstance(left, bool) or isinstance(right, bool):
        return left is right
    return abs(float(left) - float(right)) <= 1e-9 * max(1.0, abs(float(right)))


def encoded(row, value):
    """Encode a value for devices.set-parameter from its discovered parameter type."""
    if row["type"] == "boolean":
        return "b:1" if value else "b:0"
    if row["type"] == "continuous":
        return f"f:{float(value)!r}"
    return f"i:{int(value)}"


async def sampler_configuration(tool, measure, base, provider, binding, assets):
    """API-COV-001: construct, validate, preview, render and inspect a complete Sampler through MCP only."""
    rows = {row["id"]: row for row in provider["parameters"]}
    frames = int(assets[1]["frames"])

    def position(frame):
        # A position parameter is a percentage of the bound asset's frames (ADR-035).
        return 100.0 * frame / frames

    first, last = frames // 7, frames - frames // 5
    loop_first, loop_last = frames // 4, frames // 2
    wanted = {
        "start": position(first), "end": position(last), "fade-in": 2, "fade-out": 3, "reverse": True,
        "root": 57, "tune": 3, "fine": -25, "bend-range": 12, "keytrack": False, "mode": 2,
        "loop-start": position(loop_first), "loop-end": position(loop_last), "crossfade": 5, "slices": 4,
        "attack": 10, "decay": 20, "sustain": 50.0, "release": 40, "level": -3.0, "velocity": 50, "interpolation": 0,
        "velocity-slices": False, "stereo": False,
    }
    # The workflow covers every control the provider publishes, and only values inside the published ranges.
    assert set(wanted) == set(rows), sorted(set(rows) ^ set(wanted))
    for key, value in wanted.items():
        row = rows[key]
        assert row["label"] and "unit" in row and "default" in row and "step" in row, row
        if row["type"] != "boolean":
            assert row["minimum"] <= value <= row["maximum"], (key, value, row)
        if row["type"] == "choice":
            assert value in [choice["value"] for choice in row["choices"]], (key, row)
    assert all(rows[key].get("binding") == binding["id"] for key in ("start", "end", "loop-start", "loop-end"))

    added = await tool("commit_transaction", base=base, operations=[op("tracks.add", name="MCP Sampler")])
    track, revision = added["created"][0], added["revision"]
    phrase = await tool("commit_transaction", base=revision,
                        operations=[op("sources.add", name="MCP Sampler phrase", length=3840)])
    source, revision = phrase["createdSources"][0], phrase["revision"]
    edits = [
        op("devices.assign-instrument", track=track, type=provider["id"]),
        op("devices.bind-audio", track=track, binding=binding["id"], asset=assets[1]["id"]),
        *[op("devices.set-parameter", track=track, parameter=key, value=encoded(rows[key], value))
          for key, value in wanted.items()],
        op("sources.add-note", source=source, start=0, duration=1920, pitch=57, velocity=100),
        op("sources.add-note", source=source, start=1920, duration=960, pitch=58, velocity=64),
        op("clips.place-source", source=source, track=track, name="MCP Sampler phrase", start=0),
    ]
    assert len(edits) <= 64

    # Validation fails atomically and leaves the revision unchanged, including cross-parameter constraints.
    level = op("devices.set-parameter", track=track, parameter="level", value="f:-12.0")
    for invalid in (("loop-start", "f:99.0"), ("root", "i:128"), ("root", "f:60.0"), ("mode", "i:3"), ("cutoff", "f:1.0")):
        rejected = edits[:2 + len(wanted)] + [level, op("devices.set-parameter", track=track, parameter=invalid[0],
                                                       value=invalid[1])]
        await tool("preview_transaction", base=revision, operations=rejected, error="invalid")
    await tool("query", kind="assets", base=revision, limit=1)  # A changed revision would be a conflict.

    preview = await tool("preview_transaction", base=revision, operations=edits)
    baseline = await measure(revision)
    expected = await measure(revision, edits)
    assert expected != baseline
    committed = await tool("commit_transaction", base=revision, operations=edits)
    assert preview["candidateRevision"] == committed["revision"]
    current = committed["revision"]
    assert await measure(current) == expected

    # Inspect: the device and resource queries report the provider, binding and every value.
    instrument = next(row for row in await pages(tool, "resources", current) if row["id"] == track)["instrument"]
    assert instrument["deviceType"] == provider["id"] and instrument["available"], instrument
    assert instrument["audioBindings"][binding["id"]] == assets[1]["id"]
    for key, value in wanted.items():
        assert close(instrument["parameters"][key], value), (key, instrument["parameters"][key], value)

    # API-010: provider operations are discovered under the device type and invoked through transactions.
    declared = {row["id"]: row for row in provider.get("operations", [])}
    if provider["id"] == "kj.sampler":
        assert declared["match-root"]["kind"] == "mutation" and declared["match-root"]["invoke"] == "devices.invoke"
        assert declared["detect-root"]["kind"] == "query" and declared["detect-root"]["readsAudio"] is True
        assert [row["id"] for row in declared["detect-root"]["results"]] == ["note", "cents", "frequency", "confidence", "uncertain"]
        for name, arguments in (("detect-root", "none"), ("unknown", "none"), ("match-root", "strength=f:1")):
            await tool("preview_transaction", base=current, error="invalid",
                       operations=[op("devices.invoke", track=track, operation=name, arguments=arguments)])
        # The configured snare window has no stable pitch, so matching fails without a new revision.
        await tool("preview_transaction", base=current, error="invalid",
                   operations=[op("devices.invoke", track=track, operation="match-root", arguments="none")])
        # #187: custom cuts fix the slice count until a reset, which removes them.
        cut = [op("devices.set-parameter", track=track, parameter="slices", value="i:4"),
               op("devices.invoke", track=track, operation="set-marker", arguments="index=i:1,position=f:35")]
        await tool("preview_transaction", base=current, operations=[*cut, op("devices.reset-parameters", track=track)])
        fixed = await tool("preview_transaction", base=current, error="invalid",
                           operations=[*cut, op("devices.set-parameter", track=track, parameter="slices", value="i:8")])
        assert "clear-markers" in fixed["error"]["message"], fixed
    await refusals(tool, track, source, current)
    return {"track": track, "before": revision, "current": current, "expected": expected, "baseline": baseline,
            "parameters": instrument["parameters"]}


async def sampler_history(tool, measure, sampler):
    """Undo and redo the MCP sampler configuration after the desktop saved and reopened it."""
    undone = await tool("undo", base=sampler["current"])
    assert await measure(undone["revision"]) == sampler["baseline"]
    instrument = next(row for row in await pages(tool, "devices", undone["revision"])
                      if row["id"] == sampler["track"])["instrument"]
    assert instrument["deviceType"] != "kj.sampler" or instrument["parameters"] != sampler["parameters"]
    redone = await tool("redo", base=undone["revision"])
    assert await measure(redone["revision"]) == sampler["expected"]
    instrument = next(row for row in await pages(tool, "devices", redone["revision"])
                      if row["id"] == sampler["track"])["instrument"]
    assert all(close(instrument["parameters"][key], value) for key, value in sampler["parameters"].items())
    return redone["revision"]


async def item_state(tool, base, track, asset):
    """API-006: every persistent audio item property written through MCP is readable through routing."""
    frames = min(int(asset["frames"]) - 1, 4000)
    added = await tool("commit_transaction", base=base, operations=[
        op("audio-regions.add", track=track, asset=asset["id"], start=0, offset=0, frames=frames)])
    region, revision = added["created"][0], added["revision"]
    edited = await tool("commit_transaction", base=revision, operations=[
        op("audio-regions.set-fades", region=region, fadeIn=100, fadeOut=200),
        op("audio-regions.set-properties", region=region, gain=-300, muted=1, reversed=1, colour=0x336699),
        op("audio-regions.set-group", region=region, group=7),
        op("audio-regions.set-take-gain", region=region, gain=1450),
        op("audio-regions.add-take", region=region, asset=asset["id"], offset=1, select=0),
        op("audio-regions.select-take", region=region, index=1),
        op("audio-regions.set-take-gain", region=region, gain=-125),
        op("audio-regions.set-speed", region=region, pitch=-1200),
        op("audio-regions.set-time-pitch", region=region, stretch=1500000, pitch=-300),
    ])
    channel = next(row for row in await pages(tool, "routing", edited["revision"]) if row["id"] == track)
    item = next(row for row in channel["regions"] if row["id"] == region)
    assert (item["fadeIn"], item["fadeOut"], item["gain"], item["muted"], item["reversed"]) == (100, 200, -300, True, True), item
    assert (item["asset"], item["start"], item["offsetFrames"], item["frames"]) == (asset["id"], 0, "1", str(frames)), item
    assert (item["colour"], item["group"], item["takeGain"], item["take"]) == (0x336699, 7, -125, 1), item
    assert item["takes"] == [{"asset": asset["id"], "offsetFrames": "0", "gain": 1450}], item
    assert (item["stretch"], item["pitch"], item["playedFrames"]) == (1500000, -300, str(frames * 3 // 2)), item
    # API-009: an agent reads what Normalize Items reads and can apply the same take gain.
    levels = item["levels"]
    assert 0 < levels["peak"] <= 1 and len(levels["channels"]) == asset["channels"], levels
    assert abs(levels["normalizeTakeGain"] - min(6000, -2000 * math.log10(levels["peak"]))) <= 1, levels
    normalized = await tool("commit_transaction", base=edited["revision"], operations=[
        op("audio-regions.set-take-gain", region=region, gain=levels["normalizeTakeGain"])])
    channel = next(row for row in await pages(tool, "routing", normalized["revision"]) if row["id"] == track)
    item = next(row for row in channel["regions"] if row["id"] == region)
    assert item["takeGain"] == levels["normalizeTakeGain"] and item["levels"] == levels, item
    edited = await tool("undo", base=normalized["revision"])
    await tool("preview_transaction", base=edited["revision"], operations=[
        op("audio-regions.set-group", region=region, group=0),
        op("audio-regions.select-take", region=region, index=0),
        op("audio-regions.remove-take", region=region, index=1, others=0),
    ])
    return edited["revision"]


async def tempo_and_fit(tool, finished, base, track, asset):
    """ADR-063: a confirmed tempo is shared state, and advice about an item reads it and changes nothing."""
    changed = await tool("commit_transaction", base=base, operations=[
        op("assets.set-tempo", asset=asset["id"], milliBpm=92000, firstBeat=100, beatsPerBar=3)])
    revision = changed["revision"]
    row = next(row for row in await pages(tool, "assets", revision) if row["id"] == asset["id"])
    assert row["tempo"] == {"milliBpm": 92000, "firstBeatFrame": 100, "beatsPerBar": 3}, row
    receipt = await tool("analyze_asset", base=revision, asset_id=asset["id"], summary=True)
    sample = (await finished("analysis", receipt["jobId"]))["sample"]
    assert sample["tempo"]["confirmed"]["bpm"] == 92 and sample["summary"]["offset"] == 0, sample
    await tool("audio_job", kind="analysis", action="release", job_id=receipt["jobId"])
    channel = next(row for row in await pages(tool, "routing", revision) if row["id"] == track)
    region = channel["regions"][0]
    receipt = await tool("analyze_fit", base=revision, region_id=region["id"])
    heard = await finished("analysis", receipt["jobId"])
    fit = heard["fit"]
    assert heard["source"]["regionId"] == region["id"] and heard["source"]["revision"] == revision, heard
    assert fit["algorithm"] == "sample-fit" and fit["region"] == region["id"] and fit["tempo"]["basis"] == "confirmed", fit
    assert fit["advice"]["answer"] in ("fits", "some-clashes", "many-clashes", "not-assessable") and fit["advice"]["reasons"], fit
    assert len(fit["advice"]["proposals"]) <= 3, fit
    await tool("audio_job", kind="analysis", action="release", job_id=receipt["jobId"])
    assert next(row for row in await pages(tool, "routing", revision) if row["id"] == track) == channel
    await tool("analyze_fit", base=revision, region_id="999999", error="missing")
    await tool("analyze_fit", base=base, region_id=region["id"], error="conflict")
    await tool("preview_transaction", base=revision, operations=[op("assets.clear-tempo", asset=asset["id"])])
    return revision


async def placed_items(tool, base, asset):
    """#222, #223, #228: one operation places, repeats or turns an item into a track, and short replies stay short."""
    made = await tool("commit_transaction", base=base, operations=[op("tracks.add", name="MCP Chops")])
    track, frames = made["created"][0], min(int(asset["frames"]) // 2, 4000)

    async def items(revision):
        channel = next(row for row in await pages(tool, "routing", revision) if row["id"] == track)
        return sorted(channel["regions"], key=lambda row: row["snap"])

    # A field with a default can be left out, also before one that is given.
    placed = await tool("commit_transaction", base=made["revision"], operations=[
        op("audio-regions.place", track=track, asset=asset["id"], at=1920, offset=100, frames=frames, snap=1000, pitch=200, fadeOut=50)])
    item, = await items(placed["revision"])
    assert (item["snap"], item["snapFrames"], item["stretch"], item["pitch"], item["fadeOut"]) == (1920, "1000", 1000000, 200, 50), item
    assert item["start"] < 1920, item
    repeated = await tool("commit_transaction", base=placed["revision"], short=True, operations=[
        op("audio-regions.add-repeats", region=item["id"], count=8, step=240, pitch=100)])
    assert len(json.dumps(repeated)) < 2000, repeated
    rows = await items(repeated["revision"])
    assert [(row["snap"], row["pitch"]) for row in rows] == [(1920 + 240 * i, 200 + 100 * i) for i in range(9)], rows

    offered = [row for row in (await tool("discover_operations", assets=True, detail="full"))["instrumentTypes"] if row.get("fromAudioItem")]
    assert offered and offered[0]["fromAudioItem"]["operation"] == "tracks.add-from-item", offered
    plan = await tool("query", kind="instrument_from_item", base=repeated["revision"], parent=item["id"], type=offered[0]["id"])
    assert "leftOut" in json.dumps(plan), plan
    turned = await tool("commit_transaction", base=repeated["revision"], operations=[
        op("tracks.add-from-item", region=item["id"], type=offered[0]["id"])])
    listed = await pages(tool, "instruments", turned["revision"])
    assert any(row["id"] == turned["created"][0] for row in listed), listed
    slots = await tool("query", kind="inserts", base=turned["revision"], filter="no such effect")
    assert slots["items"] == [] and slots["total"] == 0, slots
    return (await tool("undo", base=turned["revision"]))["revision"]


async def glue_items(client, tool, base, asset):
    """API-007: glue renders items into a new asset inside the host and swaps them in one undoable step."""
    frames = min(int(asset["frames"]) // 2, 2000)
    # #77: consecutive commits under one step name undo together. Another name starts a new step.
    before = await invoke(client, "session_status")
    revision = base
    for name in ("Sketch A", "Sketch B"):
        receipt = await tool("commit_transaction", base=revision, step="Agent sketch", operations=[op("tracks.add", name=name)])
        revision = receipt["revision"]
    receipt = await tool("commit_transaction", base=revision, step="Other", operations=[op("tracks.add", name="Sketch C")])
    assert (await invoke(client, "session_status"))["undoStep"] == "Other"
    receipt = await tool("undo", base=receipt["revision"])
    named = await invoke(client, "session_status")
    assert named["undoStep"] == "Agent sketch" and named["redoStep"] == "Other"
    assert named["trackCount"] == before["trackCount"] + 2
    receipt = await tool("undo", base=receipt["revision"])
    assert (await invoke(client, "session_status"))["trackCount"] == before["trackCount"]
    base = receipt["revision"]

    made = await tool("commit_transaction", base=base, operations=[op("tracks.add", name="MCP Glue")])
    track = made["created"][0]
    added = await tool("commit_transaction", base=made["revision"], operations=[
        op("audio-regions.add", track=track, asset=asset["id"], start=0, offset=0, frames=frames),
        op("audio-regions.add", track=track, asset=asset["id"], start=240, offset=frames, frames=frames),
    ])
    parts, revision = added["created"], added["revision"]
    assets_before = await pages(tool, "assets", revision)
    glue = [op("audio-regions.glue", regions=parts)]
    previewed = await tool("preview_transaction", base=revision, operations=glue)
    assert len(previewed["created"]) == 1 and len(previewed["createdAssets"]) == 1, previewed
    assert await pages(tool, "assets", revision) == assets_before
    glued = await tool("commit_transaction", base=revision, operations=glue)
    assert glued["revision"] == previewed["candidateRevision"]
    channel = next(row for row in await pages(tool, "routing", glued["revision"]) if row["id"] == track)
    assert [row["id"] for row in channel["regions"]] == glued["created"], channel
    item = channel["regions"][0]
    assert (item["asset"], item["start"], item["offsetFrames"]) == (glued["createdAssets"][0], 0, "0"), item
    created = next(row for row in await pages(tool, "assets", glued["revision"]) if row["id"] == item["asset"])
    assert created["name"].endswith(" (glued)") and created["availability"] == "available", created
    assert int(created["frames"]) == int(item["frames"]) >= frames, (created, item)
    # The worker forwards both edits; KJ rejects duplicate and missing items itself.
    await tool("preview_transaction", base=glued["revision"], operations=[
        op("audio-regions.glue", regions=[item["id"], item["id"]])], error="invalid")
    await tool("preview_transaction", base=glued["revision"], operations=[
        op("audio-regions.glue", regions=parts)], error="missing")
    undone = await tool("undo", base=glued["revision"])
    channel = next(row for row in await pages(tool, "routing", undone["revision"]) if row["id"] == track)
    assert sorted(row["id"] for row in channel["regions"]) == sorted(parts), channel
    redone = await tool("redo", base=undone["revision"])
    return redone["revision"]


async def render_to_audio(tool, base, track):
    """RENDER-001: a track becomes an audio item of the project in one edit, without a confirmation."""
    before = await pages(tool, "routing", base)
    assets = await pages(tool, "assets", base)

    async def job(action, **more):
        return await tool("audio_job", kind="bounce", action=action, **more)

    async def settled(job_id):
        with anyio.fail_after(10):
            while (state := await job("status", job_id=job_id))["state"] == "running":
                await anyio.sleep(0.01)
        return state

    ticks = {"start": 0, "end": 1920}
    await tool("render_to_audio", base=base, channel="999999", error="missing")
    await tool("render_to_audio", base=str(int(base) - 1), channel=track, error="conflict")
    await tool("render_to_audio", base=base, channel="0", mute_original=True, error="invalid")
    receipt = await tool("render_to_audio", base=base, channel=track, tick_range=ticks, cut_tail=True, mute_original=True, name="Print")
    assert receipt["kind"] == "bounce" and receipt["state"] == "running", receipt
    done = await settled(receipt["jobId"])
    assert done["state"] == "completed" and done["startTick"] == 0 and done["endTick"] == 1920, done
    assert done["tailFrames"] == "0" and done["peakDbfs"] < 12 and done["originalMuted"], done
    assert [row["jobId"] for row in (await job("list"))["jobs"]] == [receipt["jobId"]]
    revision = done["revision"]
    rows = {row["id"]: row for row in await pages(tool, "routing", revision)}
    item = rows[done["trackId"]]["regions"][0]
    assert item["id"] == done["regionId"] and item["asset"] == done["assetId"] and item["start"] == 0, item
    assert item["frames"] == done["frameCount"] and rows[done["trackId"]]["name"] == "Print", item
    created = next(row for row in await pages(tool, "assets", revision) if row["id"] == done["assetId"])
    assert created["availability"] == "available" and created["name"] == "Print", created
    undone = await tool("undo", base=revision)
    assert await pages(tool, "routing", undone["revision"]) == before
    assert await pages(tool, "assets", undone["revision"]) == assets
    # ADR-134: the whole song as the kept audio of a version, in one edit.
    receipt = await tool("render_to_audio", base=undone["revision"], channel="0", asset_only=True, keep_variant="0")
    done = await settled(receipt["jobId"])
    assert done["state"] == "completed" and done["keptVariant"] == "0" and done["trackId"] is None, done
    kept = next(row for row in await pages(tool, "assets", done["revision"]) if row["id"] == done["assetId"])
    assert len(kept["kept"]) == 1 and kept["kept"][0]["variant"] == "0" and kept["kept"][0]["time"] > 1_700_000_000, kept
    undone = await tool("undo", base=done["revision"])
    assert await pages(tool, "assets", undone["revision"]) == assets
    # Whatever the cancel interrupts, a job that did not complete left the project alone.
    receipt = await tool("render_to_audio", base=undone["revision"], channel=track, sample_rate_hz=192000, asset_only=True)
    await job("cancel", job_id=receipt["jobId"])
    done = await settled(receipt["jobId"])
    if done["state"] == "completed":
        assert done["trackId"] is None, done
        return (await tool("undo", base=done["revision"]))["revision"]
    assert done["state"] == "cancelled", done
    assert await pages(tool, "assets", undone["revision"]) == assets
    return undone["revision"]


async def routing_entities(tool, base, track):
    """API-012: give the project one of every persistent entity before the field coverage check."""
    made = await tool("commit_transaction", base=base, operations=[
        op("groups.add", name="MCP Bus"), op("patterns.add", name="MCP Beat", length=1920),
        op("markers.add", name="MCP Section", start=960, length=1920),
        op("sources.add", name="MCP Beat lane", length=1920), op("tracks.add", name="MCP Child"),
        op("tempo.add-point", start=7680, milliBpm=98000), op("meter.add-point", start=7680, numerator=3, denominator=4)])
    group, pattern, child = made["created"][0], made["created"][1], made["created"][3]
    source = made["createdSources"][0]
    edited = await tool("commit_transaction", base=made["revision"], operations=[
        op("routing.output", track=track, destination=group),
        op("tracks.set-polarity", track=track, inverted=1),
        op("tracks.set-midi-input", track=track, midiInput="", midiName="", midiChannel=4),
        op("tracks.set-midi-output", track=track, midiOutput="x", midiOutputName="y",
           midiOutputChannel=4, bankMsb=128, bankLsb=2, program=0),
        op("tracks.set-role", track=track, role="instrument"),
        op("tracks.set-input", track=track, input=3, channels=2, armed=1, monitor=1),
        op("relations.add", kind="same-source", **{"from": track}, to=child, state="proposed", author="agent", note="MCP pair"),
        op("routing.send", track=child, destination=group, gain=-600),
        op("tracks.set-parent", track=child, parent=track),
        op("inserts.add", channel=track, type="kj.drive", value=600),
        op("inserts.add", channel=group, type="kj.drive", value=300),
        op("inserts.add", channel="0", type="kj.drive", value=150),
        op("inserts.bypass-all", channel=group, bypass=1),
        op("automation.set", channel=track, slot="0", parameter="gain",
           points=[{"tick": 0, "value": -300}, {"tick": 960, "value": 0}]),
        op("devices.assign-instrument", track=child, type="kj.poly-synth"),
        op("automation.set", channel=child, slot="0", parameter="instrument:attack",
           points=[{"tick": 0, "value": "5ms"}, {"tick": 960, "value": 40000, "curve": 30}]),
        op("sources.set-control", source=source, control="pitch-bend",
           points=[{"tick": 0, "value": 0}, {"tick": 480, "value": 8191}]),
        op("sources.replace-control-range", source=source, control="cc64", start=0, end=960, points=[{"tick": 0, "value": 127}]),
        op("pattern-lanes.add", pattern=pattern, track=child, name="MCP Lane", source=source),
        op("pattern-placements.add", pattern=pattern, start=0),
        op("devices.set-label", track=child, label="MCP pad"),
        op("master.set-gain", gain=-150)])
    # VARIANT-001: a version that waits is stored and read like the one that plays.
    kept = await tool("commit_transaction", base=edited["revision"], operations=[
        op("clips.add", track=child, name="MCP Riff", start=0, length=3840)])
    riff = kept["created"][0]
    tried = await tool("commit_transaction", base=kept["revision"], operations=[
        op("midi.add-notes", clip=riff, notes=[[0, 480, 60, 100], [1800, 480, 64, 90]]),
        op("variants.try", tracks=[child], start=0, length=1920, name="MCP Variant"),
        op("clips.rename", clip=riff, name="MCP Riff 2")])
    # The sound of every channel waits too. The lane of the instrument sleeps while the child has another one.
    edited = await tool("commit_transaction", base=tried["revision"], operations=[
        op("variants.try-sound", channels="all", name="MCP Mix"),
        op("devices.assign-instrument", track=child, type="kj.wave-synth"),
        op("inserts.remove", channel=group, slot=next(
            item for item in await pages(tool, "routing", tried["revision"]) if item["id"] == group)["inserts"][0]["id"]),
        op("tracks.set-gain", track=child, gain=-200)])
    # ADR-133: one setting of the sound that plays goes to the version that waits, and the others stay.
    sound = next(item["id"] for item in await pages(tool, "variant_sounds", edited["revision"]) if item["channelId"] == child)
    async def differences(base):
        page = await tool("query", kind="variant_sound_differences", parent=sound, base=base, offset=0, limit=128)
        return {row["setting"]: (row["here"], row["there"]) for row in page["items"]}
    apart = await differences(edited["revision"])
    assert {"gain", "instrument"} <= apart.keys() and apart["gain"][0] == -200, apart
    edited = await tool("commit_transaction", base=edited["revision"], operations=[
        op("variants.send-settings", channel=child, variant="0", settings="gain")])
    assert (await differences(edited["revision"])).keys() == apart.keys() - {"gain"}
    recording = (await pages(tool, "assets", edited["revision"]))[0]["id"]
    edited = await tool("commit_transaction", base=edited["revision"], operations=[
        op("variants.keep-audio", variant="0", asset=recording, time=1798700000)])
    # #244: a label says what an insert holds, and the reads say when that may have changed.
    row = next(item for item in await pages(tool, "routing", edited["revision"]) if item["id"] == track)
    slot = row["inserts"][-1]["id"]
    label = await tool("commit_transaction", base=edited["revision"], operations=[
        op("inserts.set-label", channel=track, slot=slot, label="MCP cabinet")])
    changed = await tool("commit_transaction", base=label["revision"], operations=[
        op("inserts.set", channel=track, slot=slot, value=610)])
    rows = await pages(tool, "inserts", changed["revision"])
    assert next(item for item in rows if item["slot"] == slot)["label"] == {
        "text": "MCP cabinet", "current": False, "changed": "readable"}, rows
    return await saved_scripts(tool, changed["revision"])


async def saved_scripts(tool, base):
    """SCRIPT-001 S7: a project keeps a script only when `save` names it, and runs it again by name."""
    source = 'local step = require "MCP step"\nkj.markers.add{ name = kj.args.name, start = step(3), length = 0 }\nreturn "\\\\ \u00e8"'
    module = "-- MCP\treuse \\ \u00e8\nreturn function(count) return count * kj.ppq end"
    added = await tool("commit_transaction", base=base, operations=[op("scripts.add", name="MCP step", source=module)])
    once = await tool("run_script", base=added["revision"], source=source, args={"name": "MCP once"}, mode="commit")
    assert once["state"] == "committed" and "savedScript" not in once, once
    assert [row["name"] for row in await pages(tool, "scripts", once["revision"])] == ["MCP step"]
    kept = await tool("run_script", base=once["revision"], source=source, args={"name": "MCP kept"}, seed=7, mode="commit", save="MCP marker")
    assert kept["state"] == "committed" and kept["result"] == "\\ \u00e8", kept
    row = next(item for item in await pages(tool, "scripts", kept["revision"]) if item["id"] == kept["savedScript"])
    assert (row["name"], row["seed"]) == ("MCP marker", "7"), row
    page = await tool("query", kind="script_results", base=kept["revision"], parent=row["id"], offset=0, limit=16)
    assert [(item["kind"], item["name"]) for item in page["items"]] == [("marker", "MCP kept")], page
    again = await tool("run_script", base=kept["revision"], saved="MCP marker", args={"name": "MCP again"}, mode="preview")
    assert again["state"] == "finished" and again["seed"] == "7", again
    lost = await tool("run_script", base=kept["revision"], saved="Nobody")
    assert lost["state"] == "failed" and lost["error"]["code"] == "missing", lost
    return kept["revision"]


async def described_project(tool, base):
    """AGENT-002: a description becomes one edit, repeats without effect and leaves the rest alone."""
    before = await pages(tool, "routing", base)
    description = {
        "groups": [{"as": "$bus", "name": "Described bus", "gain": -200}],
        "tracks": [{"as": "$lead", "name": "Described lead", "output": "$bus", "gain": -300,
                    "instrument": {"type": "kj.poly-synth", "parameters": {"level": 250}},
                    "inserts": [{"type": "kj.compressor", "parameters": {"threshold": "-18db"}}],
                    "automation": [{"parameter": "gain", "points": [{"tick": 960 * i, "value": -10 * i} for i in range(200)]}]}],
    }
    plan = await tool("project_plan", base=base, description=description)
    assert plan["stepCount"] == len(plan["operations"]) > 5 and plan["revision"] == base, plan
    tracks = await pages(tool, "tracks", base)
    assert [row["id"] for row in plan["untouched"] if row["kind"] == "track"] == [row["id"] for row in tracks], plan["untouched"]
    # The plan is a transaction like any other.
    preview = await tool("preview_transaction", base=base,
                         operations=[{"name": row["name"], "fields": row["fields"]} for row in plan["operations"]])
    assert preview["changed"], preview
    applied = await tool("project_apply", base=base, step="Described", description=description)
    assert applied["names"] == plan["names"] and applied["operationCount"] == plan["stepCount"], applied
    assert (await tool("project_plan", base=applied["revision"], description=description))["operations"] == []
    description["tracks"][0]["inserts"][0]["parameters"]["threshold"] = "-12db"
    change = await tool("project_plan", base=applied["revision"], description=description)
    assert [row["name"] for row in change["operations"]] == ["inserts.set-parameter"], change
    await tool("project_plan", base=base, description=description, error="conflict")
    await tool("project_plan", base=applied["revision"], description={"tracks": [{"name": "A", "volume": 1}]}, error="format")
    undone = await tool("undo", base=applied["revision"])
    assert await pages(tool, "routing", undone["revision"]) == before

    # One transaction can name what it creates.
    named = [{"name": "tracks.add", "as": "$lead", "fields": {"name": "Named"}},
             {"name": "clips.add", "as": "$riff", "fields": {"track": "$lead", "name": "Riff", "start": 0, "length": 3840}},
             {"name": "sources.add-notes", "fields": {"source": "$riff", "notes": [[0, 480, 60, 100]]}}]
    preview = await tool("preview_transaction", base=undone["revision"], operations=named)
    committed = await tool("commit_transaction", base=undone["revision"], operations=named)
    assert committed["names"] == preview["names"] and committed["names"]["$lead"] == committed["created"][0], committed
    return (await tool("undo", base=committed["revision"]))["revision"]


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="assets-mcp-", dir=args.reports))
    with desktop(args.desktop, directory, "--verify-assets-live") as (app, endpoint):
        await marker(directory, "ready", app)
        async with Client(parameters(), mode="legacy", read_timeout_seconds=6) as client:
            scopes = ["project.read", "project.write", "audio.render", "audio.analyze"]
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            await step(directory, "assets-approve", app)
            status = await invoke(client, "session_status")
            assert status["state"] == "authorized", status

            async def tool(name, /, **kwargs):
                return await invoke(client, name, session=session, **kwargs)

            async def finished(kind, job_id):
                with anyio.fail_after(10):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job_id)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(base, operations=None):
                rendered = await tool("render_audio", base=base, profile="production-stereo",
                                      tick_range={"start": 0, "end": 3840}, operations=operations)
                await finished("render", rendered["jobId"])
                analyzed = await tool("analyze_audio", render_id=rendered["jobId"], waveform_bins=16)
                result = await finished("analysis", analyzed["jobId"])
                await tool("audio_job", kind="analysis", action="release", job_id=analyzed["jobId"])
                await tool("audio_job", kind="render", action="release", job_id=rendered["jobId"])
                return result["channelMeasurements"]

            schema = await tool("discover_operations", assets=True, detail="full")
            assert len(schema["operations"]) == 51
            # The headless routing test checks the exact registry size; here the profile must reach MCP whole.
            names = set((await tool("discover_operations", routing=True))["operations"])
            assert {"tracks.add", "audio-regions.glue", "automation.set", "inserts.add", "markers.remove"} <= names, names
            assert len((await tool("discover_operations", devices=True))["operations"]) == 46
            provider = next(row for row in schema["instrumentTypes"] if row["audioBindings"])
            binding = provider["audioBindings"][0]
            assert binding["category"] == "audio-asset" and binding["required"]
            assert provider["parameters"]
            # DEVICE-001: semantics, conditions, constraints and automation capability reach the agent.
            assert all(row["description"] for row in provider["parameters"]), provider
            assert provider["automation"]["parameter"] == "instrument:PARAMETER", provider["automation"]
            rows = {row["id"]: row for row in provider["parameters"]}
            if provider["id"] == "kj.sampler":
                assert rows["tune"]["automatable"] and rows["tune"]["follows"] == "sounding-notes", rows["tune"]
                assert rows["reverse"]["automatable"] is False, rows["reverse"]
                assert rows["start"]["constraints"] == [{"relation": "less", "parameter": "end"}], rows["start"]
                assert {"parameter": "mode", "values": [2]} in rows["loop-start"]["activeWhen"], rows["loop-start"]
            base = status["revision"]
            page = await tool("query", kind="assets", base=base, limit=2)
            tail = await tool("query", kind="assets", base=base, offset=page["nextOffset"], limit=2)
            assets = page["items"] + tail["items"]
            assert len(assets) == 4 and len({row["digest"] for row in assets}) == 4
            assert all(row["availability"] == "available" for row in assets)
            # ADR-062: the music in an asset as recorded, without a render.
            frames = int(assets[1]["frames"])
            receipt = await tool("analyze_asset", base=base, asset_id=assets[1]["id"],
                                 frame_range={"start": 0, "end": frames // 2})
            heard = await finished("analysis", receipt["jobId"])
            assert heard["source"]["assetId"] == assets[1]["id"] and heard["source"]["revision"] == base, heard
            sample = heard["sample"]
            assert sample["algorithm"] == "sample-analysis" and sample["endFrame"] == frames // 2, heard
            assert sample["notes"]["texture"] in ("single", "unclear", "silent"), heard
            assert len(sample["notes"]["segments"]) == sample["notes"]["total"] and "render" not in heard, heard
            assert len(sample["cuts"]["items"]) == sample["cuts"]["total"], heard
            assert {"key", "phrases", "tempo"} <= sample.keys(), heard
            await tool("audio_job", kind="analysis", action="release", job_id=receipt["jobId"])
            await tool("analyze_asset", base=base, asset_id="999999", error="missing")
            await tool("analyze_asset", base=base, asset_id=assets[1]["id"],
                       frame_range={"start": 0, "end": frames + 1}, error="invalid")
            assert all(0 < row["levels"]["peak"] <= 1 and len(row["levels"]["channels"]) == row["channels"] for row in assets)
            original = await tool("query", kind="resources", base=base)
            track = original["items"][0]
            assert track["instrument"]["audioBindings"][binding["id"]] == assets[0]["id"]
            # API-011: a declared device query reads the bound kick at the pinned revision without changing it.
            if provider["id"] == "kj.sampler":
                root = await tool("query", kind="device_operation", base=base, channel=track["id"],
                                  operation="detect-root", arguments="none")
                assert root["revision"] == base and root["results"]["note"] == 33, root
                await tool("query", kind="device_operation", base=base, channel=track["id"], operation="match-root",
                           arguments="none", error="invalid")
            await tool("preview_transaction", base=base,
                       operations=[op("assets.remove", asset=assets[0]["id"])], error="invalid")

            add = await tool("commit_transaction", base=base, operations=[op("tracks.add", name="External percussion")])
            added_track = add["created"][0]
            revision = add["revision"]
            await tool("query", kind="assets", base=base, error="conflict")
            source = await tool("preview_transaction", base=revision,
                                operations=[op("sources.add", name="External pattern", length=3840)])
            source_id = source["createdSources"][0]
            edits = [
                op("devices.assign-instrument", track=added_track, type=provider["id"]),
                op("devices.bind-audio", track=added_track, binding=binding["id"], asset=assets[1]["id"]),
                op("devices.set-parameter", track=added_track, parameter="level", value="f:-9"),
                op("devices.bind-audio", track=track["id"], binding=binding["id"], asset=assets[2]["id"]),
                op("tracks.set-pan", track=track["id"], pan=-350),
                op("sources.add", name="External pattern", length=3840),
                op("sources.add-note", source=source_id, start=0, duration=120, pitch=60, velocity=100),
                op("sources.add-note", source=source_id, start=480, duration=120, pitch=67, velocity=80),
                op("clips.place-source", source=source_id, track=added_track, name="External pattern", start=0),
            ]
            preview = await tool("preview_transaction", base=revision, operations=edits)
            baseline = await measure(revision)
            expected = await measure(revision, edits)
            assert expected != baseline
            committed = await tool("commit_transaction", base=revision, operations=edits)
            current = committed["revision"]
            assert preview["candidateRevision"] == current
            resource_state = await tool("query", kind="resources", base=current)
            assert resource_state["items"][0]["instrument"]["audioBindings"][binding["id"]] == assets[2]["id"]
            assert await measure(current) == expected
            await step(directory, "assets-observe", app)
            undone = await tool("undo", base=current)
            original_again = await tool("undo", base=undone["revision"])
            assert await measure(original_again["revision"]) == baseline
            await step(directory, "assets-undone", app)
            sampler = await sampler_configuration(tool, measure, original_again["revision"], provider, binding, assets)
            await step(directory, "assets-sampler-saved", app)
            current = await sampler_history(tool, measure, sampler)
            current = await item_state(tool, current, sampler["track"], assets[1])
            current = await tempo_and_fit(tool, finished, current, sampler["track"], assets[1])
            current = await routing_entities(tool, current, sampler["track"])
            current = await described_project(tool, current)
            current = await render_to_audio(tool, current, sampler["track"])
            current = await placed_items(tool, current, assets[1])
            current = await glue_items(client, tool, current, assets[1])
            await step(directory, "assets-glued", app)
            # API-012: every field the desktop saved at this revision is readable through MCP.
            reads = await collect(tool, current, await invoke(client, "session_status"))
            saved = (directory / "saved.kj").read_text(encoding="utf-8")
            problems = compare(saved, reads)
            assert not problems, "\n".join(problems[:40])
            await step(directory, "assets-sampler-done", app)
            assert app.wait(timeout=5) == 0
            (directory / "sample-measurements.json").write_text(json.dumps({
                "baseline": baseline, "candidateAndCommitted": expected, "assets": assets,
            }, indent=2), encoding="utf-8")
    print(f"PASS: sample production and candidate parity over an independently authorized MCP client ({directory})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
