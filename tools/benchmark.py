"""Measures Piper TTS (SAPI edition) and Kokoro TTS voice hosts side by side: latency, CPU and memory.

    python tools/benchmark.py --out result.json [--rounds 5] [--threads 4 1]
        --kokoro <folder with bin and espeak-ng-data> --kokoro-model <model folder> --kokoro-voices af_heart [...]
        --piper <folder with bin and espeak-ng-data> --piper-voices-dir <folder> --piper-voices <medium id> <high id>

Each voice gets a host process of its own, started here on a private pipe (never the user's), and is asked for speech as
the SAPI engine asks: one SYNTH per sentence. The voices take turns, round by round, so that other work on the computer
weighs on all of them alike. Needs psutil. Logs go to a temporary folder, not the user's.

With --quick-start it measures the Quick start levels instead: first sentences, cut as the SAPI engines cut them.
"""
import argparse
import json
import os
import statistics
import struct
import subprocess
import tempfile
import time
from pathlib import Path

import psutil

HELLO, HELLO_OK, ERROR, SYNTH, AUDIO, DONE = range(1, 7)
SHUTDOWN = 10
TEXTS = {
    "word": "Okay.",
    "short": "The file was saved.",
    "medium": "The old lighthouse keeper climbed the stairs every evening at dusk.",
    "long": "From the top of the tower he could watch the fishing boats coming home to the harbor, one after another, "
            "with their lanterns lit and the gulls circling close behind them.",
}
PASSAGE = [
    "The old lighthouse keeper climbed the stairs every evening at dusk.",
    "From the top, he could watch the fishing boats coming home to the harbor.",
    "It was, he often said, the finest view in the whole world.",
    "On clear nights the light could be seen from twenty miles away.",
    "When the fog came in, he sounded the horn and waited for an answer.",
    "Most of the time there was none, and he went back to his book.",
    "His daughter visited on Sundays and brought fresh bread from the village.",
    "They sat by the window and talked until the lamp had to be lit again.",
]

# First sentences as each engine's build_steps (src/common/speak_plan.cpp) cuts them, taken from that code: a change to
# the cutting needs these looked at again. A piece is its text and Kokoro's join flags (protocol.h kSynthJoinNext 1,
# kSynthJoinPrev 2). Piper TTS has Quick start on or off only, and cuts at a clause mark or not at all.
QUICK_START = {
    "11 words, no comma": {
        "kokoro": {
            "off": [("The old lighthouse keeper climbed the stairs every evening at dusk.", 0)],
            "balanced": [("The old lighthouse keeper", 1), ("climbed the stairs every evening at dusk.", 2)],
            "fastest": [("The old lighthouse keeper", 1), ("climbed the stairs every evening at dusk.", 2)]},
        "piper": {
            "off": [("The old lighthouse keeper climbed the stairs every evening at dusk.", 0)],
            "on": [("The old lighthouse keeper climbed the stairs every evening at dusk.", 0)]}},
    "26 words, no comma": {
        "kokoro": {
            "off": [("The old man who lived beside the river told the children that the boats would not return until the wind "
                     "turned and the rain had stopped.", 0)],
            "balanced": [("The old man who lived beside", 1),
                         ("the river told the children that the boats would not return until the wind turned and the rain "
                          "had stopped.", 2)],
            "fastest": [("The old man who", 1), ("lived beside the river told the children that the boats would not return", 3),
                        ("until the wind turned and the rain had stopped.", 2)]},
        "piper": {
            "off": [("The old man who lived beside the river told the children that the boats would not return until the wind "
                     "turned and the rain had stopped.", 0)],
            "on": [("The old man who lived beside the river told the children that the boats would not return until the wind "
                    "turned and the rain had stopped.", 0)]}},
    "31 words, commas": {
        "kokoro": {
            "off": [(TEXTS["long"], 0)],
            "balanced": [("From the top of the tower", 1),
                         ("he could watch the fishing boats coming home to the harbor, one after another,", 2),
                         ("with their lanterns lit and the gulls circling close behind them.", 0)],
            "fastest": [("From the top of the tower", 1),
                        ("he could watch the fishing boats coming home to the harbor, one after another,", 2),
                        ("with their lanterns lit and the gulls circling close behind them.", 0)]},
        "piper": {
            "off": [(TEXTS["long"], 0)],
            "on": [("From the top of the tower he could watch the fishing boats coming home to the harbor,", 0),
                   ("one after another, with their lanterns lit and the gulls circling close behind them.", 0)]}},
}


def text(s):
    b = s.encode("utf-8")
    return struct.pack("<I", len(b)) + b


class Host:
    def __init__(self, engine, voice, threads, a, logs):
        self.engine, self.voice, self.next_id = engine, voice, 0
        name = f"TTSBenchmark.{os.getpid()}.{engine}.{voice}.{threads}"
        root = Path(a.kokoro if engine == "kokoro" else a.piper)
        exe = root / "bin" / ("KokoroSapiHost.exe" if engine == "kokoro" else "PiperSapiHost.exe")
        where = ["--model-dir", a.kokoro_model] if engine == "kokoro" else ["--voice", voice, "--voices-dir", a.piper_voices_dir]
        command = [str(exe), *where, "--espeak-data", str(root / "espeak-ng-data"), "--pipe", "\\\\.\\pipe\\" + name,
                   "--threads", str(threads), "--idle-seconds", "300"]
        start = time.perf_counter()
        self.process = subprocess.Popen(command, env={**os.environ, "LOCALAPPDATA": logs}, creationflags=subprocess.CREATE_NO_WINDOW)
        while True:
            try:
                self.pipe = open("\\\\.\\pipe\\" + name, "r+b", buffering=0)
                break
            except OSError:
                if time.perf_counter() - start > 30 or self.process.poll() is not None:
                    raise SystemExit(f"{voice}: the host did not start")
                time.sleep(0.002)
        self.ps = psutil.Process(self.process.pid)
        self.send(HELLO, struct.pack("<I", 2 if engine == "kokoro" else 1))
        kind, payload = self.read()
        if kind != HELLO_OK:
            raise SystemExit(f"{voice}: {payload!r}")
        self.ready_ms = (time.perf_counter() - start) * 1000
        self.speak([(TEXTS["short"], 0)])
        self.first_speech_ms = (time.perf_counter() - start) * 1000   # started from nothing to the whole sentence in hand

    def send(self, kind, payload):
        self.pipe.write(struct.pack("<II", len(payload), kind) + payload)

    def exactly(self, n):
        out = b""
        while len(out) < n:
            part = self.pipe.read(n - len(out))
            if not part:
                raise SystemExit(f"{self.voice}: the host closed the pipe")
            out += part
        return out

    def read(self):
        length, kind = struct.unpack("<II", self.exactly(8))
        return kind, self.exactly(length)

    def speak(self, sentences):
        """Speaks (text, join flags) pieces: (ms to the first audio, ms to the end, seconds of audio); the engine's two
        requests in flight. self.gap_ms: silence a listener would get because a piece came after the one before it ended."""
        start, first, audio = time.perf_counter(), None, 0.0
        played_until, self.gap_ms = 0.0, 0.0
        waiting, done = list(sentences), 0
        for _ in range(min(2, len(waiting))):
            self.synth(waiting.pop(0))
        while done < len(sentences):
            kind, payload = self.read()
            if kind == AUDIO:
                now = time.perf_counter()
                _, _, rate, count = struct.unpack_from("<IIII", payload)
                if first is None:
                    first = played_until = now
                self.gap_ms += max(0.0, now - played_until) * 1000
                played_until = max(played_until, now) + count / rate
                audio += count / rate
            elif kind == DONE:
                if struct.unpack("<II", payload)[1] != 0:
                    raise SystemExit(f"{self.voice}: synthesis failed")
                done += 1
                if waiting:
                    self.synth(waiting.pop(0))
            elif kind == ERROR:
                raise SystemExit(f"{self.voice}: {payload!r}")
        return (first - start) * 1000, (time.perf_counter() - start) * 1000, audio

    def synth(self, piece):
        sentence, flags = piece
        self.next_id += 1
        if self.engine == "kokoro":
            body = struct.pack("<IfI", self.next_id, 1.0, flags) + text(self.voice) + text(sentence)
        else:
            body = struct.pack("<IifffI", self.next_id, 0, 1.0, 0.667, 0.8, 0) + text(sentence)
        self.send(SYNTH, body)

    def cpu(self):
        t = self.ps.cpu_times()
        return t.user + t.system

    def memory(self):
        m = self.ps.memory_info()
        return {"working_set": m.rss / 2**20, "private": m.private / 2**20, "peak_working_set": m.peak_wset / 2**20}

    def stop(self):
        self.send(SHUTDOWN, b"")
        self.pipe.close()
        self.process.wait(20)


def summary(values):
    values = sorted(values)
    return {"median": statistics.median(values), "p95": values[min(len(values) - 1, int(len(values) * 0.95))], "min": values[0], "n": len(values)}


def quick_start(a, voices, logs):
    """Every level of every sentence in turn, a.rounds times over."""
    out = {"other_load_percent_before": psutil.cpu_percent(3), "runs": []}
    for threads in a.threads:
        hosts = [Host(engine, voice, threads, a, logs) for engine, voice in voices]
        cases = [{"voice": h.voice, "threads": threads, "text": name, "level": level, "first_ms": [], "gap_ms": [], "cpu_s": 0.0, "audio_s": 0.0}
                 for h in hosts for name, by_engine in QUICK_START.items() for level in by_engine[h.engine]]
        by_voice = {h.voice: h for h in hosts}
        for number in range(a.rounds + 1):   # the first round only warms up
            for c in cases:
                h = by_voice[c["voice"]]
                time.sleep(0.02)
                before = h.cpu()
                first, _, audio = h.speak(QUICK_START[c["text"]][h.engine][c["level"]])
                gap = h.gap_ms
                time.sleep(0.05)
                if number == 0:
                    continue
                c["cpu_s"] += h.cpu() - before
                c["audio_s"] += audio
                c["first_ms"].append(first)
                c["gap_ms"].append(gap)
        for h in hosts:
            h.stop()
        for c in cases:
            c["first_ms"] = summary(c["first_ms"])
            c["gap_ms"] = summary(c["gap_ms"])
            c["cpu_s"] /= a.rounds
            c["audio_s"] /= a.rounds
            print("%d threads  %-27s %-19s %-9s first %5.0f (%5.0f) ms  gap %4.0f (%4.0f) ms  cpu %.3f s  audio %.2f s" % (
                threads, c["voice"], c["text"], c["level"], c["first_ms"]["median"], c["first_ms"]["p95"], c["gap_ms"]["median"],
                c["gap_ms"]["p95"], c["cpu_s"], c["audio_s"]), flush=True)
            out["runs"].append(c)
    out["other_load_percent_after"] = psutil.cpu_percent(3)
    print("other load before/after: %.1f %% / %.1f %%" % (out["other_load_percent_before"], out["other_load_percent_after"]))
    Path(a.out).write_text(json.dumps(out, indent=1), encoding="utf-8")


def main():
    p = argparse.ArgumentParser()
    for name in ("--out", "--kokoro", "--kokoro-model", "--piper", "--piper-voices-dir"):
        p.add_argument(name, required=True)
    p.add_argument("--kokoro-voices", nargs="+", required=True)
    p.add_argument("--piper-voices", nargs="+", required=True)
    p.add_argument("--rounds", type=int, default=5)
    p.add_argument("--threads", type=int, nargs="+", default=[4, 1])
    p.add_argument("--quick-start", action="store_true")
    a = p.parse_args()
    logs = tempfile.mkdtemp(prefix="tts_benchmark_")
    voices = [("piper", v) for v in a.piper_voices] + [("kokoro", v) for v in a.kokoro_voices]
    if a.quick_start:
        return quick_start(a, voices, logs)
    out = {"cpu_count": psutil.cpu_count(), "other_load_percent_before": psutil.cpu_percent(3), "runs": []}
    for threads in a.threads:
        rows = []
        for engine, voice in voices:
            starts = []   # three times; the last one stays
            for _ in range(3):
                if starts:
                    starts[-1].stop()
                starts.append(Host(engine, voice, threads, a, logs))
            host = starts[-1]
            rows.append({"host": host, "engine": engine, "voice": voice, "threads": threads, "ready_ms": [h.ready_ms for h in starts],
                         "first_speech_ms": [h.first_speech_ms for h in starts], "memory_ready": host.memory(),
                         "latency": {k: [] for k in TEXTS}, "audio_s": {}, "cpu_s": 0.0, "wall_s": 0.0, "audio_total_s": 0.0, "rtf": []})
        for r in rows:   # warm up: every length once
            for t in TEXTS.values():
                r["host"].speak([(t, 0)])
        for _ in range(a.rounds):
            for r in rows:
                for key, t in TEXTS.items():
                    for _ in range(4):
                        time.sleep(0.02)
                        first, _, audio = r["host"].speak([(t, 0)])
                        r["latency"][key].append(first)
                        r["audio_s"][key] = audio
                cpu = r["host"].cpu()
                _, ms, audio = r["host"].speak([(t, 0) for t in PASSAGE])
                time.sleep(0.05)   # the threads' last spin belongs to the passage
                r["cpu_s"] += r["host"].cpu() - cpu
                r["wall_s"] += ms / 1000
                r["audio_total_s"] += audio
                r["rtf"].append(ms / 1000 / audio)
        idle = [r["host"].cpu() for r in rows]
        time.sleep(5)
        for r, before in zip(rows, idle):
            r["idle_cpu_percent_of_a_core"] = (r["host"].cpu() - before) / 5 * 100
            r["memory_after"] = r["host"].memory()
            r["host"].stop()
            del r["host"]
            r["latency"] = {k: summary(v) for k, v in r["latency"].items()}
            r["rtf"] = summary(r["rtf"])
            r["cpu_s_per_audio_s"] = r["cpu_s"] / r["audio_total_s"]
            r["cores_busy_while_synthesizing"] = r["cpu_s"] / r["wall_s"]
            print(json.dumps(r), flush=True)
            out["runs"].append(r)
    out["other_load_percent_after"] = psutil.cpu_percent(3)
    Path(a.out).write_text(json.dumps(out, indent=1), encoding="utf-8")
    print("other load before/after: %.1f %% / %.1f %%; logs in %s" % (out["other_load_percent_before"], out["other_load_percent_after"], logs))


if __name__ == "__main__":
    main()
