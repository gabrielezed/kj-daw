"""Use independent SDK clients and real desktop processes on disposable fixtures."""

import argparse
import asyncio
import json
import os
import subprocess
import tempfile
from contextlib import AsyncExitStack, contextmanager
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import check_authorized, parameters


@contextmanager
def desktop(executable, directory, mode="--verify-mcp"):
    child = subprocess.Popen(
        [executable, mode, directory], cwd=executable.parent,
        # Never the libraries of this user.
        env=dict(os.environ, KJ_PRESETS=str(Path(directory) / "presets"), KJ_SAMPLES=str(Path(directory) / "samples"),
                 KJ_LIBRARY=str(Path(directory) / "library")),
        startupinfo=subprocess.STARTUPINFO(dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=0),
    )
    try:
        yield child, f"kj-live-v1-{child.pid}"
    finally:
        if child.poll() is None:
            child.terminate()
            child.wait(timeout=5)


async def marker(directory, name, process):
    with anyio.fail_after(10):
        while not (directory / name).is_file():
            assert process.poll() is None, f"Desktop exited before {name}"
            await anyio.sleep(0.01)


async def step(directory, name, process):
    (directory / f"{name}.request").touch()
    await marker(directory, f"{name}.done", process)


async def invoke(client, name, /, *, error=None, **args):
    reply = await client.call_tool("kj_" + name, args)
    body = reply.structured_content
    if error in ("revoked", "expired"):
        assert reply.is_error and body["error"]["reason"] == error, (name, body)
        error = "unauthorized"
    if error:
        assert reply.is_error and body["error"]["code"] == error, (name, body)
    else:
        assert not reply.is_error and isinstance(body, dict), (name, body)
    return body


def op(name, /, **fields):
    return {"name": name, "fields": fields}


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="mcp-", dir=args.reports))
    sibling = directory / "other-desktop"
    sibling.mkdir()
    with desktop(args.desktop, directory) as (app, endpoint), desktop(args.desktop, sibling) as (other, second):
        await marker(directory, "ready", app)
        await marker(sibling, "ready", other)
        async with AsyncExitStack() as stack:
            reader, writer, competitor = [
                await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=6))
                for _ in range(3)
            ]
            listing = await invoke(reader, "list_sessions")
            assert {endpoint, second} <= {value["endpoint"] for value in listing["endpoints"]}, listing
            assert (await invoke(reader, "session_status"))["state"] == "disconnected"
            withdrawn = await invoke(reader, "connect", endpoint=endpoint)
            assert withdrawn["approvalSeconds"] == 300, withdrawn
            assert (await invoke(reader, "disconnect"))["desktopGrantRevoked"]
            denied = await invoke(reader, "connect", endpoint=endpoint)
            assert "ticket" not in denied
            assert (await invoke(reader, "session_status"))["state"] == "pending"
            await step(directory, "deny", app)
            assert (await invoke(reader, "session_status"))["state"] == "denied"
            connected = await invoke(reader, "connect", endpoint=endpoint)
            session = connected["session"]
            await step(directory, "read", app)
            initial = await invoke(reader, "session_status")
            assert initial["endpoint"] == endpoint and initial["dirty"] and initial["trackCount"] == 2, initial
            await check_authorized(reader)
            tone_edit = op("project.set-tempo", milliBpm=120000)
            await invoke(reader, "commit_transaction", error="permission", session=session,
                         base=initial["revision"], operations=[tone_edit])
            for client, checkpoint in ((writer, "write-a"), (competitor, "write-b")):
                assert (await invoke(client, "connect", endpoint=endpoint))["session"] == session
                await step(directory, checkpoint, app)
                assert "project.write" in (await invoke(client, "session_status"))["permissions"]

            async def status(client=reader):
                return await invoke(client, "session_status")

            async def query(kind, base, **filters):
                return await invoke(reader, "query", session=session, kind=kind, base=base, **filters)

            async def transaction(client, base, operations, *, preview=False, error=None):
                return await invoke(client, "preview_transaction" if preview else "commit_transaction",
                                    session=session, base=base, operations=operations, error=error)

            base = initial["revision"]
            first = await query("tracks", base, limit=1)
            second_page = await query("tracks", base, offset=first["nextOffset"], limit=1)
            assert first["total"] == 2 and second_page["nextOffset"] is None
            track = first["items"][0]["id"]
            clip, chord = [item["id"] for item in (await query("clips", base, parent=track))["items"]]
            _, chord_source = (await query("sources", base))["items"]
            source = chord_source["id"]
            note = (await query("notes", base, parent=clip))["items"][0]
            chord_notes = (await query("notes", base, parent=chord))["items"]
            offline = json.loads(subprocess.check_output([args.headless, "discover"], cwd=args.headless.parent))
            catalog = await invoke(writer, "discover_operations", session=session, timing=True)
            assert catalog["operations"] == [command["name"] for command in offline["commands"]]
            add_tempo = op("tempo.add-point", start=1920, milliBpm=132500)
            add_meter = op("meter.add-point", start=3840, numerator=3, denominator=4)
            initial_tempo, = (await query("tempos", base))["items"]
            initial_meter, = (await query("meters", base))["items"]
            tempo_point, = (await transaction(writer, base, [add_tempo], preview=True))["createdTiming"]
            meter_point, = (await transaction(writer, base, [add_meter], preview=True))["createdTiming"]
            samples = [
                tone_edit, op("tracks.add", name='Preview "track"'),
                add_tempo, op("tempo.edit-point", point=initial_tempo["id"], milliBpm=133000),
                op("tempo.move-point", point=tempo_point, start=2400), op("tempo.remove-point", point=tempo_point),
                add_meter, op("meter.edit-point", point=initial_meter["id"], numerator=6, denominator=8),
                op("meter.move-point", point=meter_point, start=7680), op("meter.remove-point", point=meter_point),
                op("tracks.rename", track=track, name="New name"), op("tracks.remove", track=track),
                op("clips.add", track=track, name="Preview clip", start=20000, length=3840),
                op("clips.move", track=track, clip=clip, start=960), op("clips.remove", clip=chord),
                op("midi.add-note", clip=chord, start=1920, duration=480, pitch=65, velocity=76),
                op("midi.edit-note", note=note["id"], start=note["start"], duration=note["duration"],
                   pitch=note["pitch"] + 3, velocity=note["velocity"] // 4),
                op("midi.remove-note", note=note["id"]), op("clips.rename", clip=clip, name="Test"),
                op("clips.resize", clip=chord, length=9600), op("clips.duplicate", clip=chord, track=track, start=20000),
                op("midi.move-notes", clip=chord, offset=240, semitones=2, notes=[chord_notes[0]["id"]]),
                op("midi.quantize-notes", clip=chord, step=240, notes=[chord_notes[0]["id"]]),
                op("midi.duplicate-notes", clip=chord, notes=[item["id"] for item in chord_notes]),
                op("sources.add", name="Preview pattern", length=7680),
                op("sources.rename", source=source, name="Preview source name"),
                op("sources.resize", source=source, length=9600),
                op("sources.duplicate", source=source, name="Independent pattern"),
                op("sources.remove", source=source),
                op("clips.place-source", source=source, track=track, name="Another placement", start=20000),
                op("clips.duplicate-linked", clip=chord, track=track, start=20000),
                op("clips.make-unique", clip=chord),
                op("clips.rebind-source", clip=clip, source=source),
                op("sources.add-note", source=source, start=1920, duration=480, pitch=65, velocity=76),
                op("sources.move-notes", source=source, offset=240, semitones=2, notes=[chord_notes[0]["id"]]),
                op("sources.quantize-notes", source=source, step=240, notes=[chord_notes[0]["id"]]),
                op("sources.duplicate-notes", source=source, notes=[item["id"] for item in chord_notes]),
            ]
            assert sorted(edit["name"] for edit in samples) == sorted(catalog["operations"])
            by_name = {edit["name"]: edit for edit in samples}
            prerequisites = {
                "tempo.move-point": [add_tempo], "tempo.remove-point": [add_tempo],
                "meter.move-point": [add_meter], "meter.remove-point": [add_meter],
            }
            for command in offline["commands"]:
                edit = by_name[command["name"]]
                schema = (await invoke(writer, "discover_operations", session=session, operation=command["name"]))["operations"][0]
                assert schema["permission"] == command["permission"]
                assert [(f["name"], f["type"]) for f in schema["fields"]] == [
                    (f["name"], f["type"]) for f in command["fields"]
                ]
                if command["name"] == "sources.remove":
                    await transaction(writer, base, [edit], preview=True, error="invalid")
                else:
                    batch = [*prerequisites.get(command["name"], ()), edit]
                    assert (await transaction(writer, base, batch, preview=True))["revision"] == base
            assert (await status())["revision"] == base
            refused = await transaction(writer, base, [tone_edit, op("clips.remove", clip="999999")], error="missing")
            assert refused["error"]["details"] == {"command": 1, "operation": "clips.remove"}, refused
            assert refused["error"]["message"].startswith("command 1 (clips.remove): "), refused
            await transaction(writer, base, [op("midi.unknown", note="3")], error="method")
            await transaction(writer, base, [op("tracks.add", name="name\nmidi.remove-note 3")], error="arguments")
            await transaction(writer, base, [tone_edit] * 65, error="arguments")
            await transaction(writer, base, [op("project.set-tempo", milliBpm=True)], error="arguments")

            await step(directory, "gui-change", app)
            await transaction(writer, base, [tone_edit], error="conflict")
            await invoke(reader, "query", error="conflict", session=session, kind="tracks", base=base, offset=1)
            base = (await status())["revision"]
            await transaction(writer, base, [op("project.set-tempo", milliBpm=140000),
                                             op("midi.remove-note", note="9999")], error="missing")
            assert (await status())["revision"] == base and (await status())["milliBpm"] == 120000
            transform = by_name["midi.edit-note"]
            await step(directory, "gesture", app)
            receipt = await transaction(writer, base, [transform])
            await step(directory, "observe", app)
            assert (await query("notes", receipt["revision"], parent=clip))["items"][0]["velocity"] == 25
            await step(directory, "undo", app)
            assert (await query("notes", (await status())["revision"], parent=clip))["items"][0] == note
            await step(directory, "redo", app)
            assert (await query("notes", (await status())["revision"], parent=clip))["items"][0]["pitch"] == 72

            base = (await status())["revision"]
            raced = await transaction(writer, base, [op("project.set-tempo", milliBpm=125000)])
            await transaction(competitor, base, [op("project.set-tempo", milliBpm=126000)], error="conflict")
            undo = await invoke(competitor, "undo", session=session, base=raced["revision"])
            redo = await invoke(competitor, "redo", session=session, base=undo["revision"])
            assert (await invoke(competitor, "disconnect"))["desktopGrantRevoked"]
            await step(directory, "resume", app)
            removed = await transaction(writer, redo["revision"], [op("midi.remove-note", note=note["id"])])
            await step(directory, "silence", app)
            inserted = await transaction(writer, removed["revision"], [
                op("midi.add-note", clip=clip, start=0, duration=note["duration"], pitch=note["pitch"], velocity=100)
            ])
            await step(directory, "insert", app)
            assert inserted["created"][0] != note["id"]
            async def script(client, source, error=None, **values):
                return await invoke(client, "run_script", error=error, session=session, base=inserted["revision"],
                                    source=source, args={"clip": clip, "track": track}, **values)

            move = "kj.clips.move{ clip = kj.args.clip, track = kj.args.track, start = kj.ppq }"
            await script(reader, move, error="permission", mode="commit")
            counted = await script(reader, "return #kj.query.notes{ clip = kj.args.clip }", mode="read")
            assert counted["state"] == "finished" and counted["result"] == 1, counted
            failed = await script(writer, move + "\nerror('stop')")
            assert failed["state"] == "failed" and failed["error"]["line"] == 2, failed
            assert (await status())["revision"] == inserted["revision"]
            moved = await script(writer, move, mode="commit", step="Move the clip")
            assert moved["state"] == "committed" and moved["changed"], moved
            await step(directory, "clip-edit", app)
            assert (await invoke(reader, "query", session=session, kind="selection"))["clipId"] == clip

            (directory / "cancel.request").touch()
            await marker(directory, "cancel.ready", app)
            with anyio.move_on_after(0.35) as cancelled:
                await transaction(writer, moved["revision"], [op("project.set-tempo", milliBpm=140000)])
            assert cancelled.cancel_called
            (directory / "cancel.release").touch()
            await marker(directory, "cancel.done", app)
            assert (await status())["revision"] == moved["revision"]
            assert (await status(writer))["uncertainWrite"]
            await invoke(writer, "resolve_write", session=session, action="discard")
            # SCRIPT-001: a run that never ends, followed by the worker until the musician presses Stop Script.
            endings = []

            async def endless():
                endings.append(await invoke(writer, "run_script", session=session, base=moved["revision"], step="Endless",
                                            source="while true do end"))

            async with anyio.create_task_group() as running:
                running.start_soon(endless)
                await step(directory, "script-stop", app)
            assert endings[0]["state"] == "cancelled", endings
            assert (await status())["revision"] == moved["revision"]
            await step(directory, "replace", app)
            assert (await status(writer))["state"] == "session"
            await transaction(writer, "0", [tone_edit], error="session")
            assert (await status())["state"] == "session"

            replacement = (await invoke(reader, "connect", endpoint=endpoint))["session"]
            assert replacement != session
            await step(directory, "read-again", app)
            assert (await query_for(reader, replacement, clip))["velocity"] == 25
            await step(directory, "revoke", app)
            assert (await status())["state"] == "revoked"
            await invoke(reader, "connect", endpoint=endpoint)
            await step(directory, "expiring", app)
            await step(directory, "expire-grant", app)
            assert (await status())["state"] == "expired"
            await invoke(reader, "connect", endpoint=endpoint)
            await step(directory, "expire-pairing", app)
            assert (await status())["state"] == "expired"
            await invoke(writer, "connect", endpoint=endpoint)
            await step(directory, "final-write", app)
            await invoke(writer, "discover_operations", session=replacement)
            (directory / "shutdown.request").touch()
            await marker(directory, "shutdown.ready", app)

            async def pending_write():
                await invoke(writer, "commit_transaction", session=replacement, base="0",
                             operations=[tone_edit], error="uncertain")

            async with anyio.create_task_group() as group:
                group.start_soon(pending_write)
                await anyio.sleep(0.2)
                (directory / "shutdown.release").touch()
            await marker(directory, "shutdown.done", app)
            assert await anyio.to_thread.run_sync(app.wait, 5) == 0
            assert endpoint not in {item["endpoint"] for item in (await invoke(reader, "list_sessions"))["endpoints"]}
    print((directory / "desktop-live.txt").read_text(encoding="utf-8-sig"))
    print("PASS: real desktops, separate MCP servers, every registry operation exercised, shared history, grants, cancellation and shutdown")
    print(f"Evidence: {directory}")


async def query_for(client, session, clip):
    return (await invoke(client, "query", session=session, kind="notes", base="0", parent=clip))["items"][0]


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--headless", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    if os.name != "nt":
        parser.error("The desktop integration needs Windows.")
    asyncio.run(run(parser.parse_args()))
