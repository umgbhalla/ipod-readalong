# ReadAlong — what it should do

ReadAlong is Duet on an iPod nano 7. It shows the book's text, highlights the
sentence being narrated, and plays the audiobook itself. The page turns with the
narration. You can browse away at any time and come back to it with one tap.

## Library

Opens on the books in `/Data/ReadAlong/books`, always as rows (one book too).
Every row has one design: the cover (a monogram until the packer adds a 44 × 62
cover), the title on up to two lines, the author, a meta line (`Ch 3 · 12:04 · 41%`,
`New` or a check and `Finished`), the resume snippet on the last-read book as a
further line, and a 2 px progress line. Tapping a book opens it where you left it.
Each book keeps its own position. While a book narrates or is paused mid-book, its
own row moves to the top, marked (tint, bar, `Ch 3 · Playing`), and returns to it
without reloading (docs/ux/polish-spec.md section 10). The list starts 8 px under
the top bar; a toast shortens the list instead of covering rows.

| Area | Shows |
| --- | --- |
| Top bar | `Library` centred (Inter SemiBold 20, like every screen title), the settings gear on the right (opens the same Settings panel as the reader, which hides the Library while open) |
| Bottom | No footer: theme and figures live in Settings |

The theme switches the whole app between light and dark at once: Library,
Reader, Contents, Settings and the figure viewer. The choice is global, saved in
`/Data/ReadAlong/state/settings.cfg` (`theme=dark`) and kept across launches.
Both themes keep body text at 7:1 or more against the page and secondary text
at 4.5:1 or more; the current-mark bar is at 3:1 or more against the page and
against the highlight tint, and text on the tint is at 7:1 or more. Disabled
ink and control borders are at 3:1 or more.

Figures on or off is global too (saved as `figures=off` in the same file). Off
leaves the figure rows out of every chapter opened afterwards.

## Reader

One screen, 240 × 432. From top to bottom:

| Area | Shows |
| --- | --- |
| Top bar (44 px) | Back icon and `Library` on the left, a Contents icon and `Ch N · p/n` (chapter and page, in Inter; shorter forms when it cannot fit), the settings gear on the right; all icons are images (`ui/icons`), not font glyphs |
| Text | The current page in Vibes Mono 14 by default, or Inter 16 when Settings → Font is Inter (the book font set, docs/fonts.md): curly quotes, dashes, ellipsis and the accents the packaged books use draw as themselves, never as boxes. The narrated sentence is highlighted with a solid marker. The narrated sentence has a tint and a 4 px bar on its left. The outer 24 px on the left and right are page-turn tap margins; the text column is x 24..216 (192 px). A tap picks the sentence under the finger or within 8 px of it, so a one-line sentence gets a 44 px band; a tap more than 8 px below the last sentence turns the page. Leftover space at the bottom previews the first whole lines of the next sentence in body ink, without "..." |
| Status strip (48 px) | A (0..48): the play or pause icon (tap plays or pauses); audio_off, not clickable, in every audio error. B (56..240): the state, highest first, a target only while it is slate-filled and its tap navigates (browsing, "Back to where I was"); otherwise a status label: error (warning icon, two lines), notice (icon, one line, 2.5 s), `Now reading · p 3` while browsing (tap returns to the spoken sentence; a gap between cues keeps it), `Back to where I was` (5 s after a jump: a Contents chapter, a bookmark or a sentence tap that seeks), `Resumed · 12:04` (3 s), book end, or `Playing` / `Paused` with `0:32 left`. The strip text is reported as icon ids, not ▶ ❚❚ glyphs |

Every tappable control is at least 44 × 44 px with at least 8 px to its neighbour (the two page margins are 24 px wide by design). There is no page bar: pages turn with a horizontal swipe in the page, or a tap on the left/right margin. Contents and Settings open as full-screen panels with no sliding animation. A swipe right that starts within 16 px of the left edge and travels 60 px or more goes to the Library (40..59 px turns back a page); any other horizontal swipe turns the page, along the dominant axis. Swipes are recognised from LVGL gestures and, as a fallback, from the press/release movement (≥ 40 px within 1 s), so slow swipes count too. A press that travels under 10 px is a tap (or a hold at 600 ms); 10..39 px does nothing, so a drift never seeks or turns. A hold has one meaning: a drag after it is not a swipe, and a button held 600 ms does not act as a tap. A hold on a sentence adds a bookmark (on one that has a bookmark it says `Already bookmarked`; with 16 it says `Bookmarks full`); bookmarks are saved per book and come back when the book reopens. Removing one is done from Contents, which asks first.

A figure shows in the text as its own row, `[Figure N] caption`, in the accent
colour with a thin rule on its left. It is laid out like any other line and is
never highlighted.

During audio-only passages the highlight clears and the page stays put.
Pages are worked out when the chapter loads. Keep each sentence together
when it fits. For a sentence taller than a page, turn the page to read
the next complete lines. Each part shares one highlight and tap target.
Follow returns to the first part because the cue times the whole sentence.

## Controls

| Input | Action |
| --- | --- |
| Physical Play/Pause (primary), or the status strip while following | Play or pause |
| Tap a sentence | Seek to its narration and follow it. Unnarrated sentence: shows `Not narrated` |
| Swipe left / right in the page, or tap the right / left margin | Next / previous page. Audio keeps playing, follow turns off |
| The status strip while browsing (`Now reading · p N`) | Return to the narrated page |
| `Ch N · p/n` | Contents. Pick a chapter to jump there |
| `‹ Library`, or swipe right from the left edge | Save and go back to the Library. Narration keeps playing; the Library shows a "Now reading" row that returns to the book |
| Swipe up from the bottom edge | Contents, full screen (Book ▸ Chapter ▸ page) |
| Swipe down from the top edge, or tap the gear | Open Settings. Choose Light or Dark, Mono (Vibes Mono) or Sans (Inter) book text, speed 0.5x, 1x or 2x, sleep timer off, 15, 30 or 60 minutes, figures on or off, and Animated or Still "Play key feedback" (how a Play/Pause key press is echoed at the screen edge). Choices persist in `settings.cfg`. |
| Tap a `[Figure N]` row | Open the figure viewer. Audio keeps playing |

The sleep timer counts uninterrupted playback. When it pauses, the strip
shows the play icon with `Paused · Sleep timer` for two seconds. Tap the strip to resume.
The settings file stores non-default choices such as `font=inter`,
`speed=0.5` or `speed=2`, `sleep=15`, `sleep=30` or `sleep=60`,
`figures=off` and `motion=reduce`.

For F6, Classic 2012 is an optional third theme alongside Light and Dark.
Choose the theme in Settings. Keep it across launches and apply it to
the Library, Reader, Settings, Contents, figure viewer and key feedback.
The current build offers Light and Dark.

Physical Play/Pause belongs to ReadAlong while a book is open or narrating: 1 click plays or pauses, 2 clicks go to the next narrated sentence, 3 clicks go back a sentence (or restart the current one if more than 2 s in). Each press is echoed at the left screen edge beside the physical key (F7, docs/ux/edge-press): the edge (a 14 × 96 region) dents in up to 12 px like glass pushed by the key (in accent_fill, the slate of the tile, in both themes), a 20 × 32 tile in accent_fill with a 16 px play, pause, next-sentence or previous-sentence icon (an unavailable icon when the action cannot run) sits in the dent for 600 ms, then the edge springs back; at most 6 small redraws per press and nothing while idle. With "Play key feedback" set to Still, or when less than two blocks of audio are queued, the dent is replaced by a static 3 px tick under the same tile. While a book is paused a 6 × 40 notch in the accent colour (at least 3:1 on the page in both themes) marks the Play/Pause key; it is a mark, not a button (it steps aside while a press shows, and is hidden in an audio error, at the end of the book and under Contents and Settings). The key centres default to y 40 / 115 / 189 (Vol+, Play/Pause, Vol−, `ui/ra_edge.h`) and a device calibration can override them with `key_y_volup=`, `key_y_play=`, `key_y_voldown=` in `settings.cfg`. Everywhere else, Play/Pause, Home, volume and sleep behave as stock; volume always uses the stock overlay.

## Figure viewer

Full screen, same theme as the reader. The figure loads when its row is tapped
(`Loading figure…` meanwhile) and its memory is returned on `‹ Back`.

| Area | Shows |
| --- | --- |
| Top bar | Back icon and `Back` on the left, the figure title, `Fit` on the right (dimmed at Fit) |
| Figure | Fitted to the screen at first. Drag pans when zoomed |
| Bottom bar | Zoom-out and zoom-in icon buttons, left and right halves (dimmed and not tappable at the limits) |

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
If the audio doesn't match the text, the reader shows `Audio doesn't match` / `Text only, no sound` and won't play; a book with no audio shows `No audio found` / `Text only, no sound`.

The local ARM engine supports 0.5x, 1x and 2x for standard 22050 Hz mono
packages. A selection made while paused applies when playback starts.
During playback, already queued speech finishes at the old speed. The
highlight follows the rate that has reached the mixer. Changing speed
does not restart the voice. Other audio formats support 1x only.

With the [P8 app and runtime](research/P8.md), a single 1x recording
with its original digest and no figure table can continue across Home.
Reopening ReadAlong follows the playing sentence. After a cold start,
the saved recording opens paused. On a background stream, pause before
selecting 0.5x or 2x. That choice switches to local playback. Local
playback stops on Home. The reader sleep timer runs in the foreground.

## Matching

The Mac packer (`tools/duet_pack.py`) aligns the narration with the EPUB. Each
cue is `text` (one sentence), `unmatched` or `gap`. A sentence read twice gets
two cues; tapping it seeks to the first.

| Book | Original Duet export | With reviewed intervals |
| --- | ---: | ---: |
| Thinking in Systems | 3,104 / 3,354 | 3,151 / 3,354 |
| The Art of Doing Science and Engineering | 4,485 / 5,217 | 4,542 / 5,217 |

[G6](research/G6.md) records the listening evidence. Keep silent passages
readable without a timed highlight. Use sentence highlighting. The word
timestamps are too inconsistent for a moving word highlight.

## Verification status

- The operator reported smooth narration, page changes, a tap seek,
  single presses, sleep and wake on 4b43e8a. The trace from that build
  still failed the stricter reserve check. See [G2](research/G2.md).
- [G8](research/G8.md) checks all three speeds in NanoEmu.
  [G7](research/G7.md) covers both complete books with a simulated
  mixer and actual LVGL layout, plus a 122-minute NanoEmu replay
  with a flat largest block and 323147000 matching stereo frames.
- The current build still needs a physical chapter crossing, a long heap
  trace, a listen at all three speeds and a P2 multi-click test. Retain
  the requirement for continuous playback during these checks.
