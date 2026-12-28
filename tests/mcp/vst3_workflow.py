"""Independent SDK client for the isolated production desktop and controlled VST3 binary."""
import argparse
import asyncio
import json
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, op, step as desktop_step


async def recovery(args):
    """Drive the production transport and both restart entry points through a real desktop."""
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="effect-mcp-", dir=args.reports))
    (directory / "bundle-path.txt").write_text(str(args.fixture), encoding="utf-8")
    (directory / "effect-path.txt").write_text(str(args.effect), encoding="utf-8")
    print(directory, flush=True)
    with desktop(args.desktop, directory, "--verify-effect-live") as (app, endpoint):
        with anyio.fail_after(45):
            while not (directory / "ready").exists():
                assert app.poll() is None, (directory / "desktop-live.txt").read_text()
                await anyio.sleep(0.02)

        async def connect(client, scopes):
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            with anyio.fail_after(20):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.02)
            return session

        async with Client(parameters(), mode="legacy", read_timeout_seconds=20) as client, \
                Client(parameters(), mode="legacy", read_timeout_seconds=20) as reader:
            session = await connect(client, ["project.read", "project.write", "audio.render", "transport.read", "transport.control"])
            assert session == await connect(reader, ["project.read"])
            baseline = await invoke(client, "session_status")
            base = baseline["revision"]
            assert baseline["dirty"] and baseline["canUndo"] and not baseline["canRedo"]

            async def tool(name, /, **kwargs):
                return await invoke(client, name, session=session, **kwargs)

            async def record(phase, instrument=False):
                with anyio.fail_after(30):
                    while True:
                        view = await invoke(client, "session_status")
                        assert view["hostingVersion"] == 1
                        for field in ("revision", "dirty", "canUndo", "canRedo"):
                            assert view[field] == baseline[field], view
                        for row in view["hosting"]:
                            if (row["slotId"] == "0") == instrument and row["state"] == phase:
                                assert row["mode"] == "isolated"
                                return row
                        await anyio.sleep(0.02)

            async def audible():
                with anyio.fail_after(12):
                    while True:
                        meters = await tool("query", kind="meters_live", base=base)
                        if abs(meters["master"]["leftPeakLinear"] - 0.125) < 0.00001:
                            return
                        await anyio.sleep(0.02)

            def address(row):
                if row["slotId"] == "0":
                    return dict(action="restart-instrument", channel=row["channelId"],
                                type=row["type"], generation=row["generation"])
                return dict(action="restart-effect", channel=row["channelId"], slot=row["slotId"],
                            type=row["type"], generation=row["generation"])

            current = await record("running")
            assert current["faults"] == "0" and not current["restartable"]
            await tool("transport_control", **address(current), error="conflict")
            await tool("transport_control", action="play")
            await audible()
            # ADR-103: the effect is made slow on purpose, 0.5 ms in each block of 5.3 ms. The instrument is not.
            with anyio.fail_after(20):
                while True:
                    loads = {row["slotId"]: row for row in (await tool("query", kind="meters_live", base=base))["loads"]}
                    if len(loads) == 2 and loads[current["slotId"]]["loadPercent"] > loads["0"]["loadPercent"]:
                        break
                    await anyio.sleep(0.1)
            assert loads[current["slotId"]]["loadPercent"] >= 9, loads
            assert all(row["worstLoadPercent"] >= row["loadPercent"] for row in loads.values()), loads
            measured = await record("running")
            assert measured["loadPercent"] > 0 and measured["worstLoadPercent"] >= measured["loadPercent"], measured
            print("Device loads", loads, flush=True)
            await desktop_step(directory, "editor-hang", app)
            stuck = (await invoke(reader, "session_status"))["editors"][0]
            assert stuck["state"] == "not responding" and stuck["pending"]
            assert stuck["slotId"] == current["slotId"] and stuck["channelId"] == current["channelId"]
            timings = {}
            for method, fields in [
                ("commit_transaction", dict(operations=[op("inserts.remove", channel=current["channelId"],
                                                          slot=current["slotId"])])),
                ("undo", {}),
            ]:
                start = anyio.current_time()
                refused = (await tool(method, base=base, error="conflict", **fields))["error"]
                window, = refused["details"]["editors"]  # #245: every refusal names the window that is in the way.
                assert (window["channelId"], window["slotId"]) == (current["channelId"], current["slotId"]), refused
                assert window["name"] in refused["message"] and window["channelName"] in refused["message"], refused
                timings[method] = round(1000 * (anyio.current_time() - start), 2)
                assert timings[method] < 1000, timings
            # #245: a render reads the committed project, so a window that does not answer cannot hold it back.
            start = anyio.current_time()
            free = await tool("render_audio", base=base, profile="production-stereo")
            timings["render_audio"] = round(1000 * (anyio.current_time() - start), 2)
            assert timings["render_audio"] < 1000 and free["pendingEditors"][0]["state"] == "not responding", (timings, free)
            with anyio.fail_after(15):
                while (await tool("audio_job", kind="render", action="status", job_id=free["jobId"]))["state"] in ("queued", "running"):
                    await anyio.sleep(0.02)
            await tool("audio_job", kind="render", action="release", job_id=free["jobId"])
            print("Hung editor API round trips (ms)", timings, flush=True)
            await desktop_step(directory, "editor-discard", app)
            reopened = (await invoke(client, "session_status"))["editors"]
            assert len(reopened) == 2 and all(e["state"] == "open" and not e["pending"] for e in reopened)
            assert (await record("running"))["generation"] == current["generation"]
            await audible()
            evidence = []
            for instrument in (False, True):
                prefix = "synth-" if instrument else ""
                current = await record("running", instrument)
                for count, (trigger, phase) in enumerate((("crash", "faulted"), ("hang", "hung")), 1):
                    before = await tool("transport_status")
                    await desktop_step(directory, prefix + trigger, app)
                    failed = await record(phase, instrument)
                    assert failed["restartable"] and failed["generation"] == current["generation"], failed
                    assert int(failed["faults"]) == count and int(failed["underruns"]) == int(current["underruns"]) + 1, failed
                    assert 0 < len(failed["reason"]) <= 64
                    for kind in ("plugins", "resources", "routing"):
                        page = await tool("query", kind=kind, base=base)
                        assert page["hostingVersion"] == 1 and failed in page["hosting"], page["hosting"]
                        assert page["editorVersion"] == 1 and page["editors"] == reopened
                        assert any((h["slotId"] == "0") != instrument and h["mode"] == "isolated"
                                       and h["state"] == "running" for h in page["hosting"])
                    during = await tool("transport_status")
                    assert during["state"] == "playing" and during["positionTicks"] > before["positionTicks"]
                    args_for_restart = address(failed)
                    await invoke(reader, "transport_control", session=session, **args_for_restart, error="permission")
                    await tool("transport_control", **(args_for_restart | {"type": "another.effect"}), error="conflict")
                    await tool("transport_control", **(args_for_restart | {"generation": "999999"}), error="conflict")
                    if trigger == "crash":
                        await desktop_step(directory, prefix + "inspect", app)
                        accepted = await tool("transport_control", **args_for_restart)
                        assert accepted["accepted"] and accepted["revision"] == base
                        assert any(h["state"] == "restarting" for h in accepted["hosting"])
                    else:
                        await desktop_step(directory, prefix + "restart-ui", app)
                    current = await record("running", instrument)
                    assert current["generation"] != failed["generation"] and current["faults"] == failed["faults"]
                    await tool("transport_control", **args_for_restart, error="conflict")
                    await audible()
                    evidence.append(dict(before=before, failure=failed, during=during, recovery=current))
            await desktop_step(directory, "recovered", app)
            assert not (await invoke(client, "session_status"))["editors"]
            (directory / "recovery.json").write_text(json.dumps(evidence, indent=2))
            await desktop_step(directory, "finish", app)
        assert app.wait(timeout=20) == 0
    print((directory / "desktop-live.txt").read_text())


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="vst3-mcp-", dir=args.reports))
    (directory / "bundle-path.txt").write_text(str(args.fixture), encoding="utf-8")
    print(directory, flush=True)
    with desktop(args.desktop, directory, "--verify-vst3-live") as (app, endpoint):
        with anyio.fail_after(45):
            while not (directory / "ready").exists():
                assert app.poll() is None, (directory / "desktop-live.txt").read_text()
                await anyio.sleep(0.02)
        async with Client(parameters(), mode="legacy", read_timeout_seconds=8) as client:
            scopes = ["project.read", "project.write", "transport.read", "transport.control",
                      "audio.render", "audio.analyze", "presets.manage"]
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            with anyio.fail_after(5):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.01)

            async def tool(name, /, **kwargs):
                return await invoke(client, name, session=session, **kwargs)

            async def step(name):
                (directory / f"{name}.request").touch()
                try:
                    with anyio.fail_after(60 if name == "stress" else 30):
                        while not (directory / f"{name}.done").is_file():
                            assert app.poll() is None, f"Desktop exited during {name}"
                            await anyio.sleep(0.01)
                except (AssertionError, TimeoutError):
                    report = directory / "desktop-live.txt"
                    if report.is_file():
                        print(report.read_text(), flush=True)
                    raise

            async def completed(kind, job):
                with anyio.fail_after(25):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(render):
                await completed("render", render["jobId"])
                analysis = await tool("analyze_audio", render_id=render["jobId"], waveform_bins=8)
                return (await completed("analysis", analysis["jobId"]))["channelMeasurements"]

            schema = await tool("discover_operations", devices=True, patterns=True, detail="full")
            size = len(json.dumps(schema, separators=(",", ":"), ensure_ascii=False).encode())
            print(f"Discovery compact JSON {size} bytes", flush=True)
            assert size < 2 * 1024 * 1024
            instrument = next(i for i in schema["instrumentTypes"] if i["name"] == "KJ ABI Instrument")
            assert len(instrument["parameters"]) == 2048
            assert any(p["label"] == "Macro 2044" for p in instrument["parameters"])
            level = next(p["id"] for p in instrument["parameters"] if p["label"] == "Level")
            created = await tool("commit_transaction", base="0", operations=[op("tracks.add", name="VST3 track")])
            track = created["created"][0]
            # #150: one device's parameters, in pages and by name.
            described, offset = [], 0
            while offset is not None:
                page = await tool("query", kind="device_type", base="1", type=instrument["id"], offset=offset)
                assert page["device"]["role"] == "instrument" and page["total"] == 2048, page["total"]
                described += page["device"]["parameters"]
                offset = page["nextOffset"]
            assert [p["id"] for p in described] == [p["id"] for p in instrument["parameters"]]
            page = await tool("query", kind="device_type", base="1", type=instrument["id"], filter="macro 2044")
            assert [p["label"] for p in page["device"]["parameters"]] == ["Macro 2044"]
            assigned = await tool("commit_transaction", base=created["revision"], operations=[
                op("devices.assign-instrument", track=track, type=instrument["id"]),
                op("devices.set-parameter", track=track, parameter=level, value="f:0.2"),
            ])
            # ADR-078: current values in the plug-in's words, and the argument behind a text.
            values = await tool("query", kind="device_values", base=assigned["revision"], channel=track, filter="level")
            assert values["state"] == "ready" and values["total"] == 1, values
            shown = values["items"][0]
            assert shown["source"] == "explicit" and abs(shown["value"] - 0.2) < 0.001 and abs(float(shown["text"]) - 0.2) < 0.001, shown
            page = await tool("query", kind="device_values", base=assigned["revision"], channel=track)
            assert page["total"] == 2048 and page["nextOffset"] == 128, page["total"]
            assert {row["source"] for row in page["items"]} == {"explicit", "preset"}
            wanted = dict(kind="device_value_for_text", base=assigned["revision"], channel=track, parameter=level)
            found = await tool("query", text="0.4", **wanted)
            assert abs(found["value"] - 0.4) < 0.001 and found["argument"].startswith("f:0."), found
            await tool("query", text="7 dB", error="invalid", **wanted)
            # ADR-079: a preset holds the whole plug-in state and applies as one undoable edit.
            async def level_now(revision):
                return (await tool("query", kind="device_values", base=revision, channel=track, filter="level"))["items"][0]["value"]

            quiet = await tool("presets_save", base=assigned["revision"], channel=track, slot="0", name="Quiet")
            assert quiet["deviceType"] == instrument["id"] and quiet["deviceLoaded"] and not quiet["otherBuild"], quiet
            assert quiet["opaqueBytes"] > 64, quiet
            await tool("presets_save", base=assigned["revision"], channel=track, slot="0", name="Quiet", error="conflict")
            louder = await tool("commit_transaction", base=assigned["revision"], operations=[
                op("devices.set-parameter", track=track, parameter=level, value="f:0.6")])
            recall = [op("devices.apply-preset", track=track, preset=quiet["id"])]
            await tool("preview_transaction", base=louder["revision"], operations=recall)
            recalled = await tool("commit_transaction", base=louder["revision"], operations=recall)
            assert abs(await level_now(recalled["revision"]) - 0.2) < 0.001
            back = await tool("undo", base=recalled["revision"])
            assert abs(await level_now(back["revision"]) - 0.6) < 0.001
            # ADR-080: the file that other hosts read, out of the library and back.
            async def followed(tool_name, /, **kwargs):
                reply = await client.call_tool("kj_" + tool_name, {"session": session, **kwargs})
                with anyio.fail_after(30):
                    while not reply.is_error and reply.structured_content["state"] == "running":
                        await anyio.sleep(0.05)
                        reply = await client.call_tool("kj_files_status", {
                            "session": session, "request_id": reply.structured_content["requestId"]})
                return reply.structured_content

            written = await followed("presets_export", preset=quiet["id"], name="Quiet")
            assert written.get("state") == "completed", written
            file = Path(written["path"])
            content = file.read_bytes()
            # ADR-094: this project was never saved, so its first file makes a folder of its own.
            assert file.parent.parent.samefile(directory) and file.name == "Quiet.vstpreset" and content[:4] == b"VST3", written
            await tool("presets_export", preset=quiet["id"], name="Refused", error="export_denied")
            assert not list(directory.rglob("Refused.vstpreset"))
            taken = await followed("presets_export", preset=quiet["id"], name="Quiet")
            assert taken["fileName"] == "Quiet 2.vstpreset", taken
            result = await followed("presets_import", type=instrument["id"], path=str(file), name="From a file")
            assert result.get("state") == "completed", result
            imported = result["preset"]
            assert imported["deviceType"] == instrument["id"] and imported["parameters"] == 0 and not imported["otherBuild"], imported
            loaded = await tool("commit_transaction", base=back["revision"], operations=[
                op("devices.apply-preset", track=track, preset=imported["id"])])
            assert abs(await level_now(loaded["revision"]) - 0.2) < 0.001
            back = await tool("undo", base=loaded["revision"])
            assert abs(await level_now(back["revision"]) - 0.6) < 0.001
            for name, data, error in (("class", content[:8] + b"0" * 32 + content[40:], "format"), ("empty", b"", "format"),
                                      ("cut", content[:-8], "format"), ("large", content + bytes(256 * 1024), "limit")):
                broken = file.with_name(f"{name}.vstpreset")
                broken.write_bytes(data)
                refused = await followed("presets_import", type=instrument["id"], path=str(broken), name=name)
                assert refused.get("error", {}).get("code") == error, (name, refused)
            await tool("presets_import", type=instrument["id"], path=str(directory / "bundle-path.txt"), name="Text", error="format")
            assert (await client.call_tool("kj_session_status", {"refresh": True})).structured_content["revision"] == back["revision"]
            assert len((await tool("query", kind="presets", base=back["revision"]))["items"]) == 2
            await tool("presets_remove", preset=imported["id"])
            again = await tool("redo", base=back["revision"])
            assert abs(await level_now(again["revision"]) - 0.2) < 0.001
            # The file holds its values inside the plug-in state. The library preset still has the explicit one.
            again = await tool("commit_transaction", base=again["revision"], operations=recall)
            assert abs(await level_now(again["revision"]) - 0.2) < 0.001
            renamed = await tool("presets_rename", preset=quiet["id"], name="Quieter")
            listed = await tool("query", kind="presets", base=again["revision"], type=instrument["id"])
            assert [(p["id"], p["name"]) for p in listed["items"]] == [(renamed["id"], "Quieter")], listed
            await tool("presets_remove", preset=quiet["id"])
            await tool("commit_transaction", base=again["revision"], operations=recall, error="missing")
            assert not (await tool("query", kind="presets", base=again["revision"]))["items"]
            assigned = again
            macros = [p["id"] for p in instrument["parameters"] if p["label"].startswith("Macro ")]
            for offset in range(0, 511, 64):
                assigned = await tool("commit_transaction", base=assigned["revision"], operations=[
                    op("devices.set-parameter", track=track, parameter=key, value="f:0.1")
                    for key in macros[offset:min(offset + 64, 511)]])
            await tool("commit_transaction", base=assigned["revision"], error="limit", operations=[
                op("devices.set-parameter", track=track, parameter=macros[511], value="f:0.1")])
            full = await tool("query", kind="devices", base=assigned["revision"])
            assert len(full["items"][0]["instrument"]["parameters"]) == 512
            await step("editor")
            view = await invoke(client, "session_status")
            assert view["editorVersion"] == 1
            assert view["editors"] == [dict(channelId=track, slotId="0", type=instrument["id"],
                                            state="open", pending=False, reason="")]
            native = await tool("commit_transaction", base=assigned["revision"], operations=[
                op("tracks.add", name="Native track"),
                op("patterns.add", name="Shared phrase", length=15360),
            ])
            native_track, pattern = native["created"]
            lanes = await tool("commit_transaction", base=native["revision"], operations=[
                op("pattern-lanes.add", pattern=pattern, track=track, name="VST3 lane", source="0"),
                op("pattern-lanes.add", pattern=pattern, track=native_track, name="Native lane", source="0"),
                op("pattern-placements.add", pattern=pattern, start=0),
                op("tracks.set-mute", track=native_track, mute=1),
            ])
            lane_items = (await tool("query", kind="pattern_lanes", base=lanes["revision"], parent=pattern))["items"]
            edited = await tool("commit_transaction", base=lanes["revision"], operations=[
                op("sources.add-note", source=row["sourceId"], start=start, duration=duration, pitch=60, velocity=100)
                for row in lane_items for start, duration in ((0, 120), (240, 15120))
            ])
            base = edited["revision"]
            await step("rack")
            active = None
            if (directory / "audio-device-blocked").is_file():
                print("BLOCKED: hosted audio-device audition and playback; continuing editor and MCP rendering.",
                      flush=True)
            else:
                preview = await tool("transport_control", action="loop-pattern", pattern_id=pattern)
                assert preview["accepted"], preview
                await tool("transport_control", action="stop")
                await tool("transport_control", action="play")
                with anyio.fail_after(25):
                    while True:
                        active = await tool("transport_status")
                        if active["positionTicks"] > 0 and active["state"] == "playing":
                            break
                        await anyio.sleep(0.01)
                assert active["activeRevision"] == base
            operations = [op("devices.set-parameter", track=track, parameter=level, value="f:0.4")]
            await tool("preview_transaction", base=base, operations=operations)
            candidate = await tool("render_audio", base=base, profile="production-stereo", operations=operations)
            measured = await measure(candidate)
            committed = await tool("render_audio", base=base, profile="production-stereo")
            original = await measure(committed)
            for channels, target in ((measured, 0.4), (original, 0.2)):
                assert abs(channels[0]["measurements"]["peakLinear"] - target) < 0.001, channels
                assert abs(channels[1]["measurements"]["peakLinear"] - target / 2) < 0.001, channels
            await step("check-editor")
            after = await tool("query", kind="devices", base=base)
            assert after["items"][0]["instrument"]["parameters"][level] == 0.2
            await step("gesture")
            automatic = (await invoke(client, "session_status"))["revision"]
            assert int(automatic) == int(base) + 1
            gesture = await measure(await tool("render_audio", base=automatic, profile="production-stereo"))
            assert abs(gesture[0]["measurements"]["peakLinear"] - 0.9) < 0.001
            rollback = await tool("undo", base=automatic)
            replay = await tool("redo", base=rollback["revision"])
            base = (await tool("undo", base=replay["revision"]))["revision"]
            changed = await tool("commit_transaction", base=base, operations=operations)
            undone = await tool("undo", base=changed["revision"])
            assert (await tool("query", kind="devices", base=undone["revision"]))["items"] == after["items"]
            await step("pending-editor")
            # #245: a render reads the committed project and reports the window. An edit of the same instrument is refused.
            unapplied = await tool("render_audio", base=undone["revision"], profile="production-stereo")
            window, = unapplied["pendingEditors"]
            assert window["channelId"] == track and window["slotId"] == "0" and window["name"] and window["channelName"], unapplied
            heard = await measure(unapplied)
            assert abs(heard[0]["measurements"]["peakLinear"] - 0.2) < 0.001, heard
            refused = (await tool("commit_transaction", base=undone["revision"], operations=operations, error="conflict"))["error"]
            assert refused["details"]["editors"] == [window] and window["name"] in refused["message"], refused
            unrelated = await tool("commit_transaction", base=undone["revision"], operations=[
                op("tracks.set-pan", track=native_track, pan=250)])
            pending = await tool("transport_status")
            assert pending["editorPending"]
            editor = (await invoke(client, "session_status"))["editors"][0]
            assert editor["channelId"] == track and editor["pending"] and editor["reason"]
            if active:
                assert pending["parameterPreview"] and pending["activeRevision"] == "0", pending
            await step("save")
            saved_revision = (await invoke(client, "session_status"))["revision"]
            assert int(saved_revision) == int(unrelated["revision"]) + 1
            saved_device = (await tool("query", kind="devices", base=saved_revision))["items"][0]["instrument"]
            assert not saved_device["parameters"], saved_device
            preset = (await tool("query", kind="device_values", base=saved_revision, channel=track, filter="level"))["items"][0]
            assert preset["source"] == "preset" and abs(preset["value"] - 0.75) < 0.001, preset
            saved = await measure(await tool("render_audio", base=saved_revision, profile="production-stereo"))
            assert abs(saved[0]["measurements"]["peakLinear"] - 0.75) < 0.001, saved
            (directory / "results.json").write_text(json.dumps(
                dict(gesture=gesture, saved=saved, candidate=measured, committed=original, transport=active, undo=undone), indent=2))
            await step("stress")
            await step("lifecycle")
            await step("finish")
        assert app.wait(timeout=10) == 0
    print((directory / "desktop-live.txt").read_text())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--fixture", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--effect", type=lambda p: Path(p).resolve())
    parser.add_argument("--recovery-only", action="store_true")
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    options = parser.parse_args()
    if options.effect:
        asyncio.run(recovery(options))
    if not options.recovery_only:
        asyncio.run(run(options))
