"""Build a small job, run it on two separate local node processes, and check results."""
from contextlib import ExitStack, contextmanager
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile

import lp


@contextmanager
def worker(exe, key):
    cmd = [sys.executable, str(lp.ROOT / "lp.py"), "serve", "--interpreter", str(exe),
           "--bind", "127.0.0.1:0"]
    env = dict(os.environ, LP_KEY=key)
    with subprocess.Popen(cmd, env=env, stdout=subprocess.PIPE, text=True,
                          creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)) as proc:
        try:
            ready = proc.stdout.readline().strip()
            if not ready.startswith("listening on "):
                raise RuntimeError("worker failed to start")
            yield lp.address(ready.split()[-1])
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()


def main():
    bundled = lp.ROOT / ("interpreter.exe" if os.name == "nt" else "interpreter")
    exe = Path(sys.argv[1] if len(sys.argv) > 1 else os.getenv("LP_INTERPRETER") or bundled)
    if not exe.is_file():
        sys.exit("Usage: python demo.py PATH_TO_INTERPRETER")
    key = secrets.token_hex(32)
    with ExitStack() as stack:
        directory = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        out = directory / "square.lbc"
        examples = lp.ROOT / "examples"
        subprocess.run([exe.resolve(), "compile", examples / "square.linked", out], check=True)
        peers = [stack.enter_context(worker(exe.resolve(), key)) for _ in range(2)]
        rows = lp.read_rows(examples / "jobs.jsonl")
        results = list(lp.distribute(peers, key.encode(), out.read_bytes(), rows))
        for row in results:
            print(json.dumps(row))
        values = [int(row["output"]) for row in results]
        if values != [i*i for i in range(1, 9)] or len({row["peer"] for row in results}) != 2:
            raise RuntimeError("unexpected output or peer assignment")
        print(f"PASS: 2 nodes, {len(values)} jobs, sum = {sum(values)}")


if __name__ == "__main__":
    main()
