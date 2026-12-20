# Packing the real book (local only, never committed)

The supplied local test book is **Thinking in Systems: A Primer** by Donella
H. Meadows (EPUB + a single 354 MB MP3, 6h 26m 27.7s). It stays in
`~/Downloads` and the generated package/transcripts stay under `private/`
(git-ignored). None of this is redistributed in Git.

## Why a transcript is needed

The folder contains only the EPUB and the MP3. The MP3's ID3v2.3 tag block is
2,187 bytes and holds only `TPE1` (artist), `TSSE` (encoder) and `TIT2` (title);
`ffprobe -show_chapters` reports zero chapters. The EPUB has the text, but no
audio timestamps or Media Overlays. Text alone cannot tell us *when* a
sentence is spoken, so timings were produced locally with speech-to-text and
fuzzy in-order alignment. If you have a separate captions/timings export for
this audiobook, it can be passed to `host/readalong_pack.py` instead
(`words`, `whisper`, `storyteller` or `srt`).

## Reproduce locally

```sh
cd /Users/zeus/hub/ipod-readalong
BOOK="$HOME/Downloads/Thinking in Systems_ A Primer - Donella H. Meadows"
EPUB="$BOOK/Donella H. Meadows - Thinking in Systems_ A Primer (2008)-Chelsea Green Publishing (2008).epub"
AUDIO="$BOOK/Thinking in Systems A Primer.mp3"
mkdir -p private/thinking-in-systems

# 1. 16 kHz mono PCM for whisper.cpp (~708 MB, local only)
ffmpeg -v error -y -i "$AUDIO" -ar 16000 -ac 1 -c:a pcm_s16le \
  private/thinking-in-systems/narration-16k.wav

# 2. Word-level transcript with whisper.cpp (ggml-base, 8 threads; 6m28s here)
whisper-cli -m "$HOME/.whisper-models/ggml-base.bin" \
  -f private/thinking-in-systems/narration-16k.wav \
  -ojf -of private/thinking-in-systems/whisper -t 8 -pp -ml 1 \
  > private/thinking-in-systems/whisper.log 2>&1

# 3. Clean whisper's zero-length / overlapping token chunks into non-overlapping
#    sentence-ish narration windows (3,323 windows, 0.53 s .. 6h26m27.4s)
python3 tools/whisper_windows.py private/thinking-in-systems/whisper.json \
  private/thinking-in-systems/whisper-windows.json

# 4. Strictly in-order alignment against the EPUB (threshold 0.60, window 70).
#    Host extraction + IDs; skipped narration becomes unmatched spans.
python3 tools/align_inorder.py --epub "$EPUB" \
  --transcript private/thinking-in-systems/whisper-windows.json \
  --duration-ms 23187631 --threshold 0.60 --window 70 \
  --out private/thinking-in-systems/inorder-alignment.json

# 5. Pack (chapter-map sets the real chapter titles and skips unnarrated
#    front/back matter; --dedupe-sentences skips 19 repeated lines).
python3 host/readalong_pack.py pack --epub "$EPUB" --audio "$AUDIO" \
  --alignment private/thinking-in-systems/inorder-alignment.json \
  --chapter-map private/thinking-in-systems/chapter-map.json \
  --out private/thinking-in-systems/package \
  --book-id thinking-in-systems --title "Thinking in Systems: A Primer" \
  --author "Donella H. Meadows" --duration-ms 23187631 \
  --alignment-source whisper --copy-audio --dedupe-sentences

python3 host/readalong_pack.py validate private/thinking-in-systems/package
```

### `chapter-map.json` used for this book

`private/thinking-in-systems/chapter-map.json` maps every spine XHTML source to
either a clean display title or `{"skip": true}`. Kept chapters and titles:

| Chapter id | Source | Title | Cues (text/total) | Range (ms) |
| --- | --- | --- | ---: | --- |
| ch04 | dedication.xhtml | Dedication | 1 / 3 | 530 .. 25,520 |
| ch07 | notefromtheeditor.xhtml | A Note from the Editor | 41 / 44 | 205,600 .. 591,670 |
| ch08 | epigraph.xhtml | Epigraph | 3 / 4 | 591,670 .. 619,980 |
| ch09 | introduction.xhtml | Introduction: The System Lens | 130 / 150 | 619,980 .. 1,606,480 |
| ch10 | part1.xhtml | Part One: System Structure and Behavior | 1 / 1 | 1,606,480 .. 1,608,640 |
| ch11 | chapter1.xhtml | One: The Basics | 289 / 397 | 1,610,880 .. 4,313,440 |
| ch12 | chapter2.xhtml | Two: A Brief Visit to the Systems Zoo | 376 / 468 | 4,317,920 .. 7,701,270 |
| ch13 | part2.xhtml | Part Two: Systems and Us | 1 / 2 | 7,701,270 .. 7,701,810 |
| ch14 | chapter3.xhtml | Three: Why Systems Work So Well | 166 / 211 | 7,701,810 .. 9,285,600 |
| ch15 | chapter4.xhtml | Four: Why Systems Surprise Us | 407 / 493 | 9,285,600 .. 12,674,170 |
| ch16 | chapter5.xhtml | Five: System Traps … and Opportunities | 456 / 642 | 12,674,170 .. 17,140,080 |
| ch17 | part3.xhtml | Part Three: Creating Change—in Systems and in Our Philosophy | 1 / 1 | 17,140,080 .. 17,143,530 |
| ch18 | chapter6.xhtml | Six: Leverage Points—Places to Intervene in a System | 379 / 451 | 17,143,530 .. 20,308,960 |
| ch19 | chapter7.xhtml | Seven: Living in a World of Systems | 348 / 434 | 20,308,960 .. 23,187,440 |

Skipped (no usable narration or non-body matter): adcard, title, copyright,
contents, noteaboutauthor, appendix, notes, bibliography, acknowledgments,
abouttheauthor. Two map keys (`cover.xhtml`, `backad.xhtml`) match no
narratable spine item and produce harmless warnings.

## Actual result and honesty about accuracy

- **Package:** `private/thinking-in-systems/package` (~355 MB including the
  copied MP3), validates with 14 chapters, **2,599 / 3,328 sentences narrated**
  (78.1%), 3,301 cue rows, **729 EPUB sentences unmatched** and **702
  unmatched narration spans** flagged in `alignment-report.json`.
- **Cue times are alignment estimates**, not publisher-supplied timestamps.
  The transcript model is `ggml-base`; sentence windows can contain more than
  one short sentence, and 729 sentences are deliberately left without a cue
  rather than forced. Expected sentence-start error is often a few hundred ms
  in clear prose, but can be > 1 s around merged short sentences, skipped
  boxes/lists, or transcription errors.
- **Not 500 ms-qualified on this real book.** The required ≤500 ms sentence
  start target is tested on the controlled fixture (exact cue spans from the
  fixture generator); no hardware audio test has been run for either.
- **DP alignment caveat:** `host/readalong_pack.py align` (global DP) matched
  2,843 / 4,054 sentences on raw whisper windows but produced overlapping
  chapter ranges (e.g. chapter 1 and 2 both reaching ~7.7M ms) for this
  single-file audiobook. The real package therefore uses
  `tools/align_inorder.py`, which is strictly sequential and yields
  non-overlapping chapter ranges.
- The real package was verified with `host/readalong_pack.py validate` and
  `inspect`. It was not copied to a physical iPod.
