# ReadAlong depth system

Status: design spec, rev 2, 2026-12-21. Nothing here is built yet. It applies
to the layouts of docs/ux/landscape-spec.md **Rev 3 and Rev 4** (text page
plus a state bar or rail, the drawer as the only control surface,
full-screen Library / Contents / Settings with a compact header) in portrait
240 x 432 and landscape 432 x 240. Rev 4 supersedes section 14's bottom
control row; this rev drops every depth rule that belonged to it. Palette
roles (polish-spec 3), type (4), icons (5) and gestures (13) are unchanged
except where section 12 lists an override.

Every number here comes from `tools/depth_mockups.py`, which holds the
reference maths for every asset; the build tool `tools/make_depth_assets.py`
reuses it (section 10):

    python3 tools/depth_mockups.py OUTDIR --report   # the tables below + 38 mockups

Mockups: `OUTDIR/depth-<screen>-<portrait|landscape>-<light|dark>.png` at 1x
(true pixels) and `depth-sheet-{portrait,landscape}.png` (all screens, both themes,
2x). Screens: reader, band, drawer, drawer-mid, drawer-pressed, library,
contents, settings, viewer, and (portrait) slide-library.

**Notation.** As polish-spec. A rect is `x0..x1 x y0..y1`, end-exclusive, in
logical pixels. Alpha is 0..255. Contrast is WCAG 2. dE is CIELAB dE76. "D"
and "L" are the Dark and Light themes.

---

## 1. What depth is for, and what it may cost

The human asked for a sensible depth design, not flat layering, and (Rev 4)
no on-screen control that a gesture or a hardware key already gives. So depth
has little chrome to decorate and one job: **show at a glance what lies on
top of what, what is current, and what gives under the thumb.** The page is
paper. A thin ledge at its edge carries state. Sheets that come over the page
float above it, cast a shadow away from one light and dim the page beneath.
The current item is a raised card. Pressed things sink. Nothing glows,
nothing bevels, nothing moves by itself.

Binding rules (they extend polish-spec rule 1, "the iPod never chokes"):

1. **One light**, top-left (section 2). Every highlight, shadow, gradient and
   inner wall agrees with it.
2. **Pre-rendered only.** Every shadow, gradient, highlight, inner wall and
   texture is a const image made at build time by
   `tools/make_depth_assets.py`. The device never computes a blur, a gradient
   or a dither. LVGL style shadows (`shadow_width`, `shadow_spread`), `bg_grad`,
   `bg_dither` and layer opacity are not used anywhere.
3. **Change-driven, nothing per frame.** At idle no depth object is touched
   (S1: zero invalidations per idle poll). A depth asset is drawn only when the
   area it sits in is redrawn for another reason (a press, a state change, a
   layer opening). During a transition the depth pixels travel inside the
   snapshot; the only live depth work is the edge profile and the dim the blit
   already applies per line (6.4).
4. **Zero heap.** All assets are const (.rodata). The transition's heap shadow
   buffer becomes const (6.4). Nothing is allocated to show depth.
5. **Contrast holds on every depth tone**, at the worst end of every gradient
   (3.2). A depth cue never carries meaning alone (polish-spec rule 6): the
   current card also has its accent ribbon and accent status text; a selected
   segment is also accent-filled.
6. **Nothing stationary over a moving viewport.** The F12 presenter shifts
   pixels (`ra_present_move`) and needs a viewport free of fixed overlays.
   Every L1 contact shadow falls outside the text clip band or inside the
   header object (6.2); a band or a viewer pill is dismissed by the gesture
   that would move pixels under it (6.5, 6.6).
7. **Whole lines at rest.** The reader's clip band holds whole grid rows only,
   with at least 12 px of paper above the first and below the last (9.1, 9.7).
   No line is ever cut by the screen edge, the state bar or a band at rest.

---

## 2. The light and the elevation model

One directional key light from the **top-left**, plus an ambient term from
all sides (the sky). A body at height **z** casts:

- **key shadow**: its shape offset by **(dx, dy) = (z/4, z/2)** px (right and
  down), Gaussian sigma **ks**, opacity **ko**;
- **ambient shadow**: its shape, not offset, sigma **as**, opacity **ao**.

The two add (`alpha = min(255, key + ambient)`), so a Light shadow is exactly
a Dark shadow times **0.45**, and one A8 asset serves both themes: Dark draws
it at `image_opa 255` recoloured `#000000`, Light at `image_opa 115` recoloured
warm umber `#3A2A18` (black on cream reads grey and dirty).

Which way an edge faces decides what lies outside it:

| Edge faces | Outside it | Profile |
|---|---|---|
| down, right (away from the light) | key shadow reaching past the edge by the offset, plus ambient | long, dark |
| up, left (toward the light) | ambient, plus the key's blur leaking back past the offset | shorter, softer |
| up, left, on the body itself | a 1 px highlight row or column inside the body: the lit edge | |

The ambient term is deliberately strong (rev 2): the drawer rises from the
bottom (portrait) or slides in from the right (landscape), so its visible
edge always faces the light, and without ambient the one edge that matters
would cast almost nothing. Rev 1 (ambient 0.38, Light x 0.32) read flat on
review (bus #6129); rev 2 gives the drawer's leading edge a 10 to 11 px shadow
peaking at 23 to 26% in Light.

```
  light, top-left, one source
     \
      \     z=12  L4  band, hint card, viewer pill         .=========.
       \    z=8   L3  drawer, a page while it moves       .===============.
        \   z=3   L2  segment, figure row, cover, card      .===.
         \  z=1   L1  state bar, rail, scrolled header  ________
          \ z=0   L0  page paper                       ---------------------------
                 L-1  pressed / selected (sunk)             \___/
  shadows fall down and right of each body, wider and softer with z;
  every body also carries a soft all-round ambient shadow
```

---

## 3. Levels

### 3.1 Roles

| Level | z | What lives there | Fill | Edge | Shadow |
|---|---|---|---|---|---|
| **L0 page** | 0 | book text and its highlight, list rows, the figure image, section headers, every full-screen panel at rest | paper (grain optional, 3.5) | none | none |
| **L1 ledge** | 1 | portrait state bar `0..240 x 424..432`; landscape rail `408..432 x 0..240`; a panel's compact header `0..W x 0..40` while its list is scrolled | flat `l1` | 1 px `l1_hi` on the lit edge facing the page (bar: top row; rail: left column; header: none, its lit edge is the screen edge) | L1 profile into the page side, 6 px (3.3) |
| **L2 raised** | 3 | Settings segments (unselected), the reader's figure row, Library covers, the **current item card** (Contents current chapter, Library now-reading book) | lit gradient `l2_top` to `l2_bot` (segments and figure row over 44 px; cards over their top 24 px, then flat `l2_bot`) | 1 px `l2_hi` row inside the top; border `line_strong` (segments) or `line` (figure row); cards and covers have none (a cover's rim is in its pixels, 4) | L2 9-slice |
| **L3 sheet** | 8 | the drawer; any full-screen page while it moves (F11, F11b) | lit edge `l3_top` to `l3_bot` over the top 64 px, then flat `l3_bot` | 1 px `l3_hi` on the leading edge (portrait: top row; landscape: left column) | leading edge: L3 profile; rounded corners: L3 r12 corner tiles |
| **L4 float** | 12 | the temporary band (errors), the first-launch hint cards and hint toast, the figure viewer's state pill | lit gradient `l4_top` to `l4_bot` over the body | 1 px `l4_hi` row + 1 px border (`line_strong` band, `line` pill) | L4 9-slice |
| **L-1 sunk** | -1 | a pressed control (well); a selected segment (accent) | `well` or `accent_fill` | inner wall on top (4 rows) and left (2 columns), lit lip on the last row | none: it lost its height |

A full-screen panel has no visible edge at rest, so at rest it is a page
(L0) and becomes an L3 sheet only while it moves. Its header rises to L1 only
while the list is scrolled away from the top.

### 3.2 Tones and contrast

Design values, drawn as XRGB8888 at rest. Tones drawn as plain
`lv_draw_fill` (`l1`, `l2_bot`, `l3_bot`, `well`) are RGB565 levels, chosen as the
nearest 565 level in CIELAB, so a transition snapshot keeps them bit for bit.
Gradient tones only appear inside dithered RGB565 strips (7).

| Tone | Light | Dark | Role |
|---|---|---|---|
| l1 / l1_hi | #FFF7EF / #FFFFFF | #211C18 / #37322C | state bar, rail, scrolled header; its lit-edge line |
| l2_top / l2_bot / l2_hi | #FDFAF5 / #F7EBDE / #FFFFFF | #2A2723 / #292421 / #453F37 | raised body top, bottom (flat card body), highlight |
| l3_top / l3_bot / l3_hi | #FDFAF5 / #F7F3E7 / #FFFFFF | #2A2723 / #211C18 / #413B34 | sheet lit edge, flat sheet body, leading-edge line |
| l4_top / l4_bot / l4_hi | #FEFCF8 / #F5F0E6 / #FFFFFF | #2A2723 / #25221E / #4A433B | float body, highlight |
| well / lip | #EFE3D6 / #FBF8F2 | #181410 / #302B26 | pressed well fill; its lit bottom lip |
| shadow | #3A2A18 at image_opa 115 | #000000 at 255 | every shadow and inner wall |

In Light, raised bodies are lighter than paper (they catch the light) and the
well is darker (it is in its own shade). In Dark the lift is capped: `ink_faint`
and `line_strong` must keep 3:1, which puts the ceiling at #2A2723 (3.06:1).
Dark elevation therefore leans on shadow, the highlight line (1.33 to 1.53:1
over its body) and the dim, not on tone.

Contrast on every fill, worst end of its gradient (thresholds polish-spec 3:
ink and ink_body 7, ink_soft, accent and warn 4.5, ink_faint and line_strong 3):

| Theme | Fill | ink | ink_body | ink_soft | accent | ink_faint | line_strong | warn |
|---|---|---|---|---|---|---|---|---|
| light | paper | 13.37 | 12.11 | 5.12 | 5.89 | 3.76 | 3.57 | 5.49 |
| light | L1 bar / header | 14.31 | 12.96 | 5.47 | 6.31 | 4.03 | 3.82 | 5.87 |
| light | L2 body | 12.93 | 11.71 | 4.95 | 5.70 | 3.64 | 3.45 | 5.31 |
| light | L3 sheet | 13.68 | 12.39 | 5.23 | 6.03 | 3.85 | 3.65 | 5.61 |
| light | L4 float | 13.36 | 12.10 | 5.11 | 5.89 | 3.76 | 3.57 | 5.48 |
| light | L-1 well | 12.02 | 10.88 | 4.60 | 5.30 | 3.38 | 3.21 | 4.93 |
| dark | paper | 14.67 | 11.03 | 6.65 | 8.21 | 3.61 | 3.65 | 7.88 |
| dark | L1 bar / header | 14.12 | 10.62 | 6.40 | 7.91 | 3.47 | 3.51 | 7.58 |
| dark | L2 body | 12.43 | 9.35 | 5.63 | 6.96 | 3.06 | 3.09 | 6.68 |
| dark | L3 sheet | 12.43 | 9.35 | 5.63 | 6.96 | 3.06 | 3.09 | 6.68 |
| dark | L4 float | 12.43 | 9.35 | 5.63 | 6.96 | 3.06 | 3.09 | 6.68 |
| dark | L-1 well | 15.32 | 11.52 | 6.94 | 8.58 | 3.77 | 3.81 | 8.23 |

No pair is under its threshold. Selected segments (sunk accent):

| Theme | Fill | Wall (rows 0-3, cols 0-1 darkest) | Lip | on_accent on fill | on_accent on wall |
|---|---|---|---|---|---|
| light | accent_fill #4A5E72 | #354452 | #637586 | 6.44 | 9.61 |
| light | accent_down #394A5C | #293542 | #556373 | 8.75 | 12.00 |
| dark | accent_fill #3D5166 | #2C3A49 | #506275 | 6.97 | 9.90 |
| dark | accent_down #2C3B4B | #202A36 | #414F5D | 9.76 | 12.38 |

Separation (decorative, no threshold), body top vs paper: Light L1 1.070,
L2 / L3 1.090, L4 1.108, well 1.113 (darker); Dark L1 1.039, L2 / L3 / L4
1.180, well 1.044 (darker). Highlight over its body: Light 1.03 to 1.06,
Dark 1.33 to 1.53.

### 3.3 Shadow geometry per level

Parameters (Dark opacity; Light = x 0.45):

| Level | z | Key (dx, dy) | Key sigma | Key opacity D (L) | Ambient sigma | Ambient opacity D (L) |
|---|---|---|---|---|---|---|
| L1 | 1 | 0, 1 | 1.2 | 0.30 (0.135) | 2.4 | 0.78 (0.351) |
| L2 | 3 | 1, 2 | 1.6 | 0.62 (0.279) | 1.0 | 0.34 (0.153) |
| L3 | 8 | 2, 4 | 5.0 | 0.62 (0.279) | 4.0 | 0.86 (0.387) |
| L4 | 12 | 3, 6 | 6.0 | 0.72 (0.324) | 3.0 | 0.52 (0.234) |

Straight-edge profiles (A8 as stored, Dark, nearest pixel first; trimmed
where alpha < 2; peak in % of full ink, Light in brackets):

| Level, facing | Length | Peak D (L) | Values |
|---|---|---|---|
| L1 up (state bar onto the page) | 6 | 35% (16.1%) | 91 54 30 14 6 2 |
| L1 left (rail onto the page) | 6 | 42% (19.2%) | 109 61 31 15 6 2 |
| L1 down (scrolled header onto its strip) | 6 | 52% (23.5%) | 134 79 38 16 6 2 |
| L3 up (portrait drawer, a sheet rising) | 10 | 50% (22.7%) | 128 99 74 52 36 23 14 8 5 2 |
| L3 left (landscape drawer, a page sliding right) | 11 | 58% (25.9%) | 148 116 87 63 44 29 18 11 7 4 2 |
| L3 down (a sheet dropping from the top) | 16 | 85% (38.4%) | 219 187 156 127 101 79 60 45 33 23 16 11 7 5 3 2 |
| L3 right (a page sliding left) | 14 | 76% (34.5%) | 196 163 131 102 77 57 41 28 19 12 8 5 3 2 |

Rounded bodies use 9-slices (A8, Dark strength; extents where alpha > 0):

| Asset | Body radius | Extends left / top / right / bottom | Corner tiles (w x h) | Edge tiles | Bytes |
|---|---|---|---|---|---|
| shadow_l2_r6 (segment, figure row) | 6 | 3 / 2 / 5 / 6 | TL 9x8, TR 11x8, BL 9x12, BR 11x12 | T 8x2, B 8x6, L 3x8, R 5x8 | 528 |
| shadow_l2_r2 (cover) | 2 | 3 / 2 / 5 / 6 | TL 5x4, TR 7x4, BL 5x8, BR 7x8 | as above | 272 |
| shadow_l2_r8 (current card) | 8 | 3 / 2 / 5 / 6 | TL 11x10, TR 13x10, BL 11x14, BR 13x14 | as above | 704 |
| shadow_l3_r12 (drawer corners only) | 12 | 11 / 10 / 15 / 17 | TL 23x22, TR 27x22, BL 23x29, BR 27x29 | the L3 profiles | 2,550 |
| shadow_l4_r8 (band, hint card) | 8 | 12 / 9 / 18 / 21 | TL 20x17, TR 26x17, BL 20x29, BR 26x29 | T 8x9, B 8x21, L 12x8, R 18x8 | 2,596 |
| shadow_l4_r16 (viewer pill) | 16 | 12 / 9 / 18 / 21 | TL 28x25, TR 34x25, BL 28x37, BR 34x37 | as above | 4,324 |

The L2 down edge peaks at 61% D / 27.8% L right under the body and is gone
in 6 px: a card reads as lifted a hair, not floating. L4 reaches 21 px below
the band: it reads as clearly above the text it covers.

### 3.4 L1 ledge

The state bar and rail are where the page ends and the device begins. They
are 8 px and 24 px of flat `l1` (lighter than paper in Light, a step
lighter in Dark), a 1 px `l1_hi` line on the edge that faces the page (the lit
edge), and a 6 px contact shadow on the page side. All three are plain fills
plus one tiled A8 strip; no gradient. The contact shadow lies in paper that
never holds text: portrait `0..240 x 418..424` (text clip ends at 412), landscape
`402..408 x 0..240` (text ends at x 384). So rule 6 holds while the page scrolls.

The scrolled header is the same ledge turned over: `l1` fill `0..W x 0..40`,
no highlight (its lit edge is the screen edge), the L1 *down* profile in a
6 px strip `0..W x 40..46` that belongs to the header object. The list
viewport starts at y 46, so the list slides *under* the shadow, never under a
stationary overlay. At the top of the list the header is paper and the strip
is paper: flat.

### 3.5 Paper grain (phase 2, behind a gate)

Unchanged from rev 1: a 64 x 32 tile of sparse fibres, each pixel one 565
green level darker (62%) or lighter than the 565-exact base. Light: 65 of
2,048 px differ, 231 of 256 8-px groups flat; Dark: 53 px, 236 of 256 flat.
XRGB8888, 8,192 B per theme. It ships only when (1) paper becomes 565-exact
(7.4), (2) the tile is anchored to the scrolled content, not the screen, and
(3) NanoEmu through `trochia run` shows F12 scroll frame mean +0.5 ms or less,
F11 blit mean +0.3 ms or less, LCD fps >= 55, lead >= 400 ms, 0 underruns.
Until then the page is the plain paper fill and the design stands without it.

---

## 4. Per-body drawing (what the asset tool emits)

Each body is drawn by one helper from its object's `LV_EVENT_DRAW_MAIN_BEGIN`
(before its children), with `LV_EVENT_REFR_EXT_DRAW_SIZE` set to its shadow
extent so an invalidation includes the shadow.

| Body | Assets | Draw calls |
|---|---|---|
| L1 state bar / rail | `lv_draw_fill` l1, 1 px fill l1_hi, edge_l1_up 8 x 6 or edge_l1_left 6 x 8 A8 tiled | 3 |
| L1 scrolled header | fill l1, edge_l1_down 8 x 6 tiled | 2 |
| L2 segment, figure row (44 tall, r6) | 3-slice: caps 6 x 44 RGB565A8 (border, AA corners, gradient, highlight baked), mid 8 x 44 RGB565 tiled (`draw_dsc.tile = 1`) | shadow 8 + 3 |
| L2 current card (r8, any height) | card.corners 8 x 8 RGB565A8 x4 (top two lit), card.lit_edge 8 x 24 RGB565 tiled across, fill l2_bot below; ribbon: a 3 px `mark_bar` fill, r1.5, inset 5 px from the card's left edge, 12 px from top and bottom | shadow 8 + 6 + 1 |
| L2 cover (44 x 62) | the cover image, whose 1 px rim and top highlight `tools/cover_prep.py` bakes at pack time (Light: rim = cover hue 45% toward ink; Dark: top/left rim 30% toward white, bottom/right 45% toward black; spine fold 1 px at x 3); shadow_l2_r2 | 8 + 1 |
| L3 drawer | sheet.corners 12 x 12 RGB565A8 (TL, TR lit for portrait; TL lit and BL flat for landscape), sheet.lit_edge 8 x 64 RGB565 tiled, fill l3_bot, 1 px l3_hi line; leading edge: edge_l3_up 8 x 10 or edge_l3_left 11 x 8 tiled; corners: shadow_l3_r12 two tiles | 4 + 1 + 2 |
| L4 band (60 tall, r8) | band caps 8 x 60 RGB565A8, mid 8 x 60 RGB565 tiled | shadow 8 + 3 |
| L4 viewer pill (32 tall, r16) | pill caps 16 x 32 RGB565A8, mid 8 x 32 | shadow 8 + 3 |
| L-1 press well (r8 rows, r12 icon targets) | well corners r x r RGB565A8 (inner wall baked), top wall 8 x 4, left wall 2 x 8, lip 8 x 1 RGB565 tiled, centre fill `well` | 4 + 3 + 1 |
| L-1 selected / pressed segment | segment_sunk_accent / segment_sunk_down / segment_press_well 3-slices, 44 tall | 3 |

Format notes, checked against the vendored LVGL 9.6 (unchanged from rev 1):

- A8 shadows go through the mask path of `lv_draw_sw_img.c:234` (recolour,
  opa), no conversion.
- RGB565A8 caps go through the fast path at `lv_draw_sw_img.c:248` (RGB565
  with an A8 mask). That path takes no transform, radius or recolour, so **no
  depth asset may be scaled or rotated**. The 96% press scale applies to the
  content (icon, label), never to the well beneath it.
- `LV_USE_IMAGEBUTTON` is 0 on the device; the 3-slice is the helper's three
  `lv_draw_image` calls. Tiling uses `lv_draw_image_dsc_t.tile`, one task per strip.
- A strip's dither phase starts at its object's origin. No two dithered
  surfaces touch (borders, shadows or paper separate them), so no seam forms.

---

## 5. Press depth: things sink

Aligned with the approved press feedback (landscape-spec 2.6): fill inset
4 px inside the hitbox, content 1 px down at 96%, 80 ms hold-over, a press
that travels 10 px clears at once. Rev 2 changes only what the fill is: a
press **sinks** into a darker well with an inner shadow from the top-left
light; it never floods the control with accent (bus #6129 item 4). Accent
fill is kept for *selection* (a selected segment), which is state, not
feedback.

| Target | At rest | Pressed (L-1) |
|---|---|---|
| Drawer rows (Contents, Bookmarks, Pause) | flat on L3 | press well r8 inset 4 px: portrait `4..236 x row+4..row+40`; landscape halves `a+6..b-6 x row+4..row+40` |
| Drawer header targets (‹ Library, gear) | flat on L3 | press well r12 inset 4 px in the 44 px hitbox |
| Library card / Contents row / Contents current card | flat L0 / L2 card | press well r8 over the row rect inset 4 px; a card loses its shadow while pressed (it sinks from L2 to L-1), its ribbon stays |
| Segment, unselected | L2 raised | segment_press_well: the same rect sinks, its shadow removed |
| Segment, selected | sunk accent_fill | sunk accent_down |
| Reader figure row | L2 | segment_press_well 3-slice across the row (same 44 px, r6); content stays accent (5.30 L / 8.58 D on the well) |
| The band | L4 | for the hold-over its body is drawn as a well (shadow removed), then it dismisses |
| State bar, rail | L1 | no press look: a touch opens the drawer, and the drawer's motion is the feedback |
| Sentences | L0 | unchanged: `line` fill, no depth (a press must never look like the highlight moved) |

The well (all values baked into its assets):

- fill `well` (Light #EFE3D6, Dark #181410);
- inner wall: rows 0 to 3 from the top edge at 62 / 34 / 14 / 5% of the shadow
  colour, columns 0 and 1 from the left edge at 36 / 12%, added, times 0.45
  in Light (so the Light top row is 28%), shadow colour as 2;
- lip: the last row is `well` 70% toward `lip`: the inner bottom wall catches
  the light;
- content: its own role colour (ink labels, ink_soft or accent icons; never
  on_accent), `translate_y 1`, `transform_scale 246` (96%) about its centre.
  Contrast on the well: ink 12.02 L / 15.32 D, ink_soft 4.60 / 6.94, accent
  5.30 / 8.58.

A selected segment uses the same geometry in accent: `accent_fill` with the
wall in black at 0.55 of the well ratios and the lip from section 3.2's
table; pressed while selected it deepens to `accent_down`.

**Release.** The action fires on release. The sunk look holds 80 ms (one
one-shot `lv_timer`), then the control returns **in one redraw**: the raised
body and its shadow come back in a single frame. No in-between frames: a
sprung ease would be an animation while audio plays (rule 3).

**Cost.** One invalidation of the control rect plus its shadow extent on press
and one on clear: a drawer row 232 x 37 = 8,584 px (no shadow at rest); a
segment 70 x 44 plus 3 + 5 by 2 + 6 = 78 x 52 = 4,056 px.

---

## 6. Layers over the page

### 6.1 The drawer

The only control surface (Rev 4). L3, rounded 12 px on its leading corners,
lit edge on top, its leading edge facing the light.

| | Portrait | Landscape |
|---|---|---|
| Rect at rest | `0..240 x 110..432` (322 tall; covers the state bar) | `152..432 x 0..240` (280 wide; covers the rail) |
| Leading edge | top, faces up: L3 *up* profile 10 px over `0..240 x 100..110`; corner tiles TL, TR | left, faces left: L3 *left* profile 11 px over `141..152 x 0..240`; corner tiles TL, BL |
| Highlight | `l3_hi` row y 110 (x 6..234, inside the corners) | `l3_hi` column x 152 (y 12..228) |
| Opens | drag up from the bottom edge (touch `0..240 x 412..432`) or tap the state bar; finger-tracked; commit past 107 px (1/3 of 322) | drag left from the right edge (touch `400..432 x 0..240`) or tap the rail; commit past 93 px |
| Closes | drag down on it, tap the dimmed page `0..240 x 0..110`, or 6 s idle | drag right on it, tap the dimmed page `0..152 x 0..240`, or 6 s idle |
| Page beneath | dimmed to x0.749 (6.3); keeps following | the same |

While it moves, the drawer is the transition's top layer: at open fraction
*f* its edge is at `T = 110 + 322 (1 - f)` (portrait) or `S = 152 + 280 (1 - f)`
(landscape), it carries its profile with it, and the visible page dims by
`1 - 0.251 f` through the blit's dim LUT. Settle and spring-back use the
existing `ra_transition` 180 ms ease-out.

**At rest the dim is a palette, not a layer.** When the drawer settles open,
the reader's visible strip redraws once with *dim tones*: every role it uses
(paper, ink_body, mark_tint, mark_bar, mark_ink, line, accent, ink_soft)
replaced by the value the blit's LUT would give it,
`(e565(q565(role)) x 191) / 255` per channel, emitted as const by the asset
tool. Follow updates while the drawer is open redraw the strip in dim tones
as usual. No snapshot is kept, no layer opacity, nothing allocated; the
handoff from the moving blit to the resting palette is bit-exact. Body text
on dim paper is 7.72:1 (L) and 6.61:1 (D): readable, clearly behind.

### 6.2 Library, Contents, Settings (full-screen)

At rest they are pages: L0, opaque, nothing shows under them (polish-spec
rule 4). Each has the compact header `0..W x 0..40` (Rev 3): title in title
type at x 20 (portrait) / 24 (landscape), baseline 27; secondary count in
ui ink_soft right-aligned at W - 20 / W - 24, baseline 26. The header is flat
paper while the list is at its top and rises to L1 (fill `l1`, *down* profile
in the strip `0..W x 40..46`) once the list scrolls away from it; that is
one invalidation of `0..W x 0..46` when the list leaves or regains the top,
none during the scroll. The list viewport is `0..W x 46..H`.

Rev 4 applied to the panels: **no back arrow and no gear** in the headers.
Back is the left-edge swipe (every panel), Settings is the pull-down from
the top edge (every screen), Bookmarks is a section of Contents. The panels
show titles and state only (section 12, item 3 asks the human to confirm).

Inside: the current item is a **raised card** (L2, r8, lit top 24 px, 3 px
accent ribbon inside its left edge, accent status text); other rows are flat
paper with no rules between items. Contents section headers (FIGURES,
BOOKMARKS) are flat: overline ui 11 ink_soft and a 1 px `line` rule. Library
covers are L2 with their baked rim. Settings segments are L2, selected ones
sunk accent.

### 6.3 The dim

One value for both themes, from Rev 3 ("page dims 25%"):
`RA_TR_DIM_MAX_OPA` **64** (today 110), so a fully covered page is multiplied
by **191/255 = 0.749**.

| Theme | Paper becomes | Paper vs dimmed | ink_body on dimmed paper |
|---|---|---|---|
| Light | #B8B4AB | 1.82:1 | 7.72:1 |
| Dark | #141210 | 1.07:1 | 6.61:1 |

Today's 110 (x 0.57) turns Light paper mid grey, a modal blackout. At 25% the
page stays a page, in the sheet's shade. In Dark the paper barely moves, but
the text drops from 11.03 to 6.61:1, which is what the eye reads as "behind",
and the sheet's lighter body (1.18:1 over paper) and its shadow do the rest.

### 6.4 Transitions keep depth

Each screen's own depth (ledge, cards, segments, a resting drawer) is in its
pixels and travels inside the snapshot for free. A transition's live depth is
one edge profile and the dim, both applied per line by the existing blit.

| Transition | Moving top layer | Its visible edge faces | Profile | Dimmed |
|---|---|---|---|---|
| Reader -> Library (left-edge swipe), any F11b horizontal back slide | the reader / current page, moving right | left | L3 left, 11 px | the Library / page beneath (lags 1/3) |
| Library -> Reader (open a book), F11b forward slides | the pushed page, entering from the right | left | L3 left | the page beneath |
| Settings (pull down from the top edge) | the reader, moving down (as built) | up | L3 up, 10 px | Settings beneath |
| Contents (from the drawer) | the reader with the drawer, moving up (as built) | down | L3 down, 16 px | Contents beneath |
| Drawer, portrait / landscape | the drawer | up / left | L3 up / left | the page (6.1) |
| Figure zoom (F11b) | the viewer, scaled | none | none (a scaled edge would need a per-frame 9-slice) | the reader |

Asked of `ui/ra_transition.c` (codex's file; posted on the bus, not done here):
replace `build_shadow()`'s quadratic 10 px x 96 ramp with the const profile for
the edge's facing and theme (`ra_depth_profile(facing, theme, &len)`), let the
span maths use that length instead of `RA_TR_SHADOW_PX`, and set
`RA_TR_DIM_MAX_OPA` to 64. The heap buffer `s.shadow` (10 x 432 = 4,320 B per
slide) goes away; nothing else in the blit changes, so fps and lead are
unaffected (it is the same per-line lookup, from .rodata instead of heap).

### 6.5 Band, hint cards, hint toast

- **Band (errors)**: L4, r8, lit gradient, `l4_hi` row, 1 px `line_strong` border,
  L4 shadow. It covers **exactly the last three grid rows** of the page:
  portrait `12..228 x 352..412`, landscape `24..384 x 160..220` (60 tall, so one
  asset serves both). The follow position keeps the spoken line above it.
  Content: warning 20 at `x0+12, cy-10`; line 1 ui (warn) at x0+44 centred on
  cy-9; line 2 ui ink_soft centred on cy+11 (cy = 382 portrait, 190
  landscape). The page is not dimmed (a notice, not a modal). 4000 ms or a
  tap; **a scroll start dismisses it** (rule 6), into the state bar / rail's
  error state (the head dot turns `warn`).
- **First-launch hints** (Rev 4): the page dims as under the drawer (dim
  tones) and three L4 cards (r8, same assets as the band, 48 tall) point at
  their edges: left edge "Swipe from the left: Library", top edge "Pull down:
  Settings", bottom edge or rail "Pull up or tap the bar: chapter and
  contents". Any touch dismisses all three in one redraw. Their exact rects
  belong to the hint spec; their depth is this.
- **Hint toast** (first tap on text with no sentence under the finger): the
  viewer pill's asset (6.6) at the band's bottom edge, 2500 ms, dismissed by
  a scroll start.

### 6.6 Figure viewer

Pinch, double tap and pan cover zoom (expectation-spec, figure viewer), so
under Rev 4 the zoom buttons and the bottom bar go. The image area is the
whole screen (L0); back is the left-edge swipe at Fit. The only chrome is an
L4 **state pill**, not a target (touches pass to the image): `Figure 1 · Fit`
or `· 150%` in ui ink, r16, 32 tall, text width + 32, centred; portrait
y `380..412`, landscape `200..232`. It shows for 2500 ms on open, on each zoom
change and at a zoom limit (`Figure 1 · 4× max`), and hides at the start of a
pan or pinch (rule 6). Redraw: the pill rect plus its shadow, on show and on
hide only.

---

## 7. RGB565 and banding

### 7.1 The pipeline, as it is

- LVGL renders into a 240 x 432 **XRGB8888** surface (`hb_lv_surface.c:177`);
  the panel is driven at 24 bpp. At rest, solid fills show their full 8-bit
  values.
- F11 / F11b **snapshots are RGB565** (LVGL truncates: `r >> 3`, `g >> 2`,
  `b >> 3`), and the blit expands them back by bit replication (`make_lut`).
- So any colour that is not a 565 level shifts at touch-down and back at the
  end of a slide, and any smooth 8-bit gradient bands inside a snapshot. That
  is why every depth gradient and texture is stored as 565 levels and every
  depth tone drawn as a plain fill is 565-exact (3.2): expansion then
  truncation returns the same value, so depth looks identical at rest and in
  motion.

### 7.2 Ordered dithering

Every gradient is stored as RGB565 levels chosen by a 4 x 4 Bayer matrix
(`floor(v x 31/255 + (B + 0.5)/16)`, 63 for green), so its local mean equals
the ideal 8-bit gradient. Strips are 8 px wide (two periods). Gradients only
span a lit edge (at most 64 px; 24 px on cards); the body below is flat.

### 7.3 Measured on the asset data

Error = the worst channel's deviation from the ideal gradient after a 4 x 4
box filter (what the eye integrates at 202 ppi), in 8-bit units. "Flat band"
= the tallest run of identical rows without dithering: that is what shows as
a contour line.

| Theme | Gradient | 565 steps | Tallest flat band, undithered | Error undithered | Error dithered |
|---|---|---|---|---|---|
| light | L2 segment / figure row, 44 px | 9 | 10 px | 3.92 | 1.00 |
| light | L2 card lit edge, 24 px | 9 | 5 px | 3.70 | 0.72 |
| light | L3 sheet lit edge, 64 px | 6 | 24 px | 4.11 | 1.00 |
| light | L4 band, 60 px | 7 | 16 px | 3.97 | 1.10 |
| light | L4 pill, 32 px | 7 | 8 px | 3.48 | 1.05 |
| light | reference: one gradient over the whole 322 px drawer | 6 | 121 px | 4.49 | 0.95 |
| dark | L2 segment / figure row, 44 px | 2 | 36 px | 2.34 | 0.63 |
| dark | L2 card lit edge, 24 px | 2 | 19 px | 2.15 | 0.74 |
| dark | L3 sheet lit edge, 64 px | 6 | 23 px | 4.45 | 1.02 |
| dark | L4 band, 60 px | 4 | 48 px | 3.79 | 0.70 |
| dark | L4 pill, 32 px | 4 | 25 px | 3.60 | 0.84 |
| dark | reference: one gradient over the whole 322 px drawer | 6 | 119 px | 4.71 | 0.94 |

Dithering takes the error from about one 565 step (4 units, seen as a
contour) to about 1 unit everywhere: no contour. The reference rows are why a
sheet gets a 64 px lit edge and a flat body: a whole-sheet gradient sits on
120 px flat bands undithered and costs 5,152 B per strip; the lit edge costs
1,024 B and leaves most of the sheet a plain fill, the fastest thing LVGL
draws.

Hardware check: in NanoEmu (through `trochia run`) and then on the device,
look at the drawer and the band at 1x under even light for contour lines.
`make_depth_assets.py --check` fails if any strip's dithered error exceeds 1.5
or any 8 consecutive rows of a strip are identical while its ideal changes.

### 7.4 Drift of the palette roles

Depth tones are 565-exact (3.2). The palette roles are not: in a snapshot
Light paper #F6F0E4 -> #F7F3E7 (dE 1.15), surface -> #EFE7D6 (0.70); Dark
paper #1B1916 -> #181810 (dE 3.36), surface -> #212018 (3.30). Advisory,
outside this design (a palette change with its own selftest update): move
paper and surface to their nearest 565 levels, Light paper #F7F3E7 (0xF79C),
Light surface #EFE7D6 (0xEF3A), Dark paper #181410 (0x18A2, dE 2.43), Dark
surface #292421 (0x2924, 1.73). Then a slide is bit-exact and grain (3.5) can
ship.

---

## 8. Cost budget

### 8.1 Memory (const, .rodata; no heap)

| Group | Bytes |
|---|---|
| Shared A8 shadows: 7 edge strips 552; 9-slices L2 r6 528, r2 272, r8 704; L3 r12 corners 2,550; L4 r8 2,596, r16 4,324 | 11,526 |
| Light set: segments (raised, sunk accent, sunk down, press well) 4 x 2,288; figure row 2,288; card 1,152; sheet lit edge + corners 2,320; band 3,840; pill 3,584; wells r8 880, r12 1,840 | 25,056 |
| Dark set (same shapes) | 25,056 |
| Dim tones (8 roles x 2 themes x 4 B) | 64 |
| **Total** | **61,702** (60.3 KiB) |
| Grain, phase 2 (both themes) | +16,384 |

For scale: the icon set is about 10.3 KB; one F11 snapshot is 207,360 B of
heap, held only while a slide runs. The transition's 4,320 B heap shadow
buffer is removed (6.4). Nothing depth-related is allocated at any time.

### 8.2 Work per event (redraw areas)

| Event | Area redrawn | Depth work in it |
|---|---|---|
| Idle, any screen, theme, orientation, drawer open or closed | none | none |
| Progress head moves 1 px (portrait: every chapter / 208; landscape: / 200) | old + new head: 2 x (8 x 8) | the l1 fill and highlight under the dot |
| Drawer open, time label tick (1/s) | the fixed-width `0:32 left` label, 64 x 18 | the flat sheet body under it |
| Press / hold-over end / drag cancel | control rect + shadow extent (drawer row 8,584 px, segment 4,056 px) | one well or one raised body |
| Segment selection change | two segments + extents | two bodies |
| Drawer settles open / closed | drawer rect + its edge shadow, and the dimmed page strip (portrait 240 x 432 once) | 7 draw calls + dim tones |
| Header rises / flattens (list leaves / regains the top) | `0..W x 0..46` once | fill + one strip |
| Band show / hide | band + shadow, portrait `0..240 x 343..432` (21,360 px) | one L4 body + 9-slice |
| Viewer pill show / hide | pill + shadow, about 150 x 62 | one L4 body + 9-slice |
| F11 / F11b frame | unchanged | profile lookup per shadow line, now from .rodata |
| F12 scroll frame | unchanged | cards, covers and the figure row carry their shadows inside the shifted content; no stationary depth over the viewport |
| Theme switch | as today (one tree walk, one full redraw) | asset and dim-tone pointers swap with the theme |

Nothing here happens without a user action, a state change or a tick that
already happens today. Audio refill (`app/ra_audio*.c`, `app/ra_refill.c`) is not
touched.

### 8.3 Forbidden on the device

LVGL style shadows, `bg_grad`, LVGL dithering, `lv_anim` for any depth effect,
layer or object opacity on a depth object, transforms on depth assets, a
periodic timer for depth, computing any asset at run time (including
`build_shadow`), keeping a snapshot alive to show a dim at rest.

---

## 9. Screens

Rects are authoritative; mockups approximate them. Levels in the right
margin. Geometry not restated here is landscape-spec Rev 3 / Rev 4.

### 9.1 Portrait reader

```
 0                          240
 +--------------------------+ 0     L0 page 0..240 x 0..420, paper
 |                          | 12      clip band 12..412: 20 whole Vibes rows (pitch 20),
 |  Every evening, just     |           or Inter pitch 24: 16 rows at 20..404
 |  as the sun slipped      |         text x 20..220; tint 16..224; bar 8..12 (flat)
 |#[She carried a small   ] |
 |#[brass lantern         ] |
 | .----------------------. |       L2 figure row: 3 grid rows, card 16..224 x
 | | [f] Figure 1 . Light >| |         row+8..row+52, r6, line border, l2_hi row,
 | '----------------------'~|         shadow_l2_r6 (+3 / +2 / +5 / +6)
 |  Its warm golden beam    |
 |  the quiet harbor and    | 412   last row ends 12 px above the bar
 |::::::::::::::::::::::::::| 418   L1 contact shadow 418..424 (6 px, up profile)
 |=========o----------------| 424   L1 state bar 0..240 x 424..432: l1 fill, l1_hi row y 424
 +--------------------------+ 432     track 16..224 x 427..429 (track), fill accent,
                                      head dot 6 px at (head, 428): accent playing,
                                      ink_soft paused, warn on error; browsing away:
                                      the 8 px now_reading glyph in accent at the head
                                    touch 0..240 x 412..432: tap or drag up = drawer;
                                      tap while browsing = glide back to the voice
```

Band (mockup `band`): L4 `12..228 x 352..412`, rows 17 to 19 exactly.

### 9.2 Portrait drawer (open)

```
 +--------------------------+ 0     page, dim tones (x0.749)
 |  Every evening, just     |         tap here closes
 |  as the sun slipped      |
 |::::::::::::::::::::::::::| 100   L3 up profile 100..110 + r12 corner tiles
 |.------------------------.| 110   L3 drawer 0..240 x 110..432, l3_hi row y 110,
 ||          ----          || 118     lit edge 110..174, flat l3_bot below
 || <- Library       (gear)|| 154     grabber 102..138 x 118..122 (line_strong L / ink_faint D)
 ||                        ||         Library 0..120 x 110..154: back 20 at 14..34 x 132..152,
 ||  Chapter 1 of 2        || 182       "Library" ui 16 accent from x 38, centred y 142
 ||  The Light on the      || 208     gear 176..240 x 110..154, icon 206..226 x 132..152 ink_soft
 ||  Point                 || 232     overline ui 13 ink_soft baseline 182
 ||  ========------------  || 250     title SemiBold 20, x 20..220, baselines 208 / 232,
 ||  41% of book  0:25 left|| 272       wraps to 2 lines, then "..." (never truncated to 1)
 ||  ----------------------|| 288     progress 20..220 x 250..252; labels ui 13 baseline 272
 ||  [=] Contents        > || 332     rows 44 tall: 288..332, 332..376, 376..420; rules
 ||  ----------------------||           20..220 at each row top; icon 20 at x 18, label
 ||  [b] Bookmarks     3 > || 376       ui 16 x 48 centred row+22; chevron 204..220
 ||  ----------------------||         Pause row: pause 20 accent, "Pause", time ink_soft
 ||  || Pause    0:32 left || 420       right-aligned at 220
 |'------------------------'| 432   bottom padding 420..432 (covers the state bar)
 +--------------------------+
```

Pressed (mockup `drawer-pressed`): Contents row well `4..236 x 292..328`, r8,
content 1 px down at 96%. Mid-drag (mockup `drawer-mid`, f = 0.5): drawer top
at y 271, page above dimmed x0.875, the up profile riding the edge.

### 9.3 Portrait Library

```
 +--------------------------+ 0     header 0..240 x 0..40: "Library" SemiBold 20 x 20,
 | Library          4 books |         baseline 27; "4 books" ui 13 ink_soft right at 220
 |~~~~~~~~ (scrolled) ~~~~~~| 40    40..46: L1 down profile when scrolled, else paper
 | .----------------------. | 46    viewport 46..432, rows pitch 96
 | || [LK]  The Lantern   | |       L2 current card 8..232 x row+2..row+94, r8, lit 24 px,
 | ||  ~    Keeper        | |         ribbon mark_bar 13..16 x row+14..row+82
 | ||       Ch 1 . Playing| |       cover 24..68 x row+16..row+78, shadow_l2_r2, baked rim
 | ||       ======------  | |       title SemiBold 16 x 80..216, baselines row+31 (+20),
 | '----------------------'~|         max 2 lines; status ui 13 (accent when current);
 |   [TA]  The Tide         |         author ui 13 ink_soft only if the title is 1 line;
 |    ~    Almanac          |         progress 80..216 x row+80..row+82
 |         New              |       other rows: flat paper, no rules
 |   ...                    | 432
 +--------------------------+
```

### 9.4 Portrait Contents

```
 +--------------------------+ 0     header: "Contents", "Ch 1 of 2"
 | Contents       Ch 1 of 2 |
 | .----------------------. | 46    chapter rows pitch 64
 | ||1 The Light on the P>| |       L2 current card 8..232 x row+2..row+62, ribbon 13..16;
 | ||  Now reading . 0:25 | |         number ui 15 ink_soft x 24, title ui 15 ink x 42
 | '----------------------'~|         baseline row+27; sub ui 13 baseline row+46 (accent
 |  2 A Storm on the Water >|         when current); chevron 206..222 x row+24..row+40
 |    0:19                  |
 |  FIGURES                 | 174   section header 36: overline ui 11 ink_soft baseline
 |  ----------------------  |         +24, rule 20..220 at +31 (flat, no band)
 |  Figure 1 . Ch 1       > | 210   item rows 56: line 1 ui 15 ink baseline +23,
 |  The lighthouse on the.. |         line 2 ui 13 ink_soft baseline +42
 |  BOOKMARKS               | 266
 |  Ch 1 . 0:12           > | 302
 |  Ch 2 . 0:31           > | 358
 +--------------------------+ 432
```

### 9.5 Portrait Settings (mockup: scrolled 20 px, header raised, Sans pressed)

```
 +--------------------------+ 0     header: "Settings", no count
 | Settings                 |       L1 while scrolled: l1 fill + down profile 40..46
 |~~~~~~~~~~~~~~~~~~~~~~~~~~| 46
 | [##Light##] [  Dark   ]  |       rows pitch 80 from y 50 (unscrolled): label ui 13
 | Font                     |         ink_soft x 20 baseline row+13; segments
 | [##Mono ##] [__Sans__]   |         16..224 x row+22..row+66, gap 6, ui 14 (13 for 3+)
 | Orientation              |       [  ] L2 raised: line_strong border, l2 gradient
 | [#Auto#][Portrait][Lands]|       [##] L-1 sunk accent_fill (selected)
 | Speed                    |       [__] L-1 press well (pressed, unselected)
 | [0.5x][###1x###][ 2x ]   |
 | Sleep timer              |
 | [#Off][ 15 ][ 30 ][60 m] |
 +--------------------------+ 432
```

### 9.6 Portrait figure viewer

```
 +--------------------------+ 0     L0 image, whole screen; fit box as built (240 x 340,
 |                          |         centred); pan, pinch, double tap; back = left-edge
 |      |      .-*-.        |         swipe at Fit
 |      |   .-'     '-.     |
 |      |.-'           '-.  |
 |      +----------------   |
 |       8pm   12am   4am   |
 |                          |
 |     .--------------.     | 380   L4 state pill r16, 32 tall, text + 32 wide, centred,
 |     |Figure 1 . Fit|~    | 412     line border; 2500 ms on open / zoom change / limit;
 |     '--------------'~    |         hidden at pan or pinch start; never a target
 +--------------------------+ 432
```

### 9.7 Landscape reader, band, drawer

```
 0                                                          384  408 432
 +-----------------------------------------------------------:---+--+ 0
 |                                                           :   |  | 20   clip 20..220:
 |   Every evening, just as the sun slipped                  :  :|| |      10 Vibes rows
 |   behind the hills, Mara climbed the                      :  :|| |      (Inter: 8 rows
 | #[She carried a small brass lantern carefully in her    ] :  :|o |      at 24..216)
 | #[right hand.                                           ] :  :|| |   text x 24..384,
 |   At the top of the tower, she trimmed                    :  :|| |   tint 20..388, bar 12..16
 |   across the quiet harbor and the                         :  :|| | 220
 +-----------------------------------------------------------:---+--+ 240
   L1 rail 408..432: l1 fill, l1_hi column x 408, left profile 402..408
   track 419..421 x 20..220 (track), fill accent top-down, head dot 6 px at (420, head)
   touch 400..432 x 0..240: tap or drag left = drawer; tap while browsing = back to the voice
   band: L4 24..384 x 160..220 (rows 7 to 9 exactly)
```

```
 0                 141 152                                    432
 +------------------::.------------------------------------------+ 0
 | page, dim tones  ::| <- Library                       (gear)  |   L3 drawer 152..432 x 0..240
 |                  ::|                                          | 44  r12 TL, BL; l3_hi column x 152
 |   Every evening, ::|  Chapter 1 of 2                          | 60  header 0..44: Library 152..292
 |   behind the hil ::|  The Light on the Point                  | 84    (back 20 at 172..192 x 12..32,
 | #[She carried a  ::|                                          |108    label x 198), gear 372..432
 |   At the top of  ::|  ===========------------------------     |122    (icon 392..412)
 |                  ::|  41% of book                 0:25 left   |142  overline baseline 60; title
 |                  ::|  ------------------------------------    |152    SemiBold 20 x 176..412,
 |                  ::|  [=] Contents     |  [b] Bookmarks       |      baselines 84 / 108 (2 lines)
 |                  ::|  ------------------------------------    |196  progress 176..412 x 122..124
 |                  ::|  || Pause                   0:32 left    |     rows: halves 152..292 / 292..432
 +------------------::'------------------------------------------+240    x 152..196 (rule x 292,
   L3 left profile 141..152; page 0..152 dimmed x0.749; tap closes        y 162..188); Pause 152..432
                                                                          x 196..240; time right at 412
```

Pressed (mockup `drawer-pressed`): Pause row well `158..426 x 200..236`, r8.

### 9.8 Landscape Library, Contents, Settings, figure viewer

- **Library**: header 0..432 x 0..40 (x 24); two-column card grid, columns
  `16..208` and `224..416`, rows pitch 96 from y 46. Current card L2 r8 over the
  cell `x..x+192 x row+2..row+92`, ribbon inside its left edge; cover
  `x+16..x+60 x row+16..row+78`; title SemiBold 15 at x+72 (116 wide, 2 lines);
  status ui 13; progress `x+72..x+180 x row+78..row+80`. Other cells flat.
- **Contents**: header; chapter rows pitch 56, current card `16..416 x
  row+2..row+54`; number x 32, title x 50 baseline row+24, sub baseline
  row+42; chevron 388..404; section headers 32 tall, rule `24..408`.
- **Settings**: header; rows pitch 52 from y 46: label ui 15 ink at x 24
  centred row+26, segments `168..408 x row+4..row+48`, gap 6, 44 tall (one
  segment asset for both orientations).
- **Figure viewer**: image on the whole screen; pill `200..232`, centred.

```
 +-----------------------------------------------------------------+
 | Settings                                                        |  header (flat at top)
 |                                                                 |
 | Theme              [####Light####] [     Dark     ]             |  L2 / L-1 as portrait
 | Font               [####Mono ####] [____ Sans ____]             |
 | Orientation        [##Auto##][ Portrait ][Landscape]            |
 | Speed              [ 0.5x ][#### 1x ####][  2x  ]               |
 +-----------------------------------------------------------------+
```

---

## 10. Building it

- `tools/make_depth_assets.py` (to write when this is built; it imports the
  maths from `tools/depth_mockups.py`, committed with this doc) writes
  `ui/depth/ra_depth.c` (const `lv_image_dsc_t`: A8, RGB565, RGB565A8 with the
  alpha plane after the RGB plane as LVGL expects, XRGB8888 for grain),
  `ui/depth/ra_depth.h`, the dim-tone tables and `ui/depth/sheet.png`, like
  `tools/make_icons.py`. `--check` regenerates in memory and fails on drift, on a
  banding limit (7.3), on a contrast threshold (3.2) or on Light != Dark x
  0.45 by more than 1 LSB. Outputs are committed; the device build needs no
  Python.
- `tools/cover_prep.py` bakes the cover rim and top highlight (4).
- `ui/depth/ra_depth.h`:

```c
enum { RA_DEPTH_DOWN, RA_DEPTH_RIGHT, RA_DEPTH_UP, RA_DEPTH_LEFT };
const uint8_t *ra_depth_profile(int facing, int theme, int *len);          /* L3 edge, A8 */
void ra_depth_ledge(lv_layer_t *l, const lv_area_t *a, int facing);        /* L1 bar/rail/header */
void ra_depth_shadow(lv_layer_t *l, const lv_area_t *body, int kind);      /* 9-slice */
void ra_depth_body(lv_layer_t *l, const lv_area_t *body, int kind, int state); /* segment, figure row, card, band, pill */
void ra_depth_sheet(lv_layer_t *l, const lv_area_t *a, int orient);        /* drawer */
void ra_depth_well(lv_layer_t *l, const lv_area_t *a, int radius);         /* press */
lv_color_t ra_depth_dim(lv_color_t role);                                  /* dim tone lookup */
```

- Callers: `ui/ra_widgets.c` (segments, wells), `ui/ra_ui.c` (state bar, rail,
  figure row, drawer, band, pill, dim tones), `ui/ra_library.c` (covers,
  current card), `ui/ra_setpanel.c` (segments, header). `ui/ra_transition.c`
  takes only `ra_depth_profile` and the dim value (codex's file; 6.4).
- Theme: helpers pick the set from `ra_theme_get()`; a theme change is the
  invalidation that already happens.

---

## 11. Tests and gates

1. **Assets**: `make_depth_assets.py --check` (sizes, bytes, banding,
   contrast, Light = Dark x 0.45).
2. **Contrast**: the selftest contrast table grows by 3.2's pairs on every
   depth fill and the well, both gradient ends.
3. **Idle**: zero invalidations per idle poll on every screen, drawer open
   and closed, band and pill shown, both themes, both orientations.
4. **Redraw areas**: a mock counter asserts 8.2 (a press invalidates the
   control plus its ext draw size and nothing else; a scroll never
   invalidates the header after its first frame).
5. **Whole lines**: at rest the reader's top row starts at >= 12 px and its
   last row ends <= 412 (portrait) / 220 (landscape); no glyph pixel of the
   book lies outside the clip band.
6. **No forbidden styles**: a selftest walk fails on any object with
   `shadow_width`, `bg_grad_dir` or `opa < 255`.
7. **Goldens**: `9x_depth_<screen>_<state>_<theme>_<orient>.png` for every
   screen in section 9: rest, pressed, selected, band, pill, drawer mid-drag
   and open, header flat and raised.
8. **NanoEmu gate** (`trochia run --`, one QEMU, `nice -n 10`):
   `tools/transition_check.py` on the F11, F11b and drawer runs and the F12
   scroll runs, before and after: LCD fps >= 55, minimum lead >= 400 ms, 0
   underruns, blit mean within 0.3 ms of the run before depth. Then the human
   looks at the device.

---

## 12. Overrides, review, open questions

Overrides (each to be copied into the named doc when this is built):

1. polish-spec rule 1 and 18 ("no gradients"): gradients are allowed only as
   pre-rendered, dithered lit-edge strips (at most 64 px) on depth surfaces.
2. polish-spec 3 / landscape-spec 2.4 (drawer and band are `surface`): the
   drawer is L3 and the band L4 with the tones of 3.2.
3. **Rev 4 applied to the panels**: no back arrow and no gear in the Library,
   Contents and Settings headers (back = left-edge swipe; Settings = pull
   down). Rev 3's header text lists a back arrow; this follows the later and
   stricter Rev 4 and the human's "no controls a swipe or a key covers".
   Confirm.
4. Rev 3 rail ("dot at the optical centre"): the play-state dot rides the
   progress line as its head, in both orientations, so the bar shows one
   thing, not two.
5. landscape-spec 2.6 press fill (`accent_fill`, content `on_accent`): a press is a
   sunk well in its own tones (5); accent stays for selection only. Drawer
   rows use the inset well (4 px) rather than polish-spec 14's edge-to-edge
   row fill.
6. landscape-spec 2.6 ("segments radius 8"): segments keep radius 6 (polish-spec
   6) so sunk and raised bodies match.
7. landscape-spec 2.8: the band covers exactly the last three grid rows (60
   tall) in both orientations; a scroll start dismisses it.
8. Figure viewer (expectation-spec, bottom bar; landscape-spec 8): zoom
   buttons and the bar go under Rev 4 (pinch and double tap cover zoom); an
   L4 state pill shows the zoom.
9. `ra_transition.c`: facing profiles from .rodata and `RA_TR_DIM_MAX_OPA` 64 (6.4).
10. The drawer's resting dim is a dim-tone palette, not a layer (6.1).

Review bus #6129 (claude), item by item:

| # | Asked | Done |
|---|---|---|
| 1 | stronger level separation: ledge shadow 6-8 px at 10-14%, 1 px highlight; drawer shadow ~12 px ~18%; dim ~25% | L1 contact shadow 6 px, 16 to 24% (L); l1_hi line; drawer leading edge 10 to 11 px, 23 to 26% (L); dim 25% |
| 2 | no clipped last line in landscape; >= 12 px margins | rule 7; clip 20..220 (landscape), 12..412 (portrait); gate 11.5 |
| 3 | drawer title wraps to 2 lines | 2 lines reserved in both orientations, then "..." |
| 4 | pressed = sink, not an accent flood | section 5 |
| 5 | covers with edge + shadow; active row a raised card or accent bar | baked rim + shadow_l2_r2; current item = L2 card with a 3 px accent ribbon |
| 6 | error band good | kept, now grid-aligned |
| 7 | segment shadow unified with the rule above | segments use the same L2 shadow as every raised body; one light |

Open questions for the human:

- **Panel headers without Back** (override 3). If a visible way back is
  wanted, the header title can become the back target without adding a glyph.
- **Grain** (3.5): specified, off until the palette advisory and the NanoEmu
  gate pass; worth it only if visible on the device.
- **Dark dim**: 25% barely moves Dark paper (1.07:1); the text and shadow carry
  it. A Dark-only 35% (`DIM_MAX_OPA` 89) is the fallback if it reads weak on
  the device.
