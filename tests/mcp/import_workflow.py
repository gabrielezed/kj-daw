"""Verify scoped local audio import, confirmation deny/timeout/allow, Sampler playback and history through MCP."""

import argparse
import asyncio
import hashlib
import json
import math
import os
import re
import struct
import subprocess
import tempfile
import wave
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, marker, op, step


async def call(client, tool_name, /, *, error=None, **args):
    reply = await client.call_tool("kj_" + tool_name, args)
    body = reply.structured_content
    if error:
        assert reply.is_error and body["error"]["code"] == error, (tool_name, body)
    else:
        assert not reply.is_error, (tool_name, body)
    return body


def write_tone_wav(path: Path, rate: int = 48000, frames: int = 12000, freq: float = 440.0, channels: int = 1) -> None:
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(channels)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        samples = [int(20000 * math.sin(2.0 * math.pi * freq * i / rate)) for i in range(frames) for _ in range(channels)]
        wav.writeframes(struct.pack(f"<{len(samples)}h", *samples))


async def wait_audio_job(tool, kind, job_id):
    with anyio.fail_after(15):
        while True:
            status = await tool("audio_job", kind=kind, action="status", job_id=job_id)
            if status["state"] == "completed":
                return await tool("audio_job", kind=kind, action="result", job_id=job_id)
            assert status["state"] in ("queued", "running"), status
            await anyio.sleep(0.05)


def recipe_calls():
    """Every call of the skill's first-loop recipe, exactly as an agent reads it."""
    skill = Path(__file__).parents[2] / "services/mcp-worker/skills/kj-daw/SKILL.md"
    section = skill.read_text(encoding="utf-8").split("## From an empty project to the first loop", 1)[1].split("\n## ", 1)[0]
    return [json.loads(block) for block in re.findall(r"```json\n(.*?)```", section, re.DOTALL)]


def fill(value, known):
    if isinstance(value, dict):
        return {key: fill(item, known) for key, item in value.items()}
    if isinstance(value, list):
        return [fill(item, known) for item in value]
    return known[value[1:]] if isinstance(value, str) and value.startswith("$") else value


async def first_loop(client, tool, session, base, asset):
    """#75: run the published recipe unchanged from an imported asset to a committed loop."""
    imported, add_track, add_sampler, candidate, measure, commit = recipe_calls()
    assert imported["tool"] == "kj_assets_import"
    assert set(imported["arguments"]) == {"session", "base", "path", "name"}
    known = {"session": session, "base": base, "asset": asset}

    async def send(entry):
        return await call(client, entry["tool"].removeprefix("kj_"), **fill(entry["arguments"], known))

    for entry, name in ((add_track, "track"), (add_sampler, "clip")):
        reply = await send(entry)
        known[name], known["base"] = reply["created"][0], reply["revision"]
    known["render"] = (await send(candidate))["jobId"]
    await wait_audio_job(tool, "render", known["render"])
    assert (await tool("query", kind="notes", base=known["base"], parent=known["clip"]))["total"] == 0
    analysis = (await send(measure))["jobId"]
    whole = (await wait_audio_job(tool, "analysis", analysis))["listening"]["whole"]
    assert whole["loudness.integratedLufs"] is not None, whole
    known["base"] = (await send(commit))["revision"]
    assert (await tool("query", kind="notes", base=known["base"], parent=known["clip"]))["total"] == 5
    await tool("audio_job", kind="analysis", action="release", job_id=analysis)
    await tool("audio_job", kind="render", action="release", job_id=known["render"])
    # The shared step name undoes the whole loop at once.
    undone = (await tool("undo", base=known["base"]))["revision"]
    assert (await tool("query", kind="tracks", base=undone))["total"] == 0


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="mcp-import-", dir=args.reports))
    tone_wav = directory / "tone.wav"
    write_tone_wav(tone_wav)
    not_audio = directory / "notes.txt"
    not_audio.write_text("not an audio file\n", encoding="utf-8")
    subdir = directory / "folder"
    subdir.mkdir()
    oversized = directory / "oversized.wav"
    oversized.touch()
    if os.name == "nt":
        subprocess.run(["fsutil", "sparse", "setflag", str(oversized)], check=False, capture_output=True)
    with open(oversized, "r+b") as handle:
        handle.seek(2 * 1024 * 1024 * 1024)
        handle.write(b"\0")

    with desktop(args.desktop, directory, mode="--verify-import-live") as (app, endpoint):
        await marker(directory, "ready", app)
        async with AsyncExitStack() as stack:
            writer, importer = [
                await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=15))
                for _ in range(2)
            ]

            # Scope dependency check: assets.import requires project.write and project.read.
            await call(importer, "connect", error="invalid", endpoint=endpoint, scopes=["assets.import"])
            await call(importer, "connect", error="invalid", endpoint=endpoint, scopes=["project.read", "assets.import"])

            # Client without assets.import scope cannot import.
            w_conn = await call(writer, "connect", endpoint=endpoint, scopes=["project.read", "project.write"])
            session = w_conn["session"]
            await step(directory, "pair-no-import", app)
            w_status = await call(writer, "session_status")
            assert "assets.import" not in w_status["permissions"], w_status
            denied = await call(writer, "assets_import", error="permission", session=session,
                                base=w_status["revision"], path=str(tone_wav), name="DeniedScope")
            assert "assets.import" in denied["error"]["message"], denied
            assert denied["error"]["details"] == {"required": "assets.import",
                                                  "granted": ["project.read", "project.write"]}, denied

            # Client with explicit assets.import scope.
            i_conn = await call(importer, "connect", endpoint=endpoint,
                                scopes=["project.read", "project.write", "assets.import", "audio.render", "audio.analyze"])
            assert i_conn["session"] == session
            await step(directory, "pair-import", app)
            status = await call(importer, "session_status")
            assert "assets.import" in status["permissions"], status
            base = status["revision"]

            async def tool(tool_name, /, *, error=None, **kwargs):
                return await call(importer, tool_name, error=error, session=session, **kwargs)

            # Pre-confirmation rejections leave the project unchanged without prompting.
            await tool("assets_import", error="missing", base=base, path=str(directory / "absent.wav"), name="Missing")
            await tool("assets_import", error="format", base=base, path=str(not_audio), name="NotAudio")
            await tool("assets_import", error="limit", base=base, path=str(oversized), name="Oversized")
            await tool("assets_import", error="invalid", base=base, path=str(subdir), name="Folder")
            await tool("assets_import", error="invalid", base=base, path="https://example.invalid/tone.wav", name="Url")
            await tool("assets_import", error="invalid", base=base, path=str(directory / "*.wav"), name="Glob")
            await tool("assets_import", error="invalid", base=base, path="relative.wav", name="Relative")
            assert (await tool("query", kind="assets", base=base))["total"] == 0

            # Per-request Deny leaves project unchanged and keeps session valid.
            deny_task = asyncio.create_task(
                tool("assets_import", error="import_denied", base=base, path=str(tone_wav), name="ToneDenied")
            )
            await step(directory, "deny-import", app)
            await deny_task
            assert (await tool("query", kind="assets", base=base))["total"] == 0

            # Per-request Timeout leaves project unchanged.
            timeout_task = asyncio.create_task(
                tool("assets_import", error="timeout", base=base, path=str(tone_wav), name="ToneTimeout")
            )
            await step(directory, "timeout-import", app)
            await timeout_task
            assert (await tool("query", kind="assets", base=base))["total"] == 0

            # Per-request Allow imports the WAV and returns metadata + revision.
            allow_task = asyncio.create_task(
                tool("assets_import", base=base, path=str(tone_wav), name="Tone")
            )
            await step(directory, "allow-import", app)
            imported = await allow_task
            assert imported["assetId"] == "1" and imported["sampleRateHz"] == 48000, imported
            assert imported["channels"] == 1 and imported["frames"] == 12000, imported
            assert len(imported["digest"]) == 64 and imported["changed"] is True, imported
            rev = imported["revision"]
            assert rev != base

            # Bind to a Sampler in an empty project and render a non-silent result without GUI automation.
            added = await tool("commit_transaction", base=rev, operations=[op("tracks.add", name="Sampler Track")])
            track, rev = added["created"][0], added["revision"]
            clip_res = await tool("commit_transaction", base=rev, operations=[
                op("devices.assign-instrument", track=track, type="kj.sampler"),
                op("devices.bind-audio", track=track, binding="sample", asset=imported["assetId"]),
                op("clips.add", track=track, name="Hit", start=0, length=1920),
            ])
            clip, rev = clip_res["created"][0], clip_res["revision"]
            note_res = await tool("commit_transaction", base=rev, operations=[
                op("midi.add-note", clip=clip, start=0, duration=960, pitch=60, velocity=110),
            ])
            rev = note_res["revision"]

            render_job = await tool("render_audio", base=rev, profile="production-stereo",
                                    tick_range={"start": 0, "end": 1920})
            render_done = await wait_audio_job(tool, "render", render_job["jobId"])
            analysis_job = await tool("analyze_audio", render_id=render_job["jobId"])
            analysis_done = await wait_audio_job(tool, "analysis", analysis_job["jobId"])
            left = analysis_done["channelMeasurements"][0]["measurements"]
            assert left["silence"] is False and left["peakLinear"] > 0.05, analysis_done
            await tool("audio_job", kind="analysis", action="release", job_id=analysis_job["jobId"])
            await tool("audio_job", kind="render", action="release", job_id=render_job["jobId"])

            # Undo back past the import removes the asset; redo restores it.
            rev = (await tool("undo", base=rev))["revision"]
            rev = (await tool("undo", base=rev))["revision"]
            rev = (await tool("undo", base=rev))["revision"]
            rev = (await tool("undo", base=rev))["revision"]
            assert (await tool("query", kind="assets", base=rev))["total"] == 0
            rev = (await tool("redo", base=rev))["revision"]
            assets_after = await tool("query", kind="assets", base=rev)
            assert assets_after["total"] == 1 and assets_after["items"][0]["digest"] == imported["digest"]

            # #118: one answer covers a whole kit. A bad file or a denial imports nothing.
            kit = [{"path": str(tone_wav), "name": f"Kit {index}"} for index in range(12)]
            broken = await tool("assets_import_files", error="missing", base=rev,
                                files=[*kit, {"path": str(directory / "absent.wav"), "name": "Absent"}])
            assert broken["error"]["details"]["file"] == 12, broken
            assert broken["error"]["details"]["path"].endswith("absent.wav"), broken
            # #227: one reply names every bad file.
            several = await tool("assets_import_files", error="missing", base=rev, files=[
                {"path": str(directory / "absent.wav"), "name": "Absent"}, *kit, {"path": str(not_audio), "name": "Text"}])
            assert [(item["file"], item["code"]) for item in several["error"]["details"]["files"]] == [(0, "missing"), (13, "format")], several
            corrupt = directory / "corrupt.wav"
            # A valid container header admits the prompt; the content only fails once it is decoded.
            corrupt.write_bytes(b"RIFF" + struct.pack("<I", 56) + b"WAVE" + b"\xff" * 52)

            denied_kit = asyncio.create_task(tool("assets_import_files", error="import_denied", base=rev, files=kit))
            await step(directory, "deny-files", app)
            await denied_kit
            surround, slow = directory / "surround.wav", directory / "slow.wav"
            write_tone_wav(surround, channels=6)
            write_tone_wav(slow, rate=6000)
            bad = [*kit[:11], {"path": str(corrupt), "name": "Kit 11"}]
            bad[3], bad[7] = {"path": str(surround), "name": "Kit 3"}, {"path": str(slow), "name": "Kit 7"}
            broken_kit = asyncio.create_task(tool("assets_import_files", error="limit", base=rev, files=bad))
            await step(directory, "corrupt-files", app)
            refused = (await broken_kit)["error"]
            assert refused["details"]["file"] == 3 and refused["message"].startswith("3 of 12 files"), refused
            assert [item["file"] for item in refused["details"]["files"]] == [3, 7, 11], refused
            assert refused["details"]["files"][0]["message"] == "6 channels, at most 2", refused
            assert "6000 Hz" in refused["details"]["files"][1]["message"], refused
            assert (await tool("query", kind="assets", base=rev))["total"] == 1

            allowed_kit = asyncio.create_task(tool("assets_import_files", base=rev, files=kit))
            await step(directory, "allow-files", app)
            received = await allowed_kit
            assert [asset["name"] for asset in received["assets"]] == [item["name"] for item in kit], received
            assert received["createdAssets"] == [asset["assetId"] for asset in received["assets"]], received
            rev = received["revision"]
            assert (await tool("query", kind="assets", base=rev))["total"] == 13
            rev = (await tool("undo", base=rev))["revision"]
            assert (await tool("query", kind="assets", base=rev))["total"] == 1

            await first_loop(importer, tool, session, rev, assets_after["items"][0]["id"])

            # ADR-069: Allow All on a connection that names no permission grants them all and asks nothing more.
            assert (await call(importer, "session_status"))["confirmationRequired"] is True
            await call(writer, "disconnect")
            await call(writer, "connect", endpoint=endpoint)
            await step(directory, "allow-all-connection", app)
            trusted = await call(writer, "session_status", refresh=True)
            assert trusted["confirmationRequired"] is False, trusted
            assert {"project.write", "assets.import", "project.save", "audio.export", "history.restore",
                    "transport.control"} <= set(trusted["permissions"]), trusted
            base = trusted["revision"]
            one = await call(writer, "assets_import", session=session, base=base, path=str(tone_wav), name="Unasked")
            assert one["state"] == "completed", one
            several = await call(writer, "assets_import_files", session=session, base=one["revision"], files=kit)
            assert len(several["assets"]) == len(kit), several
            # The checks that need no musician still apply.
            await call(writer, "assets_import", error="format", session=session, base=several["revision"],
                       path=str(not_audio), name="NotAudio")
            rev = (await call(writer, "undo", session=session, base=several["revision"]))["revision"]
            rev = (await call(writer, "undo", session=session, base=rev))["revision"]
            assert (await call(writer, "query", session=session, kind="assets", base=rev))["total"] == 1

            # ADR-115: the library has its own permission. Its sounds enter a project only through a transaction.
            samples = directory / "samples" / "Drums"
            samples.mkdir(parents=True)
            write_tone_wav(samples / "Library tone.wav", freq=220.0)
            digest = hashlib.sha256((samples / "Library tone.wav").read_bytes()).hexdigest()
            take = [op("assets.add-from-library", sound=digest)]
            await call(importer, "library_list", error="permission", session=session)
            for operations in (take, [dict(take[0], **{"as": "$sound"}), op("assets.rename", asset="$sound", name="Mine")]):
                refused = await tool("commit_transaction", error="permission", base=rev, operations=operations)
                assert refused["error"]["details"]["required"] == "library.read", refused

            async def library(**filters):
                return await call(writer, "library_list", session=session, **filters)

            async def rescan():
                await call(writer, "library_rescan", session=session)
                with anyio.fail_after(15):
                    while (page := await library())["scan"]["running"]:
                        await anyio.sleep(0.02)
                return page

            page = await rescan()
            assert [(item["id"], item["name"]) for item in page["items"]] == [(digest, "Library tone")], page
            assert str(directory) not in json.dumps(page) and page["folders"][0]["name"] == "KJ Samples", page
            assert (await library(text="drums tone"))["total"] == 1 and (await library(text="snare"))["total"] == 0
            taken = await call(writer, "commit_transaction", session=session, base=rev, operations=take)
            names = [item["name"] for item in (await call(writer, "query", session=session, kind="assets", base=taken["revision"]))["items"]]
            assert names[-1] == "Library tone" and len(taken["createdAssets"]) == 1, (names, taken)
            keep = {"session": session, "base": taken["revision"], "asset_id": assets_after["items"][0]["id"], "name": "Kept tone"}
            assert (await call(writer, "library_add_asset", **keep))["added"] is True
            assert (await call(writer, "library_add_asset", **keep))["added"] is False
            assert (directory / "samples" / "Kept tone.wav").is_file() and (await rescan())["total"] == 2
            # ADR-116: a corrected tag is found by its value, and returns to the detected one.
            await call(importer, "library_set_tag", session=session, sound_id=digest, tag="root", value="45", error="permission")
            tagged = await call(writer, "library_set_tag", session=session, sound_id=digest, tag="root", value="45")
            assert tagged["tags"]["root"] == {"note": 45, "cents": 0, "confidence": None, "origin": "musician"}, tagged
            assert (await library(text="root:45"))["total"] == 1 and (await library(text="root:46"))["total"] == 0
            tagged = await call(writer, "library_set_tag", session=session, sound_id=digest, tag="class", value="bass")
            assert tagged["tags"]["class"]["value"] == "bass" and tagged["tags"]["sound"]["value"] == "tonal", tagged
            assert (await library(text="class:bass sound:tonal"))["total"] == 1 and (await library(text="class:kick"))["total"] == 0
            await call(writer, "library_set_tag", session=session, sound_id=digest, tag="class")
            await call(writer, "library_set_tag", session=session, sound_id=digest, tag="root")
            await call(writer, "library_analyze", session=session, sound_id=digest)
            with anyio.fail_after(30):
                while (sound := (await library(text="library tone"))["items"][0])["analysis"]["state"] == "waiting":
                    await anyio.sleep(0.05)
            assert sound["tags"]["root"]["note"] == 57 and sound["tags"]["kind"]["value"] == "one-shot", sound
            assert not any("library" in tool.name and "remove" in tool.name for tool in (await writer.list_tools()).tools)
            rev = (await call(writer, "undo", session=session, base=taken["revision"]))["revision"]
            assert (await call(writer, "query", session=session, kind="assets", base=rev))["total"] == 1

            # ADR-121: a preset keeps its sound. Applying it brings the sound back, or names the one that is gone.
            async def commit(base, operations, **expected):
                return await call(writer, "commit_transaction", session=session, base=base, operations=operations, **expected)

            drum = [dict(op("tracks.add", name="Drum"), **{"as": "$drum"}), op("devices.assign-instrument", track="$drum", type="kj.drum")]
            built = await commit(rev, [dict(take[0], **{"as": "$sound"}), *drum,
                                       op("devices.bind-audio", track="$drum", binding="sample", asset="$sound")])
            saved = await call(writer, "presets_save", session=session, base=built["revision"], channel=built["names"]["$drum"], slot="0", name="Tone hit")
            assert saved["keepsSound"] and saved["sounds"] == [{"binding": "sample", "sound": digest, "name": "Library tone"}], saved
            rev = (await call(writer, "undo", session=session, base=built["revision"]))["revision"]
            built = await commit(rev, drum)
            rev, recall = built["revision"], [op("devices.apply-preset", track=built["names"]["$drum"], preset=saved["id"])]
            refused = await tool("commit_transaction", error="permission", base=rev, operations=recall)
            assert refused["error"]["details"]["required"] == "library.read", refused
            listed = (await call(importer, "query", session=session, kind="presets", base=rev))["items"]
            assert [(item["keepsSound"], "sounds" in item) for item in listed] == [(True, False)], listed
            (samples / "Library tone.wav").rename(directory / "away.wav")
            await rescan()
            with anyio.fail_after(15):  # Until the playback lets go of the sound that undo took away.
                while "missingSounds" not in (gone := await call(writer, "preview_transaction", session=session, base=rev, operations=recall)):
                    await anyio.sleep(0.05)
            assert gone["missingSounds"] == ["Library tone"] and gone["createdAssets"] == [], gone
            (directory / "away.wav").rename(samples / "Library tone.wav")
            await rescan()
            back = await commit(rev, recall)
            assert len(back["createdAssets"]) == 1 and "missingSounds" not in back, back
            rev = (await call(writer, "undo", session=session, base=back["revision"]))["revision"]
            rev = (await call(writer, "undo", session=session, base=rev))["revision"]
            assert (await call(writer, "query", session=session, kind="assets", base=rev))["total"] == 1

            # Save and reopen preserves and verifies the imported asset.
            await step(directory, "save-reopen", app)
            await step(directory, "done", app)

    (args.reports / "import-summary.json").write_text(json.dumps({"ok": True}), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=Path, required=True)
    parser.add_argument("--reports", type=Path, required=True)
    asyncio.run(run(parser.parse_args()))


if __name__ == "__main__":
    main()
