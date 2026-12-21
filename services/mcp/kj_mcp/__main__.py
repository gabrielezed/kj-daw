"""KJ MCP stdio service using the official SDK's protocol engine."""

import json
import logging
import sys
from typing import Annotated, Literal

import anyio
from mcp import types
from mcp.server import Server
from mcp.server.stdio import stdio_server
from pydantic import BaseModel, ConfigDict, Field, ValidationError

from .client import LiveClient
from .wire import ENDPOINT, MAX_BATCH, MAX_PAGE, MAX_U64, OPAQUE_ID, LiveError

MAX_MCP_LINE = 128 * 1024
Revision = Annotated[str, Field(pattern=r"^(0|[1-9][0-9]{0,19})$")]
Entity = Annotated[str, Field(pattern=r"^[1-9][0-9]{0,15}$")]
OperationName = Annotated[str, Field(pattern=r"^[a-z]+(?:[.-][a-z]+)+$", max_length=64)]
class AutomationPoint(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)
    tick: int
    value: int


FieldValue = Annotated[list[AutomationPoint], Field(max_length=1024)] | int | Annotated[str, Field(max_length=160)] | Annotated[list[Entity], Field(max_length=1024)]


class Args(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)


class Connect(Args):
    endpoint: Annotated[str, Field(pattern=f"^{ENDPOINT}$")]
    scopes: Annotated[list[Literal["project.read", "project.write", "transport.read", "transport.control", "device.read",
                                    "audio.render", "audio.analyze", "history.read", "history.checkpoint",
                                    "history.manage", "history.restore"]],
                      Field(min_length=1, max_length=11)] | None = None


class Bound(Args):
    session: Annotated[str, Field(pattern=f"^{OPAQUE_ID}$")]


class Discovery(Bound):
    operation: OperationName | None = None
    production: bool = False
    devices: bool = False
    assets: bool = False
    patterns: bool = False
    routing: bool = False


class Versions(Bound):
    action: Annotated[str, Field(pattern=r"^[a-z.-]+$", max_length=64)] | None = None
    base: Revision | None = None
    token: Annotated[str, Field(pattern=f"^{OPAQUE_ID}$")] | None = None
    fields: Annotated[dict[str, int | str | Annotated[list[str], Field(max_length=4096)]], Field(max_length=4)] = Field(
        default_factory=dict)


class Query(Bound):
    checkpoint: Annotated[str, Field(pattern=f"^{OPAQUE_ID}$")] | None = None
    kind: Literal["tracks", "clips", "notes", "sources", "source_notes", "tempos", "meters", "timing", "selection",
                  "production", "meters_live", "devices", "assets", "resources", "patterns", "routing",
                  "pattern_lanes", "pattern_placements", "ordinary_clips", "plugins", "automation", "device_operation"]
    base: Revision | None = None
    parent: Entity | None = None
    offset: int = Field(default=0, ge=0, le=100_000)
    limit: int = Field(default=MAX_PAGE, ge=1, le=MAX_PAGE)
    tick: Annotated[int, Field(ge=0, le=1_000_000_000)] | None = None
    sample_rate_hz: Annotated[int, Field(ge=8000, le=192000)] | None = None
    channel: Annotated[str, Field(pattern=r"^(0|[1-9][0-9]{0,15})$")] | None = None
    slot: Entity | None = None
    operation: Annotated[str, Field(min_length=1, max_length=96)] | None = None
    arguments: Annotated[str, Field(min_length=1, max_length=160)] | None = None


class History(Bound):
    base: Revision


class TransportControl(Bound):
    action: Literal["play", "pause", "stop", "seek", "loop-pattern"]
    position_ticks: Annotated[int, Field(ge=0, le=1_000_000_000)] | None = None
    pattern_id: Entity | None = None


class Operation(Args):
    name: OperationName
    fields: Annotated[dict[str, FieldValue], Field(min_length=1, max_length=8)]


class Transaction(History):
    operations: Annotated[list[Operation], Field(min_length=1, max_length=MAX_BATCH)]


OpaqueId = Annotated[str, Field(pattern=f"^{OPAQUE_ID}$")]
ProjectTick = Annotated[int, Field(ge=0, le=1_000_000_000)]
AudioFrame = Annotated[int, Field(ge=0, le=23_040_000)]


class TickRange(Args):
    start: ProjectTick
    end: ProjectTick


class FrameRange(Args):
    start: AudioFrame
    end: AudioFrame


class RenderAudio(History):
    checkpoint: OpaqueId | None = None
    sample_rate_hz: int = Field(default=48_000, ge=8_000, le=192_000)
    tick_range: TickRange | None = None
    operations: Annotated[list[Operation], Field(min_length=1, max_length=MAX_BATCH)] | None = None
    profile: Literal["reference-mono", "production-stereo"] = "reference-mono"


class AnalyzeAudio(Bound):
    render_id: OpaqueId
    frame_range: FrameRange | None = None
    waveform_bins: int = Field(default=0, ge=0, le=256)
    analyzers: Annotated[list[Annotated[str, Field(pattern=r"^[a-z][a-z0-9-]{0,31}$")]],
                         Field(min_length=1, max_length=8)] | None = None
    bars: bool = False
    compare_render_id: OpaqueId | None = None
    stems: Annotated[list[Annotated[int, Field(ge=1, le=MAX_U64)]], Field(min_length=1, max_length=8)] | None = None


class AudioJob(Bound):
    kind: Literal["render", "analysis"]
    action: Literal["list", "status", "result", "cancel", "release"]
    job_id: OpaqueId | None = None


class Resolve(Bound):
    action: Literal["retry", "discard"]


def build_server(client: LiveClient) -> Server:
    # Each entry declares the tool, input schema and direct adapter action.
    # The musical field schemas come from api.discover, not this table.
    tools = {
        "kj_list_sessions": (Args, "List Windows KJ endpoints and PIDs. Select the intended PID explicitly.",
                             True, lambda _: _list(client)),
        "kj_connect": (Connect, "Request access to one explicit endpoint. Omit scopes for the legacy project grant. "
                       "For scoped access the musician approves the full list or denies it. Include the corresponding "
                       "read scope along with project.write, audio.render or transport.control. Then call kj_session_status.", False,
                       lambda a: client.connect(a.endpoint, a.scopes)),
        "kj_session_status": (Args, "Check approval, permissions, session identity and exact current revision. "
                              "Reports dirty state, milli-BPM and shared history availability.", True,
                              lambda _: client.status()),
        "kj_discover_operations": (Discovery, "List operation names, or give one exact name for its fields, units "
                                   "and bounds. Set devices for stable device and parameter IDs and installed descriptors. "
                                   "Set routing for mixer paths and effects, patterns for multi-instrument operations and assets for audio binding descriptors. "
                                   "Production selects the earlier numeric profile. "
                                   "Entity IDs are decimal strings, notes are clip-relative ticks and "
                                   "clip starts are project ticks.", True,
                                   lambda a: client.discover(**a.model_dump())),
        "kj_history": (Versions, "Omit action for durable history discovery. Call context with base, then supply "
                       "base, token and discovered fields. Refresh context after writes. Select/open end all grants. "
                       "combine returns operation batches for kj_preview_transaction and kj_commit_transaction; "
                       "take lists conflict entity keys to resolve in favour of theirs.",
                       False, lambda a: client.versions(**a.model_dump())),
        "kj_query": (Query, "Optional checkpoint reads a historical project page at the current base. Read tracks, sources, clips, notes, tempos, or meters at one revision. Supply a source ID for source_notes, "
                            "a track ID for clips and a clip ID "
                     "for notes. Follow nextOffset using the same base. For timing, supply a base and project tick, "
                     "and optionally a sample rate. For selection, supply only session and kind. "
                     "Use pattern_placements and ordinary_clips together for the complete arrangement. "
                     "Supply a pattern ID for pattern_lanes. Assets lists project audio and resources lists track state. "
                     "meters_live reports signal peaks with transport.read. plugins lists discovered VST3 classes "
                     "(type, name, publisher, kind, loaded); pass a type to inserts.add or devices.assign-instrument "
                     "and the desktop loads it on first use. automation lists parameter automation lanes "
                     "(channelId, slotId, parameter, unit, points); edit them with automation.set, "
                     "automation.add-points, automation.replace-range and automation.remove-range. "
                     "device_operation runs a query a device type declares under operations: supply base, channel "
                     "(track, group or 0 for master), slot for a processor insert (omit for the track instrument), "
                     "operation and arguments (none or name=f:1.5,...). It never changes the project; queries that "
                     "read audio also require audio.analyze.",
                     True, lambda a: client.query(**a.model_dump())),
        "kj_preview_transaction": (Transaction, "Validate an ordered batch against the exact session and base "
                                   "revision. Returns a receipt and provisional IDs without publishing. Editing "
                                   "permission is required. Review this separately before any commit.",
                                   True, lambda a: client.transaction(**a.model_dump(), commit=False)),
        "kj_commit_transaction": (Transaction, "Publish one atomic, explicitly requested edit. Use the same session, "
                                  "revision and operations as the reviewed preview. On conflict, read and plan again. "
                                  "Use separate batches for steps that depend on newly created IDs.",
                                  False, lambda a: client.transaction(**a.model_dump(), commit=True)),
        "kj_undo": (History, "Undo one step of the musician's shared live history at the supplied base.",
                    False, lambda a: client.history(a.session, a.base, redo=False)),
        "kj_redo": (History, "Redo one step of the musician's shared live history at the supplied base.",
                    False, lambda a: client.history(a.session, a.base, redo=True)),
        "kj_resolve_write": (Resolve, "After an uncertain write, inspect session status and affected material first. "
                             "Discard the pending receipt or explicitly retry the exact original payload and ID. "
                             "Retry may apply the write if the desktop never admitted it.", False,
                             lambda a: client.resolve(a.session, a.action)),
        "kj_disconnect": (Args, "End this adapter's binding and revoke its grant where the desktop can acknowledge.",
                          False, lambda _: client.disconnect()),
        "kj_runtime_discover": (Bound, "List desktop runtime methods and whether this grant permits each one.",
                                True, lambda a: client.runtime(a.session, "runtime.discover")),
        "kj_transport_status": (Bound, "Observe the shared transport, project ticks and callback-processed or "
                                "requested position. This is not audible position or audio analysis.",
                                True, lambda a: client.runtime(a.session, "transport.status")),
        "kj_transport_latency": (Bound, "Observe plug-in delay compensation of the published mix: total latency D in "
                                 "frames, each insert's reported latency, chain sums and the delay applied on every "
                                 "track, send and group edge, and whether playback is presenting, clearing plug-in "
                                 "history or warming up after a seek. Requires transport.read and project.read.",
                                 True, lambda a: client.runtime(a.session, "transport.latency")),
        "kj_device_status": (Bound, "Observe current output initialization, sample rate, block and channel count "
                             "without opening a device. Requires device.read.",
                             True, lambda a: client.runtime(a.session, "device.status")),
        "kj_transport_control": (TransportControl, "Play, pause, stop, seek or loop a pattern on the shared transport on "
                                 "the musician's request. Seek alone takes position_ticks in project ticks. "
                                 "Requires transport.control. Does not change the musical revision. Observe "
                                 "status after an uncertain result instead of retrying automatically.",
                                 False, lambda a: client.transport_control(**a.model_dump())),
        "kj_audio_discover": (Bound, "Discover rendering profiles, analysis, scopes and resource limits.",
                              True, lambda a: client.audio_discover(a.session)),
        "kj_render_audio": (RenderAudio, "Queue temporary audio at an exact revision, optionally from a checkpoint. Choose production-stereo for the mix. Optional "
                            "half-open project tick range. Adding operations renders an uncommitted candidate "
                            "via canonical validation and requires project.write. Poll the returned job ID.",
                            False, lambda a: client.render_audio(**a.model_dump())),
        "kj_analyze_audio": (AnalyzeAudio, "Queue PCM16 peak, RMS, saturation and optional waveform analysis of "
                             "your completed render. Range is half-open and relative to the render in frames. "
                             "Name listening analyzers from kj_audio_discover (or [\"all\"]) for loudness, bands and "
                             "stereo measures of the whole render, per bar with bars, or as deltas against "
                             "compare_render_id, another completed render of the same length. stems (track IDs, needs audio.render) "
                             "re-renders each track soloed through its chain and reports its band contribution "
                             "to the mix and the band balance of every pair.",
                             False, lambda a: client.analyze_audio(**a.model_dump())),
        "kj_audio_job": (AudioJob, "List your jobs, or supply a job ID to read status or result, cancel work or "
                         "release a terminal job. Use list if a submission receipt is uncertain.",
                         False, lambda a: client.audio_job(**a.model_dump())),
    }
    active = anyio.Lock()
    descriptions = [
        types.Tool(
            name=name, description=description, inputSchema=model.model_json_schema(),
            annotations=types.ToolAnnotations(readOnlyHint=read_only, openWorldHint=False),
        )
        for name, (model, description, read_only, _) in tools.items()
    ]

    async def list_tools(_ctx, _params):
        return types.ListToolsResult(tools=descriptions)

    async def call_tool(_ctx, params):
        try:
            if params.name not in tools:
                raise LiveError("method")
            model, _, _, action = tools[params.name]
            args = model.model_validate(params.arguments or {})
            try:
                active.acquire_nowait()
            except anyio.WouldBlock:
                raise LiveError("busy") from None
            try:
                body = await action(args)
            finally:
                active.release()
            return tool_result(body)
        except ValidationError:
            return tool_error(LiveError("arguments"))
        except LiveError as error:
            return tool_error(error)
        except Exception:
            return tool_error(LiveError("internal"))

    return Server(
        "kj", version="0.1.0", on_list_tools=list_tools, on_call_tool=call_tool,
        instructions="Control an explicitly authorized local KJ workspace. Discover fields on demand. "
        "Keep session IDs and revisions with material, preview edits first, and commit only changes requested "
        "by the musician. Compare candidates with measured reference sine renders. Use explicit job control to cancel work.",
    )


async def _list(client):
    return client.sessions()


def tool_result(body: dict, error: bool = False):
    return types.CallToolResult(
        isError=error, structuredContent=body,
        content=[types.TextContent(type="text", text=json.dumps(body, separators=(",", ":"), ensure_ascii=False))],
    )


def tool_error(error: LiveError):
    return tool_result({"error": {"code": error.code, "message": str(error)}}, error=True)


async def bounded_input():
    # Keep SDK parsing/negotiation while bounding each peer frame before decode.
    while True:
        line = await anyio.to_thread.run_sync(sys.stdin.buffer.readline, MAX_MCP_LINE + 1, abandon_on_cancel=True)
        if not line:
            return
        if len(line) > MAX_MCP_LINE:
            print("KJ MCP: inbound frame limit exceeded.", file=sys.stderr)
            return
        try:
            yield line.decode("utf-8")
        except UnicodeError:
            print("KJ MCP: invalid inbound UTF-8.", file=sys.stderr)
            return


async def serve():
    client = LiveClient()
    server = build_server(client)
    try:
        async with stdio_server(stdin=bounded_input()) as (incoming, outgoing):
            await server.run(incoming, outgoing, server.create_initialization_options())
    finally:
        with anyio.move_on_after(1, shield=True):
            await client.disconnect()


def main():
    if sys.platform != "win32":
        print("KJ MCP requires Windows for local desktop access.", file=sys.stderr)
        return 2
    # SDK validation diagnostics can include raw input. The public tool errors
    # above contain only stable codes and fixed guidance.
    logging.getLogger("mcp").setLevel(logging.CRITICAL + 1)
    try:
        anyio.run(serve)
    except Exception:
        print("KJ MCP: stdio session ended with an application error.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
