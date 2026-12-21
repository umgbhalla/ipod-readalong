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
own row moves to the top as a raised card (depth L2, with its ribbon and
`Ch 3 · Playing`), and returns to it without reloading (docs/ux/polish-spec.md
section 10). The list starts 8 px under the header; a toast shortens the list
instead of covering rows.

| Area | Shows |
| --- | --- |
| Header | `Library` at the left and the book count (`2 books`) at the right; no gear: a pull down from the top edge opens the same Settings panel as the reader (Rev 4) |
| Bottom | No footer: theme and figures live in Settings |

The theme switches the whole app between light and dark at once: Library,
Reader, Contents, Settings and the figure viewer. The Theme row in Settings is
Light / Dark / Auto. The choice is global, saved in
`/Data/ReadAlong/state/settings.cfg` (`theme=dark`, `theme=auto`) and kept
across launches. Auto follows the local clock RetailOS keeps (the time in the
status bar, read with `hb_rtc_read`; the nano has no ambient light sensor):
Dark from 20:00 to 07:00, Light otherwise, Light when the clock cannot be read.
It is resolved at launch and when chosen, and the app looks at the clock again
every 30 s while it runs; a crossing restyles the whole app once, waiting
while a slide plays, a finger is down, or Search or the figure viewer is open.
A switch, live or by the clock, leaves no pixel of the old theme: the mock
selftest sweep (step 43) diffs every screen after every switch against a full
redraw and against the same screen built fresh. The Classic theme was removed;
a stored `theme=classic` loads as Light.
Both themes keep body text at 7:1 or more against the page and secondary text
at 4.5:1 or more; the current-mark bar is at 3:1 or more against the page and
against the highlight tint, and text on the tint is at 7:1 or more. Disabled
ink and control borders are at 3:1 or more.

Figures on or off is global too (saved as `figures=off` in the same file). Off
leaves the figure rows out of every chapter opened afterwards; the Contents
Figures section still lists every figure.

## Reader

One screen, 240 × 432. From top to bottom:

| Area | Shows |
| --- | --- |
| Top | Nothing: the reader is pure text (Rev 4, no top bar). A pull down from the top 20 px opens Settings |
| Text | The current page in Vibes Mono 14 by default, or Inter 16 when Settings → Font is Inter (the book font set, docs/fonts.md): curly quotes, dashes, ellipsis and the accents the packaged books use draw as themselves, never as boxes. The narrated sentence is highlighted with a solid marker. The narrated sentence has a tint and a 4 px bar on its left. The text is set in x 20..220 in 12..412 (the tint spans 16..224, the bar 8..12); there are no tap margins, and the sentences own the full 240 px width as tap targets. A tap picks the sentence under the finger or within 8 px of it, so a one-line sentence gets a 44 px band; a tap more than 8 px below the last sentence does nothing. The chapter is one continuous column that scrolls vertically (F12): no pages, no preview lines, no "...". At rest no line is cut by the screen edge or the pill |
| State bar (8 px, 424..432; touch 412..432) | Only state, never buttons: a 2 px chapter progress line with the play-state dot as its head (accent playing, ink_soft paused, warn after an audio error). After browsing away the head shows the accent now-reading glyph. A tap opens the drawer, or glides back to the voice while it shows the glyph; a drag up from the bottom edge opens the drawer under the finger |
| Drawer (Rev 4, the only control surface) | Rises from the bottom over the dimmed page (0..240 x 144..432): `Chapter N of M` and the chapter title (two lines, then "…"), a progress line with `41% of book` and the book's time left, then the rows Contents, Bookmarks (with their count) and Search. No Library button, gear or Play/Pause row: the left-edge swipe, the pull down from the top and the play/pause key do those. It closes by a drag down on it, a tap on the dimmed page, or 6 s without a touch. Narration keeps playing and following under it |
| Band and pill | An audio error shows once as a band over the last text rows (warning, `Audio doesn't match` / `Text only, no sound`) for 4 s, a tap or the next scroll; then the state bar's dot turns warn. Notices (`Bookmark added`, `Bookmark removed · Undo` (4 s; tap Undo), `Not narrated`, sleep timer), `Back to where I was` (5 s after a jump; tap to go back), `Resumed · 12:04` (3 s) and `The end` show as a pill at 332..364 (landscape: 8 px above the text page's bottom). A pill or band always shows its text, its shadow falls off evenly under it and leaves nothing behind when it goes (checked on the device's own framebuffer, every frame) |
| First launch | Three hint cards over the dimmed page name the three edges (pull down: Settings; from the left: Library; pull up or tap the bar: the drawer). Any touch dismisses them and still acts; the first tap that hits no sentence shows a one-time hint pill. Seen hints are saved as `hints=N` in settings.cfg |

Every tappable control is at least 44 × 44 px with at least 8 px to its neighbour. There are no pages, no page bar and no sideways swipes in the text: an up or down drag on the text scrolls the column under the finger, and a flick flies on with momentum. Contents, Settings and the Library slide in and out under the finger (Motion: Slide) or cut (Instant). A swipe right that starts within 16 px of the left edge and travels 60 px or more goes to the Library; a shorter one springs back. A press that travels under 10 px is a tap (or a hold at 600 ms); a drift of 10 px or more never seeks. One tap is one action: a second tap on the state bar right after it glided back to the voice does not open the drawer. A hold has one meaning: a drag after it is not a swipe, and a button held 600 ms does not act as a tap. A hold on a sentence adds a bookmark (with 16 it says `Bookmarks full`); a hold on a sentence that has one removes it: the notice reads `Bookmark removed` with an `Undo` action for 4 s (a tap on Undo puts it back, note and place in the list kept: `Bookmark restored`). In Contents (and the drawer's Bookmarks row, which opens it at Bookmarks) a swipe left on a bookmark row, or a hold on it, reveals a red `Delete` where its note chip was; a tap on Delete removes it (same notice and Undo, seen when Contents closes within 4 s), a tap anywhere else, a swipe right or 4 s keeps it. Every add, removal and Undo rewrites the book's `.bm` and `bookmarks.txt` at once (while narration plays, at the next pause or close). Bookmarks are saved per book and come back when the book reopens.

A figure shows in the text as its own 44 px row across the text column: a
1 px `line` border on `surface`, the 16 px picture icon, `Figure N` in the
accent colour (with `· caption` cut to one line when the book has no caption
line after it) and a chevron on the right. It is never highlighted; it darkens
to `line` while pressed. The whole row height, at any x, opens the figure.

During audio-only passages the highlight clears and the column stays put.
Row heights are measured when the chapter loads (and again on a font change);
only rows in view own a label. While narration follows, the column glides so
the spoken sentence sits in the upper third (a sentence taller than that
follows its spoken line); a low audio lead, the Instant setting or a far move
jump instead. Scrolling away pauses follow and the state bar shows the
now-reading glyph; a tap on it glides back. A drag that leaves the spoken
sentence in full view keeps following. The column ends with room for the pill,
so a resumed or followed last sentence is never under it.

## Controls

| Input | Action |
| --- | --- |
| Physical Play/Pause (the only play control on screen or off) | Play or pause |
| Tap a sentence | Seek to its narration and follow it. Unnarrated sentence: shows `Not narrated` |
| Drag up / down on the text | Scroll the column (a flick keeps going). Audio keeps playing, follow pauses |
| The state bar while it shows the now-reading glyph | Glide back to the spoken sentence |
| Tap the state bar, or drag up from the bottom edge | The drawer (chapter, progress, Contents, Bookmarks, Search) |
| Contents (drawer) | Contents, full screen, no back arrow (a left-edge swipe or a pull down at the list top closes it). Pick a chapter to jump there, a figure to open it, or a bookmark; the drawer's Bookmarks row opens it at Bookmarks. Swipe a bookmark row left (or hold it) for `Delete` |
| Swipe right from the left edge | Save and go back to the Library. Narration keeps playing; the Library shows a "Now reading" card that returns to the book |
| Pull down from the top edge (reader or Library) | Open Settings (full screen, no back arrow: a swipe up or the left edge closes it). Choose Light or Dark, Mono (Vibes Mono) or Sans (Inter) book text, speed 0.5x, 1x or 2x, Sleep (timer) off, 15, 30 or 60 minutes, figures on or off, and Motion (Slide or Instant). Choices persist in `settings.cfg`. |
| Tap a `Figure N` row in the text, or a figure in Contents → Figures | Open the figure viewer. Audio keeps playing; a swipe right from the left edge returns to where it was opened |

The sleep timer counts uninterrupted playback. When it pauses, the pill
shows `Sleep timer · Paused`; the Play/Pause key resumes.
The settings file stores non-default choices such as `font=inter`,
`speed=0.5` or `speed=2`, `sleep=15`, `sleep=30` or `sleep=60`,
and `figures=off`. Older `motion=` and `key_y_*=` lines are ignored and dropped on the next save.

Physical Play/Pause belongs to ReadAlong while a book is open or narrating: 1 click plays or pauses, 2 clicks go to the next narrated sentence, 3 clicks go back a sentence (or restart the current one if more than 2 s in). A key press has no on-screen echo (the F7 edge-press feedback was dropped after the rc3.1 device test). Everywhere else, Play/Pause, Home, volume and sleep behave as stock; volume always uses the stock overlay.

## Figure viewer

Full screen, same theme as the reader. The figure loads when its row is tapped
and zooms out of its row once the pixels are in (the reader stays meanwhile; after 0.8 s the viewer opens with `Loading figure…`). Its memory is returned when a swipe right from the left edge (at Fit) closes it.

| Area | Shows |
| --- | --- |
| Top | The figure title (not a target) |
| Figure | Fitted to the screen at first. Drag pans when zoomed |
| Foot | The caption note, if any. No Back, Fit or zoom buttons |

Pinch with two fingers zooms around the fingers. Double tap switches between
Fit and 2×; zoom goes up to 4× Fit. When zoomed,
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
| Thinking in Systems | 3,104 / 3,354 | 3,156 / 3,354 |
| The Art of Doing Science and Engineering | 4,485 / 5,217 | 4,548 / 5,217 |

[G6](research/G6.md) records the listening evidence. Keep silent passages
readable without a timed highlight. The sentence highlight stays the
reading aid. Inside it a thin underline (mark_bar, 2 px under the
baseline) marks the spoken word. Where the transcript confirms a sentence,
its word times come from the package (`chapters/chNN.words`,
[package format](package-format.md)); elsewhere the cue is shared over the
words by length. The underline moves only when the word changes, redraws
only the old and the new word's strip, and never moves while paused.
Settings has `Word underline` On / Off (the rows scroll to show it).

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
