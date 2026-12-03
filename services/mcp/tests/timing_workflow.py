"""Verify timing edits over Windows IPC and an independent MCP stdio client."""

import argparse
import asyncio
import hashlib
import tempfile
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from kj_mcp.client import LiveClient
from kj_mcp.wire import LiveError
from live_workflow import desktop, invoke, marker, op, step
from pattern_workflow import direct


async def ipc(client, name, *, error=None, **args):
    if name != "query":
        return await direct(client, name, error=error, **args)
    try:
        result = await client.query(args["session"], args["kind"], args["base"], None,
                                    args.get("offset", 0), args.get("limit", 128), args.get("tick"))
    except LiveError as exc:
        assert exc.code == error, (name, exc.code, error)
        return
    assert error is None, (name, result)
    return result


async def run(args, mcp):
    folder = Path(tempfile.mkdtemp(prefix="mcp-" if mcp else "ipc-", dir=args.reports))
    with desktop(args.desktop, folder, "--verify-timeline") as (app, endpoint):
        async with AsyncExitStack() as stack:
            await marker(folder, "ready", app)
            call = invoke if mcp else ipc

            async def connect(scopes, checkpoint):
                client = (await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=6))
                          if mcp else LiveClient())
                pairing = await call(client, "connect", endpoint=endpoint, scopes=scopes)
                await step(folder, checkpoint, app)
                assert (await call(client, "session_status"))["state"] == "authorized"
                return client, pairing["session"]

            reader, session = await connect(["project.read"], "timeline-read")
            writer, _ = await connect(["project.read", "project.write", "transport.read", "transport.control",
                                       "audio.render", "audio.analyze"], "timeline-write")

            async def query(kind, base, *, error=None, **fields):
                return await call(reader, "query", session=session, kind=kind, base=base, error=error, **fields)

            async def edit(base, operations, *, preview=False, error=None, client=writer):
                return await call(client, "preview_transaction" if preview else "commit_transaction",
                                  session=session, base=base, operations=operations, error=error)

            async def audio(name, **fields):
                return await call(writer, name, session=session, **fields)

            async def await_job(kind, job):
                with anyio.fail_after(10):
                    while True:
                        result = await audio("audio_job", kind=kind, action="result", job_id=job)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(base, operations=None):
                options = {} if operations is None else {"operations": operations}
                render = await audio("render_audio", base=base, tick_range={"start": 1440, "end": 7200}, **options)
                rendered = await await_job("render", render["jobId"])
                analysis = await audio("analyze_audio", render_id=render["jobId"], waveform_bins=16)
                measured = await await_job("analysis", analysis["jobId"])
                await audio("audio_job", kind="analysis", action="release", job_id=analysis["jobId"])
                await audio("audio_job", kind="render", action="release", job_id=render["jobId"])
                return rendered["render"], measured

            initial = await call(reader, "session_status")
            base = initial["revision"]
            assert initial["dirty"] and (await query("tracks", base))["total"] == 2
            assert (await query("tempos", base))["items"] == [{"id": "1", "start": 0, "milliBpm": 120000}]
            assert (await query("meters", base))["items"] == [{"id": "2", "start": 0, "numerator": 4, "denominator": 4}]
            operations = [
                op("tempo.edit-point", point="1", milliBpm=112500),
                op("tempo.add-point", start=1920, milliBpm=156250),
                op("tempo.add-point", start=5760, milliBpm=98000),
                op("meter.add-point", start=3840, numerator=6, denominator=8),
            ]
            await edit(base, operations, client=reader, error="permission")
            await call(reader, "transport_control", session=session, action="seek", position_ticks=3840, error="permission")
            preview = await edit(base, operations, preview=True)
            assert preview["createdTiming"] == ["3", "4", "5"] and preview["changed"]
            baseline, before = await measure(base)
            candidate, expected = await measure(base, operations)
            assert candidate["source"]["kind"] == "transaction-candidate" and candidate["source"]["baseRevision"] == base
            assert candidate["range"]["variableTempo"] and baseline["range"]["frameCount"] != candidate["range"]["frameCount"]
            assert before["waveform"] != expected["waveform"] and (await call(reader, "session_status")) == initial

            await step(folder, "timeline-play", app)
            result = await edit(base, operations)
            assert result["createdTiming"] == preview["createdTiming"] and result["revision"] == preview["candidateRevision"]
            seek = await call(writer, "transport_control", session=session, action="seek", position_ticks=1920)
            assert seek["transport"]["positionTicks"] >= 1920
            during = await edit(result["revision"], [op("tempo.move-point", point="3", start=1680),
                                                       op("tempo.remove-point", point="4"),
                                                       op("meter.edit-point", point="5", numerator=3, denominator=4)])
            back = await call(writer, "undo", session=session, base=during["revision"])
            repeat = await call(writer, "redo", session=session, base=back["revision"])
            restored = await call(writer, "undo", session=session, base=repeat["revision"])
            await step(folder, "timeline-observe", app)
            current = restored["revision"]
            await query("tempos", base, error="conflict")
            await edit(base, operations[:1], error="conflict")
            await edit(current, [op("project.set-tempo", milliBpm=118000)], error="invalid")
            await edit(current, [op("meter.move-point", point="5", start=4000)], preview=True, error="invalid")
            removable = await edit(current, [op("tempo.remove-point", point="3"), op("meter.remove-point", point="5")],
                                   preview=True)
            assert removable["changed"] and (await call(reader, "session_status"))["revision"] == current
            page = await query("tempos", current, limit=1)
            assert page["nextOffset"] == 1 and page["total"] == 3
            assert (await query("tempos", current, offset=1))["items"][0]["milliBpm"] == 156250
            location = await query("timing", current, tick=3840)
            assert location["sampleFrame"] == "88064" and location["elapsedMillis"] == "1834"
            assert location["musicalPosition"] == {"bar": 2, "beat": 1, "beatTick": 0, "barStart": 3840,
                                                    "barEnd": 6720, "numerator": 6, "denominator": 8}
            runtime = await call(writer, "transport_status", session=session)
            assert runtime["initialMilliBpm"] == 112500 and runtime["effectiveMilliBpm"] == 156250
            assert runtime["positionTicks"] == 3840 and runtime["musicalPosition"] == location["musicalPosition"]
            for position in (1919, 1920, 1921, 3839, 3840, 6720):
                receipt = await call(writer, "transport_control", session=session, action="seek", position_ticks=position)
                assert receipt["transport"]["positionTicks"] == position
            committed, actual = await measure(current)
            assert committed["range"] == candidate["range"]
            assert actual["waveform"] == expected["waveform"] and actual["measurements"] == expected["measurements"]

            moved = await edit(current, [op("tempo.edit-point", point="4", milliBpm=101000),
                                        op("tempo.move-point", point="4", start=6000)])
            undone = await call(writer, "undo", session=session, base=moved["revision"])
            assert (await query("tempos", undone["revision"]))["items"][-1]["start"] == 5760
            redone = await call(writer, "redo", session=session, base=undone["revision"])
            assert (await query("tempos", redone["revision"]))["items"][-1]["start"] == 6000
            await step(folder, "timeline-save", app)
            data = (folder / "saved.kj").read_bytes()
            assert data == args.gui.read_bytes(), "GUI and API timing project bytes differ"
            await step(folder, "timeline-done", app)
            assert app.wait(timeout=5) == 0
            print(f"PASS: {'MCP' if mcp else 'IPC'} timing parity {hashlib.sha256(data).hexdigest()} ({folder})")


async def main(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    await run(args, mcp=False)
    await run(args, mcp=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for option in ("desktop", "gui", "reports"):
        parser.add_argument(f"--{option}", type=lambda path: Path(path).resolve(), required=True)
    asyncio.run(main(parser.parse_args()))
