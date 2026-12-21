# Classic (2012) theme (F6)

Third choice in Settings > Theme: Light / Dark / Classic. It evokes the 2012
era of iPod and iOS 6 apps with original artwork drawn from numbers in
`tools/make_classic_assets.py` (no Apple assets, no bitmaps copied from
anywhere): silver two-tone gloss bars, raised glossy buttons, a glossy blue
for selection and presses, embossed labels, cream pinstripes under Settings,
a yellow highlighter with an amber margin bar on cream paper.

## How it applies to every screen and orientation

Classic is a palette (`ui/ra_theme.c`, `RA_THEME_CLASSIC`) plus skin hooks
(`ui/ra_skin.c`). A hook is keyed by the palette **role of the fill LVGL is
about to draw**, not by a screen or a layout:

| Fill drawn | Classic draws over it (before border, children, text) |
|---|---|
| `surface`, square | silver two-tone gloss strip of the body's height (bars, strip, section headers, figure row) |
| `surface`, rounded | raised button gloss (segments) |
| `accent_fill` / `accent_down`, rounded | glossy blue / sunk blue (selected, pressed segment) |
| `accent_fill` / `accent_down`, square | top-lit blue (pressed rows, pressed bar buttons, accent strip states) |
| `line`, 1 px, inside a gloss bar | the fill turns to the bar's darker edge #A4AAB2 |
| `paper` of a panel marked `ra_skin_grouped()` | cream pinstripe tile (Settings) |
| `RA_SKIN_SUNK`, rounded (a Classic-only pressed fill) | sunk silver (a held Search key) |

Rev 4 depth bodies (docs/ux/depth-system.md) have no fill of their own, so
they are skinned one level lower: in Classic, `ra_theme_set()` gives
`ra_depth_set_skin()` the function `ra_skin_depth`, and `ra_depth_body` /
`ra_depth_ledge` let it draw first. Raised segments and the figure row
take the raised gloss with a 1 px #A4AAB2 rim, selected segments the glossy
blue (rim #1E4A8E), pressed-selected the sunk blue, a pressed unselected
segment or figure row the sunk silver (darker top, lit from below, rim
#8E959F), and the 8 px state bar ledge an 8 px silver bar (its contact
shadow stays the depth asset). A pressed row, card or bar button sinks into
a silver well (`RA_DK_WELL8/12`: shadow under the lip, then flat #D6DADF,
rim #9AA1AB). The L3 sheets (the drawer and the footnote sheet) take the
cream pinstripe ground with their r12 top corners, and the drawer's
Library / Settings row a 44 px silver bar with its darker edge
(`ra_skin_sheet_head`). Band, hint, pill and cards at rest keep the Light
depth assets; shadows are the Light shadows in every case.

Search (built on open, `ui/ra_search.c`) asks for the Classic roles itself:
a silver header bar with a white field, a cool grey tray, raised gloss keys
that sink to the sunk silver when held, embossed key letters; it calls
`ra_skin_tree` on its root when it opens and on its result rows when a
query builds them. Every lazily built panel (Search, the footnote sheet, the
bookmark remove prompt's rows) is hooked where it is built, and the
selftest checks `ra_skin_missing() == 0` with each one open.

Labels over a gloss body are embossed: a light line under dark text on
silver, a dark line over white text on blue. A role is read from the draw
task itself (`LV_EVENT_DRAW_TASK_ADDED`), so a row that is pressed, a segment
that is selected, or a layout that is rebuilt in another orientation picks
the right strip by itself. Builders call `ra_skin_tree(root)` once at their
end (a no-op outside Classic); `ra_theme_recolor_tree()` calls it after a
switch into Classic. `ra_skin_missing()` proves coverage in the selftest.

## Cost

- Assets: `RA_CLASSIC_ASSET_BYTES` (20,896 B) of const RGB565 strips, 8 px wide
  (pinstripe 119 x 16), ordered dither baked in. No heap, no runtime
  gradients, no `bg_grad`, no LVGL shadows (depth-system rule 2).
- Idle: nothing. A hook runs only when LVGL redraws its object for another
  reason. The selftest checks 0 invalidated areas over 1 s paused in Classic
  for every strip state, and no `lv_anim` while playing.
- Per redraw of a skinned body: one tiled blit of a const strip (or one
  extra glyph pass for an embossed label). The reader's scrolling column
  (paper, book text, highlight) has no texture: `ra_present_move` shifts
  its pixels untouched (depth-system rule 6).
- Light and Dark: every hook returns at once; hooks are attached only while
  Classic is current.

## Contrast (selftest th_palette_checks, every pair at its threshold)

Every polish-spec pair holds on the flat role colours and on the worst end
of each strip: accent 4.62 and ink_soft 4.57 on the darkest silver row
#CDD2D8; white 4.64 on the lightest selected-blue row #3D74C8; ink_soft 5.71,
ink_faint 3.91, line_strong 3.47 on the darker pinstripe #EEE7D7. Pressed strips: ink 10+ on the sunk segment's darkest row #C3C9D1,
ink_soft 5.05 and accent 5.13 on the well #D6DADF.

## Not in this pass

NanoEmu: `emulator-bootstrap/stage_demo.py --theme classic` (or
`RA_STAGE_THEME=classic` in the environment, which readalong.py passes
through) stages `state/settings.cfg` the way the app writes it. A Classic
run of the gate's opening + 51.5 s of narration on the fixture
(`trochia run -- env RA_STAGE_THEME=classic python3 readalong.py ...`)
traced RATHEME 2, min lead 641 ms, 0 underruns, 0 starves, EOF, clean WAV
(2147328 frames, no issues). The merge gate itself (readalong-gate) still
stages the default theme. Host soak in Classic: `RA_THEME=classic tools/gate
soak` (fixture lead 567 ms, Thinking in Systems lead 552 ms, 0 underruns).

Transitions: the skin queues its strips from LV_EVENT_DRAW_TASK_ADDED, which
LVGL does not dispatch at once; ra_transition's direct_ok runs what is
runnable before choosing the direct blit, so Classic slides and the figure
zoom take the same direct path as Light/Dark (selftest step 29 checks every
overlay draw in all three themes).

Landscape (F13) is not on main yet, so only portrait is shown; the hooks
are keyed by fill role, not layout.

Wood bookshelf Library, Now Playing-style listen screen, slide switches and
a page curl (docs/goals.md F6 wish list) are not built. Paper grain stays
behind depth-system 3.5's gate. Landscape layouts (F13) are not on main yet;
the hooks are layout-free and apply to them as built.
