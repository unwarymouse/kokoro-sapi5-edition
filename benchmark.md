# Benchmark: Piper medium, Piper high and Kokoro

Measured on 19 December 2026. Three of the four voices are the same speaker, Dagoth Ur, trained for each engine from
the same 24-hour dataset. Heart is one of Kokoro's own voices, for comparison.

## Summary

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| Wait before a short sentence starts | **35 ms** | 169 ms | 298 ms | 203 ms |
| CPU while speaking, share of one core | **4.5 %** | 29 % | 38 % | 37 % |
| Memory, voice loaded | 182 MB | **174 MB** | 443 MB | 427 MB |
| Speed, times faster than it plays | **56×** | 11× | 7× | 8× |

- **Piper medium** is by far the lightest: about 5 to 8 times quicker to start than the others, on a sixth to an eighth
  of the CPU time.
- **Piper high** and **Kokoro** are much closer. Kokoro takes about 25 to 30 % more CPU time per second of speech and
  about 2.5 times the memory. It starts later on short texts and at about the same time on long ones.
- All of them use no measurable CPU when silent.
- **Quick start** makes Kokoro start a long sentence in 0.2 to 0.4 seconds instead of about 1 (see below). With it,
  Kokoro starts long sentences sooner than Piper high.

This measures cost only, not how good the voices sound.

## Latency

Time from the request to the first audio, in milliseconds: median, and in brackets the 95th percentile, of 20 requests.
Automatic setting, 4 threads.

| Text | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| One word ("Okay.") | 22 (25) | 99 (112) | 203 (258) | 161 (175) |
| Short sentence, 4 words | 35 (43) | 169 (192) | 298 (380) | 203 (213) |
| Medium sentence, 11 words | 83 (110) | 400 (511) | 540 (559) | 462 (486) |
| Long sentence, 31 words | 205 (234) | 991 (1157) | 1077 (1183) | 1174 (1283) |

All of them make a whole sentence before any of it is heard, so the wait grows with its length. These are the times with
Quick start off.

### Quick start

Quick start cuts the first sentence of a request and speaks its first part while the rest is being made. Kokoro has three
levels (Voice tab; Balanced is the default). Piper has only on (the default) and off, as a registry value.

Time to the first audio in milliseconds: median, and in brackets the 95th percentile, of 10 requests, 4 threads.

| First sentence | Level | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|---|
| 11 words, no comma | Off | 91 (95) | 396 (427) | 542 (550) | 466 (477) |
| | Balanced (Piper: on) | 90 (94) | 402 (421) | **285** (298) | **213** (230) |
| | Fastest | | | 285 (292) | 209 (219) |
| 26 words, no comma | Off | 171 (181) | 795 (810) | 884 (924) | 992 (1005) |
| | Balanced (Piper: on) | 171 (181) | 782 (828) | **365** (382) | **245** (254) |
| | Fastest | | | **269** (275) | **196** (201) |
| 31 words, commas | Off | 207 (224) | 1002 (1016) | 1076 (1117) | 1188 (1243) |
| | Balanced (Piper: on) | **98** (100) | **438** (466) | **295** (306) | **207** (216) |
| | Fastest | | | 294 (309) | 207 (224) |

- **Balanced and Fastest are often the same.** Both keep at least four words on each side of a cut, and in two of these
  three sentences they cut at the same place. Where they differed, Fastest started 50 to 100 ms sooner.
- **Piper cuts only at a comma or similar mark**, so its setting changes nothing in a sentence without one.
- **Short sentences** ("The file was saved.") are never cut, at any level.

What it costs, for the whole sentence:

| Kokoro, 31 words | Off | Balanced | Fastest |
|---|---|---|---|
| Dagoth Ur: CPU seconds | 3.04 | 3.93 | 3.92 |
| Dagoth Ur: seconds of speech | 8.2 | 10.2 | 10.2 |
| Heart: CPU seconds | 3.49 | 3.35 | 3.28 |
| Heart: seconds of speech | 9.3 | 8.9 | 8.9 |

- **Dagoth Ur speaks more slowly when cut:** the same words took 18 to 30 % longer in the three sentences, and 20 to 33 %
  more CPU time. Heart took 4 to 6 % less time to say them, and its CPU time changed by -6 to +15 %. Only a request's first
  sentence is affected.
- **No gaps on this computer:** with 4 threads the next part was always ready before the one before it ended.
- **On a slow computer there can be one.** Limited to 1 thread (2 requests each), Heart paused for about 0.3 seconds in the
  26-word sentence and under 0.1 in the 31-word one, at both levels. Dagoth Ur and Piper had no gaps.

### Starting the voice

Time after the voice host has been closed (it closes after ten idle minutes), in milliseconds, median of three starts.

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| Model loaded | 804 | 946 | 558 | 564 |
| First short sentence ready | 855 | 1139 | 1327 (see below) | 772 |

The Dagoth Ur figure is too high for normal use: the test host loaded Kokoro's own model first and his second. With
Dagoth Ur as the active voice only his model is loaded, which should come close to Heart's time (not measured).

## CPU

Eight sentences, five times over.

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| **4 threads (automatic)** | | | | |
| CPU seconds per second of speech | 0.045 | 0.294 | 0.382 | 0.367 |
| The same, as a share of all 32 logical processors | 0.14 % | 0.92 % | 1.19 % | 1.15 % |
| Cores busy during the bursts of work | 2.5 | 3.4 | 2.8 | 2.8 |
| Seconds of work per second of speech | 0.018 | 0.088 | 0.135 | 0.133 |
| **1 thread** | | | | |
| CPU seconds per second of speech | 0.037 | 0.256 | 0.333 | 0.322 |
| Seconds of work per second of speech | 0.037 | 0.255 | 0.333 | 0.320 |
| Wait before a short sentence, ms | 71 | 502 | 740 | 494 |
| **Silent** | 0 | 0 | 0 | 0 |

The work comes in short bursts ahead of the sound; the shares above are averages over the time the speech plays. Even on
one thread every voice is at least three times faster than it plays on this computer.

## Memory

Megabytes, 4 threads.

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| In use (working set) | 182 | 174 | 443 | 427 |
| Private to the process | 172 | 172 | 440 | 421 |
| Highest during the test | 337 | 390 | 964 (two models) | 657 |
| Model file on disk | 64 | 114 | 326 | 326 |

- The peak is reached while a long sentence is being made.
- Dagoth Ur's peak includes Kokoro's own model, which the test host loaded first. When you switch between an added voice
  and one of Kokoro's own, both stay loaded (about 750 MB) until one has been unused for a minute and the other speaks.

## How it was measured

- **Computer:** AMD Ryzen 9 9950X3D (16 cores, 32 logical processors), 64 GB of memory, Windows 10 Pro. It was in normal
  use; other programs took 2 to 5 % of the processor before and after.
- **Versions:** Piper TTS SAPI edition 1.7.2 and Kokoro TTS SAPI edition 1.1.0, processor only, no graphics card.
- **Voices:** `en_US-dagothur_s-medium`, `en_US-dagothur_s_high-high`, `am_dagothur_kokoro`, `af_heart`.
- **Method:** each voice had a voice host of its own, asked for one sentence at a time. The voices took
  turns, so that other work on the computer affected all of them alike.
- **Quick start:** the sentences were cut where each product's own code cuts them, and the parts sent as the SAPI engine
  sends them, two at a time. A gap is counted when a part arrives after the one before it would have finished playing.
- **Not included:** the time NVDA, Windows speech and the sound device add, which comes on top for every voice.
- **Speaking pace differs:** for the same passage Piper medium made 35.8 seconds of speech, Piper high 35.3, Kokoro's
  Dagoth Ur 31.8 and Heart 28.3. The CPU figures are per second of speech, so a faster talker gets more text for them.
- A slower computer will show longer times. The order should stay much the same.

To run it again: `python tools/benchmark.py --help`.
