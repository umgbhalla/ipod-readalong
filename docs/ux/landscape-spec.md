# ReadAlong landscape spec (F13)

Status: design spec, revision 2, 2026-12-21 (human feedback: pure text
left, one right control column, chapter and progress in a drawer, no
permanent bars; section 2 is the visual system). Nothing here is built yet. F13 starts
after F12 (vertical scrolling reader) merges. This spec builds on F12's
reader and F11's slide transitions. Every portrait rule in
docs/ux/polish-spec.md still applies unless this spec overrides it: palette
(section 3), type roles (4), icons (5), pressed states (14) and the gesture
classifier (13). The platform side is codex-platform A2
(NanoApps-platform `docs/platform/landscape.md`, RC5.3: `HB_LV_ROTATE`,
`hb_orientation()`, `hb_display_set_rotation()`).

**Notation.** It matches polish-spec. Rects are `x0..x1 x y0..y1` in
**logical landscape pixels**, end-exclusive, on a 432 x 240 screen (x runs
left to right as the user sees it). Geometry is identical in Light and
Dark. Colours are given by role, and section 3 of polish-spec gives the hex
for both themes. String widths were measured from the advance widths in
`ui/fonts/*.c` (Inter 14 unless named).

---

## 1. Which side: Home button on the left

**Decision:** support exactly one landscape pose. The user turns the
iPod **clockwise** from portrait, so the top of the device points right,
the Home button sits to the **left** of the screen and the side keys run
along the **top** edge. Display rotation is 270 degrees. In A2's naming it
is the opposite of the built `HB_LANDSCAPE_LEFT` (90, "top of the device to
the left").

Where the hardware ends up (nano 7: Vol+, Play/Pause and Vol- on the left
edge, top to bottom; Sleep/Wake on the top edge near the right corner; Home
below the screen; Lightning and headphone jack on the bottom edge):

| Part | Portrait | Home left (chosen, 270) | Home right (A2 as built, 90) |
|---|---|---|---|
| Side keys | left edge | **top edge**, left to right: Vol-, Play/Pause, Vol+ | bottom edge, left to right: Vol+, Play/Pause, Vol- |
| Home button | below the screen | left of the screen | right of the screen |
| Sleep/Wake | top edge, right end | right edge, lower end | left edge, upper end |
| Headphone + Lightning | bottom edge | left edge | right edge |

Why the Home button goes on the left:

1. **Keys on top are pressed on purpose and never by the grip.** A 76 x 40
   mm iPod held sideways rests on the fingers along its lower edge, with the
   index fingers on the upper edge. With Home on the right, Play/Pause and
   both volume keys sit on that lower edge, under the cradling fingers.
   Play/Pause has 1, 2 and 3 click meanings (play-pause, next sentence,
   back a sentence), so grip pressure would skip narration. On top, the key
   works like a camera shutter, pressed by an index finger.
2. **Volume goes up to the right.** On top the order is Vol-, Play, Vol+.
   With Home on the right, Vol+ would be on the left.
3. **Home stays away from the hand that taps.** The control column (section 3)
   is on the right, under the right thumb. With Home on the left, the right
   thumb never passes the Home button. With Home on the right, every reach
   for play/pause would graze it, and one press leaves the app.
4. **Cables leave on the left.** The earbud and charging cables exit away
   from the tapping hand and do not cross the column.

The cost is that Sleep/Wake sits at the lower end of the right edge, near
the column's play/pause button. Sleep/Wake sits on the narrow edge, and the
thumb works on the face, so a press needs a deliberate squeeze.

**Ask for codex-platform (A2 follow-up):** add `HB_LANDSCAPE_RIGHT = 270`.
Vote for it when `a[0] >= +26214` and `|x| > |y| + 9830`, with the same
200 ms, 150 ms gap and flat/diagonal rules (the mirror of the LEFT vote).
Map touch `(x, y) -> (431 - y, x)`, so logical `(lx, ly)` draws at physical
`(ly, 431 - lx)`. Use the mirrored dirty-rectangle copy. Recheck the copy
cost against the 4943 us clockwise median (it should be within 5%). The 90
pose then counts as "not ours" (section 9.2). **Fallback:** if the device
test rules out 270 (axis sign, copy cost), ship 90 with every rect in this
spec mirrored (`x' = 432 - x`), so the column sits on the left, away from the
Home button. Reason 1 is lost in that case and documented.

---

## 2. Visual system

The human brief: optical balance, a rendering system that feels made for
this device, clear feedback, and no random boxes. Every landscape screen is
built from three things only: a **page** on the left, a **column** on the
right, and a **drawer** that slides over the page when asked. There is no
top bar, no bottom strip and no permanent chapter or percent label
anywhere.

### 2.1 Page and column

| Zone | Rect | Fill | Role |
|---|---|---|---|
| Page | drawn `0..324 x 0..240`, touch `0..316 x 0..240` | paper | content only: book text, list rows, figure. Full 240 px height. Nothing is drawn over or above it except the drawer (section 4) and the temporary band (2.8) |
| Gutter | `316..324` | paper | dead 8 px between every page target and every column target (rule 2). Holds the F12 scroll indicator (not a target) |
| Column | `324..432 x 0..240` (108 wide) | paper | every control and every status word. Same paper as the page: the column is set apart by space and by its icons, not by a box |

**Separators are minimal.** No vertical rule between page and column, and
no rule anywhere on the reader. The only 1 px `line` rules left in
landscape are between list rows (Library, Contents) and between the two
navigation rows inside the drawer. Tone, not lines, marks layers: the
drawer and the band are `surface` on `paper`.

### 2.2 Grid and margins

- **Base unit 4 px.** Every rect edge in this spec sits on a multiple of 4
  (icon rects are centred inside them).
- **Horizontal margins (page):** text runs x `24..300` (276 px). Left
  margin 24, right margin 24 to the gutter, so the measure sits centred in
  the page. The spoken-sentence bar lives inside the left margin at
  `12..16`, 8 px from the text, so it never shifts the measure.
- **Vertical margins and baseline grid.** The reader text is clipped to a
  band, and its line pitch is the grid:

| Font | Pitch | Lines | Clip band (top / bottom margin) | Grid rows (line tops at rest) |
|---|---|---|---|---|
| Vibes Mono 14 | 20 (17 + 3) | 11 | `10..230` (10 / 10) | y = 10 + 20k |
| Inter 16 | **24** (20 + 4; portrait keeps 23 unless section 14 is accepted) | 9 | `12..228` (12 / 12) | y = 12 + 24k |

  The clip margins look small in pixels but read as 14 to 16 px to the
  ink, because the line box carries leading and ascender room above the
  cap height and descender room below the baseline. Measured to ink, top
  and bottom margins are within 2 px of each other and about two thirds of
  the side margins, the usual proportion for a wide page (the eye reads
  the side margins as the frame).
- **At rest the text sits on the grid.** Every follow glide, follow jump,
  rotation restore and chapter open ends with line tops on grid rows, so
  no partial line shows at the clip edges while following. Free finger
  scrolling (F12 browsing) may stop between rows; the clip band still
  keeps every cut line 10 to 12 px from the screen edge.
- **Column grid:** content is centred on x **378** (the column centre).
  Icons and labels use a 92 px slot `332..424` (8 px in from each column
  edge). The column's **optical centre is y 112**, 8 px above the
  geometric centre, because a mass at the exact centre reads low.

### 2.3 Type sizes

No new fonts (no rodata or heap growth). The physical type size matches
portrait, and F5's S/M/L/XL text size applies unchanged (pitch and grid
rows scale with it; the clip margins are recomputed so lines x pitch is
centred in 240).

| Role | Font | Where in landscape |
|---|---|---|
| book | Vibes Mono 14 or Inter 16 | page text: 30 columns of Vibes (9.125 px advance) or about 35 characters of Inter in 276 px |
| title | Inter SemiBold 20 | column screen titles (Library, Contents, Settings, Figure 2), drawer chapter title |
| row | Inter 16 | list row first lines, drawer navigation rows, drawer ‹ Library |
| ui | Inter 14 | column status line (time left, notices), drawer overline and progress labels, segments, row second lines |

### 2.4 Colour roles (polish-spec 3; no new roles, no new pairs)

| Use | Role |
|---|---|
| page, column, lists | paper |
| drawer, temporary band | surface (a raised layer); the band adds a 1 px line_strong border |
| book text / text on the spoken sentence | ink_body / mark_ink on mark_tint |
| spoken-sentence bar | mark_bar, 4 px |
| primary control glyph (play/pause) | ink |
| quiet controls (gear, drawer handle, close) | ink_soft at rest |
| navigation (Back, ‹ Library, Fit, zoom) and the "Now reading" cue | accent |
| status line (time left while playing, notices) | ink_soft |
| status line while paused | ink_faint (a stopped clock reads dimmer) |
| errors | warn, always with an icon |
| drawer progress line | track with accent fill, 2 px |
| every press | accent_fill (accent_down on a selected segment), content on_accent |

### 2.5 Icons

| Icon | Size | Where | Colour |
|---|---|---|---|
| play, pause | **32** (new size) | column transport | ink |
| settings (gear) | 20 | column top | ink_soft |
| contents (three lines) | 20 (new size of an existing icon) | column bottom: the drawer handle ≡ | ink_soft; accent while the drawer is open |
| now_reading + chevron_up / chevron_down | 20 + 20 | column middle while browsing | accent |
| return | 20 | column middle, "Back to where I was" | accent |
| close (cross) | 20 (new icon) | drawer top right | ink_soft |
| back | 20 | drawer ‹ Library, panel Back | accent |
| chevron_right, contents, bookmark | 16 | list rows, drawer rows | ink_soft / accent |
| warning, audio_off | 20 | band, column error state | warn / ink_soft |
| zoom_out, zoom_in | 24 | figure viewer column | accent |

New rodata: play and pause at 32 (A8, 2 x 1024 B), contents 20 (400 B),
close 20 (400 B): about 2.9 KB, no heap, through the existing pipeline
(polish-spec 5). Rule: one icon size per hierarchy level (32 primary, 20
secondary, 16 inside rows), never two sizes in one slot.

### 2.6 Press feedback (every target)

Every press shows **fill + slight inset** on touch-down, with no delay:

1. **Fill:** a rounded rect **inset 4 px inside the hitbox**, radius 12,
   in accent_fill. List rows and segments fill edge to edge as polish-spec
   14, radius 8. Icons and labels switch to on_accent.
2. **Inset:** the content moves **1 px down** and scales to **96%**
   (`translate_y 1`, `transform_scale 246`) about its own centre, like a
   key giving under the thumb.
3. **Hold-over:** after release the pressed look stays **80 ms** (one
   one-shot timer) before clearing, so even a 30 ms tap is seen. The
   action fires on release, not after the 80 ms.
4. A press that becomes a drag (travel >= 10, polish-spec 13) clears the
   fill at once, so a drag never looks like a press.

Cost: one invalidation of the control rect on press and one on clear,
user-initiated and bounded (allowed while audio plays, as polish-spec 14).
No animation runs; the 80 ms is a timer, not frames.

### 2.7 Status without clutter

Status lives in one place: the **status line** under the transport glyph,
`332..424 x 128..164` (two lines of ui at pitch 18, or one line at
`128..146`). The glyph's shape carries play state; the status line carries
time or a short word. Nothing else in the column changes with state.

| State | Transport glyph | Status line | Tap on the transport |
|---|---|---|---|
| Playing, following | pause 32, ink | `0:32 left` (chapter time; up to `1:02:04 left`, 74 px), ink_soft, in a fixed-width 92 px label so a tick redraws only it | pause |
| Paused | play 32, ink | `0:32 left`, ink_faint | play |
| Just toggled (1500 ms) | as above | `Playing` (48) or `Paused` (49), ink, then the time | play/pause |
| Browsing away (now reading elsewhere, F12) | **now_reading 20 + chevron 20** at `356..376` and `380..400 x 90..110`, accent; the chevron points toward the spoken line | the time, ink_soft (ink_faint if paused) | glide back, follow on (F12) |
| Back to where I was | return 20, accent, at `368..388 x 90..110` | `Back to` / `where I was`, accent | jump back, follow on |
| Resumed (2500 ms) | pause or play 32 | `Resumed` / `12:04` (or `1:02:04`), ink_soft | play/pause |
| Notice (2500 ms) | pause or play 32 | ink_soft, explicit breaks: `Bookmark` / `added`; `Bookmark` / `removed` (+ `Undo`, 4000 ms, in the portrait-style pill on the text page); `Bookmarks` / `full`; `Position` / `saved`; `Sleep timer` / `Paused`; one line `Not narrated` | play/pause |
| Book end | play 32 | `The end` (54), ink_soft | as portrait |
| Error (after the band, 2.8) | warning 20 (warn) or audio_off 20 (ink_soft) at `368..388 x 90..110` | `No sound`, warn or ink_soft | shows the band again |

While browsing, pause stays on the top-edge Play/Pause key; one tap on the
cue glides back and the play/pause glyph returns. The string-fit selftest
(polish-spec 16.5) measures every status form against 92 px.

### 2.8 Errors and notices: the temporary band

An error needs two full sentences (`Audio doesn't match` 137 /
`Text only, no sound` 131). It appears as a **temporary band inside the
page**, never a bar:

- Rect `16..308 x 172..228`, surface, radius 8, 1 px line_strong border.
  warning 20 (warn) or audio_off 20 (ink_soft) at `28..48 x 190..210`;
  line 1 (ui, warn or ink) at x `60..296` y `180..198`; line 2 (ui,
  ink_soft) at y `200..218`.
- It shows for **4000 ms** or until tapped. It is a target (292 x 56): a
  tap dismisses it and does nothing else. Then it collapses into the
  column error state (2.7), which stays until the error is fixed and
  brings the band back on tap.
- The follow position (3.2) sits above it, so the band covers at most the
  last two grid rows and never the spoken line. The text does not reflow.
- Library's "Book files are missing" uses the same band on the Library
  page. Notices never use the band; they fit the status line.

---

## 3. Reader

### 3.1 Layout

| Element | Hitbox | Ink / notes |
|---|---|---|
| Text page | `0..316 x 0..240` | one clickable container, hit test by y only (polish-spec 7.3), any x in `0..316` |
| Sentence label | `16..306` x its height | pad 8 left, 6 right, so text runs x `24..300`; lines on the grid (2.2) |
| Highlight tint + bar | tint on the sentence box `16..306`; bar `12..16` | mark_tint and mark_bar, as polish-spec 7.2: the only mark on the page |
| Bookmark mark | `302..318` x the first line of a bookmarked sentence | bookmark 16, accent, not a target; in the right margin and gutter, never in the column |
| Scroll indicator (F12) | `319..322` x proportional in `10..230` | 3 px, ink_faint, not a target, on F12's terms only (while scrolling, then fades) |
| Figure row | `16..306` x 44, any x in `0..316` | as polish-spec 7.1; caption 248 px |
| Inline image rows | scaled to fit 276 px wide | never wider than portrait, no new decode size |
| **Settings** (gear) | `324..432 x 0..52` (108 x 52) | gear 20, ink_soft, at `368..388 x 16..36`. Quiet, never accent |
| **Transport** (play/pause + status) | `324..432 x 60..172` (108 x 112) | glyph 32 at `362..394 x 84..116` (centre 378, 100); status line `332..424 x 128..164` (2.7). The glyph-and-status group centres on y 112, the column's optical centre. The largest target, under the resting right thumb |
| **Drawer handle** ≡ | `324..432 x 188..240` (108 x 52) | contents 20, ink_soft, at `368..388 x 204..224`. Tap opens the drawer (section 4); accent while open |

Gaps: gear to transport 8 (`52..60`), transport to handle 16
(`172..188`), page to column 8 (`316..324`). The gear icon is 16 px from
the top and the handle icon 16 px from the bottom, so the column is
symmetrical around its primary control.

Removed from revision 1: the Back button (Library is in the drawer and the
left-edge swipe still goes back), the Contents button with `Ch 12` (in the
drawer), the rail rule and surface, the B slot box, and the error band that
shortened the viewport.

### 3.2 Follow position (F12 in landscape)

- Auto-follow puts the top of the spoken line on **grid row 2**: y 50 in
  Vibes, y 60 in Inter. Two lines of context sit above it, and the band
  (2.8) can never cover it. A glide or jump follows F12's rule and lead
  guard and ends on the grid.
- F12's "scrolling away pauses follow" is unchanged; the cue is the
  column's browsing state (2.7).

### 3.3 Mockups (not to scale; the tables are authoritative)

The `:` at x 324 only marks the boundary in these sketches. Nothing is
drawn there.

Following, playing:

```
 0                                                      324              432
 +------------------------------------------------------:-----------------+ 0
 |                                                      :                 |
 |    Every evening, just as the sun slipped            :      (gear)     |  ink_soft 20
 |    behind the hills, Mara climbed the old            :                 | 52
 |  #[She carried a small brass lantern carefully]   [b]:                 | 60
 |  #[in her right hand.                         ]      :                 |
 |    At the top of the tower, she trimmed the          :       ||        |  pause 32, ink
 |    wick and lit the great lamp.                      :                 |
 |    Its warm golden beam swept slowly across          :    0:32 left    |  ink_soft
 |    the quiet harbor and the sleeping boats.          :                 | 172
 |    The fishermen on the shore knew that the          :                 | 188
 |    lantern keeper was watching over them.            :       ===       |  ink_soft 20
 |                                                      :                 |
 +------------------------------------------------------:-----------------+ 240
   # = mark_bar 12..16   [ ] = mark_tint   [b] = bookmark 16 in the margin
```

Browsing away (now reading elsewhere), and the temporary error band:

```
 +------------------------------------------------------:-----------------+
 |    ...text the user scrolled to...                   :      (gear)     |
 |                                                      :                 |
 |                                                      :     ((o  v      |  accent: tap glides back
 |                                                      :    0:32 left    |
 |                                                      :                 |
 |                                                      :       ===       |
 +------------------------------------------------------:-----------------+

 +------------------------------------------------------:-----------------+
 |    Every evening, just as the sun slipped            :      (gear)     |
 |    ...                                               :                 |
 |                                                      :       ||        |
 |  +------------------------------------------------+  :    0:32 left    |
 |  | /!\  Audio doesn't match                       |  :                 |
 |  |      Text only, no sound                       |  :       ===       |
 |  +------------------------------------------------+  :                 |
 +------------------------------------------------------:-----------------+
   band 16..308 x 172..228, 4000 ms or a tap; then the column shows /!\ No sound
```

---

## 4. The drawer (chapter, progress, navigation)

Everything revision 1 kept in permanent bars lives here: chapter title,
chapter number, percent, position, Library, Contents and Bookmarks.

### 4.1 Opening and closing

- **Open:** tap ≡; or drag **left** starting anywhere on the column. The
  drawer is finger-tracked: its left edge follows the finger from x 324
  toward x 0, with a 12 px soft shadow on that leading edge during motion
  only. Commit past **108 px** of travel (324 / 3) or on a flick (F11's
  velocity rule); otherwise it springs back. A tap runs the same slide in
  F11's slide time; Transitions = Instant snaps.
- **Close:** ✕; tap ≡ again; drag **right** starting anywhere on the
  drawer (tracked, same thresholds); or the left-edge swipe. Choosing
  Library, Contents or Bookmarks closes it as part of that transition.
- While open, the column stays live: play/pause works and the status line
  keeps ticking. The page under the drawer keeps following, so closing it
  shows the spoken line in place. Audio guards are F11's.

### 4.2 Layout (drawn `0..324 x 0..240`, surface)

| Element | Hitbox | Ink |
|---|---|---|
| ‹ Library | `0..120 x 0..52` | back 20, accent, at `16..36 x 16..36` + `Library` (row font, accent) from x 44. Slides to the Library (F11 back) |
| ✕ close | `264..316 x 0..52` (52 x 52) | close 20, ink_soft, at `280..300 x 16..36` |
| Overline | not a target | `Chapter 3 of 12` (ui, ink_soft) at x 24, y `56..74` |
| Chapter title | not a target | title font, ink, x `24..300`, y `76..102`, one line ending in "…" |
| Progress line | not a target | 2 px at `24..300 x 114..116`, track with accent fill to the book fraction |
| Progress labels | not a target | `41% of book` (ui, ink) at x 24; `12:04 left` (chapter, ui, ink_soft) right-aligned to x 300; y `122..140` |
| Contents › | `0..316 x 148..194` (list row, 46) | contents 16 accent at `24..40` + `Contents` (row, ink) from x 48; chevron_right 16 ink_soft at `284..300`. Opens Contents (section 6) |
| Row rule | not a target | 1 px line at `24..300 x 194` |
| Bookmarks › | `0..316 x 195..240` (list row, 45) | bookmark 16 accent + `Bookmarks` (row, ink) + count `3` (ui, ink_soft); chevron. Opens Contents scrolled to its Bookmarks section |

Library to ✕: 144 px apart. Header targets to the first row: 96 px. The
two rows are list rows (exempt from the 8 px gap, as polish-spec), each
at least 44 tall. Every drawer target is at least 8 px from the column.

```
 +------------------------------------------------------:-----------------+
 | <  Library                                     (x)   :      (gear)     |
 |                                                      :                 |
 |    Chapter 3 of 12                                   :                 |
 |    A Storm on the Water                              :       ||        |
 |                                                      :    0:32 left    |
 |    ===================---------------------------    :                 |
 |    41% of book                       12:04 left      :                 |
 |                                                      :                 |
 |    [=]  Contents                                >    :       ===       |  accent while open
 |    ---------------------------------------------     :                 |
 |    [b]  Bookmarks  3                            >    :                 |
 +------------------------------------------------------:-----------------+
   drawer = surface over the page; the column stays paper and live
```

---

## 5. Library

The page holds only rows; the column holds the screen's name and its one
control.

| Element | Hitbox | Ink |
|---|---|---|
| Settings | `324..432 x 0..52` | gear 20, ink_soft, at `368..388 x 16..36` |
| Column title | not a target | `Library` (68), title font, ink, centred on x 378 at y `96..122`; `3 books` (ui, ink_soft) at y `128..146`. Together centred on the optical centre |
| Column below y 60 | not a target | paper; the drag handle for Settings (drag down) |
| List viewport | `0..316 x 0..240` | paper, finger scroll, no momentum |
| Book row (pitch 96: 95 + a 1 px line rule `24..316`) | `0..316 x r..r+96` | cover 44 x 62 at `24..68 x r+12..r+74`. Text x `80..284`: title (row, ink) r+8, one line "…"; meta (ui, ink_soft) r+30 (`Ch 3 · 12:04 · 41%`, `New`, check 16 + `Finished`); author (ui, ink_soft) r+48; resume snippet (last-read book) r+66; progress 2 px `80..300 x r+88..r+90`. chevron_right 16 at `288..304` centred on the cover |
| Now reading row | its own row on top | mark_tint, mark_bar `0..4`, title mark_ink, meta now_reading 16 + `Ch 3 · Playing` |
| Empty state | none | drawn book 44 x 62 at `140..184 x 32..94`; `No books yet` (title) centred on x 162 at y `108..132`; the instruction (ui, ink_soft) centred in `24..300` from y 144 |
| Missing-files notice | tap dismisses | the temporary band (2.8) on the Library page, 4000 ms |

```
 +------------------------------------------------------:-----------------+
 |#+----+  The Lantern Keeper                       >   :      (gear)     |
 |#| LK |  ((o Ch 1 · Playing                          :                 |
 |#|    |  ReadAlong Fixture Authors                   :                 |
 |#+----+  "She carried a small brass lantern…"        :     Library     |
 |#        =========------------------------------     :     3 books     |
 |  ---------------------------------------------------:                 |
 |  +----+  The Tide Almanac                       >   :                 |
 |  | TA |  New                                        :                 |
 |  |    |  Another Author                             :                 |
 |  +----+                                             :                 |
 |  ---------------------------------------------------:                 |
 |  +----+  Thinking in Systems  (cut: list scrolls)   :                 |
 +------------------------------------------------------:-----------------+
```

---

## 6. Contents (full-screen panel, opaque)

| Element | Hitbox | Ink |
|---|---|---|
| Back | `324..432 x 0..52` | back 20, accent, at `368..388 x 16..36` (icon only: the column title names the screen) |
| Column title | not a target | `Contents` (88), title font, ink, centred on x 378 at y `96..122`; `Ch 3 of 12` (ui, ink_soft) at y `128..146` |
| Jump | `324..432 x 188..240` | bookmark 16 + `Bookmarks` (ui, accent), centred; scrolls the list to its Bookmarks header. Once the list is there it reads contents 16 + `Chapters` and scrolls to the top. Hidden when there are no bookmarks |
| List viewport | `0..316 x 0..240` | paper, scrolled on open so the current row is on grid row 2 |
| Chapter row (pitch 58) | `0..316 x r..r+58`, rule `24..316` | number (ui, ink_soft) right-aligned in `16..36`; title (row, ink) `44..280` at r+8, one line "…"; second line (ui, ink_soft) at r+30; chevron_right 16 at `288..304` |
| Current chapter row | same | mark_tint, mark_bar `0..4`, now_reading 16 (pause 16 while paused) before the second line |
| Figures header (36), figure row (58) | full width | as revision 1, text in `16..280` |
| Bookmarks header (36), bookmark row (58) | full width | as polish-spec 8; the remove prompt fits |

```
 +------------------------------------------------------:-----------------+
 |#1  The Light on the Point                        >   :       <         |  accent
 |#   || 0:25 left · 0%                                 :                 |
 |  ---------------------------------------------------:                 |
 |  2  A Storm on the Water                         >   :    Contents     |
 |     0:19                                             :   Ch 3 of 12    |
 |  ---------------------------------------------------:                 |
 |  [pic] Figures                                       :                 |
 |  Figure 1 · Ch 1                                 >   :                 |
 |  The lighthouse on the point, with its lamp…         :  [b] Bookmarks  |
 +------------------------------------------------------:-----------------+
```

---

## 7. Settings (full-screen panel, opaque; the same from Reader and Library)

### 7.1 The new row: Orientation

`Auto` / `Portrait` / `Landscape`, saved globally in `settings.cfg` as
`orientation=portrait` or `orientation=landscape`. Auto is the default and
is not written. `Landscape` is 73 px, so its segment is 80 wide (3.5 px of
padding a side; set letter_space -1 if the kerned width measures over 74).
Auto locks nothing. Portrait and Landscape lock the layout whatever the
device does, and with either lock the gravity read is never called. The
setting applies on the segment's release:

- If the choice changes the current layout, the Settings panel itself
  re-lays out at once, through the switch in section 9. It keeps the
  Orientation row at the same relative height, so the finger lands on the
  choice it just made. The hidden screens are restyled later (9.4).
- If the choice matches the current layout, the switch is a style write
  on the segments only.

The row sits third, after Theme and Font, so it is above the fold in both
orientations. A user stuck in the wrong layout finds the lock without
scrolling.

### 7.2 Settings scrolls (overrides polish-spec 9 "No scrolling")

Seven rows no longer fit in portrait. Settings becomes a finger-scrolled
list in both orientations (no momentum, no elastic). The panel closes with
Back, the left-edge swipe (travel >= 60) or a drag up that starts on the
column (landscape) or its bar (portrait, until section 14 is accepted).

**Portrait** (unchanged from revision 1 unless section 14 is accepted;
label column `16..80`, segments `84..232`):

| Row | Label | Segments (44 tall) |
|---|---|---|
| Theme | `Theme` | Light `84..154 x 52..96`, Dark `162..232` |
| Font | `Font` | Mono `84..154 x 106..150`, Sans `162..232` |
| Orientation | `Orientation` (73) at x 16, y `160..178` | Auto `16..64 x 182..226` (48), Portrait `72..144` (72), Landscape `152..232` (80) |
| Speed | `Speed` | 0.5× `84..128 x 236..280`, 1× `136..180`, 2× `188..232` |
| Sleep timer | `Sleep` / `timer` | Off `84..154 x 290..334`, 15 min `162..232`; 30 min `84..154 x 342..386`, 60 min `162..232` |
| Figures | `Figures` | On `84..154 x 396..440`, Off `162..232` |
| Transitions | `Transitions` | Slide `84..154 x 450..494`, Instant `162..232` |

**Landscape** (labels ui, ink_soft, in `16..92`; segments `100..316`;
rows on a 56 px pitch from y 12, 12 px apart, so the top margin matches
the page grid):

| Row | Segments (44 tall) |
|---|---|
| Theme | Light `100..204 x 12..56`, Dark `212..316` |
| Font | Mono `100..204 x 68..112`, Sans `212..316` |
| Orientation | Auto `100..148 x 124..168` (48), Portrait `156..228` (72), Landscape `236..316` (80) |
| Speed | 0.5× `100..166 x 180..224`, 1× `174..242`, 2× `250..316` |
| Sleep timer | Off `100..204 x 236..280`, 15 min `212..316`; 30 min `100..204 x 288..332`, 60 min `212..316` |
| Figures | On `100..204 x 344..388`, Off `212..316` |
| Transitions | Slide `100..204 x 400..444`, Instant `212..316` |

Content ends at y 456. The fold at 240 cuts the Sleep timer row, which
shows the list scrolls. No rules between rows: the 12 px gaps separate
them. Column: Back `324..432 x 0..52` (back 20, accent), title
`Settings` (80) centred on x 378 at y `96..122`; below y 60 the column is
the drag handle to close (drag up).

```
 +------------------------------------------------------:-----------------+
 |  Theme        [    Light    ] [     Dark     ]       :       <         |
 |  Font         [    Mono     ] [     Sans     ]       :                 |
 |  Orientation  [Auto][Portrait][  Landscape   ]       :                 |
 |  Speed        [ 0.5× ] [   1×   ] [   2×   ]         :    Settings     |
 |  Sleep timer  [    Off      ] [    15 min    ]       :                 |
 +------(fold: the list scrolls)------------------------:-----------------+
```

---

## 8. Figure viewer

Landscape suits figures best: most diagrams are wider than tall, and the
fit box grows from 240 x 340 to **324 x 240**.

| Element | Hitbox | Ink |
|---|---|---|
| Image area | drawn `0..324 x 0..240`, touch `0..316 x 0..240` | pan, double tap, pinch as portrait. Pure image, nothing over it |
| Back | `324..432 x 0..52` | back 20, accent, at `368..388 x 16..36` |
| Column title | not a target | `Figure 2` (79), title font, ink, centred on x 378 at y `68..94` |
| Status line | not a target | `332..424 x 100..118`: zoom `150%` (ui, ink_soft) while zoomed. For 2500 ms, warning 20 (warn) at `368..388 x 68..88` replaces the title and the line reads `Not enough` / `memory` (warn) at `94..130` |
| Fit | `324..432 x 136..180` | `Fit` (ui, accent), centred; shown only while zoomed in |
| Zoom out | `324..374 x 188..240` (50 x 52) | zoom_out 24 at `337..361 x 202..226`; ink_faint at Fit |
| Zoom in | `382..432 x 188..240` (50 x 52) | zoom_in 24 at `395..419 x 202..226`; ink_faint at 4x or when refused |
| Messages | not a target | `Loading figure…`, `This figure is too big to show`, centred on x 162 on the page |

- **Fit:** `scale = min(324 / w, 240 / h)`. For a wide figure this exceeds
  the base copy (packed into 240 x 340), so the viewer uses the existing
  "sharper copy when zoomed" path at Fit: the upscaled base copy first,
  the sharper copy if memory allows. View buffer 324 x 240 x 2 = 155.5 KB,
  below portrait's 163 KB. Not a packer change.
- Zoom steps (1.5×, up to 4× Fit) are relative to the landscape Fit. The
  left-edge back swipe works at Fit only.

```
 +------------------------------------------------------:-----------------+
 |                                                      :       <         |
 |        8 m |        .-*-.                            :                 |
 |        6 m |     .-'     '-.                         :    Figure 2     |
 |        4 m |  .-'           '-.                      :      150%       |
 |        2 m |-'                 '-.                   :                 |
 |            +---------------------------              :      Fit        |
 |             8pm  10pm  12am  2am  4am  6am           :                 |
 |                                                      :   (-)     (+)   |
 +------------------------------------------------------:-----------------+
```

### 8.1 Where every message goes

| Message | Portrait (today) | Landscape |
|---|---|---|
| Reader notice, resumed, back-to, now reading, book end, playing/paused | strip B | column status line (2.7) |
| Reader error | strip B, two lines | temporary band (2.8), then the column error state |
| Library toast | `16..224 x 376..424` | temporary band on the Library page (2.8) |
| Figure viewer "Not enough memory" | bottom bar, 2500 ms | column status line (8) |
| Contents remove prompt | in the row | in the row |

On a rotation, a running notice or band keeps its remaining time and is
redrawn in its new place. No timer restarts.

---

## 9. Switching

### 9.1 Detection and debounce

- Auto only. Each UI frame reads the accelerometer (`hb_accel_read_raw`:
  three words from the sensor dispatcher's buffer, no syscalls) and votes
  in the app (`ra_orient_sense`, A2's thresholds; the device SDK has no
  `hb_orientation`). Home on the left reads -X on the nano (ui/ra_orient.h
  gives the evidence; one capture confirms it), the opposite of A2's
  assumed sign. The display turn is the app's too (ui/ra_rotate.c: the
  432 x 240 canvas comes from the OS heap while landscape, never .bss, so
  the launch span stays under the device gate). That is the only
  per-frame cost of F13: under 2 us, and zero when the setting is a lock or
  the screen is off.
- **Platform debounce (A2):** the dominant gravity axis must exceed 0.4 g
  with 0.15 g separation for 200 ms of consecutive polls. A gap over 150 ms
  cancels. Flat and diagonal poses keep the last state.
- **App debounce on top:** commit only when the platform orientation has
  differed from the current layout for **500 ms** in total (the platform's
  200 ms plus 300 ms of settle, re-checked at commit). After a commit,
  hold a **1000 ms lockout** before another one. Reading in bed or on a
  bus wobbles the device, and one late rotation costs less than a
  flip-flop.
- **The other landscape** (the pose not supported, section 1) and
  upside-down portrait count as "no vote": the layout stays as it is.
- **Launch:** in Auto, take one raw sample before the first draw and use it
  if it votes clearly (same thresholds). Otherwise start in portrait. The
  app never draws portrait and then flips at launch while held sideways.
- **Screen off (G3):** no polls and no commits. On wake, take one sample
  and apply it before the first frame, together with G3's wake re-anchor
  (one redraw, not two).

### 9.2 Never mid-gesture

The commit waits (the pending orientation is kept) while any of these is
true:

- a finger is down anywhere: a pending tap or hold timer, a scroll drag, a
  column drag, a drawer drag, an edge swipe, a segment press, a pinch or a pan
- an F11 or F11b transition is tracking, completing or springing back
  (snapshots are orientation-bound)
- an F12 momentum scroll or follow glide is moving
- the Library one-shot marquee is running (it is cancelled instead: the
  marquee is cosmetic)

When all are false, the app re-reads the platform orientation. If the
device has turned back, nothing happens. Otherwise the commit runs in that
frame (the 500 ms has usually passed while the finger was down). Because a
gesture is never interrupted, no press can land on a target that moved
under the finger.

### 9.3 Keeping the place

Captured just before the commit, in the logical coordinates of the old
layout:

| Screen | Anchor | Restored as |
|---|---|---|
| Reader, following (spoken line on screen) | the spoken **line**: its sentence, the byte offset of its first character (F10 line-level interpolation inside long sentences), and its relative height `r = (y_line - top) / viewport_h` | the same line at `r x new viewport_h`, clamped to `8..(h - line - 8)`. Follow stays on, and nothing glides after the switch. The next follow move happens at the next sentence, as usual |
| Reader, browsing (spoken line off screen) | the first fully visible line's byte offset at its y | the same line at the same relative height. Browsing state and the column's "Now reading" cue stay. The chevron direction is recomputed |
| Drawer (open) | nothing: it has no scroll | stays open and is re-laid out with the screen; while it is being dragged the commit waits (9.2) |
| Contents, Library, Settings | the first visible row index and the pixel offset into it | the same row at the top. Settings keeps the Orientation row in place when it caused the switch (7.1) |
| Figure viewer | the image point at the view centre and the zoom as a multiple of the base copy | the same point centred. Zoom keeps the multiple if it is >= the new Fit, otherwise Fit |

The highlight, the bookmark marks and pressed or selected states are
attributes of sentences and rows, so they move with them. Nothing is
recomputed from the audio clock.

### 9.4 Work and cost budget

The commit runs in one UI frame:

1. Capture the anchor (9.3).
2. `hb_display_set_rotation(angle)` (A2).
3. **Visible screen only:** apply its geometry table (this spec or
   polish-spec) to the existing objects with `lv_obj_set_pos/size`. Nothing
   is created or freed and no font changes.
4. **Reader text:** re-wrap only the lines around the anchor at the new
   width: the viewport plus one viewport above and below (about 36 lines
   of Vibes), placed relative to the anchor. The rest of the chapter's line
   map is rebuilt in **64-line slices, one per frame, at most 4 ms each**,
   with the F10 font-change path and its audio-lead guard (no slice while
   the lead is under 2 blocks). Until it finishes, heights above and below
   the window are estimates. When it finishes, the scroll offset is rebased
   by the error, so the anchor does not move on screen.
5. Invalidate the screen once, which gives one full redraw (rasterise plus
   the A2 rotated copy, 4943 us median on NanoEmu).

**Budget: steps 1 to 5 take at most 40 ms on the loop.** That is the size
of F11's worst snapshot (36 ms), which ran with at least 609 ms of audio
lead. The commit is not started while the lead is under the F11 guard; it
is retried next frame. New trace marker
`RAROT <angle> <relayout_us> <draw_us> <lead_ms>`.

**Hidden screens** (the Library under the reader, Contents, Settings, the
reader under an open panel) are marked stale and re-laid out later: one
per frame in idle frames once the lead is healthy, or, at the latest, at the
touch-down that snapshots them for a transition (still within the 40 ms).
If a stale screen is not ready, that one transition snaps (F11's Instant
path) instead of stalling.

**Line maps:** the reader keeps the line maps of **both** orientations for
the open chapter. After the first round trip, switching back re-wraps
nothing. A map stores a 32-bit byte offset per line, so a 2,000-line
chapter costs 8 KB. A chapter change frees the inactive map.

**After the switch:** no per-frame work beyond the 4 ms slices, which end
when the map is complete (S1: zero invalidations per idle poll, in both
orientations).

**Memory note:** `HB_LV_ROTATE` reserves a 414,720-byte logical canvas in
BSS, in portrait too. Together with F11's two 207,360-byte snapshots this
must be checked against the G7/U6 heap trace before F13 ships.

### 9.5 Audio never notices

Rotating calls no audio API. It does no seek or pause, writes no position
(the anchor lives in RAM), loads no segment and does no file I/O (except
`settings.cfg` when the user picks a lock in Settings, which goes through
the existing deferred save). The physical keys keep their meanings. A
volume key still raises or lowers volume. The stock volume overlay is drawn
by RetailOS in portrait, so it appears sideways over a landscape app.
That is a known limitation the app cannot change.

---

## 10. F11 transitions and gestures in landscape

The classifier constants are unchanged (tap slop 10, swipe 40, edge 16,
edge travel 60, 1000 ms, hold 600). Commit thresholds are a third of the
axis the panel travels on, with the same spring and audio guard.

| Transition | Portrait | Landscape |
|---|---|---|
| Reader -> Library (back) | right swipe from x < 16, travel >= 60, commit past 80 px | **same edge and direction** (left edge, beside the Home bezel), commit past **144 px** (432 / 3). Also ‹ Library in the drawer |
| Drawer open / close | (section 14) | drag **left** from anywhere on the reader column / drag **right** on the drawer, commit past **108 px**; tap ≡ or ✕ (section 4) |
| Library -> Reader, Back buttons (F11b) | horizontal slides | the same slides on 432 px |
| Contents open | drag up on the strip | from the drawer (Contents ›, Bookmarks ›), rising from the bottom edge; or drag **up** starting anywhere on the reader column (shortcut). Commit past **80 px** (240 / 3) |
| Contents close | drag down on its bar | drag **down** on the Contents column; Back; or the left-edge swipe |
| Settings open | drag down on the top bar | tap the gear; or drag **down** starting on the reader or Library column. Drops from the top edge, commit past 80 px |
| Settings close | drag up on its bar | drag **up** on the Settings column; Back; or the left-edge swipe |
| Contents -> chapter or figure, viewer zoom (F11b) | from the row rect | the same, from the row's landscape rect |
| Library -> Home (F11c) | left-edge swipe over the launch snapshot | **disabled**: the launch snapshot and Home are portrait only. The Home key exits |
| Reader vertical scroll (F12) | drag in the text column | drag in `0..316` |

The column is the single drag handle, and the drag's direction picks the
layer: left = drawer, up = Contents, down = Settings. A press on the
transport that travels 10 px or more is a drag, not a tap, and its press
fill clears at once (2.6).

**Drawing:** A2 notes that the portrait post-render hook (F11's opaque
in-place shift, `ui/ra_transition.c`) is valid only while
`hb_lv_fb_width()` is 240. In landscape the transition shifts and dims into
the **logical canvas**, and A2's dirty-rectangle copy presents it (4943 us
a full frame). Snapshots are 432 x 240 RGB565, 207,360 bytes. The drawer
slide uses the same mechanism over the page rect only (324 x 240, 155,520
bytes, inside the existing snapshot buffer). **Acceptance:**
`tools/transition_check.py` on a landscape replay of mixed and long shows
at least 55 fps app and LCD and a minimum lead of at least 500 ms, drawer
included. Below that, landscape uses the Instant path (gestures still
work, without tracking). The human decides after seeing the numbers, as
F11 did.

---

## 11. Pressed states, themes

- Every column target (gear, transport, ≡, Back, Fit, zoom buttons, Jump)
  and every drawer header target (‹ Library, ✕): fill + inset (2.6),
  radius 12.
- The transport in its browsing and "Back to where I was" states presses
  the same way, so the cue feels like a button although it has no box at
  rest.
- List rows (Library, Contents, drawer rows): full-row accent_fill, radius
  8, content on_accent and 1 px down (no scale on rows, which would shift
  long text).
- Segments: polish-spec 14 (accent_fill, or accent_down when selected),
  plus the 1 px inset and the 80 ms hold-over.
- The temporary band: accent_fill for the hold-over, then it dismisses.
- Sentences and the reader figure row: polish-spec 14 unchanged (line
  fill), so a press never looks like the highlight moved.
- Light and Dark use identical rects. Every pair here is already a
  polish-spec section 3 selftest pair; landscape adds no colour roles.

---

## 12. Tests and goldens

1. **Geometry:** the polish-spec 16.3 target scan (>= 44 x 44, >= 8 px
   gaps) on every landscape screen and state, drawer open and closed, band
   shown, both themes. Every reader row in `0..316` does one thing (7.3).
2. **No bars:** a pixel scan of every reader golden finds only paper,
   text, the tint and bar, the bookmark mark and the scroll indicator in
   `0..324` (drawer and band closed), and no 1 px rule on the reader.
3. **Grid:** after a follow, glide, chapter open or rotation, every
   visible line top in the reader is on a grid row (2.2), Vibes and Inter.
4. **String fit:** every status form (2.7) against 92 px, every drawer
   label against its rect, every column title against 92 px.
5. **Press:** every target shows fill + inset within one frame of
   touch-down, holds 80 ms after release, and clears at once on a drag.
6. **Anchor:** the mock rotates mid-chapter while following, browsing,
   with the drawer open, inside a 3-line sentence and on a split sentence.
   The spoken line's relative height stays within one line pitch; a round
   trip restores the exact scroll offset.
7. **Deferral:** a rotation during a drag, hold, column drag, drawer drag,
   F11 slide, momentum or glide commits only after release and settle. A
   turn and turn back during a drag commits nothing.
8. **Audio:** across 50 rotations and 50 drawer open/close cycles while
   playing, the host stall test (S5) sees zero audio API calls from them,
   no underrun, and a lead never below the guard. `RAROT` <= 40 ms in
   NanoEmu, then on the device.
9. **Idle:** zero invalidations per idle poll in landscape in every status
   state, drawer open or closed (the time label tick excepted, as
   portrait).
10. **Goldens:** `9x_land_<screen>_<state>_<theme>.png` for the reader
    (playing, paused, just toggled, browsing up and down, back-to,
    resumed, each notice, book end, band, error state), the drawer
    (mid-drag, open, no bookmarks), Library (rows, Now reading, empty,
    band), Contents (current, figures, bookmarks, Jump in both forms,
    remove prompt), Settings (top, scrolled), the figure viewer (fit,
    zoomed, low memory, loading), and one pressed golden per target class.
    A `tools/ui_grid.py` sheet at 432 x 240 cells.

---

## 13. Edits other docs need when this is built

- docs/expectation-spec.md: a Landscape section (one pose, Home left; page
  plus column; the drawer holds chapter, progress and navigation), the
  Settings Orientation row and `orientation=` key, Settings scrolls, and
  F11c not offered in landscape.
- docs/ux/polish-spec.md: section 5 (play/pause 32, contents 20, close
  20), section 9 (Orientation row, row order, scrolling), section 14 (fill
  + inset + 80 ms hold-over for every target), and, if the human accepts
  it, the portrait proposal below.
- docs/goals.md F13: the chosen pose (270), the A2 follow-up ask, and the
  drawer.

---

## 14. Portrait proposal

The same feedback applies to portrait, which today spends a 44 px top bar
(Library, Contents with `Ch n`, gear) and a 48 px bottom strip (status B,
play A) on chrome: 21% of 432 px, with the chapter label as a permanent
box. Proposal, for the human to approve before anyone builds it:

- **Pure text page** `0..240 x 0..372` (touch `0..240 x 0..372`): text x
  `20..220` (21 Vibes columns, as today), bar `8..12`. Same grid rules as
  2.2: Vibes pitch 20 gives 18 lines in clip band `6..366`; Inter pitch 24
  gives 15 lines in the same band. No top bar: Library, Contents and the
  chapter label leave the top of the screen.
- **One control row** (the portrait column, turned) at `0..240 x
  380..432`, paper, no rule, 8 px below the page: gear `0..64` (ink_soft
  20), transport `72..168` (play/pause 32 at `104..136 x 382..414`, a
  one-line status `72..168 x 414..432`, ink_soft), ≡ `176..240` (ink_soft
  20). Gaps 8; quiet controls at the edges, play at the optical centre.
- **The drawer rises from the bottom** over the page (`0..240 x 0..372`,
  surface), finger-tracked from a drag up on the control row, commit past
  124 px (372 / 3). Same contents as section 4, stacked: ‹ Library and ✕
  on top, overline, chapter title (two lines), progress line and labels,
  then Contents › and Bookmarks › rows. Contents then opens from the
  drawer only, so the portrait drag-up-to-Contents moves to the drawer.
- **Status, errors, press feedback:** identical to 2.6 to 2.8. Two-line
  notices shorten to their one-line forms where they fit 96 px; the rest
  show in the band. The band is `12..228 x 300..364` inside the page.
- **Settings, Contents, Library** lose their top bars: Back (or the gear
  on Library) and the title move into the bottom row, so every screen has
  the same anatomy, content above and controls below in portrait, content
  left and controls right in landscape.
- **Cost:** Settings and Contents move their drag handles from the bar to
  the bottom row; Inter pitch 23 -> 24 changes goldens, not structure.
  Grid, margins and press rules then match landscape exactly, so a
  rotation only moves the column.

```
 +------------------------+ 0      +------------------------+
 |                        |        | <  Library        (x)  |
 |  Every evening, just   |        |                        |
 |  as the sun slipped    |        |  Chapter 3 of 12       |
 |  behind the hills,     |        |  A Storm on the        |
 |#[Mara climbed the    ] |        |  Water                 |
 |#[winding path to the ] |        |  =======-------------  |
 |  old stone lighthouse. |        |  41% of book  12:04 l. |
 |  ...                   |        |  [=] Contents       >  |
 |                        | 372    |  [b] Bookmarks 3    >  |
 | (gear)    ||     ===   | 380    | (gear)    ||     ===   |
 |        0:32 left       | 432    |        0:32 left       |
 +------------------------+        +------------------------+
   reading                           drawer open
```


## Rev 3 (human, 2026-12-21): collapsed rail + full-screen lists

Supersedes the always-open reader column and the side-column layouts for Library, Contents and Settings.

### Reader: collapsed rail by default
- Default state: text page spans x 0..408 (24 px margins kept), a 24 px **rail** at x 408..432 on level 1 depth (soft left shadow, 1 px highlight).
- Rail shows only state, never buttons: a 4x4 play-state dot (accent = playing, ink_soft = paused) at the optical centre and a 2 px vertical progress line for % of chapter.
- **A touch on the rail never activates anything.** Tap or drag left on it expands the panel (finger-tracked, ra_transition, 180 ms ease-out) to 108 px over the text (level 3 shadow, page dims 25%). Only then do gear, play/pause + time left, Contents/drawer work.
- Expanded panel has a collapse chevron at the bottom (44x44, `>`), and auto-collapses after 4 s with no touch, after a drag right on it, or after a tap on the text.
- Hardware Play/Pause, Vol keys always work, collapsed or not. Browsing away: the rail dot becomes the accent now-reading glyph; tapping the rail expands with "back to the voice" as the first control.
- Text never reflows on expand/collapse: the panel overlays; line length is fixed for the 408 px page.

### Library, Contents, Settings: full-screen
- No side column. Full width 432 with a compact header row (y 0..40): back arrow left (44x44 hit), title in title type, secondary count right-aligned muted (e.g. "3 books", "Ch 1 of 2"), gear or Bookmarks as the trailing control where relevant. Header sits on level 1 with a soft bottom shadow while content is scrolled, flat at the top.
- Content y 40..240 with the same optical margins (24 px) and baseline grid as the reader.
- Library: two-column card grid (cover + title + status + thin progress), 2 cards across, ~2 rows visible, vertical scroll.
- Contents: full-width rows; Figures and Bookmarks as section headers; the active chapter is a raised card with a left accent bar.
- Settings: two-column rows (label left, segmented control right) filling the width, vertical scroll.
- Same depth system (docs/ux/depth-system.md), same press feedback.

```text
 READER, collapsed (default)                                     rail
 ┌──────────────────────────────────────────────────────────────┬──┐
 │   Every evening, just as the sun slipped behind the hills,  │  │
 │   Mara climbed the winding path to the old stone lighthouse.│ ┃│ progress
 │  ▌She carried a small brass lantern carefully in her right  │ •│ state dot
 │  ▌hand.                                                      │  │
 │   At the top of the tower, she trimmed the wick and lit the │  │
 └──────────────────────────────────────────────────────────────┴──┘
 READER, expanded (tap rail; first tap only expands)
 ┌────────────────────────────────────────────────┬──────────────────┐
 │   Every evening, just as the sun slipped       ▒       ⚙          │
 │   Mara climbed the winding path to the old     ▒       ❚❚         │
 │  ▌She carried a small brass lantern carefully  ▒    0:32 left     │
 │   (page dims, panel casts shadow)              ▒       ≡          │
 │                                                ▒       ›  collapse│
 └────────────────────────────────────────────────┴──────────────────┘
 LIBRARY, full-screen
 ┌─────────────────────────────────────────────────────────────────┐
 │  Library                                         3 books    ⚙   │
 ├─────────────────────────────────────────────────────────────────┤
 │  ┌──┐ The Lantern Keeper          ┌──┐ The Tide Almanac         │
 │  │LK│ 🔊 Ch 1 · Playing           │TA│ New                      │
 │  └──┘ ━━━━━─────────              └──┘                          │
 │  ┌──┐ Thinking in Systems                                       │
 └─────────────────────────────────────────────────────────────────┘
```


## Rev 4 (human, 2026-12-21): no on-screen control that a gesture or a physical key already gives

Rule: the reader shows text and state only. Anything reachable by a swipe or a hardware key gets no permanent button.

| Action | Path | On-screen button |
|---|---|---|
| Play / pause | hardware Play/Pause (1 click) | none |
| Next / previous sentence | Play/Pause 2 / 3 clicks | none |
| Volume | hardware Vol +/- | none |
| Library / back | swipe from the left edge | none |
| Settings | drag down from the top edge (20 px zone) | none |
| Drawer (chapter, % , time left, Contents, Bookmarks) | drag up from the bottom edge (portrait) / left from the right edge (landscape), or tap the state bar | none |
| Back to the voice after browsing | tap the state bar (shows the now-reading glyph) | none |
| Seek | tap a sentence | none |
| Bookmark | long-press a sentence | none |

### State bar (both orientations)
- Portrait: 8 px bar at y 424..432, full width. Landscape: the 24 px rail of rev 3.
- It shows only a thin chapter progress line and the play-state dot (accent playing / ink_soft paused). After browsing away it shows the accent now-reading glyph. A touch on it never activates anything except opening the drawer, or gliding back to the voice when it shows the now-reading glyph.
- Text gets the full height: portrait text page 0..240 x 0..420.

### Drawer = the only control surface
- It holds Library, Settings, chapter N of M + title (wraps to 2 lines), progress with % of book and time left, Contents, Bookmarks, and a play/pause row (for the rare case without key access). It closes with a drag back, a tap on the dimmed page, or after 6 s idle.
- Rev 3's expanded column with gear, play and ≡ buttons is replaced by this drawer.

### Discoverability
- First launch only: a 3-step hint overlay ("swipe from the left: Library", "pull down: Settings", "pull up or tap the bar: chapter + contents") that is dismissed by any touch and saved as `hints=0`.
- Also a short hint toast the first time the user taps the text area without a sentence under the finger.
