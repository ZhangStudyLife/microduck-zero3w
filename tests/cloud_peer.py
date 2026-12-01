"""A loopback TLS peer for the Doubao WebSocket protocol, using only the standard library."""
import base64
import gzip
import hashlib
import json
import os
from pathlib import Path
import socket
import ssl
import struct
import subprocess
import sys
import tempfile


def read_frame(stream):
    header = stream.read(2)
    assert len(header) == 2 and header[0] == 0x82 and header[1] & 0x80, header
    length = header[1] & 127
    if length >= 126:
        length = int.from_bytes(stream.read(2 if length == 126 else 8), "big")
    mask = stream.read(4)
    data = stream.read(length)
    assert len(mask) == 4 and len(data) == length
    packet = bytes(c ^ mask[i % 4] for i, c in enumerate(data))
    assert packet[0] == 0x11 and int.from_bytes(packet[4:8], "big") == len(packet) - 8
    return packet[1], gzip.decompress(packet[8:])


def response(text, final=False):
    data = gzip.compress(json.dumps({"result": {"text": text}}).encode())
    return bytes([0x11, 0x92 if final else 0x90, 0x11, 0]) + struct.pack(">I", len(data)) + data


def serve(sock, scenario):
    with sock.makefile("rb") as stream:
        assert stream.readline().startswith(b"GET /api/v3/sauc/")
        headers = {}
        for line in iter(stream.readline, b"\r\n"):
            key, value = line.split(b":", 1)
            headers[key.lower()] = value.strip()
        accept = hashlib.sha1(headers[b"sec-websocket-key"] + b"258EAFA5-E914-47DA-95CA-C5AB0DC85B11").digest()
        sock.sendall(b"HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: " +
                     base64.b64encode(accept) + b"\r\n\r\n")
        kind, config = read_frame(stream)
        assert kind == 0x10 and json.loads(config)["audio"]["rate"] == 16000
        ready = response("ready")
        # A full result followed by only the first byte of another frame exercises an interrupted read.
        sock.sendall(bytes([0x82, len(ready)]) + ready + (b"\x82" if scenario == "partial-close" else b""))
        if scenario == "success":
            # SHA-256 of the client's two little-endian PCM blocks, before gzip and masking.
            for seconds, digest in ((10, "670ab4a99ca0da2fbf7e663814608cdcc2f0a0a16f14816603e1e57eb3c10cba"),
                                    (5, "bf6cd311eaf655b3ed13eade8a294b9126785e92ac883416aa55c7dd6be30430")):
                kind, pcm = read_frame(stream)
                assert kind == 0x20 and len(pcm) == 2 * seconds * 16000
                assert hashlib.sha256(pcm).hexdigest() == digest
        if scenario != "partial-close":
            assert read_frame(stream) == (0x22, b"")
        if scenario == "success":
            data = response("雪🦆", True)
            sock.sendall(bytes([0x02, 3]) + data[:3])
            sock.sendall(bytes([0x80, len(data) - 3]) + data[3:])
        elif scenario in ("hang", "partial-close"):
            assert stream.read(1) == b""


def main():
    client, scenario = sys.argv[1:]
    with tempfile.TemporaryDirectory() as tmp, socket.socket() as listener:
        cert, key = Path(tmp) / "cert.pem", Path(tmp) / "key.pem"
        domain = "openspeech.bytedance.com"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-noenc", "-days", "1",
                        "-subj", "/CN=" + domain, "-addext", "subjectAltName=DNS:" + domain,
                        "-keyout", key, "-out", cert], stderr=subprocess.DEVNULL, check=True)
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.load_cert_chain(cert, key)
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(5)
        with subprocess.Popen([client, str(listener.getsockname()[1]), scenario],
                              env={**os.environ, "SSL_CERT_FILE": str(cert)}) as process:
            try:
                tcp, _ = listener.accept()
                with tcp:
                    tcp.settimeout(10)
                    with tls.wrap_socket(tcp, server_side=True) as sock:
                        serve(sock, scenario)
                assert process.wait(timeout=4) == 0
            finally:
                if process.poll() is None:
                    process.kill()


if __name__ == "__main__":
    main()
