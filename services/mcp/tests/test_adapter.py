import json
import re
import struct
import unittest
from pathlib import Path

import anyio

from kj_mcp.client import Binding, LiveClient
from kj_mcp.inventory import LIVE_METHOD_TOOLS
from kj_mcp.registry import encode_batch, entity_id
from kj_mcp.wire import MAX_BATCH, MAX_RECORD, LiveError, decode_result, quote_text, request_frame


class InventoryTests(unittest.TestCase):
    """API-012: the desktop's live methods, the adapter's routes and the MCP tools stay in step."""

    root = Path(__file__).resolve().parents[3]

    def test_every_live_method_has_an_mcp_route(self):
        source = (self.root / "modules/ui/core/LiveSession.cpp").read_text(encoding="utf-8")
        table = re.search(r"\} methods\[\] = \{(.*?)\n\};", source, re.S)
        self.assertIsNotNone(table)
        live = dict(re.findall(r'^\s*\{"([a-z.-]+)", "([a-z.]+)"', table.group(1), re.M))
        self.assertGreater(len(live), 50)
        declared = {method: permission for method, (permission, _) in LIVE_METHOD_TOOLS.items()}
        self.assertEqual(sorted(set(live) - set(declared)), [], "live methods without an MCP route")
        self.assertEqual(sorted(set(declared) - set(live)), [], "MCP routes to methods the desktop lacks")
        self.assertEqual(live, declared, "permissions differ between the desktop and the adapter")

        server = (self.root / "services/mcp/kj_mcp/__main__.py").read_text(encoding="utf-8")
        tools = set(re.findall(r'^\s*"(kj_[a-z_]+)": \(', server, re.M))
        self.assertEqual(sorted({tool for _, tool in LIVE_METHOD_TOOLS.values()} - tools), [])
        # The adapter names each method, or composes it from a family prefix and an action its schema accepts.
        client = (self.root / "services/mcp/kj_mcp/client.py").read_text(encoding="utf-8") + server
        for method in live:
            family, _, action = method.partition(".")
            composed = (f'"{family}."' in client or f'{{kind}}.' in client) and f'"{action}"' in client
            self.assertTrue(f'"{method}"' in client or composed, method)


class WireTests(unittest.TestCase):
    def test_request_framing_and_escaping(self):
        frame = request_frame(17, "session.request", "a" * 64, fields=quote_text('Café "A" \\', 64))
        self.assertEqual(struct.unpack("<I", frame[:4])[0], len(frame) - 4)
        self.assertIn(b'\\"A\\" \\\\', frame)
        for invalid in ("", " ", "name\nmidi.remove-note 4", "nul\0", "\ud800"):
            with self.assertRaises(LiveError):
                quote_text(invalid, 160)

    def test_response_is_correlated_and_errors_are_sanitized(self):
        secret = "5" * 64
        reply = {"protocol": 1, "id": "42", "ok": False,
                 "error": {"code": "unauthorized", "reason": "denied", "message": secret}}
        with self.assertRaises(LiveError) as caught:
            decode_result(json.dumps(reply).encode(), 42)
        self.assertEqual(caught.exception.code, "denied")
        self.assertNotIn(secret, str(caught.exception))
        for response in (b"{", b'{"ok":true}', json.dumps(reply).encode(), b"\xff"):
            with self.assertRaises(LiveError) as caught:
                decode_result(response, 43)
            self.assertEqual(caught.exception.code, "response")

    def test_ids_and_registry_fields(self):
        large = "9007199254740991"
        self.assertEqual(entity_id(large), large)
        fields = [
            {"name": "clip", "type": "clipId", "maximum": int(large)},
            {"name": "notes", "type": "noteIds", "minItems": 1, "maxItems": 1024},
        ]
        schema = {"midi.test": {"name": "midi.test", "fields": fields}}
        edit = {"name": "midi.test", "fields": {"notes": ["5", large], "clip": large}}
        self.assertEqual(encode_batch(schema, [edit]), (f"midi.test {large} 5,{large}",))
        for invalid in ([5], ["05"], [large, large], [large + "0"]):
            with self.assertRaises(LiveError):
                encode_batch(schema, [{"name": "midi.test", "fields": {"clip": large, "notes": invalid}}])
        with self.assertRaises(LiveError):
            encode_batch(schema, [edit] * 65)
        glue = {"audio-regions.glue": {"name": "audio-regions.glue", "fields": [
            {"name": "regions", "type": "audioRegionIds", "minItems": 1, "maxItems": 1024}]}}
        self.assertEqual(encode_batch(glue, [{"name": "audio-regions.glue", "fields": {"regions": ["7", "9"]}}]),
                         ("audio-regions.glue 7,9",))
        for invalid in ([], ["7", "7"], [7], "7"):
            with self.assertRaises(LiveError):
                encode_batch(glue, [{"name": "audio-regions.glue", "fields": {"regions": invalid}}])
        with self.assertRaises(LiveError):
            encode_batch(schema, [{"name": "midi.test", "fields": {"clip": large, "notes": [str(i) for i in range(1, 600)]}}])

    def test_automation_points_field(self):
        fields = [{"name": "points", "type": "automationPoints", "minItems": 0, "maxItems": 128,
                   "encoding": "none | tick:value,...", "units": "lane"}]
        schema = {
            "automation.test": {"name": "automation.test", "fields": fields},
            "automation.add-points": {"name": "automation.add-points", "fields": [
                {"name": "channel", "type": "channelId", "minimum": 0, "maximum": 9007199254740991},
                {"name": "slot", "type": "slotId", "minimum": 0, "maximum": 9007199254740991},
                {"name": "parameter", "type": "string", "maxUtf8Bytes": 160},
                {"name": "points", "type": "automationPoints", "minItems": 1, "maxItems": 128,
                 "encoding": "tick:value,...", "units": "lane"},
            ]},
            "automation.replace-range": {"name": "automation.replace-range", "fields": [
                {"name": "channel", "type": "channelId", "minimum": 0, "maximum": 9007199254740991},
                {"name": "slot", "type": "slotId", "minimum": 0, "maximum": 9007199254740991},
                {"name": "parameter", "type": "string", "maxUtf8Bytes": 160},
                {"name": "start", "type": "tick", "minimum": 0, "maximum": 1000000000},
                {"name": "end", "type": "tick", "minimum": 1, "maximum": 1000000000},
                {"name": "points", "type": "automationPoints", "minItems": 0, "maxItems": 128,
                 "encoding": "none | tick:value,...", "units": "lane"},
            ]},
            "automation.remove-range": {"name": "automation.remove-range", "fields": [
                {"name": "channel", "type": "channelId", "minimum": 0, "maximum": 9007199254740991},
                {"name": "slot", "type": "slotId", "minimum": 0, "maximum": 9007199254740991},
                {"name": "parameter", "type": "string", "maxUtf8Bytes": 160},
                {"name": "start", "type": "tick", "minimum": 0, "maximum": 1000000000},
                {"name": "end", "type": "tick", "minimum": 1, "maximum": 1000000000},
            ]},
        }
        def encode(points):
            return encode_batch(schema, [{"name": "automation.test", "fields": {"points": points}}])
        self.assertEqual(encode([]), ("automation.test none",))
        self.assertEqual(encode([{"tick": 0, "value": -600}, {"tick": 960, "value": 0}]), ("automation.test 0:-600,960:0",))
        for invalid in ([{"tick": -1, "value": 0}], [{"tick": 0}], ["0:1"], [{"tick": True, "value": 0}]):
            with self.assertRaises(LiveError):
                encode(invalid)
        self.assertEqual(
            encode_batch(schema, [
                {"name": "automation.add-points", "fields": {
                    "channel": "1", "slot": "0", "parameter": "gain", "points": [{"tick": 0, "value": 0}]}},
                {"name": "automation.replace-range", "fields": {
                    "channel": "1", "slot": "0", "parameter": "gain", "start": 0, "end": 960, "points": []}},
                {"name": "automation.remove-range", "fields": {
                    "channel": "0", "slot": "0", "parameter": "gain", "start": 0, "end": 960}},
            ]),
            ('automation.add-points 1 0 "gain" 0:0',
             'automation.replace-range 1 0 "gain" 0 960 none',
             'automation.remove-range 0 0 "gain" 0 960'),
        )
        with self.assertRaises(LiveError):
            encode_batch(schema, [{"name": "automation.add-points", "fields": {
                "channel": "1", "slot": "0", "parameter": "gain", "points": []}}])


class DiscoveryTests(unittest.TestCase):
    def test_explicit_discovery_refreshes_instruments_within_a_grant(self):
        class CatalogPipe:
            instruments = []

            async def exchange(self, endpoint, frame):
                _, _, sequence, *_ = frame[4:].decode().split()
                result = {"apiVersion": 1, "ticksPerQuarter": 960, "maxRecordBytes": MAX_RECORD,
                          "live": {"protocol": 1, "deviceVersion": 1, "assetVersion": 1, "patternVersion": 1,
                                   "maxBatch": MAX_BATCH, "maxCreated": 8192},
                          "instrumentTypes": self.instruments,
                          "commands": [{"name": "tracks.add", "fields": [
                              {"name": "name", "type": "string", "maxUtf8Bytes": 160}],
                              "permission": "project.write", "errors": []}]}
                return json.dumps({"protocol": 1, "id": sequence, "ok": True, "result": result}).encode()

        async def run():
            pipe = CatalogPipe()
            client = LiveClient(pipe)
            session = "a" * 64
            client.binding = Binding("kj-live-v1-123", session, "b" * 64)
            for profile in ("devices", "assets", "patterns"):
                pipe.instruments = []
                first = await client.discover(session, None, **{profile: True})
                self.assertEqual(first["instrumentTypes"], [])
                pipe.instruments = [{"id": "test.added"}]
                refreshed = await client.discover(session, None, **{profile: True})
                self.assertEqual(refreshed["instrumentTypes"], pipe.instruments)

        anyio.run(run)


class ReceiptTests(unittest.TestCase):
    def test_runtime_uncertainty_is_not_replayed_and_old_desktops_are_rejected(self):
        class DroppedReply:
            calls = 0

            async def exchange(self, endpoint, frame):
                self.calls += 1
                raise LiveError("timeout", sent=True)

        async def run():
            pipe = DroppedReply()
            client = LiveClient(pipe)
            session = "a" * 64
            client.binding = Binding("kj-live-v1-123", session, "b" * 64)
            with self.assertRaises(LiveError) as caught:
                await client.transport_control(session, "play", None)
            self.assertEqual(caught.exception.code, "unsupported")
            self.assertEqual(pipe.calls, 0)
            client.binding.runtime = True
            with self.assertRaises(LiveError) as caught:
                await client.transport_control(session, "seek", 200)
            self.assertEqual(caught.exception.code, "runtime_uncertain")
            self.assertEqual(pipe.calls, 1)
            self.assertIsNone(client.uncertain)

        anyio.run(run)

    def test_audio_submission_does_not_retry_and_older_desktop_is_explicit(self):
        class DroppedReply:
            def __init__(self):
                self.methods = []

            async def exchange(self, endpoint, frame):
                _, _, sequence, method, *_ = frame[4:].decode().split()
                self.methods.append(method)
                if method == "render.submit":
                    raise LiveError("timeout", sent=True)
                return json.dumps({"protocol": 1, "id": sequence, "ok": True, "result": {"jobs": []}}).encode()

        async def run():
            pipe = DroppedReply()
            client = LiveClient(pipe)
            session = "a" * 64
            client.binding = Binding("kj-live-v1-123", session, "b" * 64, runtime=True)
            with self.assertRaises(LiveError) as caught:
                await client.audio_discover(session)
            self.assertEqual(caught.exception.code, "unsupported")
            self.assertEqual(pipe.methods, [])
            client.binding.audio = True
            with self.assertRaises(LiveError) as caught:
                await client.render_audio(session, "1", 48000, None, None)
            self.assertEqual(caught.exception.code, "audio_uncertain")
            self.assertEqual(await client.audio_job(session, "render", "list", None), {"jobs": []})
            self.assertEqual(pipe.methods, ["render.submit", "render.list"])

        anyio.run(run)

    def test_device_query_is_one_bounded_read(self):
        class QueryPipe:
            def __init__(self):
                self.frames = []

            async def exchange(self, endpoint, frame):
                self.frames.append(frame[4:].decode())
                sequence = frame[4:].decode().split()[2]
                result = {"revision": "4", "operation": "detect-root", "results": {"note": 57}}
                return json.dumps({"protocol": 1, "id": sequence, "ok": True, "result": result}).encode()

        async def run():
            pipe = QueryPipe()
            client = LiveClient(pipe)
            session = "a" * 64
            client.binding = Binding("kj-live-v1-123", session, "b" * 64)
            query = dict(session=session, kind="device_operation", base="4", parent=None, offset=0, limit=128)
            result = await client.query(**query, channel="7", operation="detect-root", arguments="none")
            self.assertEqual(result["results"], {"note": 57})
            self.assertIn('devices.query', pipe.frames[0])
            self.assertTrue(pipe.frames[0].rstrip("\n").endswith(' 4 7 0 "detect-root" "none"'))
            await client.query(**query, channel="0", slot="3", operation="detect-root", arguments="none")
            self.assertTrue(pipe.frames[1].rstrip("\n").endswith(' 4 0 3 "detect-root" "none"'))
            for invalid in (dict(channel="07", operation="x", arguments="none"), dict(channel="7", arguments="none"),
                            dict(channel="7", operation="x\n", arguments="none"), dict(operation="x", arguments="none")):
                with self.assertRaises(LiveError):
                    await client.query(**query, **invalid)
            with self.assertRaises(LiveError):
                await client.query(**query, channel="7", operation="other", arguments="none")  # Mismatched reply.
            with self.assertRaises(LiveError):
                await client.query(**{**query, "kind": "tracks"}, channel="7")
            self.assertEqual(len(pipe.frames), 3)

        anyio.run(run)

    def test_uncertain_write_replays_original_id_and_payload_once(self):
        class LostReceiptPipe:
            def __init__(self):
                self.frames = []

            async def exchange(self, endpoint, frame, *, submitted=None):
                if submitted:
                    submitted()
                self.frames.append(frame)
                _, _, request_id, method, *_ = frame[4:].decode().split()
                if len(self.frames) == 1:
                    return b"{malformed:receipt"
                if method == "session.describe":
                    result = {"session": "a" * 64, "apiVersion": 1, "permissions": ["project.read", "project.write"],
                              "revision": "18446744073709551614", "projectName": "b" * 64}
                else:
                    result = {"revision": "18446744073709551614", "changed": True, "created": []}
                return json.dumps({"protocol": 1, "id": request_id, "ok": True, "result": result}).encode()

        async def run():
            pipe = LostReceiptPipe()
            client = LiveClient(pipe)
            session = "a" * 64
            client.binding = Binding("kj-live-v1-123", session, "b" * 64)
            base = "18446744073709551613"
            for operation in (lambda: client.history(session, base, False), lambda: client.resolve(session, "retry")):
                with self.assertRaises(LiveError) as caught:
                    await operation()
                self.assertEqual(caught.exception.code, "uncertain")
            self.assertEqual(len(pipe.frames), 1)
            self.assertEqual((await client.status())["projectName"], "[redacted]")
            self.assertEqual((await client.resolve(session, "retry"))["revision"], "18446744073709551614")
            self.assertEqual(pipe.frames[0], pipe.frames[2])
            self.assertIsNone(client.uncertain)

        anyio.run(run)


if __name__ == "__main__":
    unittest.main()
