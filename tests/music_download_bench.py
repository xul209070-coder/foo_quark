"""Loopback HTTP Range benchmark for the C++ scheduler and asynchronous WinHTTP transport."""
import argparse
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import subprocess
import tempfile
from threading import Lock, Thread
import time


MIB = 1024 * 1024
SCENARIOS = {
    "fast": (20, 0, False, False),
    "evening": (4, 0, False, False),
    "slow": (0.75, 0, False, False),
    "delayed": (4, 0.4, False, False),
    "uneven": (4, 0, True, False),
    "disconnect": (4, 0, False, True),
    "shared-evening": (4, 0, False, False),
    "no-validator": (20, 0, False, False),
    "changed": (20, 0, False, False),
    "switch": (4, 0.5, False, False),
}
CHECKS = ("no-validator", "changed", "switch")


def handler(size, name, info, lock):
    rate, delay, uneven, disconnect = SCENARIOS[name]
    data = bytes((i * 7 + i // 65521) % 251 for i in range(size))

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *_):
            pass

        def handle(self):
            try:
                super().handle()
            except (ConnectionResetError, ConnectionAbortedError):
                pass

        def reply(self, data):
            value = json.dumps({"status": 200, "code": 0, "data": data}).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(value)))
            self.end_headers()
            self.wfile.write(value)

        def do_POST(self):
            size = int(self.headers["Content-Length"])
            fid = json.loads(self.rfile.read(size))["fids"][0]
            self.reply([{"download_url": f"https://fixture.quark.cn/media/{fid}"}])

        def do_GET(self):
            if "/config?" in self.path:
                self.reply({})
                return
            if "/file/sort?" in self.path:
                self.reply({"list": []})
                return
            match = re.fullmatch(r"bytes=(\d+)-(\d+)", self.headers.get("Range", ""))
            assert match and self.path in ("/media/current", "/media/next")
            lo, hi = map(int, match.groups())
            assert 0 <= lo <= hi < size
            with lock:
                info["ranges"][(self.path, lo)] += 1
                attempt = info["ranges"][(self.path, lo)]
                info["active"] += 1
                info["max_active"] = max(info["max_active"], info["active"])
                info["connections"].add(self.client_address[1])
            try:
                if delay:
                    time.sleep(delay)
                if uneven and self.path.endswith("current") and lo == 0 and attempt == 1:
                    time.sleep(4.0)
                self.send_response(206)
                self.send_header("Content-Length", str(hi - lo + 1))
                self.send_header("Content-Range", f"bytes {lo}-{hi}/{size}")
                if name != "no-validator":
                    self.send_header("ETag", '"fixture-v2"' if name == "changed" and lo else '"fixture-v1"')
                self.end_headers()
                for offset in range(lo, hi + 1, 64 * 1024):
                    block = data[offset:min(hi + 1, offset + 64 * 1024)]
                    body_delay = len(block) / (rate * MIB)
                    if name == "shared-evening":
                        with lock:
                            now = time.monotonic()
                            info["send_at"] = max(now, info.get("send_at", now)) + body_delay
                            body_delay = info["send_at"] - now
                    time.sleep(body_delay)
                    self.wfile.write(block)
                    if disconnect and self.path.endswith("current") and lo == 0 and attempt == 1:
                        self.close_connection = True
                        return
            except OSError:
                pass
            finally:
                with lock:
                    info["active"] -= 1

    return Handler


def run(probe, name, mode, size, rolling):
    info = {"ranges": Counter(), "active": 0, "max_active": 0, "connections": set()}
    lock = Lock()
    with ThreadingHTTPServer(("127.0.0.1", 0), handler(size, name, info, lock)) as server:
        runner = Thread(target=server.serve_forever, daemon=True)
        runner.start()
        try:
            with tempfile.TemporaryDirectory(prefix="foo-quark-network-") as profile:
                result = subprocess.run([probe, str(server.server_port), profile, str(mode), str(size),
                                         name if name in CHECKS else "rolling" if rolling else "full"],
                                        capture_output=True, encoding="utf-8", errors="replace", timeout=100)
                if result.returncode != 0:
                    raise RuntimeError(f"{name} mode {mode}: {result.stderr}")
        finally:
            server.shutdown()
            runner.join()
    row = json.loads(result.stdout)
    if name == "uneven" and mode != 0:
        assert row["head_rescues"] and row["recovered"], row
    row.update(scenario=name, mode=("original", "music-balanced", "music-high")[mode],
               max_concurrent_requests=info["max_active"], loopback_tcp_connections=len(info["connections"]),
               repeated_range_starts=sum(n - 1 for n in info["ranges"].values()))
    print(json.dumps(row), flush=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("probe", type=Path)
    parser.add_argument("--scenario", action="append", choices=SCENARIOS)
    parser.add_argument("--mode", action="append", type=int, choices=(0, 1, 2))
    parser.add_argument("--mib", type=int, default=8)
    parser.add_argument("--rolling", action="store_true", help="exercise a file larger than the 32 MiB test cache")
    args = parser.parse_args()
    if not 1 <= args.mib <= 128:
        parser.error("--mib must be between 1 and 128")
    if args.rolling and args.mib <= 32:
        parser.error("--rolling requires --mib greater than 32")
    for name in args.scenario or SCENARIOS:
        for mode in args.mode or (0, 1, 2):
            if name in CHECKS and mode == 0:
                continue
            run(args.probe.resolve(), name, mode, args.mib * MIB, args.rolling)
