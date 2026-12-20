# Real book sync: built from leaf-duet parity (local only)

The local test book is **Thinking in Systems: A Primer** by Donella H. Meadows
(EPUB + one 354 MB MP3, 6h 26m 27.7s). It is not redistributed; the package and
transcripts live under `private/` (git-ignored). The copy currently installed
on the connected iPod is `/Data/ReadAlong` (15 chapters, 3,147 cue rows).

## Mac is only the sync/pack step

The iPod does not talk to a Mac, whisper, or leaf-duet at runtime. It reads only
`manifest.json`, one chapter text file and one cue table from `/Data/ReadAlong`.
The Mac step below is a one-time conversion, just like preparing an iTunes sync.

## Source of truth: leaf-duet, not a new STT pass

`/Users/zeus/hub/leaf-duet` already built a parity index for this exact EPUB and
MP3 at `~/.local/share/leaf-duet/book.json` (see its `README.md`):

- 1,590 printed paragraphs with page labels/section mapping
- 24 spine sections; 15 are narrated and carry start times `t`
- **8,261** ordered, non-overlapping timed cues from raw ASR captions:
  - 7,962 direct matches (`match`)
  - 179 moved passages (`aside`, boxes/lists read out of printed order)
  - 77 approximate matches (`near`)
  - 43 audio-only cues (`audio`, no printed anchor)

The MP3 has no embedded captions/chapters (only artist/encoder/title ID3 tags and
zero chapters), so a parity index is required. leaf-duet's two-pass matcher
(unique 4-word phrase chain + gap/cluster recovery) is far stronger than the
first-pass in-order whisper alignment used earlier in this project. We reuse it
instead of running STT again.

## Convert leaf-duet -> ReadAlong package

`tools/duet_pack.py` uses leaf-duet's EPUB extraction, paragraph text and anchor
`(p, word)`:

- narrated sections become chapters `ch01..ch15`; paragraphs become sentence lines
- a cue's anchor word selects the sentence containing that word (same anchor
  leaf-duet highlights)
- consecutive cues anchored to the same sentence merge into one highlight row
- audio-only cues become `unmatched` rows; `aside`/`near` stay text cues and keep
  their original classification in `alignment-report.json`
- repeated narration of the same sentence is allowed as multiple non-overlapping
  `text` rows (the first cue is tap-to-seek; later repeats highlight again)
- identical normalized sentences within a chapter are included once (21 skipped;
  recorded in the report)

Reproduce (uses the existing local leaf-duet index; no transcription):

```sh
cd /Users/zeus/hub/ipod-readalong
BOOK="$HOME/Downloads/Thinking in Systems_ A Primer - Donella H. Meadows"
AUDIO="$BOOK/Thinking in Systems A Primer.mp3"
EPUB="$BOOK/Donella H. Meadows - Thinking in Systems_ A Primer (2008)-Chelsea Green Publishing (2008).epub"

python3 tools/duet_pack.py \
  --duet-json "$HOME/.local/share/leaf-duet/book.json" \
  --audio "$AUDIO" --epub "$EPUB" \
  --out private/thinking-in-systems/package \
  --book-id thinking-in-systems --title "Thinking in Systems: A Primer" \
  --author "Donella H. Meadows" --copy-audio

python3 host/readalong_pack.py validate private/thinking-in-systems/package
python3 host/readalong_pack.py inspect private/thinking-in-systems/package
```

## Result (`private/thinking-in-systems/package`)

- 15 chapters, **3,104 / 3,354 unique sentences narrated (92.5%)**
- 8,261 leaf-duet cues -> **3,147 package rows**: 3,120 text rows (includes 71
  repeated-sentence highlights), 27 unmatched audio-only rows
- lane counts after merge: `match` 3,022, `aside` 72, `near` 26, `audio` 27
- `duplicate_sentences_skipped`: 21; 250 sentences have no text cue (unmatched
  portions of boxes/figure text/captions, etc.) and are listed in
  `alignment-report.json` rather than given invented timings
- cue/chapter ranges verified non-overlapping within the 23,187,631 ms audio
- audio copied at `audio/Thinking in Systems A Primer.mp3` (355 MB package)

Chapter ranges (ms):

| id | title | start | end | narrated/sentences |
| --- | --- | ---: | ---: | ---: |
| ch01 | Dedication | 0 | 25,860 | 1/3 |
| ch02 | A Note From The Author | 25,860 | 201,000 | 19/19 |
| ch03 | A Note From The Editor | 201,000 | 591,000 | 44/44 |
| ch04 | Epigraph | 591,000 | 621,400 | 5/5 |
| ch05 | Introduction: The System Lens | 621,400 | 1,605,980 | 139/147 |
| ch06 | System Structure and Behavior | 1,605,980 | 1,613,570 | 1/2 |
| ch07 | The Basics | 1,613,570 | 4,313,360 | 381/441 |
| ch08 | A Brief Visit to the Systems Zoo | 4,317,920 | 7,694,080 | 444/535 |
| ch09 | Systems and Us | 7,696,880 | 7,700,480 | 1/2 |
| ch10 | Why Systems Work So Well | 7,700,480 | 9,287,360 | 198/207 |
| ch11 | Why Systems Surprise Us | 9,287,360 | 12,675,000 | 479/526 |
| ch12 | System Traps … and Opportunities | 12,675,000 | 17,139,240 | 586/599 |
| ch13 | Creating Change—in Systems and in Our Philosophy | 17,139,240 | 17,144,240 | 2/2 |
| ch14 | Leverage Points— Places to Intervene in a System | 17,144,240 | 20,308,600 | 407/418 |
| ch15 | Living in a World of Systems | 20,308,600 | 23,187,120 | 397/404 |

## Accuracy and honesty

- Timings come from leaf-duet's parity index, which is an estimate built from
  ASR captions plus fuzzy matching. leaf-duet itself notes that a wrong
  transcript or repeated quotation can still mislead the matcher.
- Our sentence highlight uses the sentence containing leaf-duet's cue anchor
  word; it is sentence-level, not leaf-duet's word-level emphasis. Expect the
  highlight to change at cue boundaries and be coarse around merged short
  sentences, boxes and figure captions.
- The 500 ms sentence-start target is verified only on the synthetic fixture in
  the macOS mock; it has not been measured on hardware.
- No hardware audio-sync test has been run; the device app's stock backend still
  reports track identity/position/seek unsupported until Phase 0 is verified.

## Earlier whisper fallback (kept for reference, not used for the installed package)

Before finding leaf-duet, this project ran `whisper-cli` + `tools/align_inorder.py`:

```sh
ffmpeg -i "$AUDIO" -ar 16000 -ac 1 -c:a pcm_s16le private/thinking-in-systems/narration-16k.wav
whisper-cli -m ~/.whisper-models/ggml-base.bin -f .../narration-16k.wav -ojf -of .../whisper -t 8 -pp -ml 1
python3 tools/whisper_windows.py .../whisper.json .../whisper-windows.json
python3 tools/align_inorder.py --epub "$EPUB" --transcript .../whisper-windows.json --duration-ms 23187631 --out .../inorder-alignment.json
```

That path matched only 2,599/3,328 sentences and had coarser timing; it is
superseded by the leaf-duet conversion above.
