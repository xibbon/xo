"""file send/get over --connect against fake editors (no Godot): an editor with
an older extension, and editors that send a bad get reply. The CLI must stop
before it sends an inline field that the editor ignores, and it must never
replace a local file with a reply that has no content or the wrong size."""

import base64
import json
import socket
import struct
import tempfile
import threading
from pathlib import Path

from harness import check, finish, xo

TOKEN = "fake-token"


class FakeEditor:
    """Answers hello, and answers fileGet/fileSend with `reply`."""

    def __init__(self, features, reply):
        self.features = features
        self.reply = reply
        self.methods = []
        self.server = socket.socket()
        self.server.bind(("127.0.0.1", 0))
        self.server.listen()
        self.endpoint = f"127.0.0.1:{self.server.getsockname()[1]}"
        threading.Thread(target=self._serve, daemon=True).start()

    def _serve(self):
        while True:
            try:
                conn, _ = self.server.accept()
            except OSError:
                return
            threading.Thread(target=self._connection, args=(conn,), daemon=True).start()

    def _connection(self, conn):
        with conn:
            while True:
                header = self._read(conn, 4)
                if header is None:
                    return
                msg = json.loads(self._read(conn, struct.unpack("<I", header)[0]))
                self.methods.append(msg["method"])
                if msg["method"] == "hello":
                    result = {"name": "fake", "endpoint": "tcp:" + self.endpoint, "protocol_version": 1,
                              "capabilities": ["fileGet", "fileSend"]}
                    if self.features is not None:
                        result["features"] = self.features
                else:
                    result = self.reply
                body = json.dumps({"jsonrpc": "2.0", "id": msg.get("id"), "result": result}).encode()
                conn.sendall(struct.pack("<I", len(body)) + body)

    @staticmethod
    def _read(conn, n):
        data = b""
        while len(data) < n:
            chunk = conn.recv(n - len(data))
            if not chunk:
                return None
            data += chunk
        return data

    def close(self):
        self.server.close()


def run(editor, *args):
    return xo("--connect", editor.endpoint, "--token", TOKEN, "file", *args, check=False)


work = Path(tempfile.mkdtemp(prefix="xo-compat-"))
local = work / "icon.png"
ORIGINAL = b"original local bytes"
good = {"godot_path": "res://icon.png", "local_path": str(local), "byte_count": 5,
        "content": base64.b64encode(b"hello").decode()}

# An older extension: no "features" in hello. Nothing may be sent.
old = FakeEditor(None, {"godot_path": "res://icon.png", "local_path": str(local), "byte_count": 0})
local.write_bytes(ORIGINAL)
p = run(old, "get", "res://icon.png", str(local))
check("get from an old extension fails", p.returncode == 1 and "cannot transfer files" in p.stderr, p.stderr)
check("get from an old extension keeps the local file", local.read_bytes() == ORIGINAL)
check("get from an old extension sends no fileGet", "fileGet" not in old.methods, old.methods)
p = run(old, "send", str(local), "res://icon.png")
check("send to an old extension fails", p.returncode == 1 and "cannot transfer files" in p.stderr, p.stderr)
check("send to an old extension sends no fileSend", "fileSend" not in old.methods, old.methods)
old.close()

# A new extension whose get reply has no content.
empty = FakeEditor(["file_inline"], {k: v for k, v in good.items() if k != "content"})
p = run(empty, "get", "res://icon.png", str(local))
check("get with no content fails", p.returncode == 1 and "did not send the file contents" in p.stderr, p.stderr)
check("get with no content keeps the local file", local.read_bytes() == ORIGINAL)
empty.close()

# A get reply whose content does not match byte_count.
short = FakeEditor(["file_inline"], dict(good, byte_count=10))
p = run(short, "get", "res://icon.png", str(local))
check("get with the wrong size fails", p.returncode == 1 and "is not changed" in p.stderr, p.stderr)
check("get with the wrong size keeps the local file", local.read_bytes() == ORIGINAL)
short.close()

# A correct reply.
ok = FakeEditor(["file_inline"], good)
p = run(ok, "get", "res://icon.png", str(local))
check("get with content writes the file", p.returncode == 0 and local.read_bytes() == b"hello", p.stderr)
check("get sends inline", "fileGet" in ok.methods, ok.methods)
ok.close()

finish()
