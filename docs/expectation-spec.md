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
| Bottom bar | `Figures: On` (or `Figures: Off`) on the left |

`Dark` / `Light` switches the whole app between the light and dark theme at once:
Library, Reader, Contents and the figure viewer. The choice is global, saved in
`/Data/ReadAlong/state/settings.cfg` (`theme=dark`) and kept across launches.
Both themes keep body text at 7:1 or more against the page, and the highlight
at 3:1 or more against the page with its text at 7:1 or more.

`Figures: On` / `Figures: Off` is global too (saved as `figures=off` in the
same file). Off leaves the figure rows out of every chapter opened afterwards.

## Reader

One screen, 240 × 432. From top to bottom:

| Area | Shows |
| --- | --- |
| Top bar (44 px) | `‹ Library` on the left, `Ch N · p/n` (chapter and page; opens Contents; `ChN·p/n` when the monospace font cannot fit the spaced form), the settings gear on the right |
| Text | The current page in Vibes Mono 14 by default, or Inter 16 when Settings → Font is Inter (the book font set, docs/fonts.md): curly quotes, dashes, ellipsis and the accents the packaged books use draw as themselves, never as boxes. The narrated sentence is highlighted with a solid marker. The outer 24 px on the left and right are page-turn tap margins; the text column (x 32..208) keeps 8 px of dead paper to each margin, so a tap near the seam never both seeks and turns |
| Status strip (48 px) | One full-width target. Following: `❚❚ Playing · 0:32 left` (tap pauses) or `▶ Paused · 0:32 left` (tap plays). Browsing away: `Follow ‹ p 3` (tap returns to the spoken sentence). Warnings and notices use the whole strip |

Every tappable control is at least 44 × 44 px with at least 8 px to its neighbour (the two page margins are 24 px wide by design). There is no page bar: pages turn with a horizontal swipe in the page, or a tap on the left/right margin. Contents and Settings open as full-screen panels with no sliding animation. A swipe that starts within 20 px of an edge navigates; any other horizontal swipe turns the page. Swipes are recognised from LVGL gestures and, as a fallback, from the press/release movement (≥ 30 px within 1 s), so slow swipes count too; a swipe never also taps what it started on, and any press whose finger travels ≥ 30 px is never a tap, however slow.

A figure shows in the text as its own row, `[Figure N] caption`, in the accent
colour with a thin rule on its left. It is laid out like any other line and is
never highlighted.

During audio-only passages the highlight clears and the page stays put. A page
holds whole sentences. Pages are worked out when the chapter loads.

## Controls

| Input | Action |
| --- | --- |
| Physical Play/Pause (primary), or the status strip while following | Play or pause |
| Tap a sentence | Seek to its narration and follow it. Unnarrated sentence: shows `Not narrated` |
| Swipe left / right in the page, or tap the right / left margin | Next / previous page. Audio keeps playing, follow turns off |
| The status strip while browsing (`Follow ‹ p N`) | Return to the narrated page |
| `Ch N · p/n` | Contents. Pick a chapter to jump there |
| `‹ Library`, or swipe right from the left edge | Save and go back to the Library. Narration keeps playing; the Library shows a "Now reading" row that returns to the book |
| Swipe up from the bottom edge | Contents, full screen (Book ▸ Chapter ▸ page) |
| Swipe down from the top edge, or the gear | Settings, full screen: Light/Dark, speed ½× 1× 2×, sleep timer off/15/30/60 min (pauses after that much uninterrupted playback; the strip then reads `▶ Paused · Sleep timer` for 2 s and its tap plays), figures on/off, key echo motion Full/Reduced. All saved in `settings.cfg` (`theme=`, `figures=off`, `speed=0.5|2`, `sleep=15|30|60`, `motion=reduce`). **Speed is not wired on the device yet:** the mock clock follows it, but `app/readalong.c` only calls `ra_refill_set_speed()` under `RA_REFILL_HAS_SPEED`, which the engine does not define, so on the iPod ½× and 2× are saved and shown selected while playback stays at 1× (TODO codex: speed in `ra_refill`) |
| Tap a `[Figure N]` row | Open the figure viewer. Audio keeps playing |

Physical Play/Pause belongs to ReadAlong while a book is open or narrating: 1 click plays or pauses, 2 clicks go to the next narrated sentence, 3 clicks go back a sentence (or restart the current one if more than 2 s in). Each press is echoed at the left screen edge beside the physical key (F7, docs/ux/edge-press): the edge dents in like glass pushed by the key (bezel colour: near-black on the light theme, white on the dark), a ▶ ❚❚ » « tile (– when the action is unavailable) sits in the dent for 600 ms, then the edge springs back; at most 6 small redraws per press and nothing while idle. With Reduce motion on, or when less than two blocks of audio are queued, the dent is replaced by a static 2 px tick under the same tile. While a book is paused a small static tab marks the Play/Pause key. The key centres default to y 40 / 115 / 189 (Vol+, Play/Pause, Vol−, `ui/ra_edge.h`) and a device calibration can override them with `key_y_volup=`, `key_y_play=`, `key_y_voldown=` in `settings.cfg`. Everywhere else, Play/Pause, Home, volume and sleep behave as stock; volume always uses the stock overlay.

## Figure viewer

Full screen, same theme as the reader. The figure loads when its row is tapped
(`Loading figure…` meanwhile) and its memory is returned on `‹ Back`.

| Area | Shows |
| --- | --- |
| Top bar | `‹ Back` on the left, `Fit` on the right (dimmed at Fit) |
| Figure | Fitted to the screen at first. Drag pans when zoomed |
| Bottom bar | `Zoom out` on the left, `Zoom in` on the right (dimmed at the limits) |

Pinch with two fingers zooms around the fingers. Double tap switches between
Fit and 2×. `Zoom in` and `Zoom out` step by 1.5×, up to 4× Fit. When zoomed,
a sharper copy replaces the fitted one if memory allows. Without enough memory
the viewer says `Not enough memory for this figure` and the reader is
unaffected. A zoom that needs memory the viewer cannot get says `Not enough
memory to enlarge`; a small figure is then shown 1:1 at Fit.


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
