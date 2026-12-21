"""One explicitly selected desktop session and one in-flight request per adapter."""

import re
from dataclasses import dataclass, field

import anyio

from .registry import encode_batch, entity_id, registry
from .wire import MAX_U64, OPAQUE_ID, LiveError, WindowsPipe, decode_result, quote_text, request_frame

MAX_TAKE = 4096  # combine_max_take in kj/combine.hpp
LOSS = {"unauthorized", "denied", "expired", "revoked", "session"}
AUDIO_SCOPES = {"audio.render", "audio.analyze"}
HISTORY_SCOPES = {"history.read", "history.checkpoint", "history.manage", "history.restore"}
SCOPES = HISTORY_SCOPES | {"project.read", "project.write", "transport.read", "transport.control", "device.read"} | AUDIO_SCOPES


def revision(value: str) -> str:
    if (not isinstance(value, str) or not re.fullmatch(r"0|[1-9][0-9]{0,19}", value)
            or int(value) > MAX_U64):
        raise LiveError("arguments")
    return value


def decode_id(value, allow_empty: bool = False) -> str:
    if allow_empty and value == "0":
        return value
    try:
        return entity_id(value)
    except LiveError:
        raise LiveError("response") from None


@dataclass
class Binding:
    endpoint: str
    session: str
    ticket: str | None = field(repr=False)
    state: str = "pending"
    permissions: tuple = ()
    schema: dict | None = None
    runtime: bool = False
    scoped: tuple = ()
    audio: bool = False
    production: bool = False
    production_schema: dict | None = None
    devices: bool = False
    device_schema: dict | None = None
    assets: bool = False
    asset_schema: dict | None = None
    patterns: bool = False
    pattern_schema: dict | None = None
    routing: bool = False
    routing_schema: dict | None = None


@dataclass
class UncertainWrite:
    request_id: int
    frame: bytes = field(repr=False)
    inspected: bool = False


class LiveClient:
    def __init__(self, pipe=None):
        self.pipe = pipe if pipe is not None else WindowsPipe()
        self.binding: Binding | None = None
        self.uncertain: UncertainWrite | None = None
        self.request_id = 0

    def _next_id(self) -> int:
        if self.request_id >= MAX_U64:
            raise LiveError("limit")
        self.request_id += 1
        return self.request_id

    async def _call(self, endpoint, method, session="-", ticket="-", fields="", records=()):
        request_id = self._next_id()
        frame = request_frame(request_id, method, session, ticket, fields, records)
        return decode_result(await self.pipe.exchange(endpoint, frame), request_id)

    def sessions(self) -> dict:
        return {"endpoints": [
            {"endpoint": endpoint, "pid": int(endpoint.rsplit("-", 1)[1])}
            for endpoint in self.pipe.endpoints()
        ]}

    async def connect(self, endpoint: str, scopes: list[str] | None = None) -> dict:
        if self.binding and self.binding.ticket:
            raise LiveError("busy")
        if scopes is not None and (not scopes or len(scopes) > len(SCOPES)
                                  or any(scope not in SCOPES for scope in scopes)
                                  or len(set(scopes)) != len(scopes)):
            raise LiveError("arguments")
        hello = await self._call(endpoint, "session.hello")
        if hello.get("protocol") != 1 or hello.get("apiVersion") != 1:
            raise LiveError("version")
        session = hello.get("session")
        if hello.get("endpoint") != endpoint or not isinstance(session, str) or not re.fullmatch(OPAQUE_ID, session):
            raise LiveError("response")
        if scopes and HISTORY_SCOPES.intersection(scopes) and hello.get("historyVersion") != 1:
            raise LiveError("unsupported")
        runtime = hello.get("runtimeVersion") == 1
        audio = hello.get("audioVersion") == 1
        if scopes and (not runtime or (AUDIO_SCOPES.intersection(scopes) and not audio)):
            raise LiveError("unsupported")
        method = "session.request-scopes" if scopes else "session.request"
        fields = '"KJ MCP adapter"' + (" " + ",".join(scopes) if scopes else "")
        result = await self._call(endpoint, method, session, fields=fields)
        ticket = result.get("ticket")
        seconds = result.get("approvalSeconds")
        if not isinstance(ticket, str) or not re.fullmatch(OPAQUE_ID, ticket) or seconds != 60:
            raise LiveError("response")
        self.binding = Binding(endpoint, session, ticket, runtime=runtime, scoped=tuple(scopes or ()), audio=audio)
        self.uncertain = None
        return {"state": "pending", "endpoint": endpoint, "session": session, "approvalSeconds": seconds}

    def _bound(self, session: str) -> Binding:
        if not self.binding or session != self.binding.session:
            raise LiveError("session")
        if not self.binding.ticket:
            raise LiveError(self.binding.state)
        return self.binding

    def _record_loss(self, binding: Binding, error: LiveError):
        if error.code in LOSS:
            binding.ticket = None
            binding.schema = None
            binding.permissions = ()
            binding.state = error.code
            self.uncertain = None

    async def _bound_call(self, binding: Binding, method: str, fields="", records=()):
        try:
            result = await self._call(binding.endpoint, method, binding.session, binding.ticket, fields, records)
            return self._redact(binding, result)
        except LiveError as error:
            self._record_loss(binding, error)
            raise

    @staticmethod
    def _redact(binding: Binding, value):
        # Authorization replies never enter this path. Also suppress accidental
        # echoing by future desktop fields or diagnostics.
        if isinstance(value, dict):
            return {key: LiveClient._redact(binding, item) for key, item in value.items()
                    if key.lower() not in ("ticket", "credential") and key != binding.ticket}
        if isinstance(value, list):
            return [LiveClient._redact(binding, item) for item in value]
        if isinstance(value, str) and binding.ticket:
            return value.replace(binding.ticket, "[redacted]")
        return value

    async def status(self) -> dict:
        binding = self.binding
        if binding is None:
            return {"state": "disconnected"}
        context = {"endpoint": binding.endpoint, "session": binding.session}
        if binding.ticket is None:
            return {"state": binding.state, **context}
        try:
            project_access = not binding.scoped or "project.read" in binding.scoped
            result = await self._bound_call(binding, "session.describe" if project_access else "session.permissions")
        except LiveError as error:
            if error.code in LOSS | {"pending", "unavailable"}:
                return {"state": error.code, **context}
            raise
        granted = result.get("permissions")
        if (result.get("session") != binding.session or result.get("apiVersion") != 1
                or not isinstance(granted, list) or not granted
                or any(not isinstance(scope, str) or scope not in SCOPES for scope in granted)):
            raise LiveError("response")
        if project_access:
            try:
                revision(result.get("revision"))
            except LiveError:
                raise LiveError("response") from None
        binding.permissions = tuple(granted)
        binding.state = "authorized"
        if self.uncertain:
            self.uncertain.inspected = True
        return {"state": binding.state, **context, **result, "uncertainWrite": bool(self.uncertain),
                "audioVersion": 1 if binding.audio else None}

    async def runtime(self, session: str, method: str) -> dict:
        if method not in ("runtime.discover", "transport.status", "device.status", "transport.latency"):
            raise LiveError("method")
        binding = self._bound(session)
        if not binding.runtime:
            raise LiveError("unsupported")
        return await self._bound_call(binding, method)

    def _audio_bound(self, session: str) -> Binding:
        binding = self._bound(session)
        if not binding.audio:
            raise LiveError("unsupported")
        return binding

    async def audio_discover(self, session: str) -> dict:
        return await self._bound_call(self._audio_bound(session), "audio.discover")

    async def render_audio(self, session: str, base: str, sample_rate_hz: int, tick_range, operations,
                           profile: str = "reference-mono", checkpoint: str | None = None) -> dict:
        binding = self._audio_bound(session)
        kind = "revision"
        records = ()
        revision(base)
        if operations is not None:
            records = await self._records(binding, operations)
            kind = "candidate"
        if profile == "production-stereo":
            await self.discover(session, None, production=True)
            kind += "-stereo"
        range_fields = f"ticks {tick_range['start']} {tick_range['end']}" if tick_range else "full"
        if checkpoint is not None:
            if not re.fullmatch(OPAQUE_ID, checkpoint):
                raise LiveError("arguments")
            kind = "checkpoint-" + kind
            range_fields += " " + checkpoint
        return await self._submit_audio(binding, "render.submit", f"{kind} {base} {sample_rate_hz} {range_fields}", records)

    async def analyze_audio(self, session: str, render_id: str, waveform_bins: int, frame_range,
                            analyzers=None, bars: bool = False, compare_render_id: str | None = None,
                            stems=None) -> dict:
        binding = self._audio_bound(session)
        range_fields = f"frames {frame_range['start']} {frame_range['end']}" if frame_range else "full"
        if analyzers:
            range_fields += " analyzers " + ",".join(analyzers)
            if bars:
                range_fields += " bars"
            if compare_render_id:
                if not re.fullmatch(OPAQUE_ID, compare_render_id):
                    raise LiveError("arguments")
                range_fields += " compare " + compare_render_id
            if stems:
                if compare_render_id or any(not isinstance(track, int) or not 0 < track <= MAX_U64 for track in stems):
                    raise LiveError("arguments")
                range_fields += " stems " + ",".join(str(track) for track in stems)
        elif bars or compare_render_id or stems:
            raise LiveError("arguments")
        return await self._submit_audio(binding, "analysis.submit", f"{render_id} {waveform_bins} {range_fields}")

    async def _submit_audio(self, binding: Binding, method: str, fields: str, records=()) -> dict:
        try:
            return await self._bound_call(binding, method, fields, records)
        except LiveError as error:
            if error.sent:
                raise LiveError("audio_uncertain") from None
            raise

    async def audio_job(self, session: str, kind: str, action: str, job_id: str | None) -> dict:
        binding = self._audio_bound(session)
        if (action == "list") != (job_id is None):
            raise LiveError("arguments")
        suffix = "describe" if kind == "render" and action == "result" else action
        return await self._bound_call(binding, f"{kind}.{suffix}", job_id or "")

    async def transport_control(self, session: str, action: str, position_ticks: int | None,
                                pattern_id: str | None = None) -> dict:
        binding = self._bound(session)
        if not binding.runtime:
            raise LiveError("unsupported")
        if (action not in ("play", "pause", "stop", "seek", "loop-pattern")
                or (action == "loop-pattern") != (pattern_id is not None)
                or (action == "seek") != (position_ticks is not None)
                or (position_ticks is not None and (type(position_ticks) is not int or position_ticks < 0))):
            raise LiveError("arguments")
        try:
            argument = entity_id(pattern_id) if pattern_id is not None else (
                str(position_ticks) if position_ticks is not None else "")
            return await self._bound_call(binding, "transport." + action, argument)
        except LiveError as error:
            if error.sent:
                raise LiveError("runtime_uncertain") from None
            raise

    async def discover(self, session: str, operation: str | None, production: bool = False,
                       devices: bool = False, assets: bool = False, patterns: bool = False,
                       routing: bool = False) -> dict:
        binding = self._bound(session)
        if binding.schema is None:
            schema = await self._bound_call(binding, "api.discover")
            binding.production = schema.get("live", {}).get("productionVersion") == 1
            binding.devices = schema.get("live", {}).get("deviceVersion") == 1
            binding.assets = schema.get("live", {}).get("assetVersion") == 1
            binding.routing = schema.get("live", {}).get("routingVersion") == 1
            binding.patterns = schema.get("live", {}).get("patternVersion") == 1
            if schema.get("live", {}).get("timingVersion") == 1:
                schema = await self._bound_call(binding, "api.discover-timing")
            binding.schema = registry(schema)
        data = binding.schema
        if production or (operation is not None and operation not in data["operations"] and binding.production):
            if not binding.production:
                raise LiveError("unsupported")
            if binding.production_schema is None:
                schema = await self._bound_call(binding, "api.discover-production")
                binding.production_schema = registry(schema)
            data = binding.production_schema
        if devices or (operation is not None and operation not in data["operations"] and binding.devices):
            if not binding.devices:
                raise LiveError("unsupported")
            if devices or binding.device_schema is None:
                schema = await self._bound_call(binding, "api.discover-devices")
                binding.device_schema = registry(schema)
            data = binding.device_schema
        if assets or (operation is not None and operation not in data["operations"] and binding.assets):
            if not binding.assets:
                raise LiveError("unsupported")
            if assets or binding.asset_schema is None:
                schema = await self._bound_call(binding, "api.discover-assets")
                binding.asset_schema = registry(schema)
            data = binding.asset_schema
        if patterns or (operation is not None and operation not in data["operations"] and binding.patterns):
            if not binding.patterns:
                raise LiveError("unsupported")
            if patterns or binding.pattern_schema is None:
                binding.pattern_schema = registry(await self._bound_call(binding, "api.discover-patterns"))
            data = binding.pattern_schema
        if routing or (operation is not None and operation not in data["operations"] and binding.routing):
            if not binding.routing:
                raise LiveError("unsupported")
            if routing or binding.routing_schema is None:
                binding.routing_schema = registry(await self._bound_call(binding, "api.discover-routing"))
            data = binding.routing_schema
        operations = data["operations"]
        if operation is not None and operation not in operations:
            raise LiveError("method")
        return {
            **{key: value for key, value in data.items() if key != "operations"},
            "operations": [operations[operation]] if operation else list(operations),
        }

    async def versions(self, session, action, base, token, fields):
        binding = self._bound(session)
        schema = await self._bound_call(binding, "history.discover")
        if action is None:
            if base is not None or token is not None or fields:
                raise LiveError("arguments")
            return schema
        operation = next((op for op in schema["operations"] if op["name"] == action), None)
        if not operation or not re.fullmatch(r"[a-z.-]+", action):
            raise LiveError("method")
        if operation["requiresToken"] != (token is not None):
            raise LiveError("arguments")
        args = [action, revision(base)]
        if token is not None:
            if not re.fullmatch(OPAQUE_ID, token):
                raise LiveError("arguments")
            args.append(token)
        types = dict(field.split(":") for field in operation["fields"].split())
        if types.keys() != fields.keys():
            raise LiveError("arguments")
        for key, kind in types.items():
            value = fields[key]
            if kind == "string":
                args.append(quote_text(value, schema["nameBytes"]))
            elif kind == "digest" and isinstance(value, str) and re.fullmatch(OPAQUE_ID, value):
                args.append(value)
            elif kind == "target" and isinstance(value, str) and (value == "working" or re.fullmatch(OPAQUE_ID, value)):
                args.append(value)
            elif kind == "keys" and isinstance(value, list) and len(value) <= MAX_TAKE and all(
                    isinstance(key, str) and re.fullmatch(r"[A-Za-z0-9:/._-]{1,256}", key) for key in value):
                args.append(",".join(value) if value else "-")
            elif kind in ("offset", "limit") and type(value) is int and value >= 0:
                args.append(str(value))
            else:
                raise LiveError("arguments")
        if operation["mutation"]:
            return await self._write(binding, "history.invoke", " ".join(args))
        return await self._bound_call(binding, "history.invoke", " ".join(args))

    async def _device_query(self, binding: Binding, base, parent, offset, limit, tick, sample_rate_hz, checkpoint,
                            channel, slot, operation, arguments) -> dict:
        """API-011: one provider-declared device query (ADR-036) at an exact revision."""
        current = revision(base)
        if (parent is not None or offset != 0 or limit != 128 or tick is not None or sample_rate_hz is not None
                or checkpoint is not None or not isinstance(channel, str) or operation is None or arguments is None
                or not re.fullmatch(r"0|[1-9][0-9]{0,15}", channel)):
            raise LiveError("arguments")
        target = f"{channel} {entity_id(slot) if slot is not None else 0}"
        result = await self._bound_call(binding, "devices.query",
                                        f"{current} {target} {quote_text(operation, 96)} {quote_text(arguments, 160)}")
        if (result.get("revision") != current or result.get("operation") != operation
                or not isinstance(result.get("results"), dict)):
            raise LiveError("response")
        return result

    async def query(self, session: str, kind: str, base: str | None, parent: str | None,
                    offset: int, limit: int, tick: int | None = None, sample_rate_hz: int | None = None,
                    checkpoint: str | None = None, channel: str | None = None, slot: str | None = None,
                    operation: str | None = None, arguments: str | None = None) -> dict:
        binding = self._bound(session)
        if kind == "device_operation":
            return await self._device_query(binding, base, parent, offset, limit, tick, sample_rate_hz, checkpoint,
                                            channel, slot, operation, arguments)
        if channel is not None or slot is not None or operation is not None or arguments is not None:
            raise LiveError("arguments")
        if checkpoint is not None and (not re.fullmatch(OPAQUE_ID, checkpoint)
                                       or kind in ("timing", "selection", "plugins", "meters_live")):
            raise LiveError("arguments")
        if kind == "timing":
            current = revision(base)
            rate = 48_000 if sample_rate_hz is None else sample_rate_hz
            if (parent is not None or offset != 0 or limit != 128 or type(tick) is not int
                    or not 0 <= tick <= 1_000_000_000 or type(rate) is not int or not 8000 <= rate <= 192000):
                raise LiveError("arguments")
            result = await self._bound_call(binding, "timing.position", f"{current} {tick} {rate}")
            if result.get("revision") != current or result.get("tick") != tick or result.get("sampleRateHz") != rate:
                raise LiveError("response")
            return result
        if tick is not None or sample_rate_hz is not None:
            raise LiveError("arguments")
        method = {"tracks": "tracks.list", "clips": "clips.list", "notes": "midi.notes.list",
                  "sources": "sources.list", "source_notes": "sources.notes.list",
                  "tempos": "tempo.list", "meters": "meter.list", "production": "production.tracks",
                  "meters_live": "transport.meters", "devices": "devices.tracks",
                  "assets": "assets.list", "resources": "resources.tracks",
                  "routing": "routing.list", "patterns": "patterns.list", "pattern_lanes": "pattern-lanes.list",
                  "pattern_placements": "pattern-placements.list", "ordinary_clips": "clips.list-ordinary",
                  "plugins": "plugins.list",
                  "automation": "automation.list",
                  "selection": "ui.selection.get"}[kind]
        if kind == "selection":
            if base is not None or parent is not None or offset != 0 or limit != 128:
                raise LiveError("arguments")
            result = await self._bound_call(binding, method)
            for key in ("trackId", "clipId"):
                decode_id(result.get(key), allow_empty=True)
            if "sourceId" in result:
                decode_id(result["sourceId"], allow_empty=True)
            for key in ("noteIds", "clipIds"):
                if not isinstance(result.get(key), list) or len(result[key]) > 128:
                    raise LiveError("response")
                for value in result[key]:
                    decode_id(value)
            return result
        current = revision(base)
        needs_parent = kind in ("clips", "ordinary_clips", "notes", "source_notes", "pattern_lanes")
        if not needs_parent and parent is not None:
            raise LiveError("arguments")
        owner = " " + entity_id(parent) if needs_parent else ""
        args = f"{current}{owner} {offset} {limit}"
        if checkpoint is not None:
            method, args = "history.snapshot", f"{method} {checkpoint} {args}"
        result = await self._bound_call(binding, method, args)
        if result.get("checkpoint") != checkpoint:
            raise LiveError("response")
        if (result.get("revision") != current or not isinstance(result.get("items"), list)
                or len(result["items"]) > limit):
            raise LiveError("response")
        for item in result["items"]:
            if not isinstance(item, dict):
                raise LiveError("response")
            if kind == "plugins":
                # Plug-in classes are addressed by their type string, not by a project ID.
                if not isinstance(item.get("type"), str) or item.get("kind") not in ("instrument", "effect"):
                    raise LiveError("response")
                continue
            if kind == "automation":
                # Lanes are addressed by channel, slot and parameter. Channel and slot 0 are the master and the mixer.
                decode_id(item.get("channelId"), allow_empty=item.get("channelKind") == "master")
                decode_id(item.get("slotId"), allow_empty=True)
                if not isinstance(item.get("parameter"), str) or not isinstance(item.get("points"), list):
                    raise LiveError("response")
                continue
            # routing.list ends with the master bus, the only channel with ID 0.
            decode_id(item.get("id"), allow_empty=kind == "routing" and item.get("kind") == "master")
            for key in ("sourceId", "trackId", "patternId"):
                if key in item:
                    decode_id(item[key])
        return result

    async def transaction(self, session: str, base: str, operations: list[dict], commit: bool) -> dict:
        binding = self._bound(session)
        revision(base)
        records = await self._records(binding, operations)
        if commit:
            return await self._write(binding, "transaction.commit", base, records)
        return await self._bound_call(binding, "transaction.preview", base, records)

    async def _records(self, binding: Binding, operations: list[dict]) -> tuple[str, ...]:
        await self.discover(binding.session, None)
        catalog = binding.schema["operations"]
        if binding.production and any(operation["name"] not in catalog for operation in operations):
            await self.discover(binding.session, None, production=True)
            catalog = binding.production_schema["operations"]
        if binding.devices and any(operation["name"] not in catalog for operation in operations):
            if binding.device_schema is None:
                await self.discover(binding.session, None, devices=True)
            catalog = catalog | binding.device_schema["operations"]
        if binding.assets and any(operation["name"] not in catalog for operation in operations):
            if binding.asset_schema is None:
                await self.discover(binding.session, None, assets=True)
            catalog = catalog | binding.asset_schema["operations"]
        if binding.patterns and any(operation["name"] not in catalog for operation in operations):
            if binding.pattern_schema is None:
                await self.discover(binding.session, None, patterns=True)
            catalog = catalog | binding.pattern_schema["operations"]
        if binding.routing and any(operation["name"] not in catalog for operation in operations):
            if binding.routing_schema is None:
                await self.discover(binding.session, None, routing=True)
            catalog = catalog | binding.routing_schema["operations"]
        return encode_batch(catalog, operations)

    async def history(self, session: str, base: str, redo: bool) -> dict:
        return await self._write(self._bound(session), "history.redo" if redo else "history.undo", revision(base))

    async def _write(self, binding: Binding, method: str, base: str, records=()) -> dict:
        if self.uncertain is not None:
            raise LiveError("uncertain")
        request_id = self._next_id()
        frame = request_frame(request_id, method, binding.session, binding.ticket, base, records)
        return await self._send_write(binding, UncertainWrite(request_id, frame))

    async def _send_write(self, binding: Binding, pending: UncertainWrite) -> dict:
        submitted = False

        def mark_submitted():
            nonlocal submitted
            submitted = True

        try:
            reply = await self.pipe.exchange(binding.endpoint, pending.frame, submitted=mark_submitted)
            result = decode_result(reply, pending.request_id)
            if type(result.get("changed")) is not bool or not isinstance(result.get("created"), list):
                raise LiveError("response", sent=True)
            try:
                revision(result.get("revision"))
                for values in (result["created"], result.get("createdSources", []), result.get("createdTiming", []),
                               result.get("createdAssets", [])):
                    if not isinstance(values, list):
                        raise LiveError("response")
                    for created in values:
                        entity_id(created)
            except LiveError:
                raise LiveError("response", sent=True) from None
        except anyio.get_cancelled_exc_class():
            # Cancellation closes the pipe. Admission may already have occurred.
            if submitted or self.uncertain is pending:
                self.uncertain = pending
                pending.inspected = False
            raise
        except LiveError as error:
            self._record_loss(binding, error)
            if error.sent or (self.uncertain and error.code not in LOSS and error.code in {"busy", "unavailable"}):
                pending.inspected = False
                self.uncertain = pending
                raise LiveError("uncertain") from None
            self.uncertain = None
            raise
        self.uncertain = None
        return self._redact(binding, result)

    async def resolve(self, session: str, action: str) -> dict:
        binding = self._bound(session)
        if not self.uncertain or not self.uncertain.inspected:
            raise LiveError("uncertain")
        if action == "discard":
            self.uncertain = None
            return {"discarded": True}
        return await self._send_write(binding, self.uncertain)

    async def disconnect(self) -> dict:
        binding = self.binding
        try:
            if binding and binding.ticket:
                await self._bound_call(binding, "session.disconnect")
                return {"state": "disconnected", "desktopGrantRevoked": True}
        except LiveError as error:
            if error.code not in LOSS | {"pending", "unavailable", "timeout", "busy"}:
                raise
        finally:
            self.binding = self.uncertain = None
        return {"state": "disconnected", "desktopGrantRevoked": False}
