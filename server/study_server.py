#!/usr/bin/env python3
"""Companion receiver for the ESP32 RFID desk study tracker.

Standard library only. Runs a tiny HTTP server that:
  * accepts POST /events  (JSON object or array, header X-Auth-Token)
  * de-duplicates on event_id (the device retries, so duplicates are normal)
  * appends every event to   data/events.jsonl   (raw log)
  * appends each finished session to   data/sessions.csv
  * serves a small dashboard at GET /  and JSON totals at GET /api/summary

Usage:
  python study_server.py serve --token YOUR_TOKEN [--port 5005] [--data ./data]
  python study_server.py summary [--days 7] [--data ./data]
"""
import argparse
import csv
import datetime as dt
import html
import json
import os
import sys
import threading
from collections import defaultdict
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

SESSION_FIELDS = [
    "date", "start_local", "end_local", "tag_name", "study_minutes",
    "break_minutes", "auto_stopped", "time_valid", "session_id", "tag_uid", "device_id",
]
VALID_TYPES = {"session_start", "break_start", "break_end", "session_end"}


def local(ts):
    return dt.datetime.fromtimestamp(int(ts)).astimezone()


class Store:
    def __init__(self, data_dir: Path):
        self.dir = data_dir
        self.dir.mkdir(parents=True, exist_ok=True)
        self.events_path = self.dir / "events.jsonl"
        self.sessions_path = self.dir / "sessions.csv"
        self.lock = threading.Lock()
        self.seen = set()
        self.starts = {}  # session_id -> start timestamp
        if self.events_path.exists():
            with self.events_path.open(encoding="utf-8") as f:
                for line in f:
                    try:
                        ev = json.loads(line)
                    except json.JSONDecodeError:
                        continue
                    self.seen.add(ev.get("event_id"))
                    if ev.get("event_type") == "session_start":
                        self.starts[ev.get("session_id")] = ev.get("timestamp")
        if not self.sessions_path.exists():
            with self.sessions_path.open("w", newline="", encoding="utf-8") as f:
                csv.writer(f).writerow(SESSION_FIELDS)

    def add(self, events):
        accepted = duplicates = rejected = 0
        with self.lock:
            for ev in events:
                if not isinstance(ev, dict) or not ev.get("event_id") \
                        or ev.get("event_type") not in VALID_TYPES \
                        or not isinstance(ev.get("timestamp"), int):
                    rejected += 1
                    print(f"[rejected] {ev!r}", file=sys.stderr)
                    continue
                if ev["event_id"] in self.seen:
                    duplicates += 1
                    continue
                ev["received_at"] = dt.datetime.now().astimezone().isoformat(timespec="seconds")
                with self.events_path.open("a", encoding="utf-8") as f:
                    f.write(json.dumps(ev, ensure_ascii=False) + "\n")
                self.seen.add(ev["event_id"])
                accepted += 1
                if ev["event_type"] == "session_start":
                    self.starts[ev.get("session_id")] = ev["timestamp"]
                elif ev["event_type"] == "session_end":
                    self._write_session(ev)
                print(f"[event] {ev['event_type']:<13} {ev.get('tag_name','')} "
                      f"{local(ev['timestamp']):%Y-%m-%d %H:%M:%S}")
        return accepted, duplicates, rejected

    def _write_session(self, ev):
        study = int(ev.get("duration_seconds", 0))
        brk = int(ev.get("break_seconds", 0))
        end = ev["timestamp"]
        start = self.starts.pop(ev.get("session_id"), None)
        if start is None or not ev.get("time_valid", True) or start > end:
            start = end - study - brk
        row = {
            "date": f"{local(start):%Y-%m-%d}",
            "start_local": f"{local(start):%Y-%m-%d %H:%M:%S}",
            "end_local": f"{local(end):%Y-%m-%d %H:%M:%S}",
            "tag_name": ev.get("tag_name", ""),
            "study_minutes": round(study / 60, 1),
            "break_minutes": round(brk / 60, 1),
            "auto_stopped": bool(ev.get("auto_stopped", False)),
            "time_valid": bool(ev.get("time_valid", True)),
            "session_id": ev.get("session_id", ""),
            "tag_uid": ev.get("tag_uid", ""),
            "device_id": ev.get("device_id", ""),
        }
        with self.sessions_path.open("a", newline="", encoding="utf-8") as f:
            csv.DictWriter(f, fieldnames=SESSION_FIELDS).writerow(row)

    def sessions(self):
        with self.sessions_path.open(newline="", encoding="utf-8") as f:
            return list(csv.DictReader(f))


def summarize(rows, days):
    today = dt.date.today()
    per_day = defaultdict(float)
    per_tag = defaultdict(float)
    cutoff = today - dt.timedelta(days=days - 1)
    for r in rows:
        d = dt.date.fromisoformat(r["date"])
        if d >= cutoff:
            mins = float(r["study_minutes"])
            per_day[d.isoformat()] += mins
            per_tag[r["tag_name"]] += mins
    daily = [{"date": (cutoff + dt.timedelta(days=i)).isoformat(),
              "minutes": round(per_day[(cutoff + dt.timedelta(days=i)).isoformat()], 1)}
             for i in range(days)]
    return {
        "today_minutes": round(per_day[today.isoformat()], 1),
        "period_days": days,
        "period_minutes": round(sum(per_day.values()), 1),
        "daily": daily,
        "by_tag": {k: round(v, 1) for k, v in sorted(per_tag.items())},
    }


def hm(minutes):
    m = int(round(minutes))
    return f"{m // 60}h{m % 60:02d}m"


def dashboard_html(store):
    rows = store.sessions()
    s = summarize(rows, 14)
    peak = max([d["minutes"] for d in s["daily"]] + [1])
    bars = "".join(
        f"<tr><td>{d['date'][5:]}</td><td><div class='bar' style='width:{d['minutes'] / peak * 100:.0f}%'></div></td>"
        f"<td>{hm(d['minutes'])}</td></tr>" for d in s["daily"])
    recent = "".join(
        f"<tr><td>{html.escape(r['start_local'])}</td><td>{html.escape(r['tag_name'])}</td>"
        f"<td>{hm(float(r['study_minutes']))}</td><td>{hm(float(r['break_minutes']))}</td>"
        f"<td>{'auto-stop' if r['auto_stopped'] == 'True' else ''}</td></tr>"
        for r in reversed(rows[-20:]))
    return f"""<!doctype html><meta charset=utf-8><meta http-equiv=refresh content=60>
<title>Study tracker</title>
<style>body{{font:15px system-ui;max-width:720px;margin:2em auto;padding:0 1em;color:#222}}
table{{border-collapse:collapse;width:100%;margin-bottom:2em}}td,th{{padding:4px 8px;text-align:left}}
.bar{{background:#4a7;height:12px;border-radius:3px;min-width:1px}}h1{{margin-bottom:0}}
.big{{font-size:2.2em;font-weight:600}}</style>
<h1>Study tracker</h1><p>Today <span class=big>{hm(s['today_minutes'])}</span>
&nbsp; · &nbsp; last 14 days {hm(s['period_minutes'])}</p>
<h3>Last 14 days</h3><table>{bars}</table>
<h3>Recent sessions</h3><table><tr><th>Start</th><th>Tag</th><th>Study</th><th>Break</th><th></th></tr>{recent}</table>"""


def make_handler(store, token):
    class Handler(BaseHTTPRequestHandler):
        def _send(self, code, body, ctype="application/json"):
            data = body.encode() if isinstance(body, str) else json.dumps(body).encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

        def do_POST(self):
            if self.path != "/events":
                return self._send(404, {"error": "not found"})
            if self.headers.get("X-Auth-Token") != token:
                return self._send(401, {"error": "bad token"})
            try:
                length = int(self.headers.get("Content-Length", 0))
                payload = json.loads(self.rfile.read(length) or b"null")
            except (ValueError, json.JSONDecodeError):
                return self._send(400, {"error": "invalid JSON"})
            events = payload if isinstance(payload, list) else [payload]
            accepted, dups, rejected = store.add(events)
            # Always 200 for parseable batches: a 4xx would make the device retry
            # a bad event forever and block everything queued behind it.
            self._send(200, {"ok": True, "accepted": accepted,
                             "duplicates": dups, "rejected": rejected})

        def do_GET(self):
            if self.path == "/":
                return self._send(200, dashboard_html(store), "text/html; charset=utf-8")
            if self.path.startswith("/api/summary"):
                return self._send(200, summarize(store.sessions(), 7))
            self._send(404, {"error": "not found"})

        def log_message(self, fmt, *args):  # keep the console quiet
            pass

    return Handler


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sv = sub.add_parser("serve")
    sv.add_argument("--host", default="0.0.0.0")
    sv.add_argument("--port", type=int, default=5005)
    sv.add_argument("--token", default=os.environ.get("STUDY_TOKEN"))
    sv.add_argument("--data", default=str(Path(__file__).with_name("data")))
    sm = sub.add_parser("summary")
    sm.add_argument("--days", type=int, default=7)
    sm.add_argument("--data", default=str(Path(__file__).with_name("data")))
    args = ap.parse_args()

    store = Store(Path(args.data))
    if args.cmd == "summary":
        s = summarize(store.sessions(), args.days)
        for d in s["daily"]:
            print(f"{d['date']}  {hm(d['minutes']):>7}  {'#' * int(d['minutes'] // 15)}")
        print(f"\nTotal {hm(s['period_minutes'])} over {args.days} days")
        for tag, mins in s["by_tag"].items():
            print(f"  {tag:<12} {hm(mins)}")
        return

    if not args.token:
        ap.error("--token (or STUDY_TOKEN env var) is required; it must match AUTH_TOKEN in config.h")
    srv = ThreadingHTTPServer((args.host, args.port), make_handler(store, args.token))
    print(f"Listening on http://{args.host}:{args.port}  (dashboard: http://localhost:{args.port}/)")
    print(f"Logging to {store.dir.resolve()}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
