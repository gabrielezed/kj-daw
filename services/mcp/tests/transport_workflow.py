"""Verify runtime control across real IPC and SDK stdio processes."""

import argparse
import asyncio
import sys
import tempfile
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from kj_mcp.client import LiveClient
from kj_mcp.wire import LiveError, decode_result, request_frame


async def direct(client, name, *, error=None, **args):
    session = args.get("session")
    try:
        if name == "connect":
            result = await client.connect(args["endpoint"], args.get("scopes"))
        elif name == "session_status":
            result = await client.status()
        elif name == "transport_control":
            result = await client.transport_control(session, args["action"], args.get("position_ticks"))
        elif name == "query":
            result = await client.query(session, args["kind"], args["base"], args.get("parent"), 0, 128)
        elif name == "commit_transaction":
            result = await client.transaction(session, args["base"], args["operations"], commit=True)
        else:
            result = await client.runtime(session, name.replace("_", "."))
    except LiveError as exc:
        if exc.code != error:
            raise
        return {"error": {"code": exc.code}}
    assert error is None, (name, result)
    return result


async def verify(exe, reports, mcp):
    directory = Path(tempfile.mkdtemp(prefix="mcp-" if mcp else "ipc-", dir=reports))
    with desktop(exe, directory, "--verify-transport") as (app, endpoint):
        await marker(directory, "ready", app)
        async with AsyncExitStack() as stack:
            if mcp:
                clients = [await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=6))
                           for _ in range(3)]
                call = invoke
            else:
                clients = [LiveClient() for _ in range(3)]
                call = direct
            legacy, observer, operator = clients

            async def desktop_step(name):
                await step(directory, "transport-" + name, app)

            async def connect(client, name, scopes=None):
                fields = {"scopes": scopes} if scopes else {}
                result = await call(client, "connect", endpoint=endpoint, **fields)
                assert (await call(client, "session_status"))["state"] == "pending"
                await desktop_step(name)
                return result["session"]

            session = await connect(legacy, "legacy")
            for name in ("transport_status", "device_status"):
                await call(legacy, name, session=session, error="permission")
            await call(legacy, "transport_control", session=session, action="play", error="permission")
            assert session == await connect(observer, "observer", ["transport.read"])
            assert "projectName" not in await call(observer, "session_status")
            await call(observer, "device_status", session=session, error="permission")
            await call(observer, "transport_control", session=session, action="seek", position_ticks=10,
                       error="permission")
            scopes = ["project.read", "project.write", "transport.read", "transport.control", "device.read"]
            assert session == await connect(operator, "operator", scopes)
            discovery = await call(operator, "runtime_discover", session=session)
            assert all(method["granted"] for method in discovery["methods"])
            assert "transport.latency" in {method["name"] for method in discovery["methods"]}
            # Edge addresses need project.read in addition to transport.read.
            await call(observer, "transport_latency", session=session, error="permission")
            latency = await call(operator, "transport_latency", session=session)
            assert latency["latencyFrames"] == "0" and latency["maximumFrames"] == "65536"
            assert latency["state"] == "idle" and latency["inserts"] == []
            musical = await call(operator, "session_status")
            assert musical["canRedo"] and musical["dirty"] and musical["permissions"] == scopes

            async def status():
                return await call(observer, "transport_status", session=session)

            async def control(action, error=None, **args):
                return await call(operator, "transport_control", session=session, action=action, error=error, **args)

            async def until(predicate):
                with anyio.fail_after(3):
                    while True:
                        result = await status()
                        if predicate(result):
                            return result
                        await anyio.sleep(0.02)

            initial = await status()
            device = await call(operator, "device_status", session=session)
            assert device["state"] == "uninitialized" and initial["positionTicks"] == 0
            assert initial["state"] == "stopped" and initial["positionSource"] == "requested"
            end = initial["extentTicks"]
            await control("seek", position_ticks=end + 1, error="invalid")
            if not mcp:
                # The public protocol still denies requests without a ticket.
                await raises_ipc(operator, session, "transport.status", "unauthorized")
                await raises_ipc(operator, session, "transport.seek", "format", "bogus", operator.binding.ticket)
                await raises_ipc(operator, session, "transport.toggle", "method", ticket=operator.binding.ticket)
            else:
                await control("seek", error="arguments")
            reply = await operator_play(call, operator, session)
            hardware = not reply.get("error")
            replay_frame = None
            if hardware:
                progressed = await until(lambda value: value["positionTicks"] > 70)
                assert progressed["positionSource"] == "processed"
                if mcp:
                    repeated = await control("play")
                else:
                    replay_id = operator._next_id()
                    replay_frame = request_frame(replay_id, "transport.play", session, operator.binding.ticket)
                    repeated = decode_result(await operator.pipe.exchange(endpoint, replay_frame), replay_id)
                assert not repeated["changed"]
            await desktop_step("human-pause")
            if hardware:
                paused = await status()
                assert paused["state"] == "paused"
                if replay_frame:
                    replayed = decode_result(await operator.pipe.exchange(endpoint, replay_frame), replay_id)
                    assert replayed == repeated and (await status())["state"] == "paused"
                    await raises_ipc(operator, session, "transport.stop", "duplicate_request",
                                     ticket=operator.binding.ticket, request_id=replay_id)
                assert not (await control("pause"))["changed"]
                await anyio.sleep(0.03)
                assert (await status())["positionTicks"] == paused["positionTicks"]

            for target in (100, 430, 250, 960):
                assert (await control("seek", position_ticks=target))["transport"]["positionTicks"] == target
            await desktop_step("human-play")
            if hardware:
                assert (await status())["state"] == "playing"
                assert (await call(operator, "device_status", session=session))["playbackReady"]
            assert (await control("stop"))["transport"]["positionTicks"] == 0
            assert not (await control("stop"))["changed"]
            assert await call(operator, "session_status") == musical
            await desktop_step("invariants")
            await call(operator, "commit_transaction", session=session, base=musical["revision"], operations=[
                op("midi.edit-note", note="3", start=0, duration=7680, pitch=69, velocity=25)
            ])
            await desktop_step("edit")
            assert (await status())["positionTicks"] >= 1920
            await desktop_step("undo")
            assert (await call(operator, "session_status"))["canRedo"]
            await desktop_step("restart")
            if hardware:
                await control("seek", position_ticks=end - 240)
                await control("play")
                final = await until(lambda value: value["state"] == "ended")
                assert final["positionTicks"] == end
                assert (await control("play"))["transport"]["state"] == "playing"
            await control("stop")

            (directory / "transport-cancel.request").touch()
            await marker(directory, "transport-cancel.ready", app)
            with anyio.move_on_after(0.35) as cancelled:
                await control("seek", position_ticks=1500)
            assert cancelled.cancel_called
            (directory / "transport-cancel.release").touch()
            await marker(directory, "transport-cancel.done", app)
            assert (await status())["positionTicks"] == 0
            if hardware:
                await control("play")
            await desktop_step("revoke")
            await control("stop", error="revoked")
            await desktop_step("empty")
            await call(observer, "transport_status", session=session, error="session")
            assert (await call(operator, "session_status"))["state"] in ("revoked", "session")
            session = await connect(operator, "expiring", ["transport.read", "transport.control"])
            await control("play", error="empty")
            await desktop_step("expire")
            await control("seek", position_ticks=0, error="expired")
            await desktop_step("reload")
            session = await connect(operator, "closing", ["transport.read", "transport.control"])
            (directory / "transport-done.request").touch()
            await marker(directory, "transport-done.ready", app)

            async def submit_pending_seek():
                await control("seek", position_ticks=960, error="runtime_uncertain")

            async with anyio.create_task_group() as group:
                group.start_soon(submit_pending_seek)
                await anyio.sleep(0.2)
                (directory / "transport-done.release").touch()
            await marker(directory, "transport-done.done", app)
            assert await anyio.to_thread.run_sync(app.wait, 5) == 0
    print((directory / "desktop-live.txt").read_text(encoding="utf-8-sig"))
    print(f"PASS: {'MCP stdio' if mcp else 'direct Windows IPC'} runtime verification in {directory}")


async def raises_ipc(client, session, method, code, fields="", ticket="-", request_id=None):
    request_id = request_id if request_id is not None else client._next_id()
    payload = request_frame(request_id, method, session, ticket, fields)
    try:
        decode_result(await client.pipe.exchange(client.binding.endpoint, payload), request_id)
    except LiveError as exc:
        assert exc.code == code
    else:
        raise AssertionError(f"Expected {code} from {method}")


async def operator_play(call, operator, session):
    if call is direct:
        try:
            return await call(operator, "transport_control", session=session, action="play")
        except LiveError as error:
            assert error.code == "device"
            return {"error": "device"}
    reply = await operator.call_tool("kj_transport_control", {"session": session, "action": "play"})
    assert not reply.is_error or reply.structured_content["error"]["code"] == "device"
    return reply.structured_content


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    await verify(args.desktop, args.reports, mcp=False)
    await verify(args.desktop, args.reports, mcp=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
