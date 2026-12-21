# ReadAlong component system

Status: design spec, rev 1, 2026-12-21. Nothing here is built yet. It replaces
the ad hoc, per-screen depth of `docs/ux/depth-system.md` (rev 2) with a small
set of components, each defined **once** with every state and its depth baked
in, and it replaces the warm cream palette (polish-spec 3) with one of three
cool / neutral candidates (section 5) for the human to choose. It applies to
the Rev 3 / Rev 4 layouts of `docs/ux/landscape-spec.md` in portrait 240 x 432
and landscape 432 x 240, and it honours the human feedback on device build
d7085f7 item by item (section 8).

Reference renders (1:1 device pixels, every pixel quantised to RGB565):

    python3 tools/component_mockups.py OUTDIR --report   # pal-1..3.png, pal-all.png + the tables of section 5

Each `pal-N.png` shows the same six screens, Light on the top row and Dark on
the bottom: 1 reader playing (floating pill), 2 reader browsing away (pill
"Back"), 3 drawer open over the page, 4 Settings, 5 Library, 6 Contents. The
script draws them **only** through the component functions named in section 3,
so the mockups are also the test that the screens need nothing else.

**Notation.** Rects are `x0..x1 x y0..y1`, end-exclusive, logical pixels.
Alpha and opacity are 0..1 in the tokens and 0..255 in assets. Contrast is
WCAG 2. "L" / "D" are the Light / Dark themes.

---

## 0. Rules (binding)

1. **Every screen is composed only from the components of section 3.** No
   screen file sets a colour, radius, shadow, border, padding or font of its
   own. A need the components do not cover is a change to this document and
   to `ui/ra_comp.c`, never a local style.
2. **One token set.** Colours by role (1.1), elevation E0..E4 (1.2), radius
   (1.3), spacing on a 4 px grid (1.4), type (1.5). Code names a token, never a
   hex, a pixel radius or a font file.
3. **Rounded means anti-aliased, with nothing square behind it.** Every rounded
   body is drawn through a pre-rendered alpha mask (RGB565A8 corner cells or
   A8 masks, section 7); the object that carries it has `bg_opa 0`, no LVGL
   radius, no border, no clip-corner, and its parent paints nothing in the
   corner pixels. The 1:1 gate (11.2) fails on any corner pixel that is not the
   mask blend of the body over what lies behind it.
4. **One light, straight above** (overrides depth-system 2, top-left). Shadows
   fall down, symmetric left and right, so every shadow 9-slice mirrors and
   a card in landscape looks like a card in portrait. Raised bodies have a
   1 px lit rim along their top curve (Dark; in Light it is white on white
   and is omitted).
5. **Pre-rendered, change-driven, zero heap** (depth-system rules 2 to 4 stand).
   No LVGL `shadow_*`, `bg_grad`, `bg_dither`, `radius` on a filled
   object, or layer opacity, anywhere. Assets are const .rodata.
6. **Depth never carries meaning alone.** Selected = raised thumb **and**
   SemiBold ink; current = card **and** accent ribbon and accent text;
   playing = filled accent disc **and** the pause glyph.
7. **Whole lines at rest; fades while moving.** No line of book text or list
   row is ever cut by a screen edge, the pill or a header at rest. Scrolling
   content passes under a paper fade, never under a hard edge.

---

## 1. Tokens

### 1.1 Colour roles

Values per palette are in section 5. All values are RGB565-exact (the device
colour; the design hex snaps to its nearest 565 level in CIELAB).

| Role | Meaning | Contrast rule (on every fill it sits on) |
|---|---|---|
| `paper` | E0: page, panel, list background | |
| `raised` | E1 / E2 body: card, segmented thumb (L), cover rim | |
| `sheet` | E3 body: drawer / bottom sheet | |
| `float` | E4 body: pill, toast; segmented thumb (D) | |
| `well` | sunk: segmented track, progress track, pressed well | |
| `line` | decorative 1 px (grabber at 55%, rare rules) | none (decoration) |
| `line_strong` | control outline (paused disc ring, focus fallback) | 3:1 |
| `ink` | titles, labels, selected segment text | 7:1 |
| `ink_body` | book text | 7:1 |
| `ink_soft` | secondary text, times, icons in rows, section headers | 4.5:1 |
| `ink_faint` | disabled text and icons, chevrons, row numbers | 3:1 |
| `accent` | the one accent: progress fill, status text, "Back", current | 4.5:1 |
| `accent_fill` | filled control (state disc, icon button) | on_accent 4.5:1 on it |
| `on_accent` | glyph on accent_fill | |
| `mark_tint` / `mark_ink` / `mark_bar` | spoken sentence tint / its text / the current ribbon | mark_ink 7:1 on tint; mark_bar 3:1 on paper |
| `warn` | problem text and icon (always with an icon) | 4.5:1 |
| `shadow` | colour every shadow mask is drawn in | |
| `scrim` + opacity | the dim under a sheet | |
| `edge` (colour, alpha) | 1 px hairline ring on raised bodies | decoration |
| `hi` (colour, alpha) | 1 px lit top rim on raised bodies (Dark only) | decoration |

Every hex is unique within a palette (except deliberate aliases listed in 5:
`accent` = `accent_fill` = `mark_bar` in Light, `ink_faint` = `line_strong`),
so `ra_theme_recolor_tree` still maps one to one once aliases are folded.

### 1.2 Elevation E0..E4

Two Gaussian layers per level, light straight above: a **key** shadow (the
body's mask offset down by dy, blur sigma, opacity) plus an **ambient** shadow
(not offset, blur sigma, opacity). They add (`a = min(255, key + ambient)`).
Opacities are Light strength over `shadow`; **Dark = Light x 2.2** exactly
(the strongest, E4 key, is 0.40, so no level clips), so one A8 asset per shape is stored at Dark
strength and Light draws it at `image_opa` 116 (= 255 / 2.2).

| Level | Key dy | Key sigma | Key opa L (D) | Ambient sigma | Ambient opa L (D) | Reach L / T / R / B (px, D, alpha >= 2) | Alpha right under the body, D (L) | Used by |
|---|---|---|---|---|---|---|---|---|
| **E0** | | | | | | | | Surface/Page, List row, Section header, Header at rest |
| **E1** | 1 | 1.0 | 0.10 (0.22) | 0.6 | 0.06 (0.13) | 2 / 1 / 2 / 3 | 44 (20) | segmented thumb, cover, Header scrolled (down edge only) |
| **E2** | 2 | 2.5 | 0.12 (0.26) | 0.8 | 0.07 (0.15) | 5 / 3 / 5 / 7 | 57 (26) | Card (book, chapter) |
| **E3** | 4 | 10.0 | 0.16 (0.35) | 3.0 | 0.08 (0.18) | 21 / 17 / 21 / 25 | 77 (35) | Sheet (drawer, bottom sheet), a page while it moves |
| **E4** | 6 | 9.0 | 0.18 (0.40) | 2.5 | 0.08 (0.18) | 19 / 13 / 19 / 25 | 92 (42) | Pill, Toast/band |
| **E-1** | | | | | | | | sunk: pressed well, segmented track (inner top rim `shadow` 6%) |

Elevation also lifts the **fill** in Dark (`paper` < `raised` < `sheet` <
`float`, about +1.1:1 per step), because on dark paper a shadow has almost no
room (section 5: the E3/E4 ramps keep only 2 565 levels over Dark paper, none over true black).
Dark depth therefore reads from tone + lit rim + hairline edge; Light depth
reads from shadow (bodies are white on a tinted or grey paper).

### 1.3 Radius

| Token | px | Used by |
|---|---|---|
| `r_xs` | 2 | progress bar ends (h 4), grabber |
| `r_s` | 4 | cover, sentence tint, pressed-row well corners on E0 |
| `r_m` | 8 | segmented thumb, button (text), focus ring inner |
| `r_l` | 12 | Card, Toast/band, segmented track (10 = 12 - 2 px inset so the thumb nests concentrically) |
| `r_xl` | 16 | Sheet top corners |
| `r_full` | h / 2 | Pill (20), icon button (20 / 14), state disc |

Nested radii are concentric: inner = outer - inset (track 10, thumb 8, inset 2).

### 1.4 Spacing (4 px grid)

`s1` 4, `s2` 8, `s3` 12, `s4` 16, `s5` 20, `s6` 24, `s8` 32, `s10` 40, `s12` 48.
Every x, y, width and height in section 3 is a multiple of 4 except 1 px
rims, the 3 px ribbon and text baselines (type grid).

- Screen side margin: 20 (portrait), 24 (landscape). Cards and segmented
  controls sit at 16 / 20 so their content aligns with the 20 / 24 text edge.
- Between cards: 12. Between a section header and its first row: 4.
  Between settings groups: 16 below each control.
- Touch targets: >= 44 x 44 (row 44 or 48, pill 40 with a 48 hit box).

### 1.5 Type scale

| Token | Font (repo file) | px / line | Used by |
|---|---|---|---|
| `t_book` | Vibes Mono Regular (`fonts/vibes-mono`) or Inter 16 when Settings Font = Inter | 14 / 20 | book text |
| `t_title` | Inter SemiBold | 20 / 28 | Header title, drawer chapter title |
| `t_row` | Inter Regular | 16 / 24 | list row, drawer row label |
| `t_row_sb` | Inter SemiBold | 16 / 20 (2-line titles) | card title |
| `t_ui` | Inter Regular | 14 / 20 | secondary, segment labels, status, times |
| `t_ui_sb` | Inter SemiBold | 14 / 20 | selected segment, settings heading, pill percent, "Back" |
| `t_caption` | Inter Regular | 12 / 16 | drawer progress caption |
| `t_overline` | Inter SemiBold, caps, tracking +0.8 px | 11 / 16 | Section header, drawer "CHAPTER 3 OF 12" |

Times and percents are always Inter in their own right-aligned label.
`t_caption` and `t_overline` are new LVGL fonts (Inter 12, Inter SemiBold 11)
made by `tools/font_prep.py` with digits, caps and the dot only.

### 1.6 Motion

One curve: `ra_transition` 180 ms ease-out. Every screen change from a
component (drawer row, card, pill "Back") goes through `ra_present` with the
F11 slide; nothing cuts (feedback 6). Press feedback is a delayed press
(UIScrollView `delaysContentTouches`): the look shows once the finger has
stayed within 6 px for 120 ms, so a scroll or drag that starts on a row,
card or button never flashes it; a tap released before then shows it at the
release; 80 ms hold-over after any tap (not after a 600 ms hold, which has
acted). One mechanism for every control (`ra_widgets.c`, `RA_W_STATE_DOWN`),
the reader's sentence tint included.
Equaliser bars in the playing disc (optional): 3 bars, 4 frames, 200 ms per
frame, redrawing only the 16 x 16 glyph; off while the screen is idle-dimmed
or the drawer is open.

### 1.7 State tokens (shared by every interactive component)

| State | Look (all baked; nothing computed on device) |
|---|---|
| **rest** | as the component defines |
| **pressed** | the body **sinks one level** (E2 -> E-1 well inset 4 px, r_m; E4 -> E1; E0 row -> well inset 4 px); content 1 px down. Never an accent flood. A press that travels 10 px clears at once. Shown after the press delay (1.6), never during a drag. A body that sinks keeps its radius: its shadow is the lower level's 9-slice made for that radius (or rounder), and in Dark its fill takes the lower level's tone (E4 `float` -> E1 `raised`); nothing is drawn outside the rounded shape. |
| **selected** | raised thumb (E1) on a sunk track (segmented) or the current card (E2 + ribbon); text `t_ui_sb` `ink` |
| **disabled** | content `ink_faint`, body unchanged, no press look, never hidden |
| **focus** | (hardware-key navigation, `app/ra_key_nav.h`; also the emulator) 2 px `accent` ring, 2 px outside the body, radius body + 2, from the pre-rendered ring mask; never on touch |

---

## 2. Rendering a rounded body (why the drawer showed a square)

Device build d7085f7 drew the drawer's top corners with LVGL's own `radius`
on an object whose parent (the transition overlay / sheet container) filled
its full rectangle first, and the 565 corner caps had no alpha: the result is
the stair-stepped edge and the grey square behind it (feedback 1). The rule
for every rounded thing, in order of drawing, from the owning object's
`LV_EVENT_DRAW_MAIN_BEGIN` (its own `bg_opa` 0, `radius` 0, no border):

1. **Shadow**: the E-level A8 9-slice (`ra_comp_shadow(kind)`), recoloured
   `shadow`, Light at opa 116. Corner cells once, edge cells tiled.
   `LV_EVENT_REFR_EXT_DRAW_SIZE` = the level's reach, so invalidation covers it.
   A body shorter (narrower) than its two corner cells shrinks the cells to
   half each; every cell then keeps its **outer** side: corners anchor at
   their outer corner, the bottom (right) edge cells at the slot's bottom
   (right), so their falloff ends at the shadow's edge. (RC6: the bottom edge
   cells were tiled from the slot's top, so the rows meant to lie under the
   body showed as a flat grey box under every short body: the 32 px notice
   pill, also E1 thumbs, E2 cards under 46 px, E3 / E4 bodies under 100 / 94
   px. The selftest checks every level on such a body: symmetric, and even
   along the straight bottom edge.)
2. **Body**: 4 RGB565A8 corner cells (fill + AA alpha baked from the 4x
   supersampled mask, the edge ring and lit rim baked in), straight edges and
   centre as plain `lv_draw_fill` with radius 0 (they are rectangles).
3. **Content** (children).

No parent paints the corner area: a Sheet's container is transparent; the page
under it is drawn by the page. In a transition snapshot the corners are pixels
of the snapshot and travel with it. Corner cells per radius and fill role are
generated for each theme (section 7).

---

## 3. Components

Geometry is portrait; landscape uses the same components with the landscape
margins (section 4). "D" in a cell means the Dark-only lit rim.

### 3.1 Surface / Page

The paper every screen sits on. E0, fill `paper`, never rounded, never shadowed.

| Part | Spec |
|---|---|
| Fill | `paper`, full screen |
| Reader top inset | `0..W x 0..8` solid paper, then a paper fade `8..32` (alpha 1 -> 0, curve t^1.4). At rest the first line's box starts at y 32 (portrait) / 24 (landscape), so the fade covers nothing; while scrolling, lines pass under it (feedback 8). |
| Reader bottom inset | fade `H-120..H-64` (alpha 0 -> 1), solid paper `H-64..H`. The pill sits in the solid band, so its shadow always lands on flat paper and no line is cut by it (feedback 4, 8). At rest the last whole line ends at or above H-120 + 20. |
| List bottom fade | Library / Contents / Settings: `H-40..H` fade (content continues; nothing is cut hard) |
| Fade asset | one A8 ramp per length (24, 40, 56) x 1 px, tiled across, recoloured `paper`; drawn by the viewport object, so it moves with nothing |
| States | none |

API: `ra_comp_page(parent, kind)` (`RA_PAGE_READER` adds both reader insets;
`RA_PAGE_LIST` adds the 40 px bottom fade).

### 3.2 Card

A raised, rounded container for one item. E2, `r_l` 12, fill `raised`, hairline
`edge`, D lit rim. Width = screen - 2 x 16; no rules between cards, 12 px gap.

**Book card** (Library), 208 x 100 portrait (landscape: two columns, 180 x 100):

| Part | Rect (relative to card) | Spec |
|---|---|---|
| Cover | `12..60 x 16..84` (48 x 68) | E1, `r_s`, cover pixels from `cover_prep.py` with a 1 px lit top rim baked |
| Title | x 72, baseline 32 (one line) or 28 / 48 (two lines) | `t_row_sb` `ink`, max 2 lines then "…" |
| Status | baseline title + 22 | `t_ui`: `ink_soft` ("62% · 1 h 5 min left", "New", "Finished"); current book: `accent` with the 16 px equaliser glyph ("Ch 3 · Playing") |
| Progress | `72..W-16 x 80..84` | Progress bar: track `well`, fill `accent`, `r_xs`; omitted for "New" |

**Chapter card** (Contents, current chapter only), 216 x 72 at x 12:

| Part | Spec |
|---|---|
| Ribbon | 3 x 48 `mark_bar`, r 1.5, at x 6, y 12 |
| Number | `t_ui` `accent` at x 16, baseline 28 |
| Title | `t_row_sb` `ink` at x 40, baseline 28 |
| Status | `t_ui` `accent` "Now reading · 41%", baseline 48 |
| Progress | x 40..W-16, y 58..62 |

| State | Look |
|---|---|
| rest | E2 as above |
| pressed | sinks: shadow removed, body redrawn as the E-1 well (`well` fill, inner top wall) inset 0 with `r_l`; content 1 px down; 80 ms hold-over, then `ra_present` slides to the book / chapter |
| selected (current) | book: accent status + equaliser glyph; chapter: the chapter card itself (ribbon + accent text) |
| disabled (book missing audio) | title `ink`, status `ink_faint` with the warn icon in `warn`; still opens (text-only) |
| focus | ring `r_l`+2 |

API: `ra_comp_book_card(parent, const ra_book_view_t *)`,
`ra_comp_chapter_card(parent, const ra_chapter_view_t *)`.

### 3.3 Sheet (drawer, bottom sheet)

E3, fill `sheet`, top corners `r_xl` 16, bottom corners square (they are off
screen), hairline `edge`, D lit rim along the top curve. Portrait it rises
from the bottom; landscape it enters from the right with its leading (left)
corners rounded (`corners = TL | BL`). The page beneath gets the Scrim (3.11).

Drawer (portrait), `0..240 x 116..432`:

| Part | Rect / spec |
|---|---|
| Grabber | 36 x 4, `r_xs`, `line_strong` at 55%, centred, y top+8 |
| Chapter block | `t_overline` "CHAPTER 3 OF 12" baseline top+36; `t_title` chapter title baseline top+62 (wraps to 2 lines, then "…"); icon button 40 (play / pause) at right, x W-60, y top+30 |
| Progress | Progress bar `20..220 x top+80..top+84`; `t_caption` `ink_soft` "Paused · 41%" left, "12 min left" right, baseline top+102 |
| Rows | four List rows (3.7), 48 tall, from top+116: Contents, Bookmarks, Library, Settings; each a 24 px icon (`ink_soft`) at x 20, label `t_row` `ink` at x 56, chevron 16 `ink_faint` at x W-36 (feedback 6: Settings is a row like the others with a proper 24 px gear) |

| State | Look |
|---|---|
| rest (open) | E3 at its rest rect; page under it scrimmed |
| moving | the sheet is the transition's top layer; its E3 shadow edge profile travels with it (depth-system 6.4), scrim opacity scales with the open fraction |
| pressed row | the row's well (3.7) |
| disabled row | e.g. Bookmarks with none: label and icon `ink_faint`, no chevron |
| focus | ring on the focused row |

Every row opens its screen with `ra_present` (slide), never a cut (feedback 6).
API: `ra_comp_sheet(parent, RA_SHEET_BOTTOM | RA_SHEET_RIGHT)`.

### 3.4 Pill (floating status)

Replaces the 8 px state bar (feedback 4). E4, fill `float`, `r_full` (40 tall,
radius 20), hairline `edge`, D lit rim. Bottom-centre, its bottom 16 px above
the screen edge (portrait y 376..416; landscape y 184..224), width hugs the
content. Hit box: the pill grown to >= 48 tall. Tap = open the drawer; while
browsing away, tap = glide back to the voice.

| Variant | Content (left to right, 6 px inset, gaps 10 / 8) |
|---|---|
| **playing** | state disc 28: `accent_fill` disc with the pause glyph (❚❚) in `on_accent`; "41%" `t_ui_sb` `ink`; "12 min left" `t_ui` `ink_soft` |
| **paused** | state disc 28: **outlined** (`line_strong` 1 px ring, no fill) with the play glyph (▶) in `ink`; "41%" and "12 min left" as above |
| **browsing** | disc 28 `mark_tint` with the now-reading glyph (dot + two waves) in `accent`; "Back" `t_ui_sb` `accent` |
| **no audio** | disc outlined with the audio-off glyph `ink_faint`; "41%" only |

Filled vs outlined disc is the at-a-glance cue (shape and fill, not colour
alone); the glyph shows the state (❚❚ = playing now, ▶ = paused). Optional:
the three equaliser bars may replace ❚❚ while playing (1.6).

| State | Look |
|---|---|
| rest | E4 |
| pressed | sinks to E1, content 1 px down, 80 ms hold-over |
| disabled | never (the pill always opens the drawer) |
| focus | ring `r_full` + 2 |

Redraws: only the disc on a play-state change, only the time label each
minute, only the percent label on a percent change. The pill never moves
during F12 scroll (it sits over the solid paper band, depth-system rule 6
holds because no text pixel moves under it at rest; while text scrolls
through the fade the pill is a stationary overlay drawn after the viewport,
which `ra_present_move` must exclude: its rect is reported as the viewport's
bottom inset, 64 px).

API: `ra_comp_pill(parent)`, `ra_comp_pill_set(pill, const ra_pill_state_t *)`.

### 3.5 Button

| Kind | Geometry | Rest | Pressed | Disabled | Focus |
|---|---|---|---|---|---|
| **Icon button** | disc 40 (hit 48), `r_full` | `accent_fill`, glyph 16 `on_accent` (primary: the drawer play / pause) | `accent_down` (accent_fill 12% toward ink), glyph 1 px down | `well` fill, glyph `ink_faint` | ring |
| **Icon button, quiet** | 44 x 44 hit, no body; glyph 24 `ink_soft` | none | E-1 well r 12 inset 2 | glyph `ink_faint` | ring |
| **Text button** | h 40, `r_m`, padding 16, `t_ui_sb` | E1 `raised` body, label `accent` | sinks to E-1 well, label 1 px down | label `ink_faint`, no shadow | ring |

API: `ra_comp_icon_button(parent, icon, RA_BTN_PRIMARY | RA_BTN_QUIET)`,
`ra_comp_text_button(parent, label)`.

### 3.6 Segmented control

**Label on its own line above, control full width** (feedback 5, both
orientations).

| Part | Spec |
|---|---|
| Heading | `t_ui_sb` `ink` at the 20 px margin, baseline y+14 |
| Track | `16..W-16 x y+24..y+60` (36 tall), E-1: fill `well`, `r` 10, inner top rim `shadow` at 6% (Light) |
| Segments | equal widths, (track - 4) / n |
| Thumb (selected) | inset 2 px in the track, `r_m` 8, E1, fill `raised` (L) / `float` (D), hairline edge, D lit rim |
| Labels | centred, baseline y+47: selected `t_ui_sb` `ink`, others `t_ui` `ink_soft` |
| Group pitch | 76 px (heading 24 + track 36 + 16) |

| State | Look |
|---|---|
| rest | as above |
| pressed (unselected segment) | a well-darker patch (`well` 8% toward ink) under the finger, label 1 px down; on release the thumb slides to it (120 ms, only the track redraws) |
| pressed (selected) | thumb sinks to E0 (shadow removed) |
| selected | the thumb (raised) + SemiBold `ink` label |
| disabled | labels `ink_faint`, thumb without shadow, heading `ink_soft` |
| focus | ring around the track, `r` 12 |

Landscape: heading at x 24, track 24..W-24 (384 wide).
API: `ra_comp_segmented(parent, heading, labels, n, selected, on_change)`.

### 3.7 List row

E0 on paper (Contents, bookmark list) or on a Sheet (drawer rows). No rules
between rows.

| Part | Spec |
|---|---|
| Height | 44 (Contents) or 48 (drawer); full width |
| Lead | either a number `t_ui` `ink_faint` at x 20 or an icon (20 on paper, 24 in the drawer) `ink_soft` |
| Title | `t_row` `ink` at x 44 (number / 20 icon) or 56 (24 icon), one line, "…" |
| Trail | time / chapter `t_ui` `ink_soft` right-aligned at W-20, or chevron 16 `ink_faint` at W-36 |

| State | Look |
|---|---|
| rest | flat |
| pressed | E-1 well, inset 4 px horizontally, `r_m`, content 1 px down (the well is drawn, not styled: the state change itself invalidates the row, else the device's DIRECT framebuffer redraws only the moved labels and keeps a half well) |
| selected | not a row state: the current item is a Card (3.2) |
| **bookmark row, Delete** | a swipe left on the row (40 px, sideways) or a hold (600 ms) reveals `Delete`: a `warn` pill 72 x 30 `r` 15, label `t_ui_sb` in `paper`, centred in the right 88 px of the row (the note chip's place, a full-height target); a tap on it removes the bookmark (notice with Undo, 3.9), a tap on the rest of the row, a swipe right on it or 4000 ms hides it again. One row at a time |
| disabled | title and lead `ink_faint`, no trail |
| focus | ring inset 2 |

API: `ra_comp_row(parent, const ra_row_t *)`.

### 3.8 Section header

`t_overline` `ink_soft` caps, tracking +0.8, at the 20 px margin, baseline
12 px below the last row above it; 4 px to the first row. **No rule.** E0, not
interactive (no states). API: `ra_comp_section(parent, label)`.

### 3.9 Toast / band

E4, `r_l` 12, fill `float`, hairline edge, D lit rim; 16 px from the sides, its
bottom 16 px above the pill's top (or the screen's bottom inset when no pill).
Content: 20 icon (`warn` for errors, `accent` for info) at x+12, line 1
`t_ui_sb` `ink`, line 2 `t_ui` `ink_soft`; 48 tall (one line) or 64 (two).

| State | Look |
|---|---|
| rest | E4; 4000 ms (errors) / 2500 ms (info) then gone in one redraw |
| with action (notice pill) | `Bookmark removed` `t_ui` `ink`, 16 px, then `Undo` `t_ui_sb` `accent` (>= 4.5:1 on `float` for every accent, both themes); the pill hugs both, stays 4000 ms, and is a target (grown 6 px each way to 44 tall): a tap undoes. Any newer notice ends the action with its pill |
| pressed | sinks to E1 for the 80 ms hold-over, then dismisses |
| scroll start | dismisses (depth-system rule 6) |
| show / hide | the text is set and sized before the pill shows (one refresh: no frame of an empty pill); hiding invalidates the body and its whole shadow reach (`REFR_EXT_DRAW_SIZE`), so nothing is left behind |
| disabled / selected / focus | n/a / n/a / ring |

API: `ra_comp_toast(parent, RA_TOAST_INFO | RA_TOAST_WARN, line1, line2)`.

### 3.10 Header

Screen title row of Library, Contents, Settings: `0..W x 0..52`, E0 at the
top of its list. `t_title` `ink` at x 20 / 24, baseline 36; a secondary count
`t_ui` `ink_soft` right-aligned at W-20 / W-24, baseline 35. When the list
scrolls away from the top the header rises to **E1** (fill stays `paper`, the
E1 down-edge profile in `0..W x 52..55` that belongs to the header object) in
one invalidation; the list viewport starts at y 52 and slides under that edge.
No back arrow and no gear (Rev 4). States: rest / raised only.
API: `ra_comp_header(parent, title, meta)`, `ra_comp_header_raise(h, on)`.

### 3.11 Scrim

The dim under a Sheet: `scrim` colour at `scrim_a` (section 5) blended over the
page. At rest it is a **dim palette**, not a layer (depth-system 6.1): the
page redraws once with every role replaced by its dimmed value, emitted as
const by the asset tool. While a Sheet moves, the blit's dim LUT applies
`scrim_a x f`. Tap on the scrim closes the Sheet.
API: `ra_comp_scrim_tones(on)`.

---

## 4. Screens (composition only)

| Screen | Components (portrait) |
|---|---|
| 1 Reader, playing | Page (reader insets), book text with the spoken-sentence tint (`mark_tint`, `r_s`, 3 px horizontal pad), Pill (playing) |
| 2 Reader, browsing away | Page, book text scrolled (a line passes under the top fade), Pill (browsing: "Back") |
| 3 Drawer | Page + Scrim, Sheet: grabber, chapter block with icon button, progress, 4 List rows |
| 4 Settings | Page (list), Header "Settings", Segmented x 5 (Theme, Book font, Text size, Speed, Orientation) |
| 5 Library | Page (list), Header "Library" + "4 books", Book card x n, 12 px gaps |
| 6 Contents | Page (list), Header "Contents" + "Ch 3 of 12", List rows, Chapter card (current), Section header "BOOKMARKS", List rows with bookmark icons |

Landscape (432 x 240): the same components. Pill bottom-centre at y 184..224;
Sheet from the right, 280 wide, `corners TL | BL`; Library cards in two
columns of 180; Settings groups at x 24, tracks 384 wide; Header height 52.

---

## 5. Palette candidates

All three are cool or neutral (no cream, no warm beige). Every role below is
the 565-exact value the device shows; `tools/component_mockups.py --report`
prints these tables and exits 1 on any contrast failure. Thresholds: ink and
ink_body 7, ink_soft and accent 4.5, ink_faint and line_strong 3, mark_ink on
mark_tint 7, on_accent on accent_fill 4.5, mark_bar on paper 3. Each pair is
checked on every fill it can sit on (paper, raised, sheet, float, well).

Banding: surfaces are **flat** (no body gradients at all, so nothing to band).
The only ramps are shadows and fades. Measured without dither, the Light E3 /
E4 ramps keep 5 to 6 565 levels over about 25 px (widest flat run 8 to 11 px,
error <= 5/255); Dark keeps 2 levels (widest run 12 to 16 px; none at all on
Night-first's true black), i.e. Dark shadows are a whisper and Dark depth is
carried by tone, rim and hairline (1.2). Fix in the asset tool: because a Card,
Pill and Toast always rest over flat `paper` (rule 7 and the pill's solid
band), their E1/E2/E4 shadow cells are baked per theme as **RGB565A8 with a
4 x 4 ordered dither** over `paper` (alpha only at the outer fringe); only the
Sheet's E3 shadow, which falls on the scrimmed page, stays A8 (the scrim hides
its steps).

#### 5.1 Graphite

| Role | Light | Dark |
|---|---|---|
| paper | #F7FBFF | #101418 |
| raised | #FFFFFF | #181C21 |
| sheet | #FFFFFF | #212429 |
| float | #FFFFFF | #293039 |
| well | #E7EBEF | #080C10 |
| line | #DEE3E7 | #293039 |
| line_strong | #7B828C | #7B8294 |
| ink | #181C21 | #EFF3F7 |
| ink_body | #293039 | #C6CBD6 |
| ink_soft | #5A616B | #9CA2AD |
| ink_faint | #7B828C | #7B8294 |
| accent | #2155C6 | #84AAFF |
| accent_fill | #2155C6 | #3965D6 |
| on_accent | #FFFFFF | #FFFFFF |
| mark_tint | #DEE7F7 | #212842 |
| mark_ink | #181821 | #F7FBFF |
| mark_bar | #2155C6 | #84AAFF |
| warn | #B52821 | #FF8E84 |
| shadow | #081021 | #000000 |
| scrim | #081021 | #000000 |
| scrim opacity | 0.30 | 0.50 |

Contrast (WCAG 2), worst surface first:

| Theme | Fill | ink (7.0) | ink_body (7.0) | ink_soft (4.5) | accent (4.5) | ink_faint (3.0) | line_strong (3.0) | mark_ink on mark_tint (7) | on_accent on accent_fill (4.5) | mark_bar on paper (3) |
|---|---|---|---|---|---|---|---|---|---|---|
| light | paper | 16.46 | 12.81 | 6.02 | 6.35 | 3.73 | 3.73 | 14.17 | 6.60 | 6.35 |
| light | raised | 17.12 | 13.32 | 6.26 | 6.60 | 3.88 | 3.88 | | | |
| light | sheet | 17.12 | 13.32 | 6.26 | 6.60 | 3.88 | 3.88 | | | |
| light | float | 17.12 | 13.32 | 6.26 | 6.60 | 3.88 | 3.88 | | | |
| light | well | 14.29 | 11.12 | 5.22 | 5.51 | 3.24 | 3.24 | | | |
| dark | paper | 16.59 | 11.38 | 7.21 | 8.08 | 4.81 | 4.81 | 13.96 | 5.24 | 8.08 |
| dark | raised | 15.35 | 10.53 | 6.67 | 7.48 | 4.45 | 4.45 | | | |
| dark | sheet | 13.96 | 9.57 | 6.07 | 6.80 | 4.05 | 4.05 | | | |
| dark | float | 11.95 | 8.19 | 5.19 | 5.82 | 3.47 | 3.47 | | | |
| dark | well | 17.59 | 12.07 | 7.65 | 8.57 | 5.10 | 5.10 | | | |

RGB565 banding (shadow ramps over paper, no dither; widest flat run, distinct levels):

- light: E2: 7 px ramp, 4 levels, widest 3 px, max error 4/255; E3: 25 px ramp, 5 levels, widest 9 px, max error 4/255; E4: 26 px ramp, 6 levels, widest 8 px, max error 5/255
- dark: E2: 6 px ramp, 2 levels, widest 5 px, max error 4/255; E3: 20 px ramp, 2 levels, widest 16 px, max error 5/255; E4: 21 px ramp, 2 levels, widest 14 px, max error 5/255


Contrast failures: none (script exits 1 on any).

#### 5.2 Ink & Slate

| Role | Light | Dark |
|---|---|---|
| paper | #F7F7F7 | #181818 |
| raised | #FFFFFF | #212021 |
| sheet | #FFFFFF | #292829 |
| float | #FFFFFF | #313031 |
| well | #E7E7E7 | #101010 |
| line | #DEDFDE | #393839 |
| line_strong | #7B7D7B | #848684 |
| ink | #181818 | #EFEFEF |
| ink_body | #292829 | #CECFCE |
| ink_soft | #5A595A | #9C9E9C |
| ink_faint | #7B7D7B | #848684 |
| accent | #086D6B | #4ABEB5 |
| accent_fill | #086D6B | #107973 |
| on_accent | #FFFFFF | #FFFFFF |
| mark_tint | #DEEBE7 | #183431 |
| mark_ink | #101010 | #F7F7F7 |
| mark_bar | #086D6B | #4ABEB5 |
| warn | #B52821 | #FF8E84 |
| shadow | #000000 | #000000 |
| scrim | #000000 | #000000 |
| scrim opacity | 0.30 | 0.50 |

Contrast (WCAG 2), worst surface first:

| Theme | Fill | ink (7.0) | ink_body (7.0) | ink_soft (4.5) | accent (4.5) | ink_faint (3.0) | line_strong (3.0) | mark_ink on mark_tint (7) | on_accent on accent_fill (4.5) | mark_bar on paper (3) |
|---|---|---|---|---|---|---|---|---|---|---|
| light | paper | 16.57 | 13.71 | 6.51 | 5.75 | 3.87 | 3.87 | 15.53 | 6.16 | 5.75 |
| light | raised | 17.76 | 14.69 | 6.97 | 6.16 | 4.15 | 4.15 | | | |
| light | sheet | 17.76 | 14.69 | 6.97 | 6.16 | 4.15 | 4.15 | | | |
| light | float | 17.76 | 14.69 | 6.97 | 6.16 | 4.15 | 4.15 | | | |
| light | well | 14.36 | 11.88 | 5.64 | 4.98 | 3.36 | 3.36 | | | |
| dark | paper | 15.44 | 11.36 | 6.58 | 7.88 | 4.84 | 4.84 | 12.45 | 5.24 | 7.88 |
| dark | raised | 14.12 | 10.39 | 6.02 | 7.21 | 4.43 | 4.43 | | | |
| dark | sheet | 12.77 | 9.40 | 5.44 | 6.52 | 4.00 | 4.00 | | | |
| dark | float | 11.43 | 8.41 | 4.87 | 5.84 | 3.58 | 3.58 | | | |
| dark | well | 16.55 | 12.18 | 7.05 | 8.45 | 5.19 | 5.19 | | | |

RGB565 banding (shadow ramps over paper, no dither; widest flat run, distinct levels):

- light: E2: 7 px ramp, 4 levels, widest 2 px, max error 3/255; E3: 25 px ramp, 5 levels, widest 9 px, max error 4/255; E4: 26 px ramp, 6 levels, widest 8 px, max error 4/255
- dark: E2: 6 px ramp, 2 levels, widest 4 px, max error 4/255; E3: 20 px ramp, 2 levels, widest 14 px, max error 4/255; E4: 21 px ramp, 2 levels, widest 12 px, max error 4/255


Contrast failures: none (script exits 1 on any).

#### 5.3 Night-first

| Role | Light | Dark |
|---|---|---|
| paper | #EFF3F7 | #000000 |
| raised | #FFFFFF | #101418 |
| sheet | #FFFFFF | #181C21 |
| float | #FFFFFF | #212429 |
| well | #DEE3E7 | #080C10 |
| line | #D6D7DE | #292C31 |
| line_strong | #737D8C | #6B7584 |
| ink | #101418 | #EFF3F7 |
| ink_body | #182029 | #CED3DE |
| ink_soft | #4A5563 | #949AA5 |
| ink_faint | #737D8C | #6B7584 |
| accent | #4A41C6 | #A5A2FF |
| accent_fill | #4A41C6 | #5245D6 |
| on_accent | #FFFFFF | #FFFFFF |
| mark_tint | #DEDFF7 | #181C42 |
| mark_ink | #101418 | #F7F7FF |
| mark_bar | #4A41C6 | #A5A2FF |
| warn | #B52821 | #FF8E84 |
| shadow | #081021 | #000000 |
| scrim | #081021 | #000000 |
| scrim opacity | 0.32 | 0.60 |

Contrast (WCAG 2), worst surface first:

| Theme | Fill | ink (7.0) | ink_body (7.0) | ink_soft (4.5) | accent (4.5) | ink_faint (3.0) | line_strong (3.0) | mark_ink on mark_tint (7) | on_accent on accent_fill (4.5) | mark_bar on paper (3) |
|---|---|---|---|---|---|---|---|---|---|---|
| light | paper | 16.59 | 14.74 | 6.80 | 6.58 | 3.74 | 3.74 | 14.10 | 7.34 | 6.58 |
| light | raised | 18.50 | 16.44 | 7.58 | 7.34 | 4.17 | 4.17 | | | |
| light | sheet | 18.50 | 16.44 | 7.58 | 7.34 | 4.17 | 4.17 | | | |
| light | float | 18.50 | 16.44 | 7.58 | 7.34 | 4.17 | 4.17 | | | |
| light | well | 14.31 | 12.72 | 5.86 | 5.68 | 3.22 | 3.22 | | | |
| dark | paper | 18.83 | 14.00 | 7.42 | 9.21 | 4.50 | 4.50 | 15.35 | 6.60 | 9.21 |
| dark | raised | 16.59 | 12.33 | 6.54 | 8.11 | 3.97 | 3.97 | | | |
| dark | sheet | 15.35 | 11.41 | 6.05 | 7.51 | 3.67 | 3.67 | | | |
| dark | float | 13.96 | 10.38 | 5.50 | 6.83 | 3.34 | 3.34 | | | |
| dark | well | 17.59 | 13.08 | 6.94 | 8.61 | 4.21 | 4.21 | | | |

RGB565 banding (shadow ramps over paper, no dither; widest flat run, distinct levels):

- light: E2: 7 px ramp, 4 levels, widest 3 px, max error 5/255; E3: 25 px ramp, 6 levels, widest 10 px, max error 5/255; E4: 26 px ramp, 8 levels, widest 9 px, max error 5/255
- dark: E2: 1 px ramp, 1 levels, widest 1 px, max error 0/255; E3: 1 px ramp, 1 levels, widest 1 px, max error 0/255; E4: 1 px ramp, 1 levels, widest 1 px, max error 0/255


Contrast failures: none (script exits 1 on any).



#### 5.4 Summary and recommendation

| | Graphite | Ink & Slate | Night-first |
|---|---|---|---|
| Light paper / ink | #F7FBFF / #181C21 (cool white) | #F7F7F7 / #181818 (neutral) | #EFF3F7 / #101418 (blue-grey) |
| Dark paper / ink | #101418 / #EFF3F7 | #181818 / #EFEFEF | #000000 / #EFF3F7 |
| Accent L / D | blue #2155C6 / #84AAFF | teal #086D6B / #4ABEB5 | indigo #4A41C6 / #A5A2FF |
| Body text L / D | 12.81 / 11.38 | 13.71 / 11.36 | 14.74 / 14.00 |
| Light depth | white cards on cool paper: clear | white on #F7F7F7: softest | white on blue-grey: strongest |
| Dark depth | 4 tone steps + rim | 4 tone steps + rim | tone + rim + hairline only (no shadow on black) |

Recommendation: **Graphite**. It is the calmest for long reading (cool white,
not grey), its blue accent is unambiguous as "the voice is here", and its
Dark keeps a little room for shadow. Ink & Slate is the most neutral but its
greys can only be 565-neutral at #E7/#EF/#F7/#FF and #00..#18 (other greys
carry a 1/255 green or magenta step; listed values are the closest). Night-first
gives the strongest Light separation, but the iPod nano 7 panel is an LCD, so
true black saves no power and its black is the backlight's grey; choose it
only if the human prefers the look.

---

## 6. C API: `ui/ra_comp.h`

One file owns every component; screens call it and nothing else for look.
It sits on `ui/ra_depth.c` (asset placement) and `ui/ra_theme.c` (roles).

```c
/* tokens */
typedef enum { RA_C_PAPER, RA_C_RAISED, RA_C_SHEET, RA_C_FLOAT, RA_C_WELL, RA_C_LINE,
               RA_C_LINE_STRONG, RA_C_INK, RA_C_INK_BODY, RA_C_INK_SOFT, RA_C_INK_FAINT,
               RA_C_ACCENT, RA_C_ACCENT_FILL, RA_C_ON_ACCENT, RA_C_MARK_TINT, RA_C_MARK_INK,
               RA_C_MARK_BAR, RA_C_WARN, RA_C__N } ra_color_t;
typedef enum { RA_E0, RA_E1, RA_E2, RA_E3, RA_E4, RA_E_SUNK } ra_elev_t;
typedef enum { RA_R_XS = 2, RA_R_S = 4, RA_R_M = 8, RA_R_L = 12, RA_R_XL = 16 } ra_radius_t;
typedef enum { RA_T_BOOK, RA_T_TITLE, RA_T_ROW, RA_T_ROW_SB, RA_T_UI, RA_T_UI_SB,
               RA_T_CAPTION, RA_T_OVERLINE } ra_type_t;
typedef enum { RA_S_REST, RA_S_PRESSED, RA_S_SELECTED, RA_S_DISABLED, RA_S_FOCUS } ra_state_t;
#define RA_SP(n) ((n) * 4)                      /* spacing: 4 px grid */
lv_color_t        ra_comp_color(ra_color_t role);    /* current theme, 565-exact */
const lv_font_t  *ra_comp_font(ra_type_t t);

/* the one body painter: shadow 9-slice, AA corner cells, flat centre,
   edge ring and lit rim; state picks sunk / raised. Used by every component. */
void ra_comp_draw_body(lv_layer_t *l, const lv_area_t *a, ra_elev_t e, int radius,
                       ra_color_t fill, uint8_t corners, ra_state_t st);
void ra_comp_draw_focus(lv_layer_t *l, const lv_area_t *a, int radius);
void ra_comp_draw_fade(lv_layer_t *l, const lv_area_t *a, int top);   /* paper fade */
void ra_comp_draw_progress(lv_layer_t *l, const lv_area_t *a, int permille);

/* components (each returns an lv_obj_t with bg_opa 0, radius 0, its own
   DRAW_MAIN_BEGIN painter and REFR_EXT_DRAW_SIZE = its shadow reach) */
lv_obj_t *ra_comp_page(lv_obj_t *parent, int kind);                  /* RA_PAGE_READER | RA_PAGE_LIST */
lv_obj_t *ra_comp_header(lv_obj_t *page, const char *title, const char *meta);
void      ra_comp_header_raise(lv_obj_t *header, int raised);
lv_obj_t *ra_comp_book_card(lv_obj_t *parent, const ra_book_view_t *b);
lv_obj_t *ra_comp_chapter_card(lv_obj_t *parent, const ra_chapter_view_t *c);
lv_obj_t *ra_comp_sheet(lv_obj_t *parent, int from);                 /* RA_SHEET_BOTTOM | RA_SHEET_RIGHT */
lv_obj_t *ra_comp_pill(lv_obj_t *parent);
void      ra_comp_pill_set(lv_obj_t *pill, const ra_pill_state_t *s);  /* playing/paused/browsing/no-audio, %, left */
lv_obj_t *ra_comp_icon_button(lv_obj_t *parent, int icon, int kind); /* RA_BTN_PRIMARY | RA_BTN_QUIET */
lv_obj_t *ra_comp_text_button(lv_obj_t *parent, const char *label);
lv_obj_t *ra_comp_segmented(lv_obj_t *parent, const char *heading, const char *const *labels,
                            int n, int selected, lv_event_cb_t on_change);
lv_obj_t *ra_comp_row(lv_obj_t *parent, const ra_row_t *r);
lv_obj_t *ra_comp_section(lv_obj_t *parent, const char *label);
lv_obj_t *ra_comp_toast(lv_obj_t *parent, int kind, const char *l1, const char *l2);
void      ra_comp_scrim_tones(int on);                               /* dim palette at rest */
void      ra_comp_set_state(lv_obj_t *c, ra_state_t st);             /* disabled / selected / focus */
```

Press handling lives in `ra_comp.c` once (sink, 1 px content shift, 80 ms
hold-over, 10 px travel cancel) and every component inherits it. Callers:
`ui/ra_ui.c` (reader page, pill, drawer, toast), `ui/ra_library.c` (book cards),
Contents (rows, chapter card, sections), `ui/ra_setpanel.c` (segmented),
`ui/ra_widgets.c` shrinks to what `ra_comp.c` does not cover. A selftest walk
fails on any object that sets `bg_color`, `radius`, `border_*`, `shadow_*`,
`pad_*` or `text_font` outside `ra_comp.c` (rule 1).

---

## 7. Assets: `tools/make_depth_assets.py`

Grows from the depth-system asset set to the component set; it imports the
reference maths (masks, shadows, tokens, palettes) from
`tools/component_mockups.py` so the mockups and the device cannot drift.

| Asset | Format | Per | Notes |
|---|---|---|---|
| Corner masks | A8, r x r quarter, from a 4x supersampled rounded rect, box-filtered | r 2, 4, 8, 10, 12, 16, 20 | 16 + 64 + 100 + 144 + 256 + 400 = ~1 KB; mirrored into four cells at build time (no runtime transform: the LVGL RGB565A8 fast path takes none) |
| Body corner cells | RGB565A8: fill role + mask alpha + edge ring + lit rim baked | radius x fill role x theme | card r12 raised, sheet r16 sheet (TL, TR), pill r20 float, toast r12 float, thumb r8, track r10 well, well r8 |
| Shadow 9-slices | A8 at Dark strength (Light at opa 116) for E3; RGB565A8 dithered over `paper` per theme for E1, E2, E4 | elevation x radius | E1 r4 208 B, E1 r8 464 B, E2 r12 1,316 B, E3 r16 6,148 B, E4 r20 6,692 B, E4 r12 4,452 B (A8, 8 px edge cells; x3 for RGB565A8) |
| Edge profiles | A8 strips (E1 down for the header, E3 for transitions by facing) | facing | replaces `build_shadow()` in `ra_transition.c` (depth-system 6.4) |
| Focus ring | A8 2 px ring masks | r 10, 14, 22 | |
| Fades | A8 1 px wide ramps, t^1.4 | 24, 40, 56 | recoloured `paper` |
| Dim palette | const lv_color_t per role per theme | scrim | 6.1 of depth-system, now with `scrim` / `scrim_a` |
| Icons | A8 24 / 20 / 16 via `tools/make_icons.py` | | adds a proper 24 px `settings` gear, `now`, `eq` |

Outputs: `ui/ra_depth_assets.{c,h}`, `ui/depth/sheet.png`. `--check` regenerates
in memory and fails on drift, a contrast failure (5), a corner cell whose alpha
is not the 4x mask (the anti-alias gate), a shadow not Dark = Light x 2.2 within
1 LSB, or a flat role that is not 565-exact. Total estimate ~50 KB .rodata
for both themes (well under the depth-system 8.1 budget it replaces).

---

## 8. Human feedback on d7085f7, mapped

| # | Feedback | Where it is fixed |
|---|---|---|
| 1 | jagged corners, square backing | Rule 3, section 2 (transparent owner, RGB565A8 corner cells, parent paints nothing there); gate 11.2 checks every rounded thing at 1:1 |
| 2 | Library rows inconsistent depth | Book card 3.2: cover + title + status + progress inside one E2 card, 12 px gaps, no rules |
| 3 | left-edge swipe jumps on device | Behaviour, not look; the contract for the owner of `ra_transition.c`: every path that would start a slide and falls back to an instant switch emits `RATRANS reason=<code>` with one of `gesture` (edge swipe not recognised: device touch origin or edge zone differs from the mock), `lead` (transition guard: audio lead below its floor), `snap` (snapshot buffer allocation failed), `busy` (a transition already active), `disabled` (`ra_trans_enabled()` 0), `event` (RetailOS delivered no press-move stream). Then the device trace names the cause; the fix follows the reason |
| 4 | replace the 8 px state bar | Pill 3.4 (E4, playing filled disc + ❚❚, paused outlined + ▶, %, time left; browsing "Back"); Page 3.1 bottom inset so text scrolls under a fade |
| 5 | Settings heading / full-width buttons | Segmented 3.6, portrait and landscape |
| 6 | drawer rows cut; gear too small | 3.3: rows open with `ra_present`; Settings is a row with a 24 px gear like the others |
| 7 | tap must not change play state | Behaviour contract for the seek path (one rule, not per caller): `seek(target)` keeps `playing` as it was before the tap, including across a chapter switch (the chapter load must not set autoplay); test: paused + tap in another chapter -> paused at the target; playing + tap -> playing at the target |
| 8 | half-line at the top / bottom | Page 3.1 insets: 8 px solid + 24 px fade at the top, fade + solid band at the bottom; rule 7 |

---

## 9. Overrides of earlier docs (copy when built)

1. depth-system 2: one light **straight above** (was top-left); shadows are
   symmetric, levels are E0..E4 with the profiles of 1.2 (were L0..L4 with
   per-body tones and lit-edge gradients). Body gradients are gone: every
   surface is flat (removes the 7.2 dither strips and their banding).
2. depth-system 3.4 / landscape-spec Rev 4 state bar and rail: replaced by the
   Pill in both orientations; the text page gets the full height.
3. polish-spec 3 palette: replaced by the chosen candidate of section 5.
4. landscape-spec Rev 3 Settings "label left, segmented right": replaced by
   heading / full-width control (3.6).
5. depth-system 5 "selected segment = sunk accent": replaced by the raised
   thumb on a sunk track (3.6); accent is kept for state text and the disc.
6. polish-spec 4 type: adds `t_caption` (Inter 12) and `t_overline`
   (Inter SemiBold 11 caps).

## 10. Open questions for the human

- Which palette (5.4)? Graphite is recommended.
- Pill glyph while playing: ❚❚ (as asked) or the animated equaliser bars?
  Both are specified; the mockups show ❚❚.
- The pill shows chapter percent; should it show book percent when the
  chapter is short (under 2 min)?

## 11. Tests and gates

1. `tools/component_mockups.py OUT --report` exits 0 (contrast on every fill).
2. **1:1 corner gate**: for every rounded component in both themes, a
   golden at 1:1 and a pixel check that the 2 px band outside each corner
   equals the background behind it (no square backing) and the corner pixels
   match the 4x mask blend within 1 LSB.
3. Selftest walk: no style property set outside `ra_comp.c` (rule 1).
4. Idle: zero invalidations per idle poll on every screen with the pill
   shown (equaliser off) and the drawer open.
5. Whole lines: at rest no book glyph pixel lies in `0..W x 0..32` or under the
   bottom inset; a list row is never cut by the header.
6. NanoEmu gate (`trochia run --`): F11 / F12 / drawer runs before and after:
   LCD fps >= 55, minimum lead >= 400 ms, 0 underruns.
7. Behaviour (8): a `RATRANS reason=` line for every instant fallback in the
   transition tests; seek keeps play state across chapter switches.
8. **Device framebuffer gate** (selftest step 31, `RA_SELFTEST_ONLY=toast`):
   the mock renders as `hb_lv_surface` does (`app_opts_t.direct`: DIRECT mode
   into one persistent XRGB8888 framebuffer, also the pixel shift's surface;
   landscape turns it 432 x 240). On every 30 ms frame of every notice,
   Undo, band and bookmark-row Delete, in Light and Dark, all three accents,
   portrait and landscape, the framebuffer must equal a fresh render (a
   pixel the UI forgot to invalidate shows up there, never in an
   `lv_snapshot` golden); each pill's label has glyphs on its face and the
   shadow under it falls off evenly. Goldens `bmfix_*` are framebuffer
   shots.

## Float rule (2026-12-22, human feedback)

The text runs to the foot of the screen in both orientations. The status pill, notices and error band float over it and never reserve space or a paper strip; the only fade left at the foot is 12 px. The pill hides after 3 s (playing, paused or after an error) and returns on a touch, play, pause or error; Back stays while scrolled away. In landscape everything that floats sits 12 px from the bottom right corner, over line ends. The landscape drawer is a 156 px sheet: title, one line of facts, progress, then five tiles. This replaces 3.1 paper inset and the centred pill.
