# The Lantern Keeper — ReadAlong fixture

A tiny, fully original, CC0-dedicated read-along fixture for exercising EPUB 3
Media Overlays, word-level timing JSON, a Storyteller-style transcript, and the
two mismatch directions any packer/aligner must report:

1. **Narration with no book text** — a spoken bridge between the chapters
   ("The story continues.") that is *not* in the EPUB.
2. **Book text with no narration** — one EPUB sentence (`s2-3`) that is
   deliberately left un-narrated and has no timing in `words.json` or
   `storyteller_sample.json`.

The committed files in `fixture/src/` are the source of truth and can be
inspected without regenerating. `fixture/make_fixture.py` regenerates them
byte-for-byte on the same machine (see caveats below).

## License / provenance (CC0)

Everything here — the story text, the EPUB structure, the CSS, the JSON files,
and the narration audio — is original work created for this fixture and
dedicated to the public domain under **CC0 1.0 Universal**
(https://creativecommons.org/publicdomain/zero/1.0/). No real book text, no
copyrighted audio, no DRM, no third-party assets. The narration is synthesized
locally with macOS `say` (Samantha voice); no human recording was used.

## Files

```
fixture/
  make_fixture.py            generator (stdlib + say + ffmpeg/ffprobe-free ffmpeg use)
  .gitignore                 ignores .tmp/ regeneration dirs
  src/
    the-lantern-keeper.epub  EPUB 3.0 with Media Overlays; embeds narration.mp3
    narration.mp3            44.1 kHz mono MP3, 128 kbps CBR, 48,624 ms
    words.json               word timings in ms + cue-like spans
    storyteller_sample.json  Storyteller / ghost-story style transcript (seconds)
    README.md                this file
```

### EPUB layout (`src/the-lantern-keeper.epub`)

```
mimetype                               stored, first, uncompressed ("application/epub+zip")
META-INF/container.xml                 points at OEBPS/package.opf
OEBPS/package.opf                      EPUB 3.0 metadata, manifest, spine, media-overlay attrs
OEBPS/nav.xhtml                        EPUB 3 navigation document
OEBPS/style.css                        minimal stylesheet
OEBPS/ch01.xhtml                       chapter 1, sentences in <span id="s1-N" class="sentence">
OEBPS/ch02.xhtml                       chapter 2, sentences in <span id="s2-N" class="sentence">
OEBPS/overlays/ch01.smil               Media Overlay for ch01 (5 <par> pairs)
OEBPS/overlays/ch02.smil               Media Overlay for ch02 (4 <par> pairs; s2-3 omitted)
OEBPS/audio/narration.mp3              byte-identical copy of src/narration.mp3
```

`package.opf` declares `media-overlay="overlay1"` on `ch01` and
`media-overlay="overlay2"` on `ch02`, plus `media:duration` metadata for each
overlay (25.362 s and 19.649 s; total 45.011 s = sum of the two overlays, which
excludes the silent gaps and the unmatched bridge). SMIL chapters reference
audio as `../audio/narration.mp3` and text as `../chNN.xhtml#sN-M`. Clip times
use the SMIL clock form `0:00:SS.mmm` and are identical to the sentence
`start_ms`/`end_ms` values in `words.json`.

## The story (original, 2 chapters, 10 sentences)

**Chapter 1 — The Light on the Point** (`ch01`, 5 sentences, all narrated)

| id | sentence | words | start_ms | end_ms | dur_ms | docs text_id |
|---|---|---|---:|---:|---:|---|
| s1-1 | Every evening, just as the sun slipped behind the hills, Mara climbed the winding path to the old stone lighthouse. | 20 | 0 | 6888 | 6888 | `ch01-d6676374` |
| s1-2 | She carried a small brass lantern carefully in her right hand. | 11 | 7488 | 11128 | 3640 | `ch01-64053380` |
| s1-3 | At the top of the tower, she trimmed the wick and lit the great lamp. | 15 | 11728 | 15396 | 3668 | `ch01-8faeb1be` |
| s1-4 | Its warm golden beam swept slowly across the quiet harbor and the sleeping boats. | 14 | 15996 | 20777 | 4781 | `ch01-d3587a25` |
| s1-5 | The fishermen on the shore knew that the lantern keeper was watching over them. | 14 | 21377 | 25362 | 3985 | `ch01-231c2617` |

**Between chapters** (audio only)

| item | start_ms | end_ms | dur_ms | notes |
|---|---:|---:|---:|---|
| gap `silent_gap_before_bridge` | 25362 | 26562 | 1200 | exact 1200 ms of digital silence; no words, no EPUB text |
| **UNMATCHED narration** "The story continues." | 26562 | 27975 | 1413 | spoken bridge; in both JSON files and the audio, NOT in the EPUB |
| gap `silent_gap_after_bridge` | 27975 | 28475 | 500 | digital silence before chapter 2 |

**Chapter 2 — A Storm on the Water** (`ch02`, 5 sentences, 4 narrated)

| id | sentence | words | start_ms | end_ms | dur_ms | docs text_id |
|---|---|---|---:|---:|---:|---|
| s2-1 | One cold night, a fierce wind shook the tower and rain tapped on the glass. | 15 | 28475 | 32871 | 4396 | `ch02-c7944c81` |
| s2-2 | Mara kept the flame steady through the long hours while tall waves broke on the rocks below. | 17 | 33471 | 38564 | 5093 | `ch02-9a56caff` |
| s2-3 | She whispered a quiet promise to the dark and restless water. | 11 | — | — | — | `ch02-c7eadac5` |
| s2-4 | Near dawn, a small fishing boat followed the golden beam safely home. | 12 | 39164 | 43543 | 4379 | `ch02-91643b7f` |
| s2-5 | Mara smiled, trimmed the wick, and waited for the next evening. | 11 | 44143 | 48124 | 3981 | `ch02-d4fb6861` |

Tail silence: 48124–48624 ms (500 ms). Total file duration: **48,624 ms**
(2,144,336 decoded samples @ 44.1 kHz = 48,624.4 ms; `ffprobe` reports
48.624 s).

`docs text_id` is `chXX-` + FNV-1a-32 of the normalized line per
`docs/package-format.md` (ASCII lowercase, whitespace collapsed). Note these
are *not* the same as the EPUB span ids (`s1-1`, …) — the EPUB span ids are
what `words.json` `sentence_id` and the SMIL `text src` fragments use.

### Injected anomalies (deliberate)

* **Unmatched narration (audio → no text).** `"The story continues."` is
  spoken between chapters at **26562–27975 ms**. It is absent from the EPUB.
  In `words.json` its three word entries (`The`, `story`, `continues.`) carry
  `"unmatched": true` and no `sentence_id`; in `spans` it appears as
  `{"kind": "unmatched", "label": "spoken_bridge_between_chapters", ...}`. In
  `storyteller_sample.json` it is a normal sentence entry between the chapter
  paragraphs, so a packer aligning the transcript against EPUB text must
  report it as unmatched narration.
* **Silent gap.** Immediately before the bridge, **25362–26562 ms** is exactly
  1200 ms of silence (tagged `kind: "gap"` in `spans`), followed after the
  bridge by another 500 ms of silence (27975–28475 ms, also tagged
  `"gap"`). Neither range has any word entry. If a packer treats everything
  between the last ch01 sentence and the first ch02 sentence as one gap, that
  range is 25362–28475 ms.
* **Unmatched EPUB sentence (text → no audio).** `s2-3` ("She whispered a
  quiet promise to the dark and restless water.") is in `ch02.xhtml` and the
  EPUB nav/spine but has:
  * no audio (the narration moves from `s2-2` to `s2-4` with a normal 600 ms
    pause),
  * no `<par>` in `OEBPS/overlays/ch02.smil`,
  * no entry in `words.json` (`unmatched_epub_sentences: ["s2-3"]`),
  * no entry in `storyteller_sample.json`.

  A packer must report `s2-3` as an EPUB sentence with no timing. Tapping it
  in the engine should not seek.

### Timeline summary

```
s1-1      0      .. 6888      (text, ch01)
s1-2      7488   .. 11128     (text, ch01)            +600 ms pad
s1-3      11728  .. 15396     (text, ch01)            +600 ms pad
s1-4      15996  .. 20777     (text, ch01)            +600 ms pad
s1-5      21377  .. 25362     (text, ch01)            +600 ms pad
gap       25362  .. 26562     (silence, 1200 ms)
bridge    26562  .. 27975     (UNMATCHED narration, 1413 ms)
gap       27975  .. 28475     (silence, 500 ms)
s2-1      28475  .. 32871     (text, ch02)
s2-2      33471  .. 38564     (text, ch02)            +600 ms pad
s2-4      39164  .. 43543     (text, ch02)            +600 ms pad (s2-3 skipped)
s2-5      44143  .. 48124     (text, ch02)            +600 ms pad
tail      48124  .. 48624     (silence, 500 ms)
```

## How the timings are measured

1. Each narrated sentence and the bridge is synthesized separately with
   `say -v Samantha -r 150` (to WAV, 44.1 kHz mono 16-bit), normalized with
   `ffmpeg`, then trimmed in Python to 25 ms before the first sample with
   `|x| >= 350` through 25 ms after the last such sample.
2. Trimmed clips are concatenated into one PCM track with the exact padding
   shown above (600 ms between narrated sentences, 1200 ms before the bridge,
   500 ms after it, 500 ms tail). Sentence `start_ms`/`end_ms` are the sample
   positions of each placed clip, rounded to ms — these are *measured* values,
   not estimates.
3. The PCM is encoded to MP3 (libmp3lame 128 kbps CBR, 44.1 kHz mono, ID3v2.3
   title/artist) and decoded back with `ffmpeg`; the generator aborts unless
   the decoded sample count equals the source sample count (2,144,336). LAME's
   gapless header makes the decoded MP3 clock start at the same sample as the
   source, so the ms timings above apply directly to the MP3.
4. **Word timings** are derived per synthesized clip, relative to its measured
   sentence start: boundaries start character-proportional within the clip and
   are snapped to the midpoint of a nearby internal pause (≥22 ms below
   threshold, within ±140 ms) when one exists, then clamped to be monotonic,
   ≥45 ms, and inside the sentence. First word starts at `start_ms`, last word
   ends at `end_ms`. They are deterministic and good enough for highlighting
   tests, but they are **not** phoneme/forced-alignment accurate (see
   caveats).

## File formats

### `words.json`

```json
{
  "book": {"id": "the-lantern-keeper", "title": "The Lantern Keeper", "language": "en"},
  "audio": {"file": "narration.mp3", "sample_rate": 44100, "channels": 1, "bitrate_kbps": 128},
  "duration_ms": 48624,
  "unmatched_epub_sentences": ["s2-3"],
  "spans": [
    {"kind": "text", "text_id": "s1-1", "chapter_id": "ch01", "start_ms": 0, "end_ms": 6888},
    "...",
    {"kind": "gap", "label": "silent_gap_before_bridge", "start_ms": 25362, "end_ms": 26562},
    {"kind": "unmatched", "label": "spoken_bridge_between_chapters", "text": "The story continues.", "start_ms": 26562, "end_ms": 27975},
    {"kind": "gap", "label": "silent_gap_after_bridge", "start_ms": 27975, "end_ms": 28475},
    "..."
  ],
  "words": [
    {"text": "Every", "start_ms": 0, "end_ms": 359, "sentence_id": "s1-1"},
    "...",
    {"text": "The", "start_ms": 26562, "end_ms": 26772, "unmatched": true},
    {"text": "story", "start_ms": 26772, "end_ms": 27190, "unmatched": true},
    {"text": "continues.", "start_ms": 27190, "end_ms": 27975, "unmatched": true}
  ]
}
```

* `words` has **132** entries: 129 from the 9 narrated EPUB sentences (each
  carries `sentence_id` = the EPUB span id, e.g. `s1-1`) + 3 bridge words
  (tagged `"unmatched": true`, no `sentence_id`). Words are sorted, strictly
  non-overlapping, and never cross a sentence boundary; every sentence's first
  word starts at its `start_ms` and last word ends at its `end_ms`.
* `spans` is an ordered, non-overlapping cue-table-like view (12 entries:
  9 `text`, 2 `gap`, 1 `unmatched`). Only `text` spans have `text_id`.
* `unmatched_epub_sentences` lists EPUB sentence ids with no timing (`s2-3`).
* No word entry has `start_ms` inside a `gap` span.

### `storyteller_sample.json`

Shaped like a Storyteller / `@storyteller-platform/ghost-story`
transcription JSON (`transcript` string + `timeline` of sentence entries with
nested word entries), so a Storyteller-style packer can consume it directly:

```json
{
  "transcript": "Every evening, ... The story continues. One cold night, ...",
  "timeline": [
    {
      "type": "sentence",
      "text": "Every evening, ...",
      "startTime": 0.0,
      "endTime": 6.888,
      "startOffsetUtf16": 0,
      "endOffsetUtf16": 116,
      "confidence": 1.0,
      "timeline": [
        {"type": "word", "text": "Every", "startTime": 0.0, "endTime": 0.359,
         "startOffsetUtf16": 0, "endOffsetUtf16": 5, "confidence": 1.0}
      ]
    }
  ],
  "language": "en",
  "audioFile": "narration.mp3",
  "duration": 48.624
}
```

* **10** sentence entries, in audio order: `s1-1..s1-5`, the bridge
  (`"The story continues."` at 26.562–27.975 s), then `s2-1`, `s2-2`, `s2-4`,
  `s2-5`.
* Times are **seconds** (rounded to ms), derived from the same timings as
  `words.json`. `startOffsetUtf16`/`endOffsetUtf16` index into `transcript`
  (entries separated by one space; all text is ASCII so UTF-16 == code
  points). The bridge is the 6th timeline entry and is absent from the EPUB.
* `s2-3` is intentionally absent.
* `audioFile`/`duration` are small additions for convenience; the core
  Storyteller fields are `transcript` and `timeline`.

## Regenerating

Requirements: macOS with `say` (Samantha voice installed, or another English
voice), `ffmpeg` with `libmp3lame` on `PATH`, Python 3.9+ (stdlib only). Run
from anywhere:

```sh
python3 fixture/make_fixture.py                  # writes fixture/src/
python3 fixture/make_fixture.py --voice Karen    # choose another installed voice
python3 fixture/make_fixture.py --wav-dir clips/ # reuse existing clips, no `say`
python3 fixture/make_fixture.py --keep-temp      # keep per-clip WAVs in fixture/.tmp/
```

`--wav-dir DIR` expects `<sentence-id>.wav` for each narrated sentence and
`bridge.wav` (e.g. `s1-1.wav`, …, `s2-5.wav`, `bridge.wav`; `s2-3.wav` is not
used). Any sample rate/channel count is converted by `ffmpeg` to 44.1 kHz mono
16-bit, so you can synthesize clips with another TTS engine and still get
measured timings.

What it does: synthesizes per-sentence WAVs → trims → concatenates with the
fixed padding → measures sentence/word timings → encodes `narration.mp3` and
verifies the decoded sample count → writes the EPUB, `words.json`, and
`storyteller_sample.json` → deletes the temp dir.

Determinism: on this machine (`say` Samantha, ffmpeg/libmp3lame as of
2026-12-20) two runs, and a third run using `--wav-dir` with the saved clips,
produced byte-identical outputs:

```
narration.mp3            9afca93c5425a920dc8715fc0b3a77fde8e20016f7bf60809dbec94c881044ca
the-lantern-keeper.epub  5707d779f5048afd7a7ab0e44b05495961318986b98a8c1de592f3b066805d8d
words.json               d560520fa8ea8e1d562633d64088b494d15194a372d7c178744177d0e08c9c59
storyteller_sample.json  2c9113cdc0e84bd73c43dae12e9487503362a5c149805644ff2a919fa16358e9
```

EPUB zip entries use fixed timestamps (2026-12-20 00:00:00) and a fixed
`dcterms:modified`/UUID, so the zip is reproducible.

## Caveats

* **Voice dependence.** `say` voices and their prosody differ across macOS
  versions, and some voices quantize `-r` (with Samantha on this machine
  `-r 150` and `-r 140` produce identical audio while `-r 100` is slower).
  Regenerating with a different OS/voice/rate changes clip lengths and
  therefore every timestamp; the committed `src/` files are the reference.
  The script falls back to another English voice (with a note on stderr) if
  the default Samantha is missing.
* **Word boundaries are heuristic.** Sentence and gap boundaries are measured
  sample positions; word boundaries inside each clip are pause-snapped
  character proportions, not forced alignment. They are monotonic,
  gap-free and inside each sentence, but individual word edges can be off by
  roughly 100–250 ms.
* **MP3 gapless clock.** Timings assume a decoder that honours the LAME/Xing
  gapless header (AVFoundation/AVPlayer, ffmpeg, most modern players). A
  decoder that plays the raw encoder delay would run ~25 ms (1105 samples)
  late; the relative alignment of sentences and words is unchanged.
* **Epubcheck not run.** `epubcheck` is not installed in this environment.
  The generator's output was verified structurally instead: `mimetype` first
  and stored, all XML well-formed, manifest/spine/nav references resolve,
  SMIL `<text>` targets exist in the chapters, clip ranges lie within the
  audio duration, every sentence span has at most one `<par>`, and the
  embedded MP3 equals `src/narration.mp3` byte-for-byte.
* **Not run:** the read-along packer (`readalong_pack.py`) was intentionally
  not invoked; another agent owns it. `docs text_id` values above were
  computed independently from the documented FNV-1a rule.
