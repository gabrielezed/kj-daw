"""KJ live protocol 1 framing and sanitized error mapping."""

import json
import re
import struct
import time
from contextlib import suppress
from pathlib import PureWindowsPath

import anyio

MAX_REQUEST = 70 * 1024
MAX_RESPONSE = 2 * 1024 * 1024
MAX_RECORD = 1024
MAX_PAGE = 128
MAX_BATCH = 64
MAX_U64 = (1 << 64) - 1
ENDPOINT = r"kj-live-v1-[1-9][0-9]{0,9}"
OPAQUE_ID = r"[0-9a-f]{64}"
PIPE_ROOT = "\\\\.\\pipe\\"

MESSAGES = {
    "writer_required": "Save a writable copy in the desktop first.",
    "checkpoint_required": "Checkpoint the working revision before switching.",
    "io": "The project store could not complete the request.",
    "device": "KJ has no usable audio output.",
    "empty": "The project has no playback extent.",
    "plan": "KJ has no usable playback plan.",
    "unsupported": "The selected desktop does not advertise this capability.",
    "audio_uncertain": "Submission may have been admitted. List your jobs before submitting again.",
    "runtime_uncertain": "The control reply was lost. Observe the shared transport before deciding on a new action.",
    "arguments": "Check the tool arguments and discover the operation's fields.",
    "busy": "The adapter or desktop is busy. Wait before trying again.",
    "conflict": "Read the current session revision and plan again. Discard mixed query pages.",
    "duplicate_request": "The live write identifier has already been used.",
    "format": "The live request does not match the supported schema.",
    "history": "No shared history entry is available in that direction.",
    "internal": "The adapter or desktop could not complete the request.",
    "invalid": "The supplied values are outside the allowed domain.",
    "limit": "The request exceeds a live protocol limit.",
    "method": "The desktop does not implement this live method.",
    "missing": "The referenced entity or job is unavailable.",
    "pending": "Approve the request in KJ's Session menu, then check session status.",
    "denied": "The musician denied the connection request.",
    "expired": "The pending pairing or grant expired. Request access again if appropriate.",
    "revoked": "The musician revoked the grant.",
    "permission": "This operation requires the corresponding permission from the musician.",
    "session": "The specified session is stale or unbound. Select the intended endpoint explicitly.",
    "unavailable": "The selected Windows named pipe is unavailable.",
    "unauthorized": "The desktop no longer recognizes the grant.",
    "uncertain": "A write receipt is missing. Inspect current state before resolving the write.",
    "timeout": "The local IPC response deadline elapsed.",
    "response": "The desktop returned a malformed or uncorrelated response.",
    "version": "The live protocol or operation API version is unsupported.",
}


class LiveError(Exception):
    def __init__(self, code: str, *, sent: bool = False):
        self.code = code
        self.sent = sent
        super().__init__(MESSAGES[code])


def quote_text(value: str, maximum: int) -> str:
    if not isinstance(value, str) or not value.strip(" "):
        raise LiveError("arguments")
    try:
        byte_count = len(value.encode("utf-8"))
    except UnicodeError:
        raise LiveError("arguments") from None
    if byte_count > maximum or re.search(r"[\x00-\x1f\x7f-\x9f]", value):
        raise LiveError("arguments")
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def request_frame(
    request_id: int, method: str, session: str = "-", ticket: str = "-",
    fields: str = "", records: tuple[str, ...] = (),
) -> bytes:
    header = f"KJ-LIVE 1 {request_id} {method} {session} {ticket}"
    if fields:
        header += " " + fields
    lines = (header, "KJ-EDIT 1", *records) if records else (header,)
    encoded = [line.encode("utf-8") for line in lines]
    if any(len(line) > MAX_RECORD for line in encoded):
        raise LiveError("limit")
    data = b"\n".join(encoded) + b"\n"
    if len(data) > MAX_REQUEST:
        raise LiveError("limit")
    return struct.pack("<I", len(data)) + data


def decode_result(data: bytes, request_id: int) -> dict:
    try:
        reply = json.loads(data.decode("utf-8"))
        if (
            not isinstance(reply, dict) or type(reply.get("protocol")) is not int
            or reply["protocol"] != 1 or reply.get("id") != str(request_id)
        ):
            raise ValueError()
        if reply.get("ok") is True and isinstance(reply.get("result"), dict):
            return reply["result"]
        if reply.get("ok") is False and isinstance(reply.get("error"), dict):
            error = reply["error"]
            code = error.get("code")
            reason = error.get("reason")
            if code == "unauthorized" and reason in ("denied", "expired", "revoked"):
                code = reason
            if isinstance(code, str) and code in MESSAGES:
                # The desktop's text is intentionally never forwarded.
                raise LiveError(code, sent=code in ("timeout", "internal"))
        raise ValueError()
    except (ValueError, RecursionError):
        raise LiveError("response", sent=True) from None


class WindowsPipe:
    @staticmethod
    def endpoints() -> list[str]:
        import win32file

        try:
            return sorted({
                PureWindowsPath(item[8]).name
                for item in win32file.FindFilesW(PIPE_ROOT + "kj-live-v1-*")
                if re.fullmatch(ENDPOINT, item[8])
            })
        except OSError:
            return []

    async def exchange(self, endpoint: str, frame: bytes, *, submitted=None) -> bytes:
        if not re.fullmatch(ENDPOINT, endpoint):
            raise LiveError("arguments")
        import pywintypes
        import win32con
        import win32file
        import win32pipe
        import winerror

        connect_by = time.monotonic() + 2.5
        sent = False
        try:
            with anyio.fail_after(10):
                while True:
                    await anyio.lowlevel.checkpoint()
                    try:
                        pipe = win32file.CreateFile(
                            PIPE_ROOT + endpoint, win32con.GENERIC_READ | win32con.GENERIC_WRITE, 0,
                            None, win32con.OPEN_EXISTING,
                            win32con.FILE_FLAG_OVERLAPPED | win32con.SECURITY_SQOS_PRESENT
                            | win32file.SECURITY_IDENTIFICATION, None,
                        )
                        break
                    except pywintypes.error as error:
                        if error.winerror != winerror.ERROR_PIPE_BUSY:
                            raise LiveError("unavailable") from None
                        if time.monotonic() >= connect_by:
                            raise LiveError("busy") from None
                        await anyio.sleep(0.02)
                try:
                    if win32pipe.GetNamedPipeServerProcessId(pipe) != int(endpoint.rsplit("-", 1)[1]):
                        raise LiveError("unavailable")
                    sent = True
                    if submitted is not None:
                        submitted()
                    await self._write(pipe, frame)
                    size = struct.unpack("<I", await self._read(pipe, 4))[0]
                    if not 0 < size <= MAX_RESPONSE:
                        raise LiveError("response", sent=True)
                    result = await self._read(pipe, size)
                    # Closing after reading is also a valid acknowledgement.
                    return result
                finally:
                    pipe.Close()
        except TimeoutError:
            raise LiveError("timeout", sent=sent) from None
        except pywintypes.error:
            raise LiveError("unavailable", sent=sent) from None

    @staticmethod
    async def _transfer(pipe, io, buffer) -> int:
        import pywintypes
        import win32event
        import win32file
        import winerror

        await anyio.lowlevel.checkpoint()
        operation = pywintypes.OVERLAPPED()
        operation.hEvent = win32event.CreateEvent(None, True, False, None)
        status, _ = io(pipe, buffer, operation)
        try:
            if status == winerror.ERROR_IO_PENDING:
                while win32event.WaitForSingleObject(operation.hEvent, 0) == win32event.WAIT_TIMEOUT:
                    await anyio.sleep(0.005)
            return win32file.GetOverlappedResult(pipe, operation, False)
        finally:
            if status == winerror.ERROR_IO_PENDING and win32event.WaitForSingleObject(
                operation.hEvent, 0
            ) == win32event.WAIT_TIMEOUT:
                # This handle has one operation, issued on this event-loop thread.
                # Keep the Python buffer and OVERLAPPED alive until cancellation completes.
                with suppress(pywintypes.error):
                    win32file.CancelIo(pipe)
                with suppress(pywintypes.error):
                    win32file.GetOverlappedResult(pipe, operation, True)

    async def _write(self, pipe, data: bytes) -> None:
        import win32file

        offset = 0
        while offset < len(data):
            count = await self._transfer(pipe, win32file.WriteFile, data[offset:])
            if not count:
                raise LiveError("unavailable", sent=True)
            offset += count

    async def _read(self, pipe, size: int) -> bytes:
        import win32file

        data = bytearray()
        while len(data) < size:
            buffer = win32file.AllocateReadBuffer(min(16384, size - len(data)))
            count = await self._transfer(pipe, win32file.ReadFile, buffer)
            if not count:
                raise LiveError("unavailable", sent=True)
            data.extend(memoryview(buffer)[:count])
        return bytes(data)
