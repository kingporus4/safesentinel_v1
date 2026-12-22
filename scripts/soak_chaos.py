#!/usr/bin/env python3
"""Bounded soak / health sampler for Safe Sentinel.

Starts a safe-sentinel process with a site config, polls liveness/readiness and
process telemetry from /api/health, then stops it cleanly (SIGTERM) and writes a
JSON report. Intended for pre-release 72-hour soaks and quick local checks.

Example (run for 72 hours, sample every 10 s):
  python3 scripts/soak_chaos.py --binary build/linux-release/bin/safe-sentinel \
      --config /etc/safe-sentinel/sentinel.json --data-dir /var/lib/safe-sentinel \
      --port 18080 --duration 259200 --interval 10 --report soak-report.json
"""
from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import signal
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path


def http_json(url: str, timeout: float = 2.0) -> tuple[int, dict | None]:
    try:
        with urllib.request.urlopen(url, timeout=timeout) as response:
            body = response.read().decode("utf-8", errors="replace")
            try:
                return response.status, json.loads(body)
            except json.JSONDecodeError:
                return response.status, None
    except urllib.error.HTTPError as error:
        return error.code, None
    except Exception:
        return 0, None


def wait_ready(base: str, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status, _ = http_json(base + "/api/health/ready")
        if status == 200:
            return True
        time.sleep(0.2)
    return False


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", default="build/linux-release/bin/safe-sentinel")
    parser.add_argument("--config", required=True)
    parser.add_argument("--data-dir", required=True)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=18080)
    parser.add_argument("--duration", type=float, default=30.0, help="seconds (use 259200 for 72 h)")
    parser.add_argument("--interval", type=float, default=5.0)
    parser.add_argument("--startup-timeout", type=float, default=60.0)
    parser.add_argument("--report", default="soak-report.json")
    parser.add_argument("--console", action="store_true", help="show child stdout/stderr")
    args = parser.parse_args(argv)

    binary = Path(args.binary).resolve()
    if not binary.is_file():
        print(f"binary not found: {binary}", file=sys.stderr)
        return 2
    command = [
        str(binary),
        "--config",
        str(Path(args.config).resolve()),
        "--data-dir",
        str(Path(args.data_dir).resolve()),
        "--bind",
        args.host,
        "--port",
        str(args.port),
    ]
    base = f"http://{args.host}:{args.port}"
    started = time.time()
    proc = subprocess.Popen(
        command,
        stdout=None if args.console else subprocess.DEVNULL,
        stderr=None if args.console else subprocess.DEVNULL,
    )

    samples = []
    health_failures = 0
    ready = wait_ready(base, args.startup_timeout)
    end_at = time.monotonic() + args.duration
    try:
        while time.monotonic() < end_at and proc.poll() is None:
            status, health = http_json(base + "/api/health")
            ok = status == 200 and isinstance(health, dict) and health.get("status") == "ok"
            if not ok:
                health_failures += 1
            system = (health or {}).get("components", {}).get("system", {})
            samples.append(
                {
                    "t_s": round(time.monotonic() - (end_at - args.duration), 3),
                    "utc": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                    "health_status": (health or {}).get("status", "unreachable"),
                    "rss_mb": system.get("rss_mb"),
                    "cpu_percent": system.get("cpu_percent"),
                    "db_size_bytes": system.get("db_size_bytes"),
                    "log_size_bytes": system.get("log_size_bytes"),
                }
            )
            time.sleep(max(0.1, min(args.interval, max(0.0, end_at - time.monotonic()))))
    finally:
        if proc.poll() is None:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(timeout=35)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=10)

    rss_values = [s["rss_mb"] for s in samples if isinstance(s.get("rss_mb"), (int, float))]
    cpu_values = [s["cpu_percent"] for s in samples if isinstance(s.get("cpu_percent"), (int, float))]
    report = {
        "started_at_utc": dt.datetime.fromtimestamp(started, dt.timezone.utc).strftime(
            "%Y-%m-%dT%H:%M:%SZ"
        ),
        "ended_at_utc": dt.datetime.now(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "duration_s": round(time.time() - started, 3),
        "command": command,
        "ready": ready,
        "samples": len(samples),
        "health_failures": health_failures,
        "exit_code": proc.returncode,
        "rss_mb": {
            "avg": round(sum(rss_values) / len(rss_values), 2) if rss_values else None,
            "max": round(max(rss_values), 2) if rss_values else None,
            "first": round(rss_values[0], 2) if rss_values else None,
            "last": round(rss_values[-1], 2) if rss_values else None,
        },
        "cpu_percent": {
            "avg": round(sum(cpu_values) / len(cpu_values), 2) if cpu_values else None,
            "max": round(max(cpu_values), 2) if cpu_values else None,
        },
        "status": "ok" if ready and health_failures == 0 and proc.returncode == 0 else "failed",
        "telemetry": samples,
    }
    Path(args.report).write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(
        f"soak {report['status']}: duration={report['duration_s']}s samples={report['samples']} "
        f"health_failures={report['health_failures']} rss_max_mb={report['rss_mb']['max']} "
        f"exit={report['exit_code']} report={args.report}"
    )
    return 0 if report["status"] == "ok" else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
