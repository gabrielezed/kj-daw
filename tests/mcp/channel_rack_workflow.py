"""Verify canonical rack editing and scoped candidate audio through the MCP SDK."""

import argparse
import asyncio
import json
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="channel-rack-mcp-", dir=args.reports))
    with desktop(args.desktop, evidence, "--verify-rack-live") as (app, endpoint):
        await marker(evidence, "ready", app)
        async with (
            Client(parameters(), mode="legacy", read_timeout_seconds=6) as reader,
            Client(parameters(), mode="legacy", read_timeout_seconds=6) as writer,
        ):
            session = (await invoke(reader, "connect", endpoint=endpoint, scopes=["project.read"]))["session"]
            await step(evidence, "rack-read", app)
            initial = await invoke(reader, "session_status")
            add = op("patterns.add", name="External pocket", length=3840)
            await invoke(reader, "commit_transaction", session=session, base=initial["revision"],
                         operations=[add], error="permission")
            await invoke(reader, "transport_control", session=session, action="loop-pattern",
                         pattern_id="1", error="permission")

            scopes = ["project.read", "project.write", "transport.read", "transport.control", "audio.render", "audio.analyze"]
            await invoke(writer, "connect", endpoint=endpoint, scopes=scopes)
            await step(evidence, "rack-write", app)

            async def tool(name, **kwargs):
                return await invoke(writer, name, session=session, **kwargs)

            async def commit(base, *operations):
                return await tool("commit_transaction", base=base, operations=list(operations))

            async def page(kind, base, **kwargs):
                return (await tool("query", kind=kind, base=base, **kwargs))["items"]

            async def finish(kind, job_id):
                with anyio.fail_after(10):
                    while True:
                        result = await tool("audio_job", kind=kind, job_id=job_id, action="result")
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(base, start, operations=None):
                render = await tool("render_audio", base=base, profile="production-stereo",
                                    tick_range={"start": start, "end": start + 3840}, operations=operations)
                await finish("render", render["jobId"])
                analysis = await tool("analyze_audio", render_id=render["jobId"], waveform_bins=16)
                result = await finish("analysis", analysis["jobId"])
                await tool("audio_job", kind="analysis", job_id=analysis["jobId"], action="release")
                await tool("audio_job", kind="render", job_id=render["jobId"], action="release")
                return result["channelMeasurements"]

            discovered = await tool("discover_operations", patterns=True)
            assert len(discovered["operations"]) == 66
            assert len((await tool("discover_operations", assets=True))["operations"]) == 51
            base = initial["revision"]
            tracks = await page("resources", base)
            percussion, melody = tracks[0], tracks[-1]
            pattern_preview = await tool("preview_transaction", base=base, operations=[add])
            pattern, = pattern_preview["created"]
            create = [add, op("pattern-lanes.add", pattern=pattern, track=percussion["id"], name="Hit", source="0"),
                      op("pattern-lanes.add", pattern=pattern, track=melody["id"], name="Bass", source="0")]
            draft = await tool("preview_transaction", base=base, operations=create)
            beat, bass = draft["createdSources"]
            create.extend([op("sources.add-note", source=beat, start=0, duration=120, pitch=60, velocity=116),
                           op("sources.add-note", source=bass, start=480, duration=960, pitch=38, velocity=96),
                           op("pattern-placements.add", pattern=pattern, start=0)])
            draft = await tool("preview_transaction", base=base, operations=create)
            placement = draft["created"][-1]
            create.extend(op("pattern-placements.duplicate", placement=placement, start=i * 3840, independent=0)
                          for i in range(1, 8))
            baseline = await measure(base, 0)
            predicted = await measure(base, 0, create)
            assert baseline != predicted
            assert (await invoke(writer, "session_status"))["revision"] == base
            committed = await commit(base, *create)
            current = committed["revision"]
            assert await measure(current, 0) == predicted
            await tool("commit_transaction", base=base, operations=[add], error="conflict")
            await tool("query", kind="clips", base=current, parent=percussion["id"], error="version")
            assert await page("ordinary_clips", current, parent=percussion["id"])
            lanes = await page("pattern_lanes", current, parent=pattern)
            assert [(lane["sourceId"], lane["trackId"]) for lane in lanes] == [
                (beat, percussion["id"]), (bass, melody["id"])]
            assert (await page("patterns", current))[0]["id"] == pattern
            assert all(p["patternId"] == pattern for p in await page("pattern_placements", current))
            loop = await writer.call_tool("kj_transport_control",
                                          {"session": session, "action": "loop-pattern", "pattern_id": pattern})
            loop_result = loop.structured_content
            if loop.is_error:
                assert loop_result["error"]["code"] == "device", loop_result
            else:
                assert loop_result["transport"]["looping"] and loop_result["transport"]["patternId"] == pattern
                assert loop_result["transport"]["loopTempoSource"] in ("playhead", "placement")
                # Another tempo is for listening only (ADR-087). Zero follows the song again.
                slower = await tool("transport_control", action="loop-pattern", pattern_id=pattern, milli_bpm=70000)
                assert (slower["transport"]["milliBpm"], slower["transport"]["loopTempoSource"]) == (70000, "chosen")
                song = await tool("transport_control", action="loop-pattern", pattern_id=pattern, milli_bpm=0)
                assert song["transport"]["milliBpm"] == loop_result["transport"]["milliBpm"]
            await tool("transport_control", action="loop-pattern", pattern_id=pattern, milli_bpm=5, error="invalid")
            stopped = await tool("transport_control", action="stop")
            assert stopped["transport"]["revision"] == current and not stopped["transport"]["looping"]
            assert stopped["transport"]["loopTempoSource"] is None
            await step(evidence, "rack-edit", app)
            current = (await invoke(writer, "session_status"))["revision"]
            note, = await page("source_notes", current, parent=beat)
            assert note["velocity"] == 66

            last = (await page("pattern_placements", current))[-1]
            unique = op("pattern-placements.make-unique", placement=last["id"])
            unique_draft = await tool("preview_transaction", base=current, operations=[unique])
            copied_note = unique_draft["created"][2]
            change = op("midi.edit-note", note=copied_note, start=1200, duration=120, pitch=60, velocity=127)
            first_mix = await measure(current, 0)
            last_mix = await measure(current, last["start"])
            changed_last_mix = await measure(current, last["start"], [unique, change])
            assert changed_last_mix != last_mix
            assert await measure(current, 0, [unique, change]) == first_mix
            final = await commit(current, unique, change)
            assert final["createdSources"] == unique_draft["createdSources"]
            assert await measure(final["revision"], last["start"]) == changed_last_mix
            undone = await tool("undo", base=final["revision"])
            assert await measure(undone["revision"], last["start"]) == last_mix
            redone = await tool("redo", base=undone["revision"])
            assert await measure(redone["revision"], last["start"]) == changed_last_mix
            routing = await tool("discover_operations", routing=True, detail="full")
            assert "patterns.add" in routing["operations"]
            effect = routing["effectTypes"][0]
            base = redone["revision"]
            group = op("groups.add", name="Return")
            bus, = (await tool("preview_transaction", base=base, operations=[group]))["created"]
            route = [group, op("routing.output", track=melody["id"], destination=bus),
                     op("routing.send", track=percussion["id"], destination=bus, gain=-900),
                     op("inserts.add", channel=bus, type=effect["id"], value=effect["default"]),
                     op("groups.set-gain", group=bus, gain=-1200)]
            processed = await measure(base, 0, route)
            assert processed != await measure(base, 0)
            routed = (await commit(base, *route))["revision"]
            channels = await page("routing", routed)
            # Discovered plug-in classes are listed by type, loaded or not. The verification desktop may offer none.
            for plugin in await page("plugins", routed):
                assert plugin["kind"] in ("instrument", "effect") and isinstance(plugin["loaded"], bool)
            # Channels list tracks, then groups, then the master bus last.
            assert channels[-1]["kind"] == "master" and channels[-1]["id"] == "0"
            assert channels[-2]["id"] == bus and channels[-2]["inserts"][0]["available"]
            assert await measure(routed, 0) == processed
            restored = (await tool("undo", base=routed))["revision"]
            assert not any(c["kind"] == "group" for c in await page("routing", restored))
            media = (await page("assets", restored))[0]
            child = op("tracks.add-child", parent=percussion["id"], name="Layer")
            child_id, = (await tool("preview_transaction", base=restored, operations=[child]))["created"]
            layer = op("tracks.set-audio", track=child_id, asset=media["id"], start=960)
            layered = (await commit(restored, child, layer))["revision"]
            row = next(item for item in await page("routing", layered) if item["id"] == child_id)
            assert row["parent"] == percussion["id"] and row["audioAsset"] == media["id"]
            assert int(row["audioStart"]) == 960
            detached = (await commit(layered, op("tracks.set-parent", track=child_id, parent="0")))["revision"]
            row = next(item for item in await page("routing", detached) if item["id"] == child_id)
            assert row["parent"] == "0" and row["audioAsset"] == media["id"]
            restored_layer = (await tool("undo", base=detached))["revision"]
            await tool("undo", base=restored_layer)
            await step(evidence, "rack-final", app)
            assert app.wait(timeout=5) == 0
            (evidence / "candidate-audio.json").write_text(json.dumps({
                "loop": "BLOCKED: No audio endpoint" if loop.is_error else "PASS",
                "firstOccurrence": first_mix, "linkedLastOccurrence": last_mix,
                "independentLastOccurrence": changed_last_mix,
            }, indent=2), encoding="utf-8")
    print(f"PASS: independent MCP Channel Rack workflow ({evidence})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
