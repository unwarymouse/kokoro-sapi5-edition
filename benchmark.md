# Benchmark: Piper medium, Piper high and Kokoro

Measured on 19 December 2026. Three of the four voices are the same speaker, Dagoth Ur, trained for each engine from
the same 24-hour dataset. Heart is one of Kokoro's own voices, for comparison. Kokoro TTS 1.1.3 gave the same results as
1.1.0 did earlier that day, within the few percent that two runs differ by.

## Summary

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| Wait before a short sentence starts | **37 ms** | 174 ms | 308 ms | 209 ms |
| CPU while speaking, share of one core | **4.5 %** | 31 % | 38 % | 38 % |
| Memory, voice loaded | **180 MB** | 182 MB | 444 MB | 428 MB |
| Speed, times faster than it plays | **54×** | 11× | 7× | 7× |

- **Piper medium** is by far the lightest: about 5 to 8 times quicker to start than the others, on a seventh to a
  ninth of the CPU time.
- **Piper high** and **Kokoro** are much closer. Kokoro takes about 20 to 25 % more CPU time per second of speech and
  about 2.4 times the memory. It starts later: by 20 to 100 % on short texts, by 10 to 20 % on long ones.
- All of them use no measurable CPU when silent.
- **Quick start** makes Kokoro start a long sentence in 0.2 to 0.4 seconds instead of about 1 (see below). With it,
  Kokoro starts long sentences sooner than Piper high.

This measures cost only, not how good the voices sound.

## Latency

Time from the request to the first audio, in milliseconds: median, and in brackets the 95th percentile, of 20 requests.
Automatic setting, 4 threads.

| Text | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| One word ("Okay.") | 22 (24) | 104 (109) | 210 (258) | 167 (172) |
| Short sentence, 4 words | 37 (39) | 174 (190) | 308 (314) | 209 (236) |
| Medium sentence, 11 words | 85 (88) | 407 (443) | 549 (570) | 477 (528) |
| Long sentence, 31 words | 206 (217) | 1010 (1138) | 1093 (1110) | 1200 (1284) |

All of them make a whole sentence before any of it is heard, so the wait grows with its length. These are the times with
Quick start off.

### Quick start

Quick start cuts the first sentence of a request and speaks its first part while the rest is being made. Kokoro has three
levels (Voice tab; Balanced is the default). Piper has only on (the default) and off, as a registry value.

Time to the first audio in milliseconds: median, and in brackets the 95th percentile, of 10 requests, 4 threads.

| First sentence | Level | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|---|
| 11 words, no comma | Off | 84 (86) | 387 (423) | 532 (567) | 464 (480) |
| | Balanced (Piper: on) | 83 (91) | 390 (421) | **280** (290) | **209** (212) |
| | Fastest | | | 282 (287) | 209 (213) |
| 26 words, no comma | Off | 165 (176) | 769 (806) | 875 (894) | 975 (1010) |
| | Balanced (Piper: on) | 165 (171) | 762 (815) | **360** (371) | **242** (248) |
| | Fastest | | | **264** (270) | **194** (200) |
| 31 words, commas | Off | 201 (208) | 954 (995) | 1067 (1081) | 1164 (1192) |
| | Balanced (Piper: on) | **91** (97) | **428** (469) | **291** (294) | **205** (210) |
| | Fastest | | | 292 (295) | 206 (214) |

- **Balanced and Fastest are often the same.** Both keep at least four words on each side of a cut, and in two of these
  three sentences they cut at the same place. Where they differed, Fastest started 50 to 100 ms sooner.
- **Piper cuts only at a comma or similar mark**, so its setting changes nothing in a sentence without one.
- **Short sentences** ("The file was saved.") are never cut, at any level.

What it costs, for the whole sentence:

| Kokoro, 31 words | Off | Balanced | Fastest |
|---|---|---|---|
| Dagoth Ur: CPU seconds | 3.17 | 3.71 | 3.68 |
| Dagoth Ur: seconds of speech | 8.2 | 10.2 | 10.2 |
| Heart: CPU seconds | 3.47 | 3.29 | 3.29 |
| Heart: seconds of speech | 9.3 | 8.9 | 8.9 |

- **Dagoth Ur speaks more slowly when cut:** the same words took 18 to 30 % longer in the three sentences, and 13 to 28 %
  more CPU time. Heart took 4 to 6 % less time to say them, and its CPU time changed by -5 to +13 %. Only a request's first
  sentence is affected.
- **No gaps on this computer:** with 4 threads the next part was always ready before the one before it ended.
- **On a slow computer there can be one.** Limited to 1 thread (2 requests each), Heart paused for 0.2 to 0.3 seconds in the
  26-word sentence, at both levels. The other sentences, Dagoth Ur and Piper had no gaps.

### Starting the voice

Time after the voice host has been closed (it closes after ten idle minutes), in milliseconds, median of three starts.

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| Model loaded | 870 | 950 | 574 | 612 |
| First short sentence ready | 920 | 1151 | 1395 (see below) | 824 |

The Dagoth Ur figure is too high for normal use: the test host loaded Kokoro's own model first and his second. With
Dagoth Ur as the active voice only his model is loaded, which should come close to Heart's time (not measured).

## CPU

Eight sentences, five times over.

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| **4 threads (automatic)** | | | | |
| CPU seconds per second of speech | 0.045 | 0.309 | 0.385 | 0.375 |
| The same, as a share of all 32 logical processors | 0.14 % | 0.97 % | 1.20 % | 1.17 % |
| Cores busy during the bursts of work | 2.4 | 3.4 | 2.8 | 2.8 |
| Seconds of work per second of speech | 0.018 | 0.091 | 0.137 | 0.134 |
| **1 thread** | | | | |
| CPU seconds per second of speech | 0.037 | 0.255 | 0.334 | 0.319 |
| Seconds of work per second of speech | 0.037 | 0.257 | 0.334 | 0.318 |
| Wait before a short sentence, ms | 71 | 504 | 738 | 493 |
| **Silent** | 0 | 0 | 0 | 0 |

The work comes in short bursts ahead of the sound; the shares above are averages over the time the speech plays. Even on
one thread every voice is about three times faster or more than it plays on this computer.

## Memory

Megabytes, 4 threads.

| | Piper medium | Piper high | Kokoro (Dagoth Ur) | Kokoro (Heart) |
|---|---|---|---|---|
| In use (working set) | 180 | 182 | 444 | 428 |
| Private to the process | 172 | 174 | 441 | 422 |
| Highest during the test | 333 | 398 | 963 (two models) | 658 |
| Model file on disk | 64 | 114 | 326 | 326 |

- The peak is reached while a long sentence is being made.
- Dagoth Ur's peak includes Kokoro's own model, which the test host loaded first. When you switch between an added voice
  and one of Kokoro's own, both stay loaded (about 750 MB) until one has been unused for a minute and the other speaks.

## How it was measured

- **Computer:** AMD Ryzen 9 9950X3D (16 cores, 32 logical processors), 64 GB of memory, Windows 10 Pro. It was in normal
  use; other programs took 1 to 2 % of the processor before and after each part, but 10 % just before the first.
- **Versions:** Piper TTS SAPI edition 1.7.2 and Kokoro TTS SAPI edition 1.1.3, processor only, no graphics card.
- **Voices:** `en_US-dagothur_s-medium`, `en_US-dagothur_s_high-high`, `am_dagothur_kokoro`, `af_heart`.
- **Method:** each voice had a voice host of its own, asked for one sentence at a time. The voices took
  turns, so that other work on the computer affected all of them alike.
- **Quick start:** the sentences were cut where each product's own code cuts them, and the parts sent as the SAPI engine
  sends them, two at a time. A gap is counted when a part arrives after the one before it would have finished playing.
- **Not included:** the time NVDA, Windows speech and the sound device add, which comes on top for every voice.
- **Speaking pace differs:** for the same passage Piper medium made 35.5 seconds of speech, Piper high 35.7, Kokoro's
  Dagoth Ur 31.8 and Heart 28.3. The CPU figures are per second of speech, so a faster talker gets more text for them.
- A slower computer will show longer times. The order should stay much the same.

To run it again: `python tools/benchmark.py --help`.
