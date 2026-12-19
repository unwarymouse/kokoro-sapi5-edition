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

All of them make a whole sentence before any of it is heard, so the wait grows with its length. In normal use the wait
for a long first sentence is shorter than shown: both products have a Quick start setting that speaks its first
few words early. It was not part of this test.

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
- **Not included:** the time NVDA, Windows speech and the sound device add, which comes on top for every voice.
- **Speaking pace differs:** for the same passage Piper medium made 35.8 seconds of speech, Piper high 35.3, Kokoro's
  Dagoth Ur 31.8 and Heart 28.3. The CPU figures are per second of speech, so a faster talker gets more text for them.
- A slower computer will show longer times. The order should stay much the same.

To run it again: `python tools/benchmark.py --help`.
