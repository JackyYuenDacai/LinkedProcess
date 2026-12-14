from contextlib import contextmanager
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import threading
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import lp

EXE = os.getenv("LP_INTERPRETER")
KEY = secrets.token_bytes(32)


@contextmanager
def node(executable=sys.executable, **kwargs):
    with lp.Node(("127.0.0.1", 0), KEY, executable, **kwargs) as server:
        thread = threading.Thread(target=server.serve_forever, args=(0.02,))
        thread.start()
        try:
            yield server.server_address
        finally:
            server.shutdown()
            thread.join()


class Protocol(unittest.TestCase):
    def test_ping(self):
        with node() as addr:
            self.assertEqual(lp.request(addr, KEY, b"P"), "pong")
            with self.assertRaisesRegex(lp.ProtocolError, "authentication"):
                lp.request(addr, b"x"*32, b"P")
            with self.assertRaisesRegex(lp.JobError, "invalid job"):
                lp.request(addr, KEY, b"Jbad")

    def test_integrity(self):
        left, right = socket.socketpair()
        with left, right:
            lp.send_frame(left, KEY, b"request", b"one", b"data")
            with self.assertRaises(lp.ProtocolError):
                lp.receive_frame(right, KEY, b"request", b"two", lp.time.monotonic()+1)
            left.sendall(b"LPN1\xff\xff\xff\xff")
            with self.assertRaisesRegex(lp.ProtocolError, "header"):
                lp.receive_frame(right, KEY, b"request", b"one", lp.time.monotonic()+1)

    def test_reject_bad_payload(self):
        for args in (None, [1], ["\0"], ["a"*8193]):
            with self.assertRaises(ValueError):
                lp.job(b"LNK\x01", args)
        with self.assertRaises(ValueError):
            lp.job(b"source", [])


@unittest.skipUnless(EXE, "configure LINKED_INTERPRETER for integration")
class Integration(unittest.TestCase):
    def compile(self, source):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d)/"app.lbc"
            subprocess.run([EXE, "compile", "-", out], input=source.encode(), check=True)
            return out.read_bytes()

    def test_order_and_failover(self):
        code = self.compile("int x=int(arg(0));print(x*x);")
        jobs = [[str(x)] for x in range(1, 9)]
        with node(EXE) as a, node(EXE) as b:
            rows = list(lp.distribute([a, b], KEY, code, jobs))
            self.assertEqual([int(r["output"]) for r in rows], [x*x for x in range(1, 9)])
            self.assertEqual(len({r["peer"] for r in rows}), 2)
            with node(EXE) as offline:
                pass
            result = next(lp.distribute([offline, b], KEY, code, [["9"]], timeout=3))
            self.assertEqual(result["output"], "81\n")
            self.assertEqual(result["peer"], "%s:%s" % b)

    def test_errors(self):
        with node(EXE) as addr:
            with self.assertRaisesRegex(lp.JobError, "division by zero"):
                lp.request(addr, KEY, lp.job(self.compile("print(1/0);"), []))
            with self.assertRaises(lp.JobError):
                lp.request(addr, KEY, lp.job(b"LNK\x01", []))
            self.assertEqual(lp.request(addr, KEY, b"P"), "pong")

    def test_unicode(self):
        code = self.compile("print(arg(0));")
        with node(EXE) as addr:
            self.assertEqual(lp.request(addr, KEY, lp.job(code, ["计算节点 🌏"])), "计算节点 🌏\n")

    def test_range_reduction(self):
        examples = lp.ROOT / "examples"
        code = self.compile((examples / "range.linked").read_text(encoding="utf-8"))
        with node(EXE) as a, node(EXE) as b:
            rows = lp.read_rows(examples / "ranges.jsonl")
            results = list(lp.distribute([a, b], KEY, code, rows))
            self.assertEqual(sum(int(r["output"]) for r in results), 50005000)
            self.assertEqual(len({r["peer"] for r in results}), 2)

    def test_timeout(self):
        with node(EXE, job_timeout=0.000001) as addr:
            with self.assertRaisesRegex(lp.JobError, "timed out"):
                lp.request(addr, KEY, lp.job(self.compile("while(true){}"), []))

    def test_cli(self):
        with tempfile.TemporaryDirectory() as d:
            key = secrets.token_hex(32)
            with lp.Node(("127.0.0.1", 0), key.encode(), EXE) as server:
                thread = threading.Thread(target=server.serve_forever, args=(0.02,))
                thread.start()
                try:
                    code = Path(d)/"map.lbc"
                    code.write_bytes(self.compile("int x=int(arg(0));print(x*x);"))
                    rows = Path(d)/"jobs.jsonl"
                    rows.write_text('["1"]\n["2"]\n["3"]\n["4"]\n', encoding="utf-8")
                    output = subprocess.check_output(
                        [sys.executable, str(lp.ROOT/"lp.py"), "map", "--sum",
                         "--peer", "%s:%s" % server.server_address, code, rows],
                        env=dict(os.environ, LP_KEY=key))
                    self.assertEqual(output.strip(), b"30")
                finally:
                    server.shutdown()
                    thread.join()


if __name__ == "__main__":
    unittest.main()
