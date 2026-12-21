# ReadAlong landscape spec (F13)

Status: design spec, 2026-12-21. Nothing here is built yet. F13 starts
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
3. **Home stays away from the hand that taps.** The control rail (section 3)
   is on the right, under the right thumb. With Home on the left, the right
   thumb never passes the Home button. With Home on the right, every reach
   for play/pause would graze it, and one press leaves the app.
4. **Cables leave on the left.** The earbud and charging cables exit away
   from the tapping hand and do not cross the rail.

The cost is that Sleep/Wake sits at the lower end of the right edge, near
the rail's play/pause button. Sleep/Wake sits on the narrow edge, and the
thumb works on the face, so a press needs a deliberate squeeze.

**Ask for codex-platform (A2 follow-up):** add `HB_LANDSCAPE_RIGHT = 270`.
Vote for it when `a[0] >= +26214` and `|x| > |y| + 9830`, with the same
200 ms, 150 ms gap and flat/diagonal rules (the mirror of the LEFT vote).
Map touch `(x, y) -> (431 - y, x)`, so logical `(lx, ly)` draws at physical
`(ly, 431 - lx)`. Use the mirrored dirty-rectangle copy. Recheck the copy
cost against the 4943 us clockwise median (it should be within 5%). The 90
pose then counts as "not ours" (section 9.2). **Fallback:** if the device
test rules out 270 (axis sign, copy cost), ship 90 with every rect in this
spec mirrored (`x' = 432 - x`), so the rail sits on the left, away from the
Home button. Reason 1 is lost in that case and documented.

---

## 2. Principles

- **One chrome rail instead of two bars.** At 240 px tall, a 44 px top bar
  plus a 48 px strip would cost 38% of the height. Portrait chrome is
  horizontal (top bar plus bottom strip). In landscape, all of it moves into
  one **rail** on the right edge, `328..432 x 0..240` (104 px wide). The
  content (text, lists, figure) gets `0..320` and the full 240 px of height.
  The 8 px gap `320..328` is dead paper and keeps every content target 8 px
  from every rail target (rule 2).
- **The same fonts at the same sizes.** Reading distance does not change
  when the device turns, so the physical type size stays the same. No new
  font files are added (no rodata or heap growth). Vibes Mono 14, Inter 16,
  Inter 14 and Inter SemiBold 20 keep their roles. F5's S/M/L/XL text size
  applies unchanged.
- **Same objects, new positions.** Rotating moves and resizes the existing
  LVGL objects of the visible screen. It never creates or frees widgets,
  changes fonts or touches audio.
- **Sheets stay vertical, the back stack stays horizontal.** Contents still
  rises from the bottom and Settings still drops from the top. Library is
  still underneath to the left (section 10).
- **Rail anatomy, shared by every screen:** surface fill, a 1 px `line`
  rule at x 328 (the rail's first column, inside the hitboxes), and targets
  that span the full rail width (104) or half of it (48 + 8 + 48). Titles
  are centred on x 380 in `336..424` (88 px), in Inter SemiBold 20, ink, and
  are never targets.

---

## 3. Reader

### 3.1 Layout

| Element | Hitbox | Ink / notes |
|---|---|---|
| Text column | `0..320 x 0..240` (`0..320 x 0..192` while the error band shows, 3.4) | one clickable container. Hit test as polish-spec 7.3, by y only, any x in `0..320` |
| Sentence label | `16..300` x its height | pad 6 left/right and 4 top/bottom, so text runs x `22..294` (272 px): **29 columns of Vibes Mono 14** (9.125 px advance; portrait is 21) or about **34 characters of Inter 16** (7.9 px average; portrait about 25). Line pitch 20 px (Vibes 17 + 3) or 23 px (Inter 20 + 3). **12 lines** on screen in Vibes or 10 in Inter (portrait shows 16 or 14), so a landscape screen holds about the same amount of text as portrait (about 350 characters) on fewer, longer lines. 29 to 34 characters per line is the widest a 240 px tall screen supports while showing two lines of context above the spoken line. Wider lines would mean fewer of them |
| Content padding | | 8 px paper above the first line and below the last (scroll content inset) |
| Highlight tint + bar | tint on the sentence box; bar `12..16` | as polish-spec 7.2 |
| Bookmark mark | `300..316` x the first line of a bookmarked sentence | bookmark 16, accent, not a target |
| Scroll position bar (F12) | `317..320` x proportional in `8..232` | 3 px, ink_faint, not a target. It is shown on the terms F12 gives the portrait bar |
| Figure row | `16..300` x 44, any x in `0..320` opens it | as polish-spec 7.1. The caption gets 256 px instead of 156 |
| Inline image rows | scaled to fit 284 px wide | never wider than in portrait, so no new decode size |
| Rail rule | `328..329 x 0..240` | line |
| **Back** (Library) | `328..376 x 0..44` | back 20, accent, at `342..362 x 12..32`. Icon only: "Library" (46) plus the icon does not fit beside the gear in 104 px. The left-edge swipe also goes back |
| **Settings** | `384..432 x 0..44` | gear 20, accent, at `398..418 x 12..32` |
| **Contents** | `328..432 x 52..96` | contents 16 + 4 px + label (ui, ink), centred, label at most 64 px. Forms: `Ch 12` (37), `Ch 128` (45), `128` (23). F12 removes page numbers, so there is no `p n/m` |
| **B slot** (status) | `328..432 x 104..180` (104 x 76), a target only while accent-filled | section 3.2 |
| **A play/pause** | `328..432 x 188..240` (104 x 52) | play or pause 20 at `370..390 x 204..224`. Disabled and audio_off rules as polish-spec 7.5 A. It sits in the lower right corner, under the resting right thumb |

Gaps: Back to Settings is 8 (`376..384`). Rail rows are 8 apart (`44..52`,
`96..104`, `180..188`). Text column to rail is 8 (`320..328`).

### 3.2 Rail slot B states

B uses the polish-spec 7.5 states, priorities and lifetimes, but the
content is laid out vertically in the 88 px between x 336 and 424, centred.
There are three templates (fixed positions, chosen once per state change):

- **icon + 2 lines**: icon 20 at `370..390 x 112..132`, line 1 at y
  `136..154`, line 2 at y `156..174`
- **icon + 1 line**: icon at y `120..140`, line at y `146..164`
- **2 lines**: lines at y `124..142` and `144..162`

| State | Fill | Template and text (width) | Tap |
|---|---|---|---|
| 7 Following | surface | 2 lines: `Playing` (48) / `Paused` (49), ink; time `0:32 left` (55, up to `1:02:04 left` 74), ink_soft, in a fixed 88 px centred label (a tick invalidates only that label) | none (a label) |
| 4 Browsing, F12 "Now reading" | accent_fill | icon + 1 line: now_reading 20 and chevron_up or chevron_down 20 side by side (8 px apart, centred: `356..376`, `384..404`), the chevron pointing toward the spoken line; `Now reading` (84), on_accent | glide back, follow on (F12) |
| 3 Back to where I was | accent_fill | icon + 2 lines: return 20; `Back to` (50) / `where I was` (80), on_accent | jump back, follow on |
| 5 Resumed | surface | icon + 2 lines: now_reading 20 accent; `Resumed` (62) / `12:04` (36; `1:02:04` 49), ink | none |
| 2 Notice | surface | icon + 1 or 2 lines with the portrait icon. Landscape forms (explicit break, never LVGL wrap): `Bookmark` / `added`; `Bookmark` / `removed`; `Already` / `bookmarked` (83); `Bookmarks` / `full`; `Not narrated` (83, one line); `Position` / `saved`; `Sleep timer` (75) / `Paused` | none |
| 6 Book end | surface | 1 line `The end` (54), centred at y `131..149` | none |
| 1 Error | surface, empty | B shows nothing. The error is the band in 3.4. A shows audio_off in ink_faint, not clickable | none |

The string-fit selftest (polish-spec 16.5) measures every landscape form
against 88 px.

### 3.3 Follow position (F12 in landscape)

- Auto-follow puts the top of the spoken line at **y 64** (inside the upper
  third, `0..80`). That leaves two lines plus the 8 px inset above it for
  context. A glide or jump follows F12's rule and lead guard.
- F12's "scrolling away pauses follow" and "tap B to glide back" are
  unchanged. Only B's location moves.

### 3.4 Errors in landscape

An error needs two full sentences (`Audio doesn't match` 137 /
`Text only, no sound` 131), which do not fit 88 px. It therefore shows as a
**band at the bottom of the content area**: `0..320 x 192..240`, surface,
1 px line rule at y 192. The band holds a warning or audio_off icon 20 at
`16..36 x 206..226`, line 1 (warn) at x `44..304` y `197..215`, and line 2
(ink_soft) at y `217..235`. It is the portrait strip-B error content with
260 px of text. While the band shows, the text viewport and column hitbox
end at y 192, so no line hides under it and no tap goes through it. That is
the Library toast rule. Errors last until fixed, so the shorter viewport is
the text-only reading mode.

### 3.5 Mockups (not to scale; the tables are authoritative)

Following, playing (Light; Dark has the same geometry):

```
 0                                                 320 328              432
 +--------------------------------------------------+ +-----------------+ 0
 |  Every evening, just as the sun               |  | |  <-   |  (gear) |
 |  slipped behind the hills, Mara climbed       |  | |       |         | 44
 |  the winding path to the old stone            |  | +-----------------+ 52
 |  lighthouse.                                  |  | |   [=] Ch 1      |
 |#[ She carried a small brass lantern     ]    [b]| |                 | 96
 |#[ carefully in her right hand.          ]      || +-----------------+ 104
 |  At the top of the tower, she trimmed         |  | |                 |
 |  the wick and lit the great lamp.             |  | |     Playing     |
 |                                               |  | |    0:32 left    |
 |  Its warm golden beam swept slowly            |  | |                 | 180
 |  across the quiet harbor and the              |  | +-----------------+ 188
 |  sleeping boats.                              |  | |                 |
 |  The fishermen on the shore knew that         |  | |       ||        |
 |  the lantern keeper was watching over         |  | |                 | 240
 +--------------------------------------------------+ +-----------------+
  # = mark_bar 12..16   [ ] = mark_tint   [b] = bookmark mark   | at 317 = scroll bar
```

Browsing away (F12 Now reading, B accent_fill), and the error band:

```
 +--------------------------------------------------+ +-----------------+
 |  ...text the user scrolled to...                 | |  <-   |  (gear) |
 |                                                  | +-----------------+
 |                                                  | |   [=] Ch 1      |
 |                                                  | +=================+
 |                                                  | ||  ((o  v      ||   accent_fill
 |                                                  | ||  Now reading ||   tap = glide back
 |                                                  | +=================+
 |                                                  | |       >         |
 +--------------------------------------------------+ +-----------------+

 +--------------------------------------------------+ +-----------------+
 |  Every evening, just as the sun ...              | |  <-   |  (gear) |
 |  ...                                             | +-----------------+
 |  (text viewport ends at y 192)                   | |   [=] Ch 1      |
 +--------------------------------------------------+ +-----------------+
 | /!\ Audio doesn't match                          | |   (empty B)     |
 |     Text only, no sound                          | +-----------------+
 +--------------------------------------------------+ |    x( (faint)   |
                                                      +-----------------+
```

---

## 4. Library

| Element | Hitbox | Ink |
|---|---|---|
| Rail title | not a target | `Library` (68), title font, ink, centred on x 380, y `8..36` |
| Settings | `328..432 x 52..96` | gear 20, accent, centred at `370..390 x 64..84` |
| Rail below y 104 | not a target | surface. It is the drag handle for Settings (section 10) |
| List viewport | `0..320 x 0..240` (`0..320 x 0..176` while a toast shows) | paper, finger scroll only, no momentum, the whole viewport is the scroll target |
| Book row (pitch **96**: 95 + the 1 px line rule `16..320` as its last row) | `0..320 x r..r+96` | cover 44 x 62 at `16..60 x r+12..r+74` (1 px line border in dark). Beside it, x `72..284`: title in row font, ink, at y r+8, **one line** ending in "…". Meta line (ui, ink_soft) at r+30, for example `Ch 3 · 12:04 · 41%` (128), `New`, or check 16 + `Finished`. Author (ui, ink_soft) at r+48. Resume snippet (F9, last-read book only) in curly quotes at r+66, one line ending in "…". Progress line 2 px `72..304 x r+88..r+90`, track with accent fill. chevron_right 16 at `296..312` centred on the cover (r+35) |
| Now reading row | the book's own row in the top slot | as polish-spec 10: mark_tint, mark_bar `0..4`, title mark_ink, meta now_reading 16 + `Ch 3 · Playing` |
| Empty state | none | drawn book 44 x 62 at `138..182 x 32..94`; `No books yet` (title font, 127) centred on x 160 at y 106..130; the instruction (ui, ink_soft) wrapped and centred in `32..288` from y 140 (3 lines) |
| Toast | not a target | `16..304 x 184..232`, toast_bg, 1 px line_strong border, warning 20 warn at x 24, two lines (toast_ink) from x 52. The list ends at y 176 while it shows |

2.5 rows are visible, and the cut third row shows the list scrolls.
Portrait (3 rows of 126) carries the same information. Landscape stacks the
four text lines beside the cover instead of putting author and snippet
under it.

```
 +--------------------------------------------------+ +-----------------+
 |#+----+  The Lantern Keeper                    >  | |     Library     |
 |#| LK |  ((o Ch 1 · Playing                       | |                 |
 |#|    |  ReadAlong Fixture Authors                | +-----------------+
 |#+----+  "She carried a small brass lantern…"     | |     (gear)      |
 |#        =========-------------------------------- | +-----------------+
 |--------------------------------------------------| |                 |
 | +----+  The Tide Almanac                      >  | |                 |
 | | TA |  New                                      | |                 |
 | |    |  Another Author                           | |                 |
 | +----+                                           | |                 |
 |         -----------------------------------------| |                 |
 |--------------------------------------------------| |                 |
 | +----+  Thinking in Systems  (cut: list scrolls) | |                 |
 +--------------------------------------------------+ +-----------------+

 toast:   +----------------------------------------------+   y 184..232
          | /!\  Book files are missing                  |
          |      Copy its folder again                   |
          +----------------------------------------------+
```

---

## 5. Contents (full-screen panel, opaque)

| Element | Hitbox | Ink |
|---|---|---|
| Back | `328..432 x 0..44` | back 20 at `340..360 x 12..32` + `Back` (33) accent from x 364 |
| Title | not a target | `Contents` (88), title font, centred on x 380, y `52..80` |
| Rail below y 88 | not a target | surface, the drag handle to close (drag down, section 10) |
| List viewport | `0..320 x 0..240` | paper, finger scroll, scrolled on open so the current row is visible |
| Chapter row (pitch **58**) | `0..320 x r..r+58`, rule `16..320` inside | number (ui, ink_soft) right-aligned in `16..36`; title (row font, ink) `44..284` at r+8, **one line** ending in "…" (240 px holds about 30 characters, enough for most titles; portrait needs 72 px rows for two lines); second line (ui, ink_soft) `44..284` at r+30 (`18:02`, `12:40 left · 22%`, check + duration, `Loading…`); chevron_right 16 at `296..312` |
| Current chapter row | same | mark_tint, mark_bar `0..4`, now_reading 16 (pause 16 while paused) at `44..60` in front of the second line |
| Figures header | `0..320 x f..f+36`, not a target | surface; figure 16 at `16..32`; `Figures` ui ink_soft at x 38 |
| Figure row (58) | full width | `Figure 2 · Ch 2` row font at x 16; caption ui ink_soft `16..284` one line; chevron. A tap opens the viewer (section 7) |
| Bookmarks header (36), bookmark row (58) | full width | as polish-spec 8, text in `16..284`; the long-press remove prompt (`Tap again to remove` 156 / `Tap elsewhere to keep it` 163) fits |

About 4 rows are visible, and the order is chapters, Figures, Bookmarks.

```
 +--------------------------------------------------+ +-----------------+
 |#1  The Light on the Point                     >  | |  <-  Back       |
 |#   || 0:25 left · 0%                             | +-----------------+
 |--------------------------------------------------| |    Contents     |
 | 2  A Storm on the Water                       >  | |                 |
 |    0:19                                          | |                 |
 |--------------------------------------------------| |   (drag down    |
 | [pic] Figures                                    | |    to close)    |
 | Figure 1 · Ch 1                               >  | |                 |
 | The lighthouse on the point, with its lamp…      | |                 |
 |--------------------------------------------------| |                 |
 | [bm] Bookmarks                                   | |                 |
 | Ch 1 · 0:00                                   >  | |                 |
 +--------------------------------------------------+ +-----------------+
```

---

## 6. Settings (full-screen panel, opaque; the same panel from Reader and Library)

### 6.1 The new row: Orientation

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
orientations. The rows below move down. A user stuck in the wrong layout
finds the lock without scrolling.

### 6.2 Settings now scrolls (overrides polish-spec 9 "No scrolling")

Seven rows no longer fit in portrait: Transitions (F11) already ended at y
418. Settings becomes a finger-scrolled list in both orientations (no
momentum, no elastic). F12 already limits panel drags to bars, so a drag in
the list body scrolls it. The panel closes with Back, the left-edge swipe
(travel >= 60) or a drag that starts on its bar (portrait) or rail
(landscape). The cut row at the fold shows that the list scrolls.

**Portrait** (label column `16..80`, segments `84..232`; the Orientation
row puts its label above full-width segments because three words cannot fit
148 px):

| Row | Label | Segments (44 tall) |
|---|---|---|
| Theme | `Theme` | Light `84..154 x 52..96`, Dark `162..232` |
| Font | `Font` | Mono `84..154 x 106..150`, Sans `162..232` |
| Orientation | `Orientation` (73) at x 16, y `160..178` | Auto `16..64 x 182..226` (48), Portrait `72..144` (72), Landscape `152..232` (80) |
| Speed | `Speed` | 0.5× `84..128 x 236..280`, 1× `136..180`, 2× `188..232` |
| Sleep timer | `Sleep` / `timer` | Off `84..154 x 290..334`, 15 min `162..232`; 30 min `84..154 x 342..386`, 60 min `162..232` |
| Figures | `Figures` | On `84..154 x 396..440`, Off `162..232` (cut by the fold at 432) |
| Transitions | `Transitions` | Slide `84..154 x 450..494`, Instant `162..232` |

Content ends at y 502 (70 px of scroll).

**Landscape** (label column `16..96`: `Orientation` 73, `Sleep timer` 75
and `Transitions` 71 each fit on one line; segments `104..320`; rows start
at y 8, 10 px apart):

| Row | Segments (44 tall) |
|---|---|
| Theme | Light `104..208 x 8..52`, Dark `216..320` |
| Font | Mono `104..208 x 62..106`, Sans `216..320` |
| Orientation | Auto `104..152 x 116..160` (48), Portrait `160..232` (72), Landscape `240..320` (80) |
| Speed | 0.5× `104..170 x 170..214`, 1× `178..246`, 2× `254..320` |
| Sleep timer | Off `104..208 x 224..268`, 15 min `216..320`; 30 min `104..208 x 276..320`, 60 min `216..320` |
| Figures | On `104..208 x 330..374`, Off `216..320` |
| Transitions | Slide `104..208 x 384..428`, Instant `216..320` |

Content ends at y 436. The fold at 240 cuts the first Sleep timer line.
The rail holds Back `328..432 x 0..44` and the title `Settings` (80)
centred on x 380 at y `52..80`. Below y 88 the rail is the drag handle to
close.

```
 +--------------------------------------------------+ +-----------------+
 | Theme        [   Light   ] [    Dark    ]        | |  <-  Back       |
 | Font         [   Mono    ] [    Sans    ]        | +-----------------+
 | Orientation  [Auto][Portrait][Landscape ]        | |    Settings     |
 | Speed        [ 0.5× ] [  1×  ] [  2×  ]          | |                 |
 | Sleep timer  [   Off     ] [   15 min   ]        | |  (drag up to    |
 +------(fold: the list scrolls)--------------------+ +---- close) -----+
```

---

## 7. Figure viewer

Landscape suits figures best: most diagrams and charts are wider than
tall, and the fit box grows from 240 x 340 to **328 x 240**.

| Element | Hitbox | Ink |
|---|---|---|
| Image area | drawn `0..328 x 0..240`, touch `0..320 x 0..240` | pan, double tap, pinch as in portrait |
| Back | `328..432 x 0..44` | back icon + `Back` |
| Title | not a target | `Figure 2` (79), title font, centred on x 380, y `52..80` |
| Rail notice zone | `328..432 x 52..128`, not a target | for 2500 ms it replaces the title with warning 20 at y `56..76` and `Not enough` (77) / `memory` (54) at y `80..98` and `100..118`, never over the figure |
| Fit | `328..432 x 136..180` | `Fit`, ui accent, centred; shown only while zoomed in |
| Zoom out | `328..376 x 188..240` | zoom_out 24 at `340..364 x 202..226`; disabled at Fit |
| Zoom in | `384..432 x 188..240` | zoom_in 24 at `396..420 x 202..226`; disabled at 4x or when refused |
| Messages | not a target | `Loading figure…` (104), `Not enough memory` / `This figure is too big to show`, centred on x 164 |

- **Fit in landscape:** `scale = min(328 / w, 240 / h)` of the figure's
  real size. For a wide figure this exceeds the base copy (packed into 240
  x 340), so the viewer uses the existing "sharper copy when zoomed" path
  at Fit. It shows the upscaled base copy first and swaps in the sharper
  copy if memory allows. The view buffer is 328 x 240 x 2 = 157 KB, below
  portrait's 163 KB, so no new memory ceiling applies. Not a packer change.
- Zoom steps (1.5×, up to 4× Fit) are relative to the landscape Fit.
- The left-edge back swipe works at Fit only, as in portrait.

```
 +--------------------------------------------------+ +-----------------+
 |                                                  | |  <-  Back       |
 |        8 m |        .-*-.                        | +-----------------+
 |        6 m |     .-'     '-.                     | |    Figure 2     |
 |        4 m |  .-'           '-.                  | |                 |
 |        2 m |-'                 '-.               | |                 |
 |            +---------------------------          | +-----------------+
 |             8pm  10pm  12am  2am  4am  6am       | |      Fit        |
 |                                                  | +-----------------+
 |                                                  | |  (-)   |  (+)   |
 +--------------------------------------------------+ +-----------------+
```

---

## 8. Toasts and notices: where each goes

| Message | Portrait | Landscape |
|---|---|---|
| Reader notice (2500 ms), resumed, back-to, now reading, book end, following | strip B | rail B (3.2) |
| Reader error (until fixed) | strip B, two lines | content band `0..320 x 192..240` (3.4) |
| Library toast | `16..224 x 376..424` | `16..304 x 184..232`; the list ends at y 176 |
| Figure viewer "Not enough memory to enlarge" | bottom bar, 2500 ms | rail notice zone (7) |
| Contents remove prompt | in the row | in the row |

On a rotation, a running notice keeps its remaining time and is redrawn in
its new place. No timer restarts.

---

## 9. Switching

### 9.1 Detection and debounce

- Auto only. Each UI frame calls `hb_orientation()` (A2: three words read
  from the sensor dispatcher's buffer, a vote, no syscalls). That is the only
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
  rail drag, an edge swipe, a segment press, a pinch or a pan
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
| Reader, browsing (spoken line off screen) | the first fully visible line's byte offset at its y | the same line at the same relative height. Browsing state and the B "Now reading" cue stay. The chevron direction is recomputed |
| Contents, Library, Settings | the first visible row index and the pixel offset into it | the same row at the top. Settings keeps the Orientation row in place when it caused the switch (6.1) |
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
| Reader -> Library (back) | right swipe from x < 16, travel >= 60. The reader follows the finger and Library sits underneath with parallax and dim; shadow strip on the reader's left edge; commit past 80 px | **same edge and direction** (the left edge, next to the Home bezel). Commit past **144 px** (432 / 3) |
| Library -> Reader open, Back buttons (F11b) | horizontal slides | the same horizontal slides on 432 px |
| Contents open | drag **up** starting on the strip | drag **up** starting anywhere on the reader **rail** (`328..432 x 0..240`). Contents rises from the bottom edge, shadow on its top edge. Commit past **80 px** (240 / 3) |
| Contents close | drag down (from the panel's bar under F12) | drag **down** starting on the Contents rail; or Back; or the left-edge swipe |
| Settings open | drag **down** starting on the top bar | drag **down** starting anywhere on the reader or Library rail. Settings drops from the top edge, shadow on its bottom edge. Commit past 80 px |
| Settings close | drag up from its bar | drag **up** starting on the Settings rail; or Back; or the left-edge swipe |
| Contents -> chapter or figure, viewer zoom from its row (F11b) | from the row rect | the same, from the row's landscape rect |
| Library -> Home (F11c) | the left-edge swipe continues off the Library over the launch snapshot | **disabled.** The launch snapshot (`hb_launch_snapshot`) and Home are portrait only, so sliding over them sideways would show a lie. The left-edge swipe on the landscape Library does nothing. The Home button (under the left thumb) exits |
| Reader vertical scroll (F12) | drag in the text column | drag in `0..320` |
| Horizontal drag on the rail | | nothing |

The rail is the single drag handle. Its direction picks the sheet: up
gives Contents, down gives Settings. A press on A or B that travels 10 px
or more is not a tap (polish-spec 13), so a drag may start on the
play/pause button, as it may start on the portrait strip.

**Drawing:** A2 notes that the portrait post-render hook (F11's opaque
in-place shift, `ui/ra_transition.c`) is valid only while
`hb_lv_fb_width()` is 240. In landscape the transition shifts and dims into
the **logical canvas**, and A2's dirty-rectangle copy presents it (4943 us
a full frame). Snapshots are 432 x 240 RGB565, 207,360 bytes, the same as
portrait. A horizontal landscape slide shifts logical rows, which are
contiguous. **Acceptance:** `tools/transition_check.py` on a landscape
replay of mixed and long shows at least 55 fps app and LCD and a minimum
lead of at least 500 ms. Below that, landscape uses the Instant path
(rail and edge gestures still work, without tracking). The human decides
after seeing the numbers, as F11 did.

---

## 11. Pressed states, themes

- Rail buttons (Back, Settings, Contents, Fit, the zoom buttons, the
  Library gear): the rect is the hitbox, filled with accent_fill, with
  on_accent icon and label. A: accent_fill. B in accent states:
  accent_down. B in surface states: no pressed look (it is a label).
  Rows, segments and sentences: as polish-spec 14.
- Light and Dark use identical rects. The rail is `surface` (#EDE5D4 /
  #25221E) with the `line` rule (#D6C9B0 / #3A352E) against `paper`
  (#F6F0E4 / #1B1916). Every text-on-fill pair is already a polish-spec
  section 3 selftest pair. Landscape adds no new colour pairs.

---

## 12. Tests and goldens

1. **Geometry:** the polish-spec 16.3 target scan (>= 44 x 44, >= 8 px
   gaps) on every landscape screen and state, both themes. Every reader row
   in `0..320` does one thing (7.3).
2. **String fit:** every landscape form in 3.2, 4, 5, 6 and 7 against its
   slot.
3. **Anchor:** the mock rotates mid-chapter while following, browsing,
   inside a 3-line sentence and on a split sentence (Vibes and Inter). The
   spoken line's relative height stays within one line pitch, and the
   browsing state and highlight survive. A round trip restores the exact
   scroll offset.
4. **Deferral:** a rotation during a drag, hold, rail drag, F11 slide,
   momentum and glide commits only after release and settle. A turn and
   turn back during a drag commits nothing.
5. **Audio:** across 50 rotations while playing, the host stall test (S5)
   sees zero audio API calls from the switch, no underrun, and a lead never
   below the guard. `RAROT` <= 40 ms in NanoEmu. Then on the device.
6. **Idle:** zero invalidations per idle poll in landscape, in every B
   state.
7. **Goldens:** `9x_land_<screen>_<state>_<theme>.png` for the reader (every
   polish-spec 7.6 state plus F12 browsing, the error band), Library (rows,
   Now reading, empty, toast), Contents (current, figures, bookmarks,
   remove prompt), Settings (top and scrolled), and the figure viewer (fit,
   zoomed, low memory, loading). Plus portrait Settings with the
   Orientation row. A `tools/ui_grid.py` sheet at 432 x 240 cells.

---

## 13. Edits other docs need when this is built

- docs/expectation-spec.md: a Landscape section (one pose, Home left), the
  Settings Orientation row and `orientation=` key, Settings scrolls, and
  F11c not offered in landscape.
- docs/ux/polish-spec.md section 9: the Orientation row, the new row
  order, scrolling.
- docs/goals.md F13: the chosen pose (270) and the A2 follow-up ask.
