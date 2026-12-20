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
  audio/                 # optional copy of DRM-free audio (not required in Git)
    book.m4a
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

`validate` exits 0 and prints a one-line summary for a valid package.
