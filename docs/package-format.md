# ReadAlong package format v1

A ReadAlong book is a self-contained local folder. EPUB parsing, audio
identification and alignment happen on the Mac. The device only reads the
manifest, one chapter text file and one cue table at a time.

## Layout

```
<package>/
  manifest.json
  chapters/
    ch01.txt
    ch01.cues
    ch02.txt
    ch02.cues
    ch01.figs            # optional (F2): figures of chapter 1
  images/                # optional (F2): figure pixels, RGB565 little-endian
    fig-001.bin
    fig-001-2x.bin       # optional sharper copy for zooming
  audio/                 # either a copy of the DRM-free audio (v1 legacy) ...
    book.m4a
  audio/seg/             # ... or the on-device segmented MP3 stream:
    s0000.mp3
    s0001.mp3
    ...
```

`manifest.json` is UTF-8 JSON:

```json
{
  "format": "ipod-readalong",
  "version": 1,
  "book": {
    "id": "the-lantern-keeper",
    "title": "The Lantern Keeper",
    "author": "Example Author",
    "language": "en"
  },
  "audio": {
    "files": [
      {
        "id": "main",
        "file": "audio/the-lantern-keeper.mp3",
        "sha256": "<64 lowercase hex chars>",
        "duration_ms": 62340
      }
    ]
  },
  "chapters": [
    {
      "id": "ch01",
      "order": 1,
      "title": "The Light on the Point",
      "text": "chapters/ch01.txt",
      "cues": "chapters/ch01.cues",
      "audio_id": "main",
      "start_ms": 0,
      "end_ms": 31120,
      "sentences": 7,
      "narrated_sentences": 7
    }
  ],
  "source": {
    "epub_sha256": "<64 lowercase hex chars>",
    "audio_sha256": "<64 lowercase hex chars>",
    "alignment": "media-overlay | storyteller | whisper | manual"
  }
}
```

All paths are relative to the package folder and may not contain `..`.
`audio.files[].file` may point outside the package (for example
`../../private/books/foo.mp3` is forbidden; instead symlink or copy the
DRM-free file into `audio/`, or omit the `file` key and supply only `id`,
`sha256` and `duration_ms`). On-device playback addresses an audio file by its
`id`; the manifest is the single source of truth for audio identity.

### Segmented on-device audio stream (optional)

A package built for the in-app player omits `file` and carries a `stream`
object instead. It describes compact, independently decodable MP3 segments
that the device reads one file at a time (there is no random-access file read
in the NanoApps SDK):

```json
"audio": {
  "files": [
    {
      "id": "main",
      "original_file": "book.m4b",
      "sha256": "<sha256 of the original source audio>",
      "duration_ms": 23187631,
      "stream": {
        "format": "mp3-cbr-segments",
        "codec": "mp3",
        "sample_rate": 22050,
        "channels": 1,
        "bitrate_kbps": 48,
        "frame_samples": 576,
        "frames_per_segment": 1280,
        "preroll_frames": 4,
        "total_frames": 887654,
        "segment_count": 694,
        "dir": "audio/seg",
        "pattern": "s%04d.mp3",
        "duration_ms": 23187696
      }
    }
  ]
}
```

The Mac packer
(`tools/duet_pack.py` / `tools/stream_prep.py`) transcodes the source audio to
mono 22.05 kHz 48 kbps CBR MP3 with ffmpeg and cuts it on MP3 frame
boundaries. Segment `k` contains frames
`[k*frames_per_segment - preroll_frames, (k+1)*frames_per_segment)`, clipped
at 0: the extra leading frames prime the MP3 bit reservoir so a decoder can
start at any segment boundary and seek to any frame. `segment_count` must
equal `ceil(total_frames / frames_per_segment)`, and every
`dir/pattern % k` file must exist and be non-empty. `duration_ms` in the
stream block is the decoded frame duration; the outer `duration_ms` remains
the source audio duration used by cues/chapters. The source audio is not
copied into the package.

Chapter order is strictly increasing by `order`. Chapter time ranges lie
within the referenced audio file and do not overlap within one audio file.
A chapter references exactly one audio file. Cue timestamps are milliseconds
in that audio file's media clock (absolute, from the start of the file).

## Chapter text (`chapters/chXX.txt`)

UTF-8, LF line endings. Each non-empty line is exactly one sentence or other
narratable text unit. Blank lines are paragraph separators. Leading/trailing
spaces are not significant. The file must end with a newline.

Each line gets a deterministic stable text ID:

```
text_id = <chapter_id> + "-" + fnv1a32_hex(normalize(line))
```

`normalize` performs, on the UTF-8 bytes: trim ASCII whitespace, collapse
every run of ASCII whitespace to one space, and lowercase ASCII `A`-`Z`.
Punctuation and non-ASCII UTF-8 bytes are kept unchanged. `fnv1a32_hex` is
the 32-bit FNV-1a hash formatted as eight lowercase hex digits. If two lines
in one chapter would collide, packing fails.

## Figures (optional, `chapters/chXX.figs`, `images/`)

Additive to v1: `version` stays 1 and readers that ignore these keys still
work, because a figure is also an ordinary text line.

**Marker line.** Each kept EPUB image (`<img>` outside headings, not an
icon-sized decoration, decodable) becomes its own paragraph in the chapter
text, placed where the image stood:

```
[Figure N] short caption
```

`N` is the number from the caption ("Figure 3a" keeps `3a`; a dotted number
such as "Figure 1.1" or "Figure 9. II" keeps `1.1` / `9.II`) or a running
count; the short caption is the first sentence of `<figcaption>` (or of a
following "Figure N ..." / caption-class paragraph, or the `alt` text) cut to
40 characters at a word boundary with "…". The full caption stays in the text
as its own sentence and is narrated as before. A marker line must never have a
cue (it is not narrated) and its text must be unique in the chapter.

**Images.** `images/fig-NNN.bin` is raw RGB565, little-endian, row-major,
`w*h*2` bytes, no header; transparency is flattened onto white. The base copy
is contain-fitted into 240 × 340 (the viewer body) without upscaling (packages
made before the viewer grew its 44 px top bar used 240 × 352; they stay valid
and the viewer fits them slightly below 1:1). When the
base was downscaled, `images/fig-NNN-2x.bin` holds a sharper copy of up to
twice the size (at most 480 × 704 and 256 KiB) for zooming; small figures
have none. Book-wide numbering `NNN` starts at 001.

**Index.** `chapters/chXX.figs` is UTF-8 TSV, LF, no header, one row per
figure in text order:

```
text_id<TAB>file<TAB>w<TAB>h[<TAB>file2x<TAB>w2<TAB>h2]
```

`text_id` is the marker line's ID. Manifest additions:

```json
"chapters": [ { ..., "figures": "chapters/ch01.figs", "figure_count": 1 } ],
"book": { ..., "figures": { "format": "rgb565le", "count": 2, "max_w": 240,
                            "max_h": 352, "zoom_max_bytes": 262144 } }
```

`readalong_pack.py pack --no-figures` (and `tools/duet_pack.py --no-figures`)
leaves figures out entirely. On the device the Library setting
`Figures: Off` drops the marker lines (those listed in `.figs`) when a
chapter loads, so pages are laid out as if the book had no figures.

## Inline images (optional, `chapters/chXX.imgs`, `images/inl-NNNN.bin`)

Additive to v1 like figures: old readers show the `[Image K]` line as a
short text line and ignore the files. Many EPUBs set equations, symbols and
small tables as pictures without any caption markup (Hamming's *The Art of
Doing Science and Engineering* has 220 of them). The packer classifies each
`<img>` from the EPUB itself, never from the alignment, so cue timings do not
change:

- **figure** (F2 above): an image next to a short "Figure N" / "Fig. N"
  paragraph (the paragraph after it first, else the one before; each label
  captions one image), a block image taller than 150 px, or a block image
  wider than 364 px (it needs the viewer's zoom); an image inside a sentence
  only when taller than 150 px;
- **inline**: every other image at least 3 × 3 px;
- **skip**: smaller images (rules, spacers) and undecodable files.

**Line.** An inline image is the line `[Image K]` (K counts from 1 per
chapter). A block image is its own paragraph where it stood; an image inside
a paragraph is a line of that paragraph after the sentence it follows, and
the text after it continues the paragraph. Like a figure marker it never has
a cue, is not a sentence for narration or highlight, and its text is unique.

**Pixels.** `images/inl-NNNN.bin` (book-wide numbering, one file per source
image, shared when the same image repeats) is an ink-coverage bitmap: the
image is flattened onto white, converted to gray, kept at its natural size
and scaled down only to fit 208 px wide and 160 px high. Each pixel is ink
0..15 (0 = paper); `bpp` 1 stores 0/15 only, 4 stores every level. Rows are
MSB first (4 bpp: even x in the high nibble), each padded to a whole byte, so
the file is exactly `h * ceil(w * bpp / 8)` bytes. The reader draws it in the
theme's body ink on the theme's paper, so dark mode inverts it.

**Index.** `chapters/chXX.imgs` sits next to `chapters/chXX.txt` (same name,
`.imgs`), UTF-8 TSV, LF, no header, one row per image line in text order:

```
text_id<TAB>file<TAB>w<TAB>h<TAB>bpp
```

At most 128 rows per chapter; `file` is at most 47 bytes. Manifest additions:

```json
"chapters": [ { ..., "inline_images": "chapters/ch01.imgs", "inline_image_count": 2 } ],
"book": { ..., "inline_images": { "format": "ink-gray-packed", "count": 2,
                                  "files": 2, "max_w": 208, "max_h": 160 } }
```

The reader loads the `.imgs` table with the chapter, gives each image line a
fixed-height row (never split across pages) and reads a page's image files
only after the page is built, one at a time through the paced figure reader,
freeing them when the page changes. `--no-figures` leaves inline images out
too.

## Rich text (optional, `chapters/chXX.rich`, `chapters/chXX.notes`)

Additive to v1 (F5): `chapters/chXX.txt`, text IDs and cues are byte for
byte what a plain pack gives, so old readers ignore the files. Footnote
reference labels (`class="en-ref"`, `href="#fn…"`) are left out of the
sentences, as leaf-duet does. The packers (`tools/duet_pack.py` for the real
books, `host/readalong_pack.py pack`) read the styles from the EPUB itself
(`tools/epub_rich.py`): `<em>/<i>/<cite>`, `<strong>/<b>`, `<sup>/<sub>` and
CSS classes with `font-style: italic`, `font-weight: bold|600+` or
`font-variant: small-caps`. `--no-rich` leaves the files out.

**Rows.** `chapters/chXX.rich`, UTF-8 TSV, LF, no header, one row per styled
or structured sentence, in text order:

```
text_id<TAB>block<TAB>runs<TAB>notes
```

- `block`: `;`-joined tokens, empty for plain prose. `h=1..3` heading
  (h1–h6, or a short all-bold paragraph not ending in . , ;), `q` block quote
  (`<blockquote>` or a class indented at least 1.5em, not inside a list),
  `li=depth:marker` list item (marker `•` or `n.`, on its first sentence
  only), `td=row:col` table cell (each cell a line of its own; the
  reader puts the cells of a table row side by side, see below).
- `runs`: `a-b:flags` comma-separated, UTF-8 byte offsets into the
  sentence, `a < b`, on character boundaries; flags from `i` italic, `b`
  bold, `c` small caps, `p` superscript, `u` subscript.
- `notes`: `byte:k` comma-separated: footnote `k` is referenced at that
  byte offset (0..len) of the sentence.

**Notes.** `chapters/chXX.notes`, `k<TAB>label<TAB>text` (k from 1 per
chapter, text at most 1000 bytes, plain).

Device limits (validated as warnings): 640 rows and 8 KB of `.rich`, 96
notes and 4 KB of `.notes` per chapter. Manifest additions:

```json
"chapters": [ { ..., "rich": "chapters/ch01.rich", "rich_count": 12,
                     "notes": "chapters/ch01.notes", "note_count": 1 } ],
"book": { ..., "rich": { "format": "ra-rich-1", "rows": 15, "notes": 1 } }
```

The reader draws a styled sentence in the same one-label row with synthetic
faces (docs/fonts.md), insets quotes with a 2 px left rule, gives list items
a hanging indent (the marker is drawn in a column left of the text, so
wrapped lines and the item's later sentences start under the text; 14 px
more per nesting level) and puts a superscript marker after a note reference.

**Tables.** Consecutive `td` lines are one table (a new one starts when the
row number goes back). The reader sizes its columns like a browser's auto
table, from the body font at layout time: each column at least its longest
word, the rest of the 208 px shared by how much more each column's text
wants, 12 px of padding and rule per cell. The cells of a table row then sit
side by side at one top (a cell with several lines stacks them in its
column) and the next row starts below the tallest column; a tap picks the
cell under the finger. When the longest words cannot fit side by side (or
there are more than 8 columns) the table is drawn stacked: each table row
as a record, its first cell at the quote inset and the others 12 px further
in. For those tables the packers (`tools/epub_rich.py` `table_too_wide`,
estimated at the widest body cell, 9.1 px) also render the whole table with
the book font and add it as a figure (F2) before the table's first cell:
the line `[Figure N] Table` (or the table's `<caption>`), which opens the
zoomable viewer. The cells stay narratable lines, so cues do not change.

**Headings in `readalong_pack.py`.** Its text model keeps headings as
chapter titles only, so a plain pack has no heading lines to mark. Pass
`--heading-lines` to both `align` and `pack` to keep h1–h6 as narratable
lines as well (as `tools/duet_pack.py` does through leaf-duet), so they get
`h=1..3` rows. It is opt-in because it changes the lines, text IDs and
alignment of a book packed without it.
A tap on a marker opens the note on a small L3 sheet (from the bottom, or
from the top when the marker is low) without seeking or scrolling; any tap
closes it.

## Cue table (`chapters/chXX.cues`)

UTF-8 TSV with LF line endings. No header. Rows are sorted by `start_ms` and
must not overlap. Empty lines are ignored; `#` starts a comment line.

```
text_id<TAB>start_ms<TAB>end_ms<TAB>kind
```

* `kind = text`: `text_id` is a sentence ID from the chapter text,
  `0 <= start_ms < end_ms <= audio.duration_ms`. A sentence may appear in more
  than one non-overlapping `text` row: moved/repeated passages are narrated
  again later, so later rows highlight the same sentence again by media clock.
  The first chronological cue for a sentence is its tap-to-seek target.
* `kind = unmatched`: `text_id` is `-`. Narration that has no matching text
  (narrator preamble, skipped paragraph, uncertain alignment). The engine
  clears the highlight for the whole range.
* `kind = gap`: `text_id` is `-`. Explicit silence / non-narrated span. The
  engine clears the highlight for the whole range.

Rows with different kinds share the same non-overlap rule. Time not covered
by any row is an implicit gap and also clears the highlight. A sentence with
no `text` cue is simply not narrated (tapping it does not seek).

## Search index (optional, `search.idx`)

Built offline by `readalong_pack.py pack` (or `readalong_pack.py index <dir>`
for an existing package) and recorded as
`book.search = {"file": "search.idx", "format": "rasx1", "bytes": N, "words": W}`.
A package without it still plays; the drawer's Search row then says
"This book has no search index". All integers are little-endian.

- Header, 32 bytes: `"RASX"`, u16 version (1), u16 chapters, u32 words,
  u32 lines, u32 offsets of the chapter table, the word blocks, the word
  offsets and the postings.
- Chapter table: (chapters + 1) u32 global line numbers; chapter `c` owns
  lines `base[c] .. base[c+1]-1`, one per non-empty line of `chXX.txt`.
- Words: sorted, in blocks of 16, front-coded (u8 shared prefix, suffix, NUL).
  Words are folded to ASCII (NFKD), lower case `a-z0-9`, apostrophes dropped,
  2 to 24 characters. Figure and image marker lines count as lines but are
  not indexed.
- Postings, one per word: varint `count << 1 | dense`, then a bitmap of
  `ceil(lines / 8)` bytes (dense) or varint line deltas.

A query matches each typed word (2+ characters) as a prefix; words AND
together. The reader keeps the index in RAM only while Search is open
(about 158 KB for a 660 KB book) and reads one chapter text per tick to
draw the result rows. `validate` rejects an index whose bytes, words or
lines do not match the package.

## Word timings (optional, `chapters/chXX.words`)

Additive to v1 like figures: `version` stays 1, a reader that ignores the
keys still highlights whole sentences, and a package without the file is
valid. The reader underlines the spoken word inside the highlighted sentence
(Settings: Word underline, on by default; `words=off` in `settings.cfg`).

**Words.** A word is a maximal run of bytes that are not ASCII whitespace
(space, TAB, LF, CR, VT, FF) in the chapter line, counted from 0. The Mac
and the device split the same way (`host/readalong_pack.py sentence_words`,
`core/readalong.c ra_word_span`); punctuation stays part of its word.

**Rows.** UTF-8 (in practice ASCII), LF, no header, `#` starts a comment.
One row per timed `text` cue, keyed by the cue's `start_ms` (cues never
overlap, so a start names one cue; a sentence read twice can have a row for
each reading):

```
start_ms<TAB>hex
```

`hex` holds two hex digits per word of the cue's sentence, in order: word
`k` starts `d[k] * 20` ms after word `k-1` (word 0: after the cue start).
Deltas saturate at `ff` (5.1 s). Every word must start before the cue's
`end_ms`. Example: `205000<TAB>1e04070c` - four words at 205.60, 205.68,
205.82 and 206.06 s.

**Cues without a row** (and every cue of a package without the file) share
the cue over its words by length: each word weighs its letters (ASCII
alphanumerics, one per non-ASCII character) + 1, plus 2 after `, ; :` and 4
after `. ! ?` (closing quotes and brackets ignored), and starts at the cue
start plus its share of the words before it (`ra_word_at`).

**Size.** The device reads the file whole into its 36 KiB chapter scratch,
so the file is at most 36863 bytes and a chapter carries at most 12288 timed
words (`RA_MAX_WORDS`); the packer stops adding rows at the size limit, and
rows past the word limit fall back to the length share. A row whose hex does
not fit its sentence is skipped by the device (the validator rejects it).

**Manifest additions:**

```json
"chapters": [ { ..., "words": "chapters/ch01.words", "word_cues": 212 } ],
"book": { ..., "words": { "unit_ms": 20, "source": "whisper.json", "timed_cues": 3096 } }
```

**Making it.** `readalong_pack.py words <package> --transcript <file>`
reads word times from any transcript `align` accepts or from whisper.cpp
word-level JSON (`-ml 1`; tokens without a leading space continue the word
before them), matches each text cue's words to the transcript words around
the cue (normalized tokens, longest matching blocks), keeps the matches as
anchors, shares the spans between anchors by word length, spreads runs of
words stamped with one time, and writes a row only when the transcript
confirms at least half of the sentence's words. A word heard after its cue
has ended confirms nothing: one such match is dropped, two or more mean the
sentence runs on past its cue and the row is not written. No row is written
in which two words in a row would each be underlined for less than 40 ms
(the device shares such a cue by word length instead). It rewrites the package in
place and validates it; `--dry-run` reports only.
## Voice editions (`"narration": "vocalizer"`)

A book with no recording. The iPod system voice reads it through the RC6
speech service (NanoApps-platform `sdk/hb_speech.h`, `HB_SAY_BOOK`;
docs/platform/P5-background.md). The manifest has a top-level
`"narration": "vocalizer"`, no `audio` block, and each chapter has only
`id`, `title` and `text` (no `cues`, `audio_id`, `start_ms`, `end_ms` or
`figures`; either reader rejects a voice edition that has them). Limits:
128 chapters, 768 sentence lines and 98,303 bytes per chapter, the folder
named for the book id, chapters at `chapters/chNN.txt`.

Build one from any EPUB (the packer's EPUB reader and sentence splitter,
then the platform's own `tools/vocalizer_book.py` writes the package):

```sh
python3 tools/epub_voice.py BOOK.epub OUT/<new-book-id>
```

The Library marks it with the voice badge ("iPod voice"). It opens in the
same reader: Play (drawer or Play/Pause key) starts the voice at the
chapter's first sentence, a tap on a sentence speaks from there, double and
triple clicks move one sentence, the highlight follows and the column
scrolls with it, and the voice reads on into the next chapter. Home keeps it
speaking; reopening the app follows the live chapter and sentence. Library
stops it. No position is saved (the voice is sentence-indexed and has no
recording checkpoint). An SDK without `hb_speech.h` still builds the app;
such a book then says "Voice unavailable".

## Validation

`readalong_pack.py validate <package>` must reject, with non-zero exit and a
clear message:

* wrong/missing format or version
* missing manifest keys, missing text/cue/audio files, unsafe paths
* missing audio file when a file path is declared, or SHA-256 mismatch
* duplicate chapter IDs, orders or text IDs
* chapter ranges outside audio duration, negative ranges or overlapping
  chapter ranges in the same audio file
* cue rows with bad columns, unknown kind, `start_ms >= end_ms`, negative or
  out-of-range timestamps, unknown text ID, or overlapping rows (a row starting
  before the previous row's `end_ms`)
* `sentences` / `narrated_sentences` counts that do not match the files
* figures: `figures` without `figure_count` (or the reverse); a missing
  `.figs` file or a row with other than 4 or 7 columns; a `text_id` that is
  not a line of the chapter, not a `[Figure N] ...` marker, listed twice, or
  has a `text` cue; an image path that is unsafe or longer than 47 bytes, a
  missing image or one whose size is not `w*h*2`; a base copy larger than
  240 × 352 or a detail copy larger than 480 × 704 / 256 KiB; more than 64
  figures in a chapter; `book.figures.count` that differs from the chapters'
  total, or chapter figures without a `book.figures` block
* word timings: `word_cues` without `words`; a missing or unsafe `.words`
  file or one over 36863 bytes; a row that is not `start_ms<TAB>hex`, names
  no text cue start, repeats a cue, has bad hex, a word count other than the
  sentence's, or a word starting at or after the cue end; `word_cues` that
  differs from the row count

`validate` exits 0 and prints a one-line summary for a valid package.
