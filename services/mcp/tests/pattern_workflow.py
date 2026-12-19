"""Verify linked composition through direct Windows IPC and independent MCP stdio."""

import argparse
import asyncio
import hashlib
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from kj_mcp.client import LiveClient
from kj_mcp.wire import LiveError
from live_workflow import desktop, invoke, marker, op, step
from render_analysis_workflow import ipc

PATTERN_TICKS = 15_360


async def direct(client, name, *, error=None, **args):
    try:
        if name == "query":
            result = await client.query(args["session"], args["kind"], args["base"], args.get("parent"),
                                        args.get("offset", 0), args.get("limit", 128))
        elif name == "preview_transaction":
            result = await client.transaction(args["session"], args["base"], args["operations"], commit=False)
        elif name in ("undo", "redo"):
            result = await client.history(args["session"], args["base"], redo=name == "redo")
        else:
            return await ipc(client, name, error=error, **args)
    except LiveError as exc:
        assert exc.code == error, (name, exc.code, error)
        return
    assert error is None, (name, result)
    return result


async def compose(call, client, session, desktop_step):
    async def status():
        return await call(client, "session_status")

    async def query(kind, base, **filters):
        return await call(client, "query", session=session, kind=kind, base=base, **filters)

    async def edit(base, *operations, preview=False, error=None):
        return await call(client, "preview_transaction" if preview else "commit_transaction",
                          session=session, base=base, operations=list(operations), error=error)

    async def job(kind, action, identifier):
        return await call(client, "audio_job", session=session, kind=kind, action=action, job_id=identifier)

    async def ready(kind, identifier):
        with anyio.fail_after(10):
            while True:
                result = await job(kind, "result", identifier)
                if result["state"] not in ("queued", "running"):
                    assert result["state"] == "completed", result
                    return result
                await anyio.sleep(0.01)

    async def measure(base, operations=None):
        excerpt = {"start": PATTERN_TICKS, "end": PATTERN_TICKS + 960}
        options = {"operations": operations} if operations is not None else {}
        render = await call(client, "render_audio", session=session, base=base, tick_range=excerpt, **options)
        rendered = await ready("render", render["jobId"])
        analysis = await call(client, "analyze_audio", session=session, render_id=render["jobId"], waveform_bins=8)
        measured = await ready("analysis", analysis["jobId"])
        await job("analysis", "release", analysis["jobId"])
        await job("render", "release", render["jobId"])
        return rendered["render"]["source"], measured

    base = (await status())["revision"]
    first = await edit(base, op("tracks.add", name="Track 1"), op("sources.add", name="MIDI Pattern", length=PATTERN_TICKS))
    track, = first["created"]
    source, = first["createdSources"]
    assert (await query("sources", first["revision"]))["items"][0]["uses"] == 0
    added = await edit(first["revision"], op("sources.rename", source=source, name="Beacon"),
                       op("sources.add-note", source=source, start=0, duration=480, pitch=69, velocity=96))
    tone, = added["created"]
    first_placement = await edit(added["revision"], op("clips.place-source", source=source, track=track, name="Beacon", start=0))
    first_clip, = first_placement["created"]
    linked = await edit(first_placement["revision"],
                        op("clips.duplicate-linked", clip=first_clip, track=track, start=PATTERN_TICKS),
                        op("clips.place-source", source=source, track=track, name="Beacon", start=2 * PATTERN_TICKS))
    second, third = linked["created"]
    assert linked["createdSources"] == []
    base = linked["revision"]
    query_page = await query("clips", base, parent=track, offset=1, limit=1)
    assert query_page["nextOffset"] == 2 and query_page["items"][0]["id"] == second
    assert all(clip["sourceId"] == source for clip in (await query("clips", base, parent=track))["items"])
    await edit(base, op("sources.rename", source=source, name="Invalid batch"),
               op("sources.remove", source=source), error="invalid")
    assert (await status())["revision"] == base

    shared = op("midi.move-notes", clip=second, offset=240, semitones=0, notes=[tone])
    proposed = await edit(base, shared, preview=True)
    baseline_render, baseline = await measure(base)
    candidate_render, candidate = await measure(base, [shared])
    assert candidate_render["baseRevision"] == base and candidate_render["kind"] == "transaction-candidate"
    assert baseline_render["revision"] == base and baseline["waveform"] != candidate["waveform"]
    assert (await status())["revision"] == base
    await desktop_step("patterns-play")
    committed = await edit(base, shared)
    await desktop_step("patterns-edited-during-play")
    assert proposed["candidateRevision"] == committed["revision"]
    _, measured = await measure(committed["revision"])
    assert candidate["waveform"] == measured["waveform"] and candidate["measurements"] == measured["measurements"]
    await call(client, "query", session=session, kind="sources", base=base, error="conflict")
    moved = (await query("source_notes", committed["revision"], parent=source))["items"]
    assert moved[0]["id"] == tone and moved[0]["start"] == 240
    for clip in (first_clip, second, third):
        assert (await query("notes", committed["revision"], parent=clip))["items"] == moved

    detach = op("clips.make-unique", clip=third)
    detached_preview = await edit(committed["revision"], detach, preview=True)
    unique = await edit(committed["revision"], detach)
    assert detached_preview["created"] == unique["created"] and detached_preview["createdSources"] == unique["createdSources"]
    independent, = unique["createdSources"]
    independent_note, = unique["created"]
    undone = await call(client, "undo", session=session, base=unique["revision"])
    assert (await query("clips", undone["revision"], parent=track))["items"][2]["sourceId"] == source
    redone = await call(client, "redo", session=session, base=undone["revision"])
    changed = await edit(redone["revision"], op("sources.move-notes", source=independent, offset=0,
                                               semitones=1, notes=[independent_note]))
    variation = await edit(changed["revision"], op("clips.duplicate", clip=third, track=track, start=3 * PATTERN_TICKS))
    cloned, = variation["createdSources"]
    page = (await query("sources", variation["revision"]))["items"]
    assert [(item["id"], item["uses"], item["noteCount"]) for item in page] == [
        (source, 2, 1), (independent, 1, 1), (cloned, 1, 1)]
    moved_clip, _ = variation["created"]
    moved = await edit(variation["revision"], op("clips.move", clip=moved_clip, track=track, start=4 * PATTERN_TICKS))
    await call(client, "undo", session=session, base=moved["revision"])


async def run(exe, gui, reports, mcp):
    directory = Path(tempfile.mkdtemp(prefix="mcp-" if mcp else "ipc-", dir=reports))
    with desktop(exe, directory, "--verify-patterns") as (app, endpoint):
        await marker(directory, "ready", app)

        async def verify(call, client):
            access = await call(client, "connect", endpoint=endpoint,
                                scopes=["project.read", "project.write", "audio.render", "audio.analyze"])
            await step(directory, "patterns-authorize", app)
            async def desktop_step(name):
                await step(directory, name, app)
            await compose(call, client, access["session"], desktop_step)
            await step(directory, "patterns-save", app)
            published = (directory / "saved.kj").read_bytes()
            assert published == gui.read_bytes(), "Native GUI and external composition files differ"
            await step(directory, "patterns-done", app)
            assert app.wait(timeout=5) == 0
            print(f"PASS: {'MCP' if mcp else 'IPC'} pattern composition and GUI byte parity "
                  f"{hashlib.sha256(published).hexdigest()} ({directory})")

        if mcp:
            async with Client(parameters(), mode="legacy", read_timeout_seconds=6) as client:
                await verify(invoke, client)
        else:
            await verify(direct, LiveClient())


async def main(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    await run(args.desktop, args.gui, args.reports, mcp=False)
    await run(args.desktop, args.gui, args.reports, mcp=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for option in ("desktop", "gui", "reports"):
        parser.add_argument(f"--{option}", type=lambda path: Path(path).resolve(), required=True)
    asyncio.run(main(parser.parse_args()))
