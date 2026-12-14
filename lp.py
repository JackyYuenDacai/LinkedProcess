"""LinkedProcess node and ordered batch client. Requires the C library and Python 3.9+."""
import argparse
import concurrent.futures
import ctypes as ct
import functools
import hashlib
import hmac
import json
import os
from pathlib import Path
import secrets
import socket
import socketserver
import struct
import subprocess
import sys
import threading
import time

ROOT = Path(__file__).resolve().parent
MAX_FRAME = 5 * 1024 * 1024
MAX_CODE = 4 * 1024 * 1024
MAX_ARGS = 8192


class ProtocolError(Exception):
    pass


class JobError(Exception):
    pass


@functools.lru_cache(maxsize=1)
def library():
    names = ("linkedprocess.dll", "liblinkedprocess.so", "liblinkedprocess.dylib")
    paths = (ROOT, ROOT / "build" / "Release", ROOT / "build", ROOT / "build" / "Debug")
    path = os.environ.get("LP_LIBRARY") or next(
        (d / name for d in paths for name in names if (d / name).is_file()), None)
    if not path:
        raise OSError("Build LinkedProcess first or set LP_LIBRARY")
    lib = ct.CDLL(str(Path(path).resolve()))
    lib.linked_Header.argtypes = [ct.c_void_p, ct.c_uint32]
    lib.linked_Header.restype = ct.c_ubyte
    lib.linked_Length.argtypes = [ct.c_char_p, ct.POINTER(ct.c_uint32)]
    lib.linked_Length.restype = ct.c_ubyte
    lib.linked_Peer.argtypes = [ct.c_uint64, ct.c_uint32, ct.c_uint32]
    lib.linked_Peer.restype = ct.c_uint32
    return lib


def exact(sock, size, deadline):
    data = bytearray()
    while len(data) < size:
        sock.settimeout(max(0.001, deadline - time.monotonic()))
        if time.monotonic() >= deadline:
            raise TimeoutError("receive timeout")
        chunk = sock.recv(min(size - len(data), 65536))
        if not chunk:
            raise ProtocolError("connection closed")
        data.extend(chunk)
    return bytes(data)


def sign(key, label, nonce, body=b""):
    return hmac.new(key, label + nonce + body, hashlib.sha256).digest()


def send_frame(sock, key, label, nonce, body):
    header = ct.create_string_buffer(8)
    if not 0 < len(body) <= MAX_FRAME or library().linked_Header(header, len(body)):
        raise ProtocolError("invalid frame length")
    sock.sendall(header.raw + sign(key, label, nonce, header.raw + body) + body)


def receive_frame(sock, key, label, nonce, deadline):
    header = exact(sock, 8, deadline)
    size = ct.c_uint32()
    if library().linked_Length(header, ct.byref(size)):
        raise ProtocolError("invalid frame header")
    tag = exact(sock, 32, deadline)
    data = exact(sock, size.value, deadline)
    if not hmac.compare_digest(sign(key, label, nonce, header + data), tag):
        raise ProtocolError("authentication failed")
    return data


def arguments(args):
    if (not isinstance(args, list) or len(args) > 128 or
            any(not isinstance(a, str) or "\0" in a for a in args)):
        raise ValueError("each job requires up to 128 string arguments")
    raw = json.dumps(args, ensure_ascii=False).encode()
    if len(raw) > MAX_ARGS:
        raise ValueError("job arguments exceed 8192 bytes")
    return raw


def job(code, args):
    if not code.startswith(b"LNK\x01") or len(code) > MAX_CODE:
        raise ValueError("expected Linked v1 bytecode (max 4 MiB)")
    raw = arguments(args)
    return b"J" + struct.pack("!I", len(raw)) + raw + code


def execute(executable, payload, timeout):
    if payload == b"P":
        return b"Opong"
    if payload[:1] != b"J" or len(payload) < 9:
        raise ValueError("invalid job")
    n, = struct.unpack_from("!I", payload, 1)
    if n > MAX_ARGS:
        raise ValueError("argument list too long")
    args = json.loads(payload[5:5+n].decode())
    code = payload[5+n:]
    job(code, args)  # validate the received data independently
    env = os.environ.copy()
    env.pop("LP_KEY", None)
    try:
        proc = subprocess.run([executable, "exec", "-", *args], input=code,
                              capture_output=True, timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        return b"Eexecution timed out"
    except OSError:
        return b"Einterpreter unavailable"
    if proc.returncode:
        return b"E" + (proc.stderr[:4096] or b"interpreter failed")
    return b"O" + proc.stdout


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        sock, server = self.request, self.server
        deadline = time.monotonic() + server.io_timeout
        try:
            challenge = exact(sock, 32, deadline)
            nonce = challenge + secrets.token_bytes(32)
            sock.sendall(nonce[32:] + sign(server.key, b"server", nonce))
            payload = receive_frame(sock, server.key, b"request", nonce, deadline)
            try:
                reply = execute(server.executable, payload, server.job_timeout)
            except (ValueError, RecursionError):
                reply = b"Einvalid job"
            sock.settimeout(server.io_timeout)
            send_frame(sock, server.key, b"response", nonce, reply)
        except (OSError, ProtocolError):
            return


class Node(socketserver.ThreadingTCPServer):
    """Bound connections before starting threads or child processes."""
    daemon_threads = False
    request_queue_size = 64

    def __init__(self, address, key, executable, slots=4, job_timeout=10, io_timeout=5):
        library()
        if len(key) < 32 or not 1 <= slots <= 64 or not 0 < job_timeout <= 3600:
            raise ValueError("invalid key, slots or job timeout")
        self.key = key
        self.executable = str(Path(executable).resolve(strict=True))
        if not Path(self.executable).is_file():
            raise ValueError("interpreter must be a file")
        self.capacity = threading.BoundedSemaphore(slots)
        self.job_timeout = job_timeout
        self.io_timeout = io_timeout
        super().__init__(address, Handler)

    def process_request(self, request, client_address):
        if not self.capacity.acquire(blocking=False):
            self.shutdown_request(request)
            return
        try:
            super().process_request(request, client_address)
        except BaseException:
            self.capacity.release()
            raise

    def process_request_thread(self, request, client_address):
        try:
            super().process_request_thread(request, client_address)
        finally:
            self.capacity.release()


def request(addr, key, payload, timeout=20):
    if len(key) < 32:
        raise ValueError("LP_KEY must contain at least 32 bytes")
    deadline = time.monotonic() + timeout
    with socket.create_connection(addr, timeout=timeout) as sock:
        challenge = secrets.token_bytes(32)
        sock.sendall(challenge)
        hello = exact(sock, 64, deadline)
        nonce = challenge + hello[:32]
        if not hmac.compare_digest(hello[32:], sign(key, b"server", nonce)):
            raise ProtocolError("node authentication failed")
        send_frame(sock, key, b"request", nonce, payload)
        reply = receive_frame(sock, key, b"response", nonce, deadline)
    if reply[:1] == b"E":
        raise JobError(reply[1:].decode(errors="replace").strip())
    if reply[:1] != b"O":
        raise ProtocolError("invalid response")
    return reply[1:].decode()


def distribute(peers, key, code, rows, parallelism=4, timeout=20):
    """One in-flight job per client lane. Yield ordered results with bounded buffering."""
    if not peers or not 1 <= parallelism <= 64 or not 0 < timeout <= 3600:
        raise ValueError("invalid peers, parallelism or timeout")
    lib = library()

    def run(index, args):
        payload = job(code, args)
        failed = []
        for attempt in range(len(peers)):
            addr = peers[lib.linked_Peer(index, attempt, len(peers))]
            try:
                output = request(addr, key, payload, timeout)
                return {"id": index, "peer": "%s:%s" % addr, "output": output}
            except (OSError, ProtocolError) as e:
                failed.append("%s:%s" % addr + " " + str(e))
            except JobError as e:
                raise JobError(f"job {index}: {e}") from e
        raise JobError(f"job {index} failed: " + "; ".join(failed))

    from collections import deque
    pending = deque()
    with concurrent.futures.ThreadPoolExecutor(max_workers=parallelism) as pool:
        for index, row in enumerate(rows):
            pending.append(pool.submit(run, index, row))
            if len(pending) >= parallelism:
                yield pending.popleft().result()
        while pending:
            yield pending.popleft().result()


def address(s):
    host, sep, port = s.rpartition(":")
    if not sep or not host or not port.isdecimal() or not 0 <= int(port) <= 65535:
        raise argparse.ArgumentTypeError("expected host:port")
    return host, int(port)


def read_rows(path):
    with open(path, encoding="utf-8") as f:
        for i, line in enumerate(f, 1):
            if not line.strip():
                continue
            try:
                row = json.loads(line)
                arguments(row)
                yield row
            except ValueError as e:
                raise ValueError(f"{path} line {i}: {e}") from e


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    commands = cli.add_subparsers(dest="cmd", required=True)
    commands.add_parser("keygen")
    serve = commands.add_parser("serve")
    serve.add_argument("--bind", type=address, default=("127.0.0.1", 9410))
    bundled = ROOT / ("interpreter.exe" if os.name == "nt" else "interpreter")
    serve.add_argument("--interpreter", default=os.getenv("LP_INTERPRETER") or
                       (str(bundled) if bundled.is_file() else None))
    serve.add_argument("--slots", type=int, default=4)
    serve.add_argument("--timeout", type=float, default=10)
    for name in ("ping", "run", "map"):
        sub = commands.add_parser(name)
        sub.add_argument("--peer", action="append", type=address, required=True)
        sub.add_argument("--timeout", type=float, default=20)
        if name != "ping":
            sub.add_argument("bytecode")
        if name == "map":
            sub.add_argument("rows", help="JSON Lines, one array of string arguments per line")
            sub.add_argument("--parallel", type=int, default=4)
            sub.add_argument("--sum", action="store_true", help="sum integer outputs")
        if name == "run":
            sub.add_argument("args", nargs="*")
    opts = cli.parse_args()
    if opts.cmd == "keygen":
        print(secrets.token_hex(32))
        return
    key = os.getenv("LP_KEY", "").encode()
    if len(key) < 32:
        cli.error("set LP_KEY using keygen (minimum 32 bytes)")
    if not 0 < opts.timeout <= 3600:
        cli.error("timeout must be in (0, 3600]")
    if opts.cmd == "serve":
        if not opts.interpreter:
            cli.error("provide --interpreter or LP_INTERPRETER")
        with Node(opts.bind, key, opts.interpreter, opts.slots, opts.timeout) as server:
            print("listening on %s:%s" % server.server_address, flush=True)
            server.serve_forever()
    elif any(port == 0 for host, port in opts.peer):
        cli.error("peer ports must be nonzero")
    elif opts.cmd == "ping":
        for peer in opts.peer:
            print("%s:%s" % peer, request(peer, key, b"P", opts.timeout))
    else:
        with open(opts.bytecode, "rb") as src:
            code = src.read(MAX_CODE+1)
        if opts.cmd == "run":
            response = next(distribute(opts.peer, key, code, [opts.args], 1, opts.timeout))
            sys.stdout.buffer.write(response["output"].encode())
        else:
            results = distribute(opts.peer, key, code, read_rows(opts.rows), opts.parallel, opts.timeout)
            if opts.sum:
                print(sum(int(result["output"]) for result in results))
            else:
                for result in results:
                    print(json.dumps(result), flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
    except (OSError, ValueError, JobError, ProtocolError) as e:
        sys.exit(f"LinkedProcess: {e}")
