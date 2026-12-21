# ReadAlong polish spec (one design for every screen)

Status: design spec, 2026-12-21. Supersedes the layout parts of docs/ux-research.md
section 3.4 and the strip/edge wording in docs/expectation-spec.md where they differ
(the edits those docs need are listed in section 19). Nothing here is built yet.

Inputs merged here: the human device report (themes look wrong, mis-taps, missing
icons and boxes, swipes not working, going back a page hides what is playing, no
resume cue), the Claude review of evidence/mock 40-53, and four audits: hit-test
(real pointer probes P1-P22 on every selftest screen), glyphs and icons (every UI
string rendered through the shipped fonts), colour and contrast (WCAG 2 ratios for
every pair the code draws), and native fit (stock nano 7 captures).

Screen: 240 x 432 at 202 ppi, 1 mm = 8 px, a fingertip is about 72 px wide.

**Notation.** A rect is `x0..x1 x y0..y1` in screen pixels, end-exclusive, so
`0..84 x 0..44` is 84 x 44. "Hitbox" is the area LVGL's `lv_indev_search_obj`
returns for the control. "Ink" rects are where pixels are drawn. Fonts are named
by role (section 4); hex values by role (section 3). Every string width quoted was
measured from the advance widths in ui/fonts/*.c.

---

## 1. Binding rules

1. **The iPod never chokes.** Change-driven redraws only: a widget is touched only
   when its text, icon, flag or style actually changes (S1, zero invalidations per
   idle poll). No `lv_anim` while audio plays, no looping animation, no fades, no
   gradients, no momentum or elastic scrolling, no `LONG_MODE_SCROLL_CIRCULAR`.
   Timers are one-shot (notice expiry, resume line), never periodic UI timers.
   Every state change below is one style/flag/src write on fixed-size objects.
2. **Targets.** Every tappable control is at least 44 x 44 with at least 8 px of
   non-target space to the next control. Exceptions, stated once: (a) list rows
   (Contents, Library, Settings is not a list) stack with no gap and a 1 px rule,
   and show a full-row pressed state; every list starts 8 px below its top bar
   (y 52), so the first row keeps the gap to Back and the gear. There are no
   page-turn tap margins (dropped after the rc3.1 device test: pages turn by
   swipe only), so the selftest has no exemption by width or identity.
3. **One meaning per target.** A target never changes what it does without also
   changing how it looks (fill colour and icon), and the play/pause target never
   changes meaning at all.
4. **Panels are opaque to touch.** A full-screen panel (Contents, Settings, figure
   viewer) is `LV_OBJ_FLAG_CLICKABLE` and the reader nodes under it are
   `LV_OBJ_FLAG_HIDDEN` while it is open (this also stops redraws beneath it).
5. **Icons are images, not glyphs.** Fonts carry text only. Every icon is a
   pre-baked A8 `lv_image_dsc_t` recoloured by style (section 5). No string in code,
   docs or goldens may contain ▶ ❚ ⏸ ✓ ⚙ ☰ ↺ → or any other symbol codepoint.
6. **Colour never carries meaning alone.** Selected, current, warning and disabled
   each also differ in luminance, an icon, a bar or a word.
7. **Strings fit.** Every chrome string is measured against its slot at layout
   time; long forms fall back to listed short forms (never clip, never run off
   screen). A selftest measures every fixed string against its slot (section 16).

---

## 2. Conflicts between the audits and how they are resolved

| Topic | Positions | Decision | Why |
|---|---|---|---|
| Palette | Native-fit: move to stock white lists, blue accent. Contrast: keep warm paper, fix roles. | Keep warm paper and slate, fix every role (section 3). | Stock look was F6 (Classic theme, dropped 2026-12-21). "Looks wrong" traced to the slab highlight, bright dark-theme slabs, invisible pressed/current/disabled states, missing icons and grey status text, all fixed here. A second paper colour would double the recolour set. |
| Highlight | Tint + bar (contrast, native-fit, F5, ux-research R1). | Tint + 4 px bar, square corners, no reflow. | Unanimous. |
| Chrome font | F8 made Vibes Mono the UI font. Glyph and native-fit audits: chrome in Inter. | Vibes Mono stays the default **book** face and the screen-title face. All controls, lists, times and the strip use Inter. | Monospace widths caused every clip in the review ('Vibes', 'Ch1·1/3', the strip). Vibes' dotted zero misreads in times. The human's choice still shapes every page of text. |
| Pressed state | Contrast: a darker paper (#E2D6BE). Native-fit: accent fill. | Accent fill + on_accent content for buttons, rows, strip and segments; tint for sentences. | 1.15-1.25:1 paper shifts are invisible under a finger; accent is 5.3:1+ and matches stock blue selection. |
| Strip | Hit-test: split play/pause from Follow. Native-fit/F9: whole strip accent "Now reading". | Two fixed targets always: play/pause A and slot B. B is accent-filled only when its action is "go somewhere". | Play/pause never moves or changes meaning; browsing still gets the loud F9 cue. |
| Library-by-edge-swipe | Hit-test: make it deliberate or drop it. Human: swipes did not work. | Keep, deliberate: start x < 16 and travel >= 60 px. A shorter edge swipe is "previous page". | Library keeps narration, so a mistaken trigger is recoverable from the Now reading row. |
| Settings layout | Native-fit: drill-down rows. Hit-test/contrast: one segmented group per row. | One labelled row per setting, segments on the right; sleep timer gets its own two-line row. Fits without scrolling. | Drill-down adds screens and taps for two-value settings. |
| Panel title position | Glyph/native-fit: back on the left. Native-fit: centred title. | Back on the left on every bar; every title (Library, Contents, Settings, Figure N) centred on the screen (x 120) in `64..176` in Inter SemiBold 20. | One header system on every screen: a title centred in 88..188 sat at x 138 and read as left-aligned next to Back on Contents and Settings while Library (no Back) read as centred. The 112 px box clears the "Back" ink (ends x 63) and the gear / Fit (start x 196); a title is not a target, so it may sit over Back's empty hitbox. |
| Library hero | Current single-book hero. Native-fit: always rows. | Always rows. Hero mode deleted. | Hero turned every swipe into "open" (P22) and showed one giant cover. |
| Dead space at page end | Native-fit: overlap preview. Codex main 1fb04eb: every sentence may start a page. | F10 (rc4 device feedback: ~90 px wasted, captions cut): paginate by line (7.4); a sentence continues on the next page. The preview lines are gone. | Page map at chapter load / font change only; follow turns inside a split sentence (7.4). |
| Bookmarks long-press | F9 wants it. Hit-test: holds currently seek (P9). | Hold 600 ms on a sentence = bookmark with a visible notice; the following CLICKED is swallowed; any travel >= 10 px cancels. | Gives the hold one explicit meaning instead of a hidden seek. |
| Chapter-end prompt | Native-fit: "Next: Ch 4 ›". | Cut. | Narration already continues into the next chapter (spec). Only book end gets "The end". |
| Stock gradient bars | Native-fit. | Cut. | Gradient = per-row fill work and off-palette. |

---

## 3. Palette (role: Light / Dark)

Ratios measured (WCAG 2). "vs paper" unless named. Every hex is unique within its
palette so `ra_theme_recolor_tree` still maps light to dark one to one;
`RA_THEME_RECOLOR_FIELDS` grows to cover the new reader-set roles.

| Role | Light | Dark | Used for | Ratios L / D |
|---|---|---|---|---|
| paper | #F6F0E4 | #1B1916 | page and panel background | |
| surface | #EDE5D4 | #25221E | top bar, strip, unselected segments, list section headers | |
| line | #D6C9B0 | #3A352E | decorative 1 px rules (bar rules, row separators, dark cover edge) | 1.44 (decoration only) |
| line_strong | #887D69 | #7A7163 | control borders (unselected segments) | 3.57 / 3.65; 3.23 / 3.29 on surface |
| ink | #2A2520 | #F2EADB | titles, row titles, segment text, state words | 13.37 / 14.67 |
| ink_body | #332C25 | #D6CCBA | book text | 12.11 / 11.03 |
| ink_soft | #6E6455 | #A99E8C | secondary text, times, row labels, chevrons | 5.12 / 6.65; 4.63 / 6.00 on surface |
| ink_faint | #857964 | #7A7062 | disabled icons and labels | 3.76 / 3.61; 3.41 / 3.26 on surface |
| accent | #4A5E73 | #9DB4CC | nav text (Library, Back), icons on bars, progress fill, figure row words | 5.89 / 8.21; 5.34 / 7.42 on surface |
| accent_fill | #4A5E72 | #3D5166 | selected segment, pressed fill, strip B when it navigates | deep slate in both themes with light text, so selected never reads as disabled; only 2.14:1 on dark paper, so never a graphic on paper by itself (the paused notch is accent) |
| accent_down | #394A5C | #2C3B4B | pressed fill on an already-selected segment, pressed progress track | |
| on_accent | #FFFAF0 | #F4ECDE | text and icons on accent_fill / accent_down, pressed progress fill | 6.44 / 6.97 on accent_fill; 8.75 / 9.76 on accent_down |
| mark_tint | #DCE4EB | #2A3440 | current sentence, current chapter row, Now reading row, sentence pressed | |
| mark_ink | #1F1B17 | #F6EFE2 | text on mark_tint | 13.31 / 11.04 on tint |
| mark_bar | #4A5E74 | #9DB4CD | the 4 px "current" bar | 5.88 / 8.22; 5.20 / 5.92 on tint |
| track | #DDD0B8 | #3A342C | progress track | accent on track 4.39 / 5.76 |
| warn | #9A4A1E | #E0A070 | problem text and warning icon (always with an icon) | 5.49 / 7.88; 4.97 / 7.11 on surface |
| toast_bg | #E5DBC8 | #36312A | Library toast, a raised panel with a 1 px line_strong border in both themes | |
| toast_ink | #26211C | #F3EBDC | text on toast | 11.62 / 10.88 |
| cream, check_ink, cover hues | unchanged | unchanged | covers and cover badge; covers get a 1 px line border in dark | |

Removed roles: `paper_hover`, `row_current`, `hilite`, `ink_active`, `badge`,
`badge_ink` (folded into pressed = accent_fill, current = mark_tint, MOCK badge =
surface + ink_soft). `hair` becomes `line`, `card` becomes `surface`.

Spec rule replacing "highlight at 3:1 or more against the page": **the current-mark
bar is at 3:1 or more against paper and against the tint; text on the tint is at
7:1 or more; body text 7:1 or more; secondary text 4.5:1 or more; disabled and
control borders 3:1 or more.** Every row of the table above is a selftest pair.

---

## 4. Type scale

| Role | Font (existing file) | Where |
|---|---|---|
| book | Vibes Mono 14 (`ra_font_vibes14`) by default; Inter 16 (`ra_font_body16`) when Settings Font = Inter | Reader sentences |
| title | Inter SemiBold 20 (`ra_font_head20`) in both families | "Library", "Contents", "Settings", "No books yet" |
| row | Inter 16 (`ra_font_body16`) | list row first lines (chapter, book title, bookmark) |
| ui | Inter 14 (`ra_font_ui14`) | every control label, bar text, strip, row second lines, segments (except the "Vibes" sample), notices, times |
| sample | Vibes Mono 14 | the "Vibes" segment label only |

- **Times and digits**: always Inter 14, in their own label, right-aligned, fixed
  width (strip time 88 px; Contents subtitle times inline). Inter's zero is open, so
  0:48 never reads as 6:48. A ticking time redraws only that label. Optional: bake
  Inter's `tnum` digit forms into the ui14 0-9 slots in tools/font_prep.py when
  fontTools is available; until then the fixed-width right-aligned label stops the
  jitter from moving anything else.
- The screen's `text_font` is set to `ra_font_ui14` once at create so a label made
  without an explicit font can never fall back to Montserrat (which lacks · ‹ › ½ ×).
- No symbol glyphs are added to any font. FontAwesome symbols leave `font_prep.py`
  SYMBOLS once the icon set replaces them.

---

## 5. Icons (A8 images)

**Rev 4 (F12, as built).** The reader has no top bar and no strip, so the
icons moved: back 20 + `Library` and the gear 20 (ink_soft) sit in the
drawer's top row; contents 16, bookmark 20 and play / pause / audio_off 20
(accent) lead the drawer's three rows, chevron_right 16 ends Contents and
Bookmarks; now_reading 16 marks the state bar's head while browsing (the
spec's 8 px glyph has no artwork yet: the 16 px icon is drawn centred on
the head, 412..428). The chevron_up / chevron_down browsing arrows and
chevron_left are unused in portrait. Depth (L1..L4, wells) is not icon
work: it comes from `ui/ra_depth_assets.c` (tools/make_depth_assets.py).

Own artwork, 24-unit viewBox, 2012 nano style: solid filled transport glyphs,
round-cap strokes for navigation (stroke 2.0 at 24, 1.75 at 20, 1.5 at 16, with
hand-hinted `@16` overrides where the 1.5 stroke is soft). Pipeline:
`tools/icon_prep.py` reads `ui/icons/src/<name>.svg` (+ optional `<name>@16.svg`),
rasterises at 16x supersampling with Pillow, box-downsamples to A8 and writes
`ui/icons/ra_icons.c` (const data, `LV_COLOR_FORMAT_A8`, stride = w),
`ui/icons/ra_icons.h` (`enum RA_ICON_*`, `const lv_image_dsc_t *ra_icon(int id, int px)`)
and `ui/icons/sheet.png`. Outputs are committed like ui/fonts; the device build
needs no Python. Drawn as `lv_image` with `image_recolor_opa = COVER` (the path F7
already proves on NanoEmu). Icon + text controls are flex rows of `lv_image` +
`lv_label` (no imgfont on the device lib). Theme change recolours through styles
once; state change is one `lv_image_set_src`.

| Icon | Sizes | Used in | Colour |
|---|---|---|---|
| back (chevron left with stem) | 20 | every top bar back button | accent |
| contents (three lines with dots) | 16 | Reader top bar Contents button | accent |
| settings (gear, 6 teeth, open centre) | 20 | Reader and Library top bar | accent |
| chevron_right | 16, 20 | Contents, Library rows (16); strip B while browsing, spoken page later (20) | ink_soft / on_accent |
| chevron_left | 20 | strip B while browsing, spoken page earlier | on_accent |
| play, pause | 20, 16 | strip A (20), pause 16 on the paused Contents current row and Library Now reading row | ink (A), accent (rows) |
| now_reading (speaker, two waves) | 16, 20 | Contents current row and Library Now reading meta line while narration plays (16; pause 16 when paused, so the icon never contradicts "Paused"), strip B browsing and resumed (20) | accent / on_accent |
| return (curved arrow) | 20 | strip B "Back to where I was" | on_accent |
| bookmark (filled) | 16, 20 | Contents Bookmarks header and right-margin mark (16), notice (20) | accent |
| figure (picture) | 16 | reader figure row, Contents Figures header | accent |
| audio_off (speaker with cross) | 20 | Not narrated, Audio unavailable, Audio not linked | ink_soft / warn |
| warning (triangle) | 20 | Audio doesn't match, Could not load, Not enough memory | warn |
| check | 16, 20 | Library "Finished" and cover badge (16), Position saved (20) | ink_soft / accent |
| sleep_timer (stopwatch) | 20 | Sleep timer notice | accent |
| theme_light (sun), theme_dark (moon) | 16 | Settings Theme segments | ink / on_accent |
| zoom_out, zoom_in | 24 | figure viewer | accent, ink_faint (full opacity) when disabled |

24 icons, 13 at 16 px, 13 at 20 px, 3 at 24 px: about 10.3 KB of .rodata, no heap.
Cut from earlier proposals: speed, library, bookmark outline (no screen needs them).

---

## 6. Shared components

**Top bar** (all screens): `0..240 x 0..44`, surface, 1 px line rule at y 43.
**Back button**: hitbox `0..80 x 0..44`; back icon (accent) at `8..28 x 12..32`; label
(ui, accent) from x 30, vertically centred ("Library" 46 px, "Back" 33 px).
**Icon button**: hitbox 44 x 44; icon 20 centred.
**Panel title**: title font (Inter SemiBold 20), ink, centred on the screen in `64..176`, centred on y 22; not a target. The same on every screen (Library, Contents, Settings, figure viewer).
**List row**: full width, pitch 58 unless stated; the 1 px line rule (x 16 to 240)
is the row's own last pixel row, inside its hitbox (a 58 px row is 57 px of
content + the rule, hitbox `r..r+58` end-exclusive; rows stack with no gap). Row
title (row font) and second line (ui, ink_soft); chevron_right 16 at `216..232`,
vertically centred. Text column ends at x 204. Text cut to fit ends in a real
ellipsis "…" (`ra_w_fit_text`), never LVGL's ASCII "...".
**Segment**: 44 tall, surface + 1 px line_strong border, radius 6, ink label;
selected = accent_fill, no border, on_accent content.
**Status strip**: `0..240 x 384..432`, surface, 1 px line rule at y 384 drawn over A and B (an accent B never hides it) (section 7.5).
**Lists scroll** by finger only: `LV_OBJ_FLAG_SCROLL_MOMENTUM` and
`SCROLL_ELASTIC` off, scrollbar off.

---

## 7. Reader

### 7.1 Layout (Light and Dark identical in geometry)

| Element | Hitbox | Ink | Notes |
|---|---|---|---|
| Top bar | | `0..240 x 0..44` surface | rule y 43 |
| Back "Library" | `0..80 x 0..44` | icon `8..28 x 12..32`, label x 30..76 | saves, goes to Library, narration continues |
| Contents button | `88..188 x 0..44` | flex centred: contents 16 + 4 px + label (ui, ink), max label 80 px (16 + 4 + 80 fills the 100 px button) | label forms, the first that fits 80 on every page of the chapter (measured with the widest page number, so a page turn never changes the form): `Ch 2 · p 3/3` (79), `12 · p 14/22`, `p 128/384`, `128/384` ("p" says the count is pages) |
| Settings button | `196..240 x 0..44` | gear 20 at `208..228 x 12..32` | |
| Text column | `0..240 x 52..376` (the full width: no tap margins) | sentences set in `16..224` (208 px, 16 px paper each side) | one clickable container; hit-test in 7.3 by y only, so a tap beside the text picks the sentence at that height |
| Sentence label | x `16..224`, height per layout | pad 6 left/right, 4 top/bottom; text x 22..218 (196 px) | not clickable itself |
| Highlight tint | the current sentence's box | mark_tint fill, radius 0 | text switches to mark_ink |
| Highlight bar | `12..16` x the current sentence's y range | mark_bar | in the side margin, not a target |
| Bookmark mark | `224..240` x first line of a bookmarked sentence (16 px) | bookmark 16 accent | static, not clickable |
| Figure row | `16..224` x 44 (RA_UI_FIG_ROW_H), one per figure, alone on its line | surface fill, 1 px line border; figure 16 accent at `22..38`, "Figure N" body font accent in `42..198` (with " · caption" cut to one line with "…" only when no "Figure N. caption" line follows), chevron_right 16 ink_soft at `202..218`, all centred in the 44 px | tap anywhere on its 44 px height (any x) opens the viewer; never highlighted; pressed: line fill |
| Status strip | `0..240 x 384..432` | see 7.5 | |

rc3.1 device feedback: the 24 px page-turn tap margins are gone (swipes worked;
the margins only stole taps meant for sentences). The text is set 208 px wide with
16 px of paper each side, and the column container is the only target across the
whole 240 px width, so sentences own the full width.

### 7.2 Highlight

- Current sentence: mark_tint behind the full sentence box, mark_ink text, and a
  4 px mark_bar in `12..16` spanning the same y range. Square corners, no padding
  change, so it never reflows. Moving the highlight = restyle two labels and move
  one bar object: three invalidations, as today.
- Audio-only passage: tint and bar clear; the strip keeps "Playing" and its time.
- Paused: the highlight stays on the resume sentence (F9).

### 7.3 Text-column hit test

Taps on the column resolve by the finger's y, not by object boxes:
1. y inside a sentence box, or within 8 px of one: that sentence (nearest box
   centre wins when two are in range). Sentences shorter than 44 px thus get a
   44 px tap band without overlapping hitboxes.
2. Either part of a sentence split over two pages (7.4) is that sentence: a tap
   on the rest of it at the top of a page seeks to the sentence's start, so the
   page goes back to where the sentence begins (follow is on).
   The band of a box is the box plus 8 px above and below, or more for a box
   shorter than 44 px: `max(8, ceil((44 - h) / 2))` px each side, so its band is
   44 px (the '"Yes."' box, 25 px, gets 206-10..231+9). Bands stay inside the
   column and never overlap: where two short items meet (a figure row, 44 px,
   right above a one-line sentence) their boundary sits in the gap between the
   boxes and each band then grows away from it, into a neighbour that keeps
   44 px or into free rows down to the column end, so both keep 44 px.
3. y below the last item's band: nothing (pages turn by swipe only). Pages fill to
   the column end (`RA_UI_PAGE_BUDGET` = 324 - 4 = 320 px, F10), so on a full
   page this zone is a few px or none; the 44 px next-page reserve
   (`RA_UI_NEXT_MIN_PX`) is gone. The last item keeps a 44 px band of its own. A
   figure row's band is its own 44 px box: the neighbours' bands stop at its
   edges. Every row of the column does one of the three.
Release with travel >= 10 px is never a tap (section 13).

### 7.4 Pages fill by line (F10)

rc4 device feedback: about 90 px (4 lines) under the last line of each page was
paper, and a caption could stop at its first words ("Figure 1. The") in the
preview. Pages are now laid out by LINE, not by sentence:

- Every page fills from the top bar to the strip: the 320 px of the column
  (`RA_UI_PAGE_BUDGET`, 324 less the 2 px pads). A sentence whose next line
  does not fit continues on the next page at that line boundary (the same
  LVGL line breaks as the label, with the kerning recheck at the cut). A page
  ends early only when the next item's first line with its padding (4 + 4 px,
  +5 px for a paragraph, 2 px gap) cannot fit, or the next item is a whole row.
  Measured on the fixture: the last line ends 18..29 px above the strip in
  both fonts (8 px of that is the gap above the strip).
- Inline image rows (`ui/ra_inline*.c`) and figure rows (44 px) are never
  split: when one does not fit it starts the next page; the text before it
  still fills its page.
- The continued part starts the next page with the sentence's box (4 px pad,
  no paragraph space), no "..." on either side. Both parts are one sentence:
  one highlight (tint and bar on the part on screen), one tap target (7.3),
  one bookmark (a hold on either part; the bookmark mark is drawn on the
  sentence's first line only).
- Auto-turn inside a split sentence: the cue's time is shared over the
  sentence's bytes (line-level interpolation). The page stores where it begins
  as a share of the sentence (`page_frac`, 1/65536); follow turns to it when
  `(media_ms - first cue start) / (last cue end - first cue start)` reaches
  that share, so the turn lands when narration reaches the first word of the
  continued part. Otherwise follow turns when narration enters a sentence that
  starts on the next page, as before. "Now reading · p N", Follow and resume
  use the page of the spoken part; a tap, a bookmark and Contents go to the
  sentence start (its first page).
- Cost: the page map (`sentence_page` plus `page_offset` / `page_frac` per
  page in `ra_chapter_t`) is built once at chapter load and on a font change,
  in 64-line slices. A page turn sets each label to a stored byte range (no
  measuring); playing polls compare a few integers. Nothing per frame.
- The preview lines at the page end (former 7.4) are removed.

### 7.5 Status strip

Two targets, fixed geometry, never relaid out:

| Target | Hitbox | Content |
|---|---|---|
| A, play/pause | `0..48 x 384..432` | icon 20 at `14..34 x 398..418`: pause while playing, play while paused (ink); play in ink_faint and not clickable when there is no usable audio or at book end |
| (gap) | `48..56` | dead surface |
| B, slot | `56..240 x 384..432` | icon 20 at `64..84 x 398..418` when the state has one; text from x 88 (or x 64 without icon) to x 232, max 144 px single line, or two lines of 14 px for errors (y 389..407 and 409..427); time label `136..224` right-aligned |

States of B, highest priority first. Text is ui unless stated.

| # | State | B fill | B content (measured width) | B tap | Lifetime |
|---|---|---|---|---|---|
| 1 | Error | surface | warning or audio_off 20 warn; line 1 warn says what is wrong, line 2 ink_soft what still works or what to do: "Audio doesn't match" / "Text only, no sound" (`RA_UI_ERR_WRONG_AUDIO`, the one wording for wrong audio: the notices for a chapter or key with the wrong audio say "Audio doesn't match" with the warning icon too); "No audio found" / "Text only, no sound" (`RA_UI_ERR_NO_AUDIO`, audio_off); host errors such as "Could not load" / "Try it from Contents"; A shows audio_off in ink_faint, not clickable, in every error, and the paused notch is hidden (no play affordance where nothing plays) | none | until fixed |
| 2 | Notice | surface | icon + one line: bookmark 20 accent "Bookmark added" (112); audio_off 20 ink_soft "Not narrated" (83); check 20 accent "Position saved" (96); sleep_timer 20 accent "Sleep timer · Paused" (136); bookmark 20 accent "Bookmark removed" (129) | none (a label) | one-shot 2500 ms |
| 4 | Browsing away (outranks 3) | accent_fill | now_reading 20 + "Now reading · p 5" (117) in x 88..208, or "Now p 125" (69) when the page number makes it exceed 120; chevron_left (spoken page earlier) / chevron_right (later) 20 at `212..232 x 398..418`, the way a swipe or margin tap turns the page | return to the spoken page, follow on | while the shown page is not the spoken page; a gap between cues keeps the last spoken page (no flicker) |
| 3 | Back to where I was | accent_fill | return 20 + "Back to where I was" (133), on_accent | jump back to the saved (chapter, ms), follow on | 5000 ms after a jump (Contents chapter, bookmark, a sentence tap that seeks) |
| 5 | Resumed | surface | now_reading 20 accent + "Resumed · 12:04" (110; "Resumed · 1:02:04" 123) ink | none (a label; A plays) | one-shot 3000 ms after opening a book at a saved position past the chapter start (never "Resumed · 0:00"); any tap or play clears it |
| 6 | Book end | surface | "The end" (54) ink | none | until a seek; only while the last page of the book is shown (an earlier page shows state 7) |
| 7 | Following | surface | "Playing" (48) or "Paused" (49) ink at x 64, time "0:32 left" ink_soft in `136..224` (up to "1:02:04 left", 74) | none (a label; A plays and pauses) | default |

- A is always play/pause and always looks like it. B is a target only while it is
  accent-filled (states 3 and 4, its tap navigates); in every surface state it is a
  status label, not clickable, so a press never fills a plain "Paused 0:48 left"
  with slate and a tap right after a swipe cannot pause by surprise.
- While browsing the strip's B fill and its left/right chevron are the F9 cue. No
  chevron is drawn in the page margins: pages turn sideways, and a 10 px up/down
  mark at the margin read as "scroll vertically".
- Time text changes at most once per second; the label is fixed width, so a tick is
  one small invalidation. Word and icon change only on play-state change.
- Sleep timer end: state 2 "Sleep timer · Paused", A shows play.

### 7.6 Screens to render (both themes, both fonts where text differs)

following playing; following paused; browsing earlier page;
browsing later page; resumed; each notice; each error; book end; Back to where I
was; figure row; bookmark mark; a sentence continued from the page before (F10); pressed sentence;
pressed A; pressed B (browsing: accent_down; following: unchanged, B is a label
in its surface states, 7.5).

---

## 8. Contents (full-screen panel, opaque)

| Element | Hitbox | Ink |
|---|---|---|
| Top bar | | surface, rule y 43 |
| Back | `0..80 x 0..44` | back icon + "Back" accent |
| Title | not a target | "Contents" title font, ink, centred on the screen in `64..176` |
| List viewport | `0..240 x 52..432` (8 px under the top bar, rule 2a) | paper, finger scroll only |
| Chapter row i | `0..240 x 52+72i .. 52+72i+72` (72 px: 71 of content + the 1 px rule, end-exclusive) | number ui ink_soft right-aligned in `16..36` on every row; title row font ink `44..204` at row y+8, up to two lines (dots after the second); a one-line title is centred in the row with its second line right below it (no empty line between them); second line ui ink_soft `44..204` at y+50..68 under a two-line title: duration "18:02" (36), current "12:40 left · 22%" (104), finished check 16 + duration; chevron_right 16 at `216..232`, centred |
| Current chapter row | same | mark_tint fill, mark_bar `0..4` full row height, the number stays, now_reading 16 accent (pause 16 while paused) in front of the second line at `44..60` (the line moves to x 64), title mark_ink, second line ink_soft (4.52 / 4.78 on tint) |
| Loading row | same | second line "Loading…" (65) until CH_READY (`ra_ui_set_chapter_loading`); the panel stays open until then |
| Figures header | `0..240 x f..f+36` (f = end of the chapter rows), not a target | surface; figure 16 accent at `16..32`, "Figures" ui ink_soft at x 38 |
| Figure row k | 58 pitch, hitbox `f+36+58k .. +58` with the rule inside, full width | "Figure 2 · Ch 2" row font ink at x 16; the caption ui ink_soft `16..204` one line ending in "…"; chevron_right 16 at `216..232`; tap opens the figure viewer on it (Back returns to Contents); pressed: full-row accent_fill |
| Bookmarks header | `0..240 x h..h+36` (h = end of the Figures section, or of the chapters), not a target | surface; bookmark 16 accent at `16..32`, "Bookmarks" (74) ui ink_soft at x 38 |
| Bookmark row | 58 pitch (RA_UI_BOOKMARK_ROW_H, hitbox `h+36+58k .. +58` with the rule inside) | "Ch 3 · 12:04" (79) row font ink at x 16; snippet ui ink_soft `16..204` one line ending in "…"; chevron_right |
| Bookmark row, long-press 600 ms or swipe left | | reveals a warn "Delete" pill in the note chip's place (components.md 3.7); a tap on it removes (notice "Bookmark removed" with Undo, 4000 ms), a tap on the rest of the row, a swipe right or 4000 ms hides it |

No 32-row cap (scrolling list, `RA_MAX_CHAPTERS`). Order: chapters, Figures,
Bookmarks. The Figures section (rc3.1 device feedback: no figure could be found)
lists every figure of the book, up to 64 (`RA_UI_MAX_FIGURES`), in book order,
whatever Settings → Figures says (Off only drops the rows from the text); it is
absent when the book has none. The host builds the list (mock at load; device one
chapter per frame after the book opens, trace `RAFIGIX`) and calls
`ra_ui_figures_changed`; the section is rebuilt only when the count changes. The
Bookmarks section exists only when the book has bookmarks. On open, the list scrolls (no
animation) so the current row is visible.

---

## 9. Settings (full-screen panel, opaque; same panel from Reader and Library)

**Rev 4 (F12, as built).** Opened by a pull down from the top 20 px of the
reader, a pull down on the Library header, or the drawer's gear; closed by a
swipe up or the left-edge swipe. The header keeps its 44 px row with the
title at the left and no back arrow (the hidden Back button stays for hosts
and tests; depth-system override 3). Segments are L2 raised 3-slices with
their shadow; pressed they sink to a well, selected ones are sunk accent
(pressed: sunk accent_down), all pre-rendered (`ra_w_depth_segment`). Rows
keep the geometry below (header 44, not the 40 of Rev 3: deviation, the
segments' grid did not move).

Top bar as Contents with title "Settings" (80 px). One row design for every
setting: the label (ui, ink_soft) at x 16 in `16..80` (up to two lines, max width
64), vertically centred on its segments; the segments in one column `84..232`
(two of 70 or three of 44, 8 px apart). The sleep timer's four choices take two
lines of two. Measured from the build (the selftest checks every segment against
this table):

| Row | Label | Segment hitboxes (each 44 tall) | Segment content |
|---|---|---|---|
| Theme | "Theme" | Light `84..154 x 52..96`, Dark `162..232` | text |
| Font | "Font" | Mono `84..154 x 106..150` (drawn in Vibes Mono), Sans `162..232` (Inter) | each word in its own face, so the choice shows what it does |
| Speed | "Speed" | 0.5× `84..128 x 160..204`, 1× `136..180`, 2× `188..232` | text; "0.5×" not "½×": the ½ glyph drew smaller than 1 and 2 and spaced the × differently |
| Figures | "Figures" | On `84..154 x 214..258`, Off `162..232` | text |
| Sleep timer | "Sleep" (one line, as every label; Transitions is "Motion") | Off `84..154 x 268..312`, 15 min `162..232`; 30 min `84..154 x 320..364`, 60 min `162..232` | text |

Rows are 10 px apart vertically, segments 8 px apart horizontally (gaps >= 8 px
everywhere); `364..432` is panel paper (opaque). The "Play key feedback" row
(Animated / Still) went with F7. No scrolling. Theme switch: the panel restyles at once and stays open; the hidden
reader under it is restyled when the panel closes (one tree walk, not during the
tap: a full walk plus the panel redraw cost a 430 ms loop while narrating). Speed shows the existing
not-wired-on-device caveat until codex wires it. A press on a segment that
travels 10 px or more at any point, even if it comes back before the release, is
not a tap (the panel tracks the furthest point, section 13).

---

## 10. Library

| Element | Hitbox | Ink |
|---|---|---|
| Top bar | | surface, rule y 43; "Library" title font ink centred on the screen in `64..176` |
| Settings button | `196..240 x 0..44` | gear 20 accent; opens the Settings panel (Theme and Figures live there now; the "Dark"/"Light" word and the "Figures: On" footer are removed) |
| Book row (pitch 126: 125 of content + the 1 px line rule `16..240` as its last pixel row), one design for every book | `0..240 x r..r+126` (end-exclusive, rule inside) | two zones. Beside the cover (`72..208`, nothing under the chevron): cover 44 x 62 at `16..60 x r+12..r+74` (real cover, monogram fallback, 1 px line border in dark); title row font ink from y r+8, one or two lines ("…" after the second); 2 px under it the meta line ui ink_soft: "Ch 3 · 12:04 · 41%" (120), "New" (30), check 16 + "Finished" (56); chevron_right 16 at `216..232` centred on the cover (r+35). Under the cover, full width `16..224`: the author ui ink_soft at r+82 (208 px: "ReadAlong Fixture Authors", 175, shows whole; it was always cut to "ReadAlong Fixtur..." in 132 px), and on the last-read book the resume snippet in curly quotes at r+100, one line ending in "…" (F9), never in place of the author; progress line 2 px `16..224 x r+120..r+122`, track with accent fill to the progress fraction. Every cut line ends in a real "…" |
| Now reading (only while a book is loaded mid-book) | the book's own row, moved to the top slot | the same row design marked: mark_tint fill, mark_bar `0..4`, title mark_ink, meta line now_reading 16 accent + "Ch 3 · Playing" / "Ch 3 · Paused"; tap returns to the Reader without reloading |
| Empty state | none | a drawn book (44 x 62 slate cover with spine and title bars over a page edge, not an empty outline that read as a missing glyph) centred near y 112, "No books yet" title font ink centred below it, then "Connect the iPod to your computer and copy each book folder into ReadAlong/books on the iPod." ui ink_soft wrapped and centred in `24..216` |
| Toast | not a target | `16..224 x 376..424`, toast_bg with a 1 px line_strong border in both themes, warning 20 warn at x 24, toast_ink ui on up to two lines: what happened, then what to do ("Book files are missing" / "Copy its folder again"). While it shows the list ends at y 368 (8 px above it), so no row is hidden under it and no tap goes through it |

- Always rows, for one book too (hero mode and "Tap to open" are deleted).
- Rows start at y 52 (8 px under the top bar); 3 book rows visible (52..430). Every book
  is listed once: the Now reading book's row moves to the top slot and is
  marked; the rows that were above it move down one slot.
- The list is the scroll target over its whole height, empty paper below the
  last row included (no dead zone).
- Library Settings covers the Library: its bar, list and toast are hidden while
  the panel is open (rule 4).
- No marquee on entry: titles end in "…" and stay still. Holding a row still for
  600 ms (`RA_UI_LONG_PRESS_MS`, the one hold time on every screen; it was LVGL's
  400 ms, which silently dropped a 400..599 ms press) runs a one-shot marquee of
  that title (only when audio is not playing) and swallows the click; a still
  press shorter than that is a tap. A press that travels 10 px or more at any
  point never opens the book, even if it comes back before the release (the row
  tracks the furthest point, not the release point).
- A pressed row keeps its progress readable: the track turns accent_down and the
  fill on_accent.
- Covers: packages that carry a 44 x 62 RGB565 cover (to add to the packer and
  docs/package-format.md if absent) are read at Library entry, one cover per frame
  and none while the audio lead is under 2 blocks; freed on leaving the Library.
- The resume snippet (first 64 bytes of the resume sentence) is saved with the
  position in `state/<id>`, so the Library reads no chapter data.

---

## 11. Figure viewer

| Element | Hitbox | Ink |
|---|---|---|
| Top bar | | surface, rule y 43 |
| Back | `0..80 x 0..44` | back icon + "Back" |
| Title | not a target | "Figure 2" (set by the host on open), a screen title like every other (Inter SemiBold 20, ink, centred in `64..176`); no icon beside it (a speaker there did not say what it meant) |
| Fit | `196..240 x 0..44` | the word "Fit" ui accent, centred; shown only while zoomed in (at Fit there is nothing to fit back, and a disabled word told apart by ink_faint alone broke rule 6) |
| Image area | drawn `0..240 x 44..384`, touch `0..240 x 52..376` (8 px from Back, Fit and the zoom buttons, rule 2) | pan, double tap |
| Bottom bar | | `0..240 x 384..432` surface, rule y 384; hidden with the zoom buttons when no figure is shown (no empty toolbar) |
| Zoom out | `0..116 x 384..432` | zoom_out 24 centred `46..70 x 396..420`; disabled (ink_faint at full opacity) at Fit |
| Zoom in | `124..240 x 384..432` | zoom_in 24 centred `170..194 x 396..420`; disabled at 4x and when the view buffer was refused |
| Message | not a target | warning 20 warn + text centred in the image area: "Not enough memory" (135) warn, with a second line "This figure is too big to show" in ink_soft (Back in the bar is the way out, so no "Back returns to the book" line); "Not enough memory to enlarge" as a strip-style notice in the bottom bar for 2500 ms (two lines, never over the figure); "Loading figure…" (108) ink_soft centred. With no figure shown (loading, no memory) Fit and both zoom buttons are hidden |

The packer fits the base copy into 240 x 340; copies packed for the older 240 x 352
body are sampled to Fit just below 1:1 (shown 1:1 and cropped if the view buffer is
refused). Figure labels are drawn at 11 px or more in the 1x copy.

---

## 12. Edge press (F7): dropped

Dropped after the rc3.1 device test (2026-12-21): the dent, tile, paused notch,
the "Play key feedback" setting and the `motion=` / `key_y_*=` settings are
gone (old lines in settings.cfg are ignored and dropped on the next save). The
physical Play/Pause key still plays, pauses and steps sentences; the device
logs each action as `RAKEYACT` but draws nothing for it.

---

## 13. Gesture map

Constants (ra_ui.h): `RA_UI_TAP_SLOP 10` (px, about 1.25 mm), `RA_UI_SWIPE_MIN_PX 40`,
`RA_UI_EDGE_PX 16`, `RA_UI_EDGE_TRAVEL 60`, `RA_UI_SWIPE_MAX_MS 1000`,
`RA_UI_LONG_PRESS_MS 600`.

Classification of one press (the same tracker for LVGL gestures and the release
delta; the LVGL gesture path uses the real dx, dy, never a synthetic axis).
"Travel" is the furthest the finger got from where it went down during the
press, not the distance at the release: a drift out and back is still a drift
(reader, Contents rows, Library rows and the Settings panel all track it):
- travel < 10 px and released before 600 ms: **tap** (`LV_EVENT_SHORT_CLICKED`).
- travel < 10 px and held 600 ms: **hold** (CLICKED afterwards is swallowed). A
  hold has one meaning: a drag that follows it is not a swipe, and on a control
  (strip, buttons, segments, figure rows) a press held 600 ms is not a tap.
- a press whose page turned under the finger (auto-turn) is dropped on release.
- 10 <= travel < 40: **nothing** (`lv_indev_reset` on release; no tap, no swipe).
- travel >= 40 within 1000 ms: **swipe** along the dominant axis (|dx| >= |dy|
  is horizontal), started where the press began. Both paths (LVGL gesture and
  release delta) check the 1000 ms, so a press held and then flicked is never a
  swipe, whatever the finger speed.
- the hold is tracked for every press (reader, Contents, Settings), not only on a
  sentence or a bookmark row: a still press past 600 ms on the strip, the
  top bar, a segment or a chapter row followed by a drag does nothing.
- a still press released on the first read at or past 600 ms is a hold (on a
  sentence it bookmarks; on a bookmark row it asks to remove), never nothing.

| Screen | Input | Zone (press start) | Action |
|---|---|---|---|
| Reader | tap | sentence band (7.3), any x `0..240` | seek, follow on |
| Reader | tap | figure row (its 44 px height, any x) | open the figure viewer |
| Reader | tap | column below the last item's band (a few px on a full page) | nothing (pages turn by swipe only) |
| Reader | hold | sentence | bookmark added (notice 2), mark appears; on an existing bookmark: it is removed, mark gone, notice "Bookmark removed" with Undo for 4000 ms (a tap on Undo restores it: "Bookmark restored"); with 16 bookmarks: notice "Bookmarks full", nothing added or dropped |
| Reader | swipe left | x >= 16, any y (the top bar too) | next page |
| Reader | swipe right | x >= 16, any y (the top bar too) | previous page |
| Reader | swipe right | x < 16 | travel >= 60: Library (narration continues); 40..59: previous page |
| Reader | swipe up | y >= 384 (the strip) | Contents |
| Reader | swipe down | y < 44 (the top bar) | Settings |
| Reader | swipe left/right on the strip | y >= 384 | next / previous page (as now) |
| Contents | swipe down, or right from x < 16 (travel >= 60) | anywhere | close (back to Reader) |
| Settings | swipe up, or right from x < 16 (travel >= 60) | anywhere | close (back to Reader or Library) |
| Contents, Settings | vertical drag (Contents) | list | scroll, finger only |
| Library | vertical drag | list | scroll, finger only; a row press that travelled >= 10 px at any point never opens |
| Library | hold 600 ms | row | one-shot marquee (when not playing), no open; the only marquee (none on entry) |
| Figure viewer | drag | image, zoomed | pan |
| Figure viewer | double tap | image | Fit / 2x |
| Figure viewer | pinch | image | zoom about the fingers |
| Figure viewer | swipe right from x < 16, travel >= 60, at Fit only | | back |
| Any | Play/Pause key 1 / 2 / 3 clicks | | play-pause / next sentence / back rule (no on-screen echo) |

LVGL's gesture event comes on the read that crosses its threshold: the tracker
uses that read's point (not the previous PRESSING one), and a right swipe from
x < 16 that has not yet travelled 60 px is left to the release, so a fast edge
swipe never locks in "previous page".

Panels bubble their press events to the root tracker; `ra_ui_on_swipe` handles the
open-panel cases above instead of returning early.

---

## 14. Pressed states (every target, both themes)

**Rev 4 / depth rev 2 (F12, as built; replaces the table below where they
differ).** A pressed control sinks: `ra_w_pressable` draws a well (L-1,
r12 when the target is 64 px or less both ways, else r8) inset 4 px under
its content, the content moves 1 px down, and the well holds 80 ms after a
release (`RA_W_STATE_HELD`, one shared one-shot timer, dropped before any
snapshot) so a fast tap is seen; a press that travels 10 px loses it at
once. Colours stay (no accent flood, no on_accent): accent is for selection
only. Segments sink to their pre-rendered well; the Library's current card
loses its shadow and sinks. The state bar has no press look (the drawer's
motion is the feedback). Not done: the 96% content scale (it needs a layer
per press and resamples glyphs on the SW renderer; the 1 px drop is kept).

Rev 4 deviations from docs/ux/depth-system.md, to confirm: (1) the page
under a resting drawer is dimmed by one black scrim at opa 64 over
0..240 x 0..124 (x0.749, the blit's LUT end value) instead of dim-tone
palettes: one object, no restyle walk, and the reader's pixel shift is off
while the drawer is open; (2) the const depth assets are 102,002 bytes, not
the 61.7 KB estimate (both themes' bodies at full 44/60 px heights);
(3) lines are not yet snapped to whole grid rows at rest, so a line can be
cut at 412 or by the band; (4) the follow position does not yet keep the
spoken line above the band; (5) the figure viewer still has its bars and
zoom buttons (the L4 state pill is not built); (6) the browsing glyph is
the 16 px now_reading icon; (7) the NanoEmu gate (depth-system 11.8: drawer
and slides with shadows vs the pre-depth fps) has not run yet: the one
QEMU slot was taken by another run, so the fps numbers are still owed.

Applied with `LV_STATE_PRESSED` styles: one invalidation of the control on press and
on release, no animation. Allowed while audio plays (user-initiated, bounded).

| Target | Pressed look |
|---|---|
| Back, Contents, Settings, Fit, Zoom buttons | rect = hitbox, accent_fill, icon and label on_accent |
| Strip A | accent_fill, icon on_accent |
| Strip B (accent states 3 and 4) | accent_down |
| Strip B (surface states) | none: B is a status label there, not a target (7.5), so a press shows nothing and the hit test resolves to the reader root |
| Sentence | line fill (ink_body text, no bar) while the finger is down, the current sentence too (its bar stays), so a press never looks like the highlight moved |
| Figure row (reader) | line fill, words stay accent |
| Figure row (Contents) | full-row accent_fill, text and icons on_accent (a list row) |
| List rows (Contents, Library, Now reading) | full-row accent_fill, all text and icons on_accent |
| Segment unselected | accent_fill, on_accent |
| Segment selected | accent_down, on_accent |
| Disabled | no pressed state, not clickable |

---

## 15. Theme x screen matrix and goldens (fix 19)

Every screen below is rendered in Light and Dark (`mock --theme dark` for start-up
dark), at Font = Vibes; Reader, Contents and Library also at Font = Inter.
Goldens go to evidence/mock with names `7x_<screen>_<state>_<theme>.png`, plus one
sheet per screen at 1x (`tools/ui_grid.py --scale 1`) with light and dark side by
side.

Reader (all states in 7.6), Contents (current, loading, bookmarks, remove-bookmark
prompt), Settings (each selection once), Library (rows, Now reading row, finished,
new, empty, toast), Contents Figures section (`81_contents_figures_<theme>`), reader figure row
(`82_reader_figure_row_<theme>`), figure viewer (fit, zoomed, low memory,
loading; `83_contents_figure_viewer_light` opened from Contents), pressed state
of every target class in section 14. The edge-press goldens (48-58) were deleted
with F7.

Removed: the old on-demand chrome golden `16_persistent_chrome.png` and its
`step_on_demand_chrome` selftest step (fix 16); 00-21 and 40-41b are regenerated or
deleted so no review judges a stale layout.

---

## 16. Tests that hold the spec

1. **Overlay hit-scan**: for Contents, Settings and the figure viewer, every
   `lv_indev_search_obj` result on a 2 px grid belongs to the panel's subtree.
2. **Probe regressions**: P1-P22 from the hit-test audit as pointer scripts with
   the outcomes in section 13 (titles and gaps are no-ops; a 900 ms hold makes a
   bookmark, not a seek; 12 and 25 px drifts do nothing; diagonal edge swipe uses
   the dominant axis; a swipe on the Library list opens nothing).
3. **Target geometry**: every clickable object (with or without a handler, at any
   width; an ADV_HITTEST area by its real touch area) is >= 44 x 44 and >= 8 px from
   its neighbours, except list rows (rule 2), on the Reader,
   Contents, Settings, the Library (with and without Now reading), Library Settings
   and the figure viewer at Fit and zoomed, in both themes. The scan holds 256
   targets and fails (never drops them) past that. The text column is scanned row
   by row on every page of every chapter in both book fonts: no row does nothing,
   the free zone under the last item runs to the column end and is inert, and the item above it owns >= 44 px (7.3). The
   Settings segments are checked against the section 9 table.
4. **Glyph coverage**: walk every `lv_label` on every screen, both themes, both
   font families, and fail on any `is_placeholder` glyph through the fallback chain.
5. **String fit**: every fixed string and every fallback form in sections 7-11
   measured with `lv_text_get_size` against its slot.
6. **Contrast table**: every pair in section 3 at or above its threshold; every
   reader-set hex unique per palette.
7. **Idle**: zero invalidations per idle poll in every strip state; one label per
   second while the time ticks; zero `lv_anim` objects while playing.
8. **Short sentence fixture**: a one-line sentence ('"Yes."') between two others;
   taps at its centre and 8 px above and below it seek to it, and the rows that
   pick it are one contiguous band of 44 px or more.
9. **Misfires**: a 30 px out-and-back drift and a 15 px out-and-back in three
   reads open nothing on a Library row and choose nothing on a Settings segment;
   a still 700 ms press on a row is a hold, a still 460 ms press is a tap; strip B
   is not clickable while it shows a status; one Library row
   reads the same in light and dark for the same saved position.

10. **Full pages (F10)**: `mock/test_contents.c` lays out 48 sentences with a
   figure row in both fonts and themes and checks every page but the last: no
   overflow, and the room left under the last row is less than the next item's
   first line needs (a whole row: its height); every sentence reads whole across
   its parts; a sentence over three pages follows, seeks and bookmarks on each
   part. Selftest step 28 does the same on every page of the fixture's chapters
   (Vibes and Inter, light and dark), then narrates a split sentence over the
   turn (highlight on both parts, `84_f10_split_*` goldens), taps and holds
   both parts and opens the bookmark from Contents. Core: `split_pages` in
   `core/tests/test_engine.c`.

---

## 17. The 20 fixes listed to the human, mapped

| # | Fix | Section |
|---|---|---|
| 1 | Chapter label | 7.1 Contents button (icon + Inter, fallback forms) |
| 2 | Highlight | 7.2 |
| 3 | Dead space | 7.1 column 208 px (was 192 with tap margins), 7.4 pages fill by line (F10; the preview lines are gone) |
| 4 | Strip: play/pause separate | 7.5 target A |
| 5 | Strip: no clipping, Inter times | 7.5, 4 |
| 6 | Strip: browsing cue | 7.5 state 4 (B fill and its left/right chevron) |
| 7 | Contents chevron | 8 |
| 8 | Contents current row | 8 (tint + bar + now_reading) |
| 9 | Contents 58 px rows | 8 |
| 10 | Contents times + Bookmarks | 8 |
| 11 | Library icon button | 10 (gear opens Settings) |
| 12 | Real covers | 10 |
| 13 | Marquee | 10, 8 (one-shot, never while playing) |
| 14 | Progress line | 10 |
| 15 | Resume snippet | 10, 7.5 state 5 |
| 16 | Delete old 16_on_demand screen | 15 |
| 17 | Status messages with icon | 7.5 states 1-2, 11 |
| 18 | Icon set | 5 |
| 19 | Every screen in both themes | 15 |
| 20 | Pressed states | 14 |

---

## 18. Cut (adds idle work or complexity for little gain)

Stock gradient bars; chapter-end "Next: Ch 4" prompt; chapter title flash after a
switch; looping or periodic marquee; marquee while playing; the F7 edge echo;
pinned page-turn chevrons in the margins; momentum scrolling; drill-down Settings
screens; speed, library and bookmark-outline icons; a separate 27 px status bar;
page-turn tap margins; Library hero mode; the "Dark"/"Light" word and "Figures"
footer in the Library.

## 19. Edits other docs need when this is built (not part of this commit)

- docs/expectation-spec.md: highlight contrast rule (section 3 wording); Library
  top/bottom bar table (gear, no footer, rows always); Reader top-bar and strip rows
  (two targets, B states, icon ids instead of ▶ ❚❚); text column 16..224 with no tap
  margins; swipe thresholds (section 13).
- docs/goals.md: F7 dropped; F8 "Inter fallback for ▶ ❚❚" (false:
  icons are images) and "UI font" scope; F9 strip text as icon ids.
- ui/ra_theme.c header contrast table and the selftest contrast checks.
