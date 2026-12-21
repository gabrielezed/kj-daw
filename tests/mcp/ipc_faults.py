"""Fault injection only, using an independent grant on the disposable desktop."""
import json
import struct
import time
from contextlib import contextmanager

import pywintypes
import winerror
import win32con
import win32file
import win32pipe


@contextmanager
def connection(pid):
    path = rf"\\.\pipe\kj-live-v1-{pid}"
    deadline = time.monotonic() + 2.5
    while True:
        try:
            pipe = win32file.CreateFile(
                path, win32con.GENERIC_READ | win32con.GENERIC_WRITE, 0, None,
                win32con.OPEN_EXISTING, win32con.SECURITY_SQOS_PRESENT | win32file.SECURITY_IDENTIFICATION, None)
            break
        except pywintypes.error as exc:
            if exc.winerror != winerror.ERROR_PIPE_BUSY or time.monotonic() >= deadline:
                raise
            time.sleep(0.01)
    try:
        if win32pipe.GetNamedPipeServerProcessId(pipe) != pid:
            raise RuntimeError("Unexpected verification endpoint")
        yield pipe
    finally:
        pipe.Close()


@contextmanager
def partial_frame(pid):
    with connection(pid) as pipe:
        win32file.WriteFile(pipe, struct.pack("<I", 64) + b"KJ")
        yield


class Faults:
    def __init__(self, pid, session, scopes):
        self.pid = pid
        self.session = session
        self.ticket = "-"
        self.ticket = self.send(1, "session.request-scopes", '"IPC verification" ' + scopes)["ticket"]

    def send(self, sequence, method, fields="", *, error=None, anonymous=False):
        ticket = "-" if anonymous else self.ticket
        body = f"KJ-LIVE 1 {sequence} {method} {self.session} {ticket} {fields}".rstrip().encode() + b"\n"
        with connection(self.pid) as pipe:
            def read(size):
                data = bytearray()
                while len(data) < size:
                    chunk = win32file.ReadFile(pipe, size - len(data))[1]
                    assert chunk
                    data.extend(chunk)
                return data

            win32file.WriteFile(pipe, struct.pack("<I", len(body)) + body)
            size, = struct.unpack("<I", read(4))
            assert 0 < size <= 2 * 1024 * 1024
            reply = json.loads(read(size))
            win32file.WriteFile(pipe, b"\0")
            assert reply["protocol"] == 1 and reply["id"] == str(sequence)
            if error:
                assert not reply["ok"] and reply["error"]["code"] == error
            else:
                assert reply["ok"]
                return reply["result"]
