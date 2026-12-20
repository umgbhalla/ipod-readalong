# ReadAlong — what it should do

ReadAlong is Duet on an iPod nano 7. It shows the book's text, highlights the
sentence being narrated, and plays the audiobook itself. The page turns with the
narration. You can browse away at any time and come back to it with one tap.

## Library

Opens on the books in `/Data/ReadAlong/books`. Each shows its real cover, title,
author and progress. Tapping a book opens it where you left it. Each book keeps
its own position.

| Area | Shows |
| --- | --- |
| Top bar | `Library` on the left, `Dark` (or `Light` in the dark theme) on the right |

`Dark` / `Light` switches the whole app between the light and dark theme at once:
Library, Reader, Contents and the figure viewer. The choice is global, saved in
`/Data/ReadAlong/state/settings.cfg` (`theme=dark`) and kept across launches.
Both themes keep body text at 7:1 or more against the page, and the highlight
at 3:1 or more against the page with its text at 7:1 or more.

## Reader

One screen, 240 × 432. From top to bottom:

| Area | Shows |
| --- | --- |
| Top bar | `‹ Library` on the left, `Ch N of M` on the right (opens Contents) |
| Text | The current page in Inter 16 (the book font set, docs/fonts.md): curly quotes, dashes, ellipsis and the accents the packaged books use draw as themselves, never as boxes. The narrated sentence is highlighted with a solid marker |
| Page bar | `‹ Prev`, `N / M`, `Next ›`. A direction with no page is dimmed, not hidden |
| Bottom bar | `Playing` / `Paused` on the left. On the right, time left, or `Follow` while browsing |

All controls are always visible. Nothing hides, slides in, or needs a swipe.

During audio-only passages the highlight clears and the page stays put. A page
holds whole sentences. Pages are worked out when the chapter loads.

## Controls

| Input | Action |
| --- | --- |
| `Playing` / `Paused`, or physical Play/Pause | Play or pause |
| Tap a sentence | Seek to its narration and follow it. Unnarrated sentence: shows `Not narrated` |
| `‹ Prev` / `Next ›` | Browse pages. Audio keeps playing, follow turns off |
| `Follow` | Return to the narrated page |
| `Ch N of M` | Contents. Pick a chapter to jump there |
| `‹ Library` | Save, stop audio, go back to the Library |

Physical Play/Pause belongs to ReadAlong only while a book is open. Everywhere
else, it and Home, volume and sleep behave as stock.

## Audio

Playback is smooth: no clicks, gaps or stutter. Pause and play pick up at the
same word. The highlight follows the real audio position, never a timer.
Narration carries on into the next chapter. At the end of the book it stops.
If the audio doesn't match the text, the reader shows `Wrong audio` and won't play.

## Matching

The Mac packer (`tools/duet_pack.py`) aligns the narration with the EPUB. Each
cue is `text` (one sentence), `unmatched` or `gap`. A sentence read twice gets
two cues; tapping it seeks to the first.

| Book | Narrated sentences |
| --- | ---: |
| Thinking in Systems | 3,104 / 3,354 |
| The Art of Doing Science and Engineering | 4,485 / 5,217 |

## Status

- Done: Library, Reader, pagination, follow, tap-to-seek, Contents, per-book resume,
  physical Play/Pause in the Reader.
- Broken: playback is choppy on the device. Likely cause: `ra_ui_refresh` redraws
  the bars about 10 times a second even when nothing changed.
- Not checked on the device: screen-off and wake, chapter-to-chapter playback.
- Not built: paging across chapters, an end-of-book screen.
