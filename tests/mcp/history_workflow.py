"""Exercise musical history via independent SDK clients and an isolated, musician-authorized desktop."""
import argparse
import asyncio
import json
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step

ORDINARY = ["project.read", "project.write"]
FULL = ORDINARY + ["history.read", "history.checkpoint", "history.manage", "history.restore",
                   "audio.render", "audio.analyze"]


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="versions-", dir=args.reports))
    print(folder, flush=True)
    with desktop(args.desktop, folder, "--verify-history-live") as (app, endpoint):
        await marker(folder, "ready", app)

        async def pair(client, stage, scopes=FULL):
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            await step(folder, stage, app)
            status = await invoke(client, "session_status")
            assert status["state"] == "authorized" and status["session"] == session, status
            return session

        async with Client(parameters(), mode="legacy") as client, Client(parameters(), mode="legacy") as peer:
            session = await pair(client, "ordinary", ORDINARY)
            base = "0"

            async def tool(name, **args):
                return await invoke(client, name, session=session, **args)

            async def context(**args):
                return await tool("history", action="context", base=base, **args)

            async def history(action, *, error=None, token=None, **fields):
                token = token or (await context())["token"]
                return await tool("history", action=action, fields=fields, base=base, token=token, error=error)

            async def query(kind, checkpoint=None, **args):
                return (await tool("query", kind=kind, base=base, checkpoint=checkpoint, **args))["items"]

            async def measure(checkpoint=None, operations=None):
                async def done(kind, job):
                    with anyio.fail_after(10):
                        while True:
                            result = await tool("audio_job", kind=kind, action="result", job_id=job)
                            if result["state"] not in ("queued", "running"):
                                assert result["state"] == "completed", result
                                return result
                            await anyio.sleep(0.02)

                render = (await tool("render_audio", base=base, checkpoint=checkpoint, operations=operations,
                                     profile="production-stereo", tick_range={"start": 0, "end": 3840}))["jobId"]
                source = (await done("render", render))["render"]["source"]
                assert source.get("checkpoint") == checkpoint and source["baseRevision"] == base
                assert source["kind"] == ("transaction-candidate" if operations else
                                          "checkpoint" if checkpoint else "revision"), source
                analysis = (await tool("analyze_audio", render_id=render, waveform_bins=32))["jobId"]
                result = await done("analysis", analysis)
                await tool("audio_job", kind="analysis", action="release", job_id=analysis)
                await tool("audio_job", kind="render", action="release", job_id=render)
                return result["channelMeasurements"]

            await context(error="permission")
            await tool("history", action="checkpoint", base=base, token="0"*64, fields={"name": "Denied"},
                       error="permission")
            await invoke(client, "disconnect")
            session = await pair(client, "historian")
            assert all(row["granted"] for row in (await tool("history"))["operations"])
            await context(error="writer_required")
            await step(folder, "save", app)
            assert session == await pair(peer, "peer", ORDINARY + ["history.read", "history.manage"])
            track = (await query("resources"))[0]
            clip = (await query("ordinary_clips", parent=track["id"]))[0]
            notes = await query("notes", parent=clip["id"])
            original = await measure()
            assert notes and original[0]["measurements"]["peakLinear"] > 0
            first = (await history("checkpoint", name="Original"))["checkpoint"]
            before = await context()
            assert before["head"] == first and before["activeVariant"] == "Main"
            await history("create", name="Trial")
            await invoke(peer, "history", session=session, base=base, action="rename", token=before["token"],
                         fields={"name": "Main", "to": "Stale"}, error="conflict")
            await invoke(peer, "history", session=session, base=base, action="select", token=(await context())["token"],
                         fields={"name": "Main"}, error="permission")
            await history("rename", name="Trial", to="Pulse")
            edits = [
                op("midi.add-note", clip=clip["id"], start=720, duration=120, pitch=62, velocity=116),
                op("devices.set-parameter", track=track["id"], parameter="tune", value="i:7"),
                op("automation.set", channel=track["id"], slot="0", parameter="pan",
                   points=[{"tick": 0, "value": -800, "curve": 40}, {"tick": 1920, "value": 700}]),
                op("tracks.set-gain", track=track["id"], gain=-640),
            ]
            candidate = await measure(first, edits)
            assert candidate != original
            base = (await tool("commit_transaction", base=base, operations=edits))["revision"]
            await invoke(peer, "history", session=session, base="0", action="context", error="conflict")
            assert await measure() == candidate and await measure(first) == original
            assert await query("notes", first, parent=clip["id"]) == notes
            assert len(await query("notes", parent=clip["id"])) == len(notes) + 1
            assert (await query("automation"))[0]["points"][1]["value"] == 700
            assert (await query("automation"))[0]["points"][0]["curve"] == 40
            # #98: the optional channel narrows the page, also at a checkpoint; unknown channels are missing.
            lanes = await query("automation", channel=track["id"])
            assert [(lane["channelId"], lane["parameter"]) for lane in lanes] == [(track["id"], "pan")]
            assert await query("automation", channel="0") == []
            assert await query("automation", first, channel=track["id"]) == []
            await tool("query", kind="automation", base=base, channel="999999", error="missing")
            edited = (await query("resources"))[0]
            assert edited["instrument"]["parameters"]["tune"] == 7 and edited["mixer"]["gain"] == -640
            await step(folder, "pending", app)
            await history("checkpoint", name="Pending", error="busy")
            await step(folder, "settled", app)
            unchanged = await context()
            # Faults are injected by the fixture owner. No filesystem path crosses MCP.
            stage = folder / "saved.kj.kj-history" / "record.tmp"
            stage.mkdir()
            try:
                await history("checkpoint", name="Failed", error="io")
            finally:
                stage.rmdir()
            assert await context() == unchanged
            second = (await history("checkpoint", name="Pulse mix"))["checkpoint"]
            info = await history("inspect", checkpoint=second)
            assert info["parents"] == [first] and info["snapshot"] == unchanged["workingSnapshot"]
            # HISTORY-002 (ADR-041): the semantic diff names the committed edits.
            diff = await history("compare", checkpoint=first, against=second)
            kinds = {change["entity"]: change for change in diff["changes"]}
            track_key = f"track:{track['id']}"
            assert diff["summary"]["note"]["added"] == 1 and diff["from"] == first and diff["against"] == second
            assert kinds[track_key]["fields"]["gain"]["after"] == -640, kinds[track_key]
            assert kinds[track_key]["fields"]["instrument.parameter.tune"]["after"] == 7
            assert kinds[f"{track_key}/automation:0:pan"]["fields"]["at.1920"]["after"] == 700
            assert (await history("compare", checkpoint=second, against="working"))["changeCount"] == 0
            await history("compare", checkpoint=first, against="0" * 64, error="missing")
            # HISTORY-002 (ADR-042): bringing the first checkpoint back into the working music is a plan, not a write.
            plan = await history("combine", checkpoint=second, theirs=first, take=[])
            names = {operation["name"] for operation in plan["operations"]}
            assert plan["conflicts"] == [] and plan["unsupported"] == [], plan
            assert {"midi.remove-note", "tracks.set-gain", "devices.set-parameter", "automation.set"} <= names, plan
            assert len(plan["batches"]) == 1 and plan["batches"][0].startswith("KJ-EDIT 1\n")
            assert (await context())["workingSnapshot"] == unchanged["workingSnapshot"]
            await history("combine", checkpoint=second, theirs=first, take=["bad key"], error="arguments")
            # #187: a key that matches no conflict is reported and changes nothing.
            assert plan["unusedTake"] == [], plan
            unused = await history("combine", checkpoint=second, theirs=first, take=["track:999999"])
            assert unused["unusedTake"] == ["track:999999"] and unused["operations"] == plan["operations"], unused
            assert (await history("checkpoints", offset=0, limit=1))["nextOffset"] == 1
            assert (await history("checkpoints", offset=2, limit=1))["nextOffset"] is None
            # VARIANT-003: KJ kept the music of the save by itself. The named one holds the same music.
            rows = (await history("checkpoints", offset=0, limit=8))["items"]
            assert [(row["name"], row["kept"], row["thinned"]) for row in rows] == [
                ("Saved", "save", False), ("Original", None, False), ("Pulse mix", None, False)], rows
            assert rows[0]["snapshot"] == rows[1]["snapshot"] and rows[1]["author"] == "KJ MCP adapter", rows
            asset = folder / "saved.kj.kj-assets" / (await query("assets"))[0]["digest"]
            hidden = asset.with_suffix(".missing")
            asset.rename(hidden)
            try:
                await history("select", name="Main", error="missing")
            finally:
                hidden.rename(asset)
            assert (await context())["head"] == second
            # ADR-120: the switch is one undo step in the same session, for every client.
            stale = base
            base = (await history("select", name="Main"))["revision"]
            assert int(base) > int(stale)
            await step(folder, "returned", app)
            assert (await context())["activeVariant"] == "Main"
            await invoke(peer, "history", session=session, base=stale, action="context", error="conflict")
            assert (await invoke(peer, "history", session=session, base=base, action="context"))["head"] == first
            assert await measure() == original and (await query("resources"))[0] == track
            again = await history("select", name="Main")
            assert not again["changed"] and again["revision"] == base, again
            await invoke(peer, "undo", session=session, base=base, error="permission")
            base = (await tool("undo", base=base))["revision"]
            assert (await context())["activeVariant"] == "Pulse" and await measure() == candidate
            base = (await tool("redo", base=base))["revision"]
            assert (await context())["activeVariant"] == "Main" and await measure() == original
            await step(folder, "reopen", app)
            await context(error="session")
            session = await pair(client, "reopened")
            base = "0"
            variants = (await history("variants", offset=0, limit=2))["items"]
            assert {row["name"]: row["head"] for row in variants} == {"Main": first, "Pulse": second}
            await history("remove", name="Main", error="conflict")
            await history("remove", name="Pulse")
            assert await history("inspect", checkpoint=second) == info
            assert await measure(second) == candidate and await measure() == original
            base = (await history("open", checkpoint=second))["revision"]
            await step(folder, "opened", app)
            assert (await context())["openedFrom"] == second and await measure() == candidate
            # A switch keeps the working music first, so nothing is lost without a name.
            base = (await tool("commit_transaction", base=base, operations=[
                op("tracks.set-gain", track=track["id"], gain=-120)]))["revision"]
            edited = (await context())["workingSnapshot"]
            base = (await history("select", name="Main"))["revision"]
            last = (await history("checkpoints", offset=3, limit=8))["items"][-1]
            assert (last["name"], last["kept"], last["parents"]) == ("Before switching to Main", "switch", [second]), last
            assert last["snapshot"] == edited and (await context())["head"] == first
            await step(folder, "finish", app)
            assert app.wait(timeout=5) == 0
            (folder / "measurements.json").write_text(json.dumps({
                "variants": variants, "experiment": info, "original": original, "candidate": candidate,
            }, indent=2), encoding="utf-8")
    print("PASS: authorized musical variants, checkpoint renders, stale writes, preservation and reopen")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
