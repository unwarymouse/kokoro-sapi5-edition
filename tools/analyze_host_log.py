"""Timing statistics from a Kokoro SAPI host log. Usage: python analyze_host_log.py <log> [<date prefix> ...]
Lines: '2026-11-08 13:53:25.003 [pid:tid] req 4: 65 bytes, 1 chunks, status 0, 297 ms' (logged when the request ends;
the duration starts when the worker takes the job, so start = end - ms). Status 0 done, 1 cancelled, 2 error.
The Kokoro backend adds one line per synthesis that produced phonemes ('synth af_heart: 18 chars, 17 tokens, 1 runs,
audio 1350 ms, synth 410 ms, g2p 0.8 ms, first audio 410 ms, rtf 0.304'; older logs lack the g2p field), and the host one when it loaded ('backend loaded in
1417 ms: kokoro (ONNX Runtime 1.32.0, 4 threads), from ...')."""
import re
import statistics
import sys
from collections import defaultdict
from datetime import datetime, timedelta

REQ = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) \[(\d+):(\d+)\] req (\d+): (\d+) bytes, (\d+) chunks, status (\d+), (\d+) ms")
HOST = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) \[(\d+):(\d+)\] (host \S+ serving|backend loaded in (\d+) ms|"
                  r"the \S+ backend failed to load|idle exit|SHUTDOWN|host exiting)")
SYNTH = re.compile(r"^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d{3}) \[(\d+):(\d+)\] synth (\S+): (\d+) chars, (\d+) tokens, (\d+) runs, "
                   r"audio (\d+) ms, synth (\d+) ms, (?:g2p ([\d.]+) ms, )?first audio (\d+) ms, rtf ([\d.]+)")


def pct(values, p):
    if not values:
        return float("nan")
    s = sorted(values)
    k = (len(s) - 1) * p / 100.0
    lo = int(k)
    hi = min(lo + 1, len(s) - 1)
    return s[lo] + (s[hi] - s[lo]) * (k - lo)


def describe(name, values, unit="ms"):
    if not values:
        print(f"  {name}: none")
        return
    print(f"  {name}: n={len(values)}  median {pct(values, 50):.0f}  p75 {pct(values, 75):.0f}  p90 {pct(values, 90):.0f}  "
          f"p99 {pct(values, 99):.0f}  max {max(values):.0f} {unit}")


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__.splitlines()[0])
    path = sys.argv[1]
    days = sys.argv[2:] or None
    reqs = []
    events = []
    synths = []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = REQ.match(line)
            if m:
                end = datetime.strptime(m.group(1), "%Y-%m-%d %H:%M:%S.%f")
                reqs.append({"end": end, "pid": int(m.group(2)), "id": int(m.group(4)), "bytes": int(m.group(5)),
                             "chunks": int(m.group(6)), "status": int(m.group(7)), "ms": int(m.group(8))})
                continue
            m = SYNTH.match(line)
            if m:
                synths.append({"day": m.group(1)[:10], "voice": m.group(4), "chars": int(m.group(5)), "tokens": int(m.group(6)),
                               "runs": int(m.group(7)), "audio": int(m.group(8)), "synth": int(m.group(9)),
                               "g2p": float(m.group(10)) if m.group(10) else None,
                               "first": int(m.group(11)), "rtf": float(m.group(12))})
                continue
            m = HOST.match(line)
            if m:
                events.append((m.group(1), int(m.group(2)), line.rstrip()[24:150]))
    if not reqs:
        print(f"{path}: no request lines (nothing was synthesized while this log was kept)")
        return
    print(f"{path}: {len(reqs)} requests, {reqs[0]['end']} .. {reqs[-1]['end']}")
    by_day = defaultdict(list)
    for r in reqs:
        by_day[r["end"].strftime("%Y-%m-%d")].append(r)
    print("requests per day:", ", ".join(f"{d}: {len(v)}" for d, v in sorted(by_day.items())))
    print("host starts / stops:")
    for ts, pid, text in events:
        if days is None or any(ts.startswith(d) for d in days):
            print(f"  {ts} pid {pid}: {text}")

    for day in (days or sorted(by_day)):
        rs = [r for r in reqs if r["end"].strftime("%Y-%m-%d").startswith(day)]
        if not rs:
            continue
        print(f"\n===== {day}: {len(rs)} requests")
        done = [r for r in rs if r["status"] == 0 and r["chunks"] > 0]
        dropped = [r for r in rs if r["status"] == 1 and r["ms"] == 0 and r["chunks"] == 0]
        cancelled_running = [r for r in rs if r["status"] == 1 and not (r["ms"] == 0 and r["chunks"] == 0)]
        errors = [r for r in rs if r["status"] not in (0, 1)]
        print(f"  finished {len(done)}, cancelled while running {len(cancelled_running)}, cancelled before they started {len(dropped)}, errors {len(errors)}")
        describe("text size of finished requests", [r["bytes"] for r in done], "bytes")
        describe("synthesis time of finished requests", [r["ms"] for r in done])
        ss = [x for x in synths if x["day"].startswith(day)]
        if ss:
            describe("Kokoro: time to first audio", [x["first"] for x in ss])
            describe("Kokoro: real-time factor x 1000 (synthesis time / audio time)", [x["rtf"] * 1000 for x in ss], "")
            g2p = [x["g2p"] for x in ss if x["g2p"] is not None]
            if g2p:
                print(f"  Kokoro: text to phonemes median {pct(g2p, 50):.1f} ms, max {max(g2p):.1f} ms")
            describe("Kokoro: phoneme tokens per synthesis", [x["tokens"] for x in ss], "tokens")
            print(f"  Kokoro: {sum(x['audio'] for x in ss) / 1000:.1f} s of audio in {sum(x['synth'] for x in ss) / 1000:.1f} s; "
                  f"{sum(1 for x in ss if x['runs'] > 1)} syntheses split into more than one run")
        # ms against bytes: least squares
        xs = [r["bytes"] for r in done]
        ys = [r["ms"] for r in done]
        if len(xs) > 10:
            mx, my = statistics.fmean(xs), statistics.fmean(ys)
            sxx = sum((x - mx) ** 2 for x in xs)
            b = sum((x - mx) * (y - my) for x, y in zip(xs, ys)) / sxx if sxx else 0.0
            a = my - b * mx
            print(f"  fit: synthesis ms = {a:.0f} + {b:.2f} x bytes  (so 20 bytes ~ {a + 20 * b:.0f} ms, 100 ~ {a + 100 * b:.0f} ms, 200 ~ {a + 200 * b:.0f} ms)")
        for lo, hi in ((1, 15), (16, 40), (41, 80), (81, 130), (131, 200), (201, 100000)):
            sel = [r["ms"] for r in done if lo <= r["bytes"] <= hi]
            describe(f"  {lo}-{hi if hi < 100000 else '...'} bytes", sel)
        # by hour: ms per byte (requests of 30 bytes or more, to keep the fixed part small)
        print("  by hour (finished requests of 30+ bytes): count, median ms per byte, p90 ms per byte")
        hours = defaultdict(list)
        for r in done:
            if r["bytes"] >= 30:
                hours[r["end"].strftime("%H")].append(r["ms"] / r["bytes"])
        for h in sorted(hours):
            v = hours[h]
            print(f"    {h}h: n={len(v):5d}  median {pct(v, 50):.2f}  p90 {pct(v, 90):.2f}")
        # cancelled while running: the worker stays busy until the sentence is done
        describe("worker time spent on requests that were cancelled while running", [r["ms"] for r in cancelled_running])
        print(f"  total worker time on them: {sum(r['ms'] for r in cancelled_running) / 1000:.1f} s")
        # a request that starts the moment a cancelled one ends was waiting in the queue behind it
        waited = []
        waited_any = []
        prev = None
        for r in rs:
            start = r["end"] - timedelta(milliseconds=r["ms"])
            if prev is not None and prev["pid"] == r["pid"] and not (r["status"] == 1 and r["ms"] == 0 and r["chunks"] == 0):
                gap = (start - prev["end"]).total_seconds() * 1000.0
                if prev["status"] == 1 and prev["ms"] >= 32 and gap <= 32:
                    waited.append(prev["ms"])
                    waited_any.append((r["end"], prev["ms"], prev["bytes"], r["bytes"], r["ms"], r["status"]))
            if not (r["status"] == 1 and r["ms"] == 0 and r["chunks"] == 0):
                prev = r
        describe("requests that started the instant a cancelled one ended (queued behind it): that one's run time", waited)
        over = [w for w in waited if w >= 150]
        print(f"  of those, behind a cancelled run of 150 ms or more: {len(over)}; 300 ms or more: {len([w for w in waited if w >= 300])}; 600 ms or more: {len([w for w in waited if w >= 600])}")
        worst = sorted(waited_any, key=lambda t: -t[1])[:8]
        for end, prev_ms, prev_bytes, b, ms, st in worst:
            print(f"    {end.strftime('%H:%M:%S')}: behind a cancelled {prev_bytes}-byte request that ran {prev_ms} ms; own text {b} bytes took {ms} ms (status {st})")
        # utterance starts: a finished or cancelled-running request whose worker start is more than 400 ms after the previous end
        slow = sorted(done, key=lambda r: -r["ms"])[:8]
        print("  slowest finished requests:")
        for r in slow:
            print(f"    {r['end'].strftime('%H:%M:%S')}: {r['bytes']} bytes, {r['chunks']} chunks, {r['ms']} ms ({r['ms'] / max(1, r['bytes']):.1f} ms per byte)")


if __name__ == "__main__":
    main()
