# G6. Time a new book without editing captions

Use one DRM-free EPUB and one recording of the same edition. The Mac
needs Python 3, ffmpeg, ffprobe and whisper.cpp with a local model.
Pillow enables the packer's image support. Keep purchased material in
the ignored `private/` directory.

```sh
python3 tools/align_audio.py --epub book.epub --audio recording.m4b \
    --out private/reader-book --model ~/.whisper-models/ggml-base.bin
```

The default model is the one shown. The command detects speech language,
decodes ten minutes at a time, prepares the segmented MP3, validates the
result and renames the staging directory into place. It refuses an existing
destination. Use `--book-id` to override the slug derived from the EPUB
filename. Use `--transcript` in place of `--model` to supply timed words,
Whisper JSON, Storyteller JSON or SRT for the same recording. Cached input
uses the EPUB language. Use `--language en` to override bad metadata.

## One score per book

Read the JSON on stdout or `quality` in `alignment-report.json`.
`score_pct` is 100 times the credited count divided by all sentences
extracted from the EPUB. The denominator includes repeats, silent prose
and entire untimed spine sections. The packer's separate `summary` describes
the rows actually published to the reader.

* With `basis=reference`, both boundaries must be within 300 ms of the
  reference for the same text ID. The tool uses publisher SMIL only when
  the single embedded track has the same SHA-256 as the input recording.
  Or supply an independent, complete `--reference ALIGNMENT.json` from the
  same edition and recording. The tool grades after matching. It refuses
  to publish if the reference contradicts a highlight. Missing highlights
  lose credit and do not block publication.
* With `basis=transcript_estimate`, credit means text supported by
  timed speech recognition. This measures estimated coverage. It cannot
  establish correct endpoints or rule out every false match. The tool
  cannot prove that a cached transcript belongs to a specific recording.

## Rules and failure classes

1. Join Whisper subwords before grouping speech by punctuation and gaps.
   A line break in an SRT does not end a sentence. A caption containing
   several sentences uses the packer's proportional split. With fresh
   ASR, a nearby measured pause can trim touching speech intervals.
2. Use the packer's ordered word matches. For fewer than five words,
   require an exact match. Otherwise require at least 0.72 similarity.
   Reject weak, repetitive or discontinuous readings. After the ordered
   pass, recover an aside only if at least five words match exactly once
   in each source and the free window lies between anchors of its chapter.
3. Normalize English cardinals from 0 through 99 for matching only.
   Reject conflicting numbers, complex numeric notation, equation markers
   and standalone numbers. The tool leaves unproven text unlit. Repeated
   same-chapter IDs cannot identify separate occurrences reliably.
4. Keep spoken gaps with the chapter of their last anchor. In run
   r0257bf the file validator accepted a wholly silent first chapter
   and the C loader failed at phase 2. The core requires a positive
   range (`core/readalong.c:166,299`). Omit wholly untimed chapters
   from the playback manifest and list them in `skipped_chapters`.
   Silent lines within narrated chapters remain readable. The reader
   check also enforces its chapter count, byte and row limits.

## Measured results

Run rd63217 used speech recognition from scratch on all three fixture
EPUBs. These variants share the same 48.6-second recording. Each yielded
the exact nine publisher text IDs, zero unexpected highlights and a
maximum absolute endpoint error of 44 ms. The clock test covers nine
distinct sentences. The extra silent print lowers the scores.

| Reference check | Credited / printed | Book score |
| --- | ---: | ---: |
| The Lantern Keeper | 9 / 10 | 90.00% |
| With figures | 9 / 11 | 81.82% |
| With inline images | 9 / 15 | 60.00% |

The two long-book runs used the same local recordings as the reviewed
packages but **no reviewed timings**. Run r986eba consumed the systems
book's cached word fragments and the science book's 79 cached subtitle
chunks joined on their absolute clocks. The import omitted invalid
zero-length subtitle intervals. The science EPUB advertised Russian
for English prose, so the cached run used `--language en`. Each run
re-encoded the entire original recording.

| Transcript estimate | Systems | Science |
| --- | ---: | ---: |
| Book score | 68.16% | 72.89% |
| Credited / all printed | 2730 / 4005 | 4003 / 5492 |
| Exact recoveries included | 26 | 0 |
| Chapters packed / skipped | 15 / 9 | 32 / 3 |
| No reliable match | 808 | 1011 |
| Repeated text | 121 | 19 |
| Equation or marker | 96 | 106 |
| Standalone number or symbol | 58 | 85 |
| Complex number | 26 | 57 |
| Number mismatch | 76 | 131 |
| Weak or discontinuous | 90 | 80 |

The seven failure rows plus credited sentences sum to the book total.
Runs ra35297 and r60149d isolated subtitle grouping. Joining wrapped
lines raised candidate matches for Science from 2716 to 4196 before
the stricter number checks. The older [Duet results](G6.md) use a
different subset of the text and include manual review. Keep those
packages for existing readers. Neither score establishes 98% accuracy.

Both fresh packages passed `make -C mock book-pages PKG=...` with two
font families and figures both enabled and disabled. This traversed
up to 3376 and 5543 rows respectively with at most 11 live rows. It
checks the C reader and layout, independently of the timing score.

Implementation evidence is in `tools/align_audio.py:33-165` for matching
and scoring, `:166-282` for publisher checks, pauses and transcription,
and `:283-346` for packaging. See `host/readalong_pack.py:1818-1867`
for the shared matcher and ownership of unmatched speech and
`:3972-3992` for the device limits. Reproduce the early tests with
`python3 -m unittest discover -s host/tests -p test_align_audio.py`.
