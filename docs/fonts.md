# Book fonts (F1, F8)

ReadAlong has two font families. **Vibes Mono** (F8, the default) and
**Inter** (F1), chosen in Settings → Font and kept in settings.cfg as
`font=inter` (no line = Vibes Mono). See "Vibes Mono (F8)" below. F1 made
three Inter 4.1 bitmap fonts with `tools/font_prep.py` (lv_font_conv 1.5.3,
4 bpp, kerning kept):

| Font | Source | Used for |
| --- | --- | --- |
| `ra_font_body16` | Inter Regular 16 px (line 20) | Reader sentences, pagination, Contents rows |
| `ra_font_ui14` | Inter Regular 14 px (line 18) + FontAwesome OK/LEFT/RIGHT | Bars, buttons, Library rows and covers |
| `ra_font_head20` | Inter SemiBold 20 px (line 24) | "Library" header, hero title, monograms |

The generated C files live in `ui/fonts/` and are committed, so a build needs
neither node nor the TTFs. Both the device (`app/build_nanoapp.sh` copies
them flat) and the mock (`mock/Makefile`) link them. They sit in .rodata:
no LVGL or OS heap, no file I/O, nothing in the 10 Hz poll.

## Glyph set

ASCII 0x20-0x7E, a fixed typography set (curly single/double quotes, low
quotes, hyphen/en/em dashes, ellipsis, primes, guillemets, bullet, middle dot,
degree, plus-minus, multiply, divide, minus, copyright, registered, trademark,
NBSP) and every codepoint found in the scanned packages (chapter text, book
and chapter titles). The current set is 128 codepoints; the three packaged
books use 15 non-ASCII ones (em dash 844, right quote 586, curly double quotes
380, ellipsis 105, en dash 70, multiply 23, degree 18, bullet 5, o-umlaut 4,
plus-minus 4, a-acute 3, left quote 1, e-acute 1, divide 1).
`ui/fonts/ra_fonts.json` records the set; a re-run keeps it even without the
private packages. `ra_font_covers(cp)` (generated `ui/fonts/ra_fonts.c`) lets
the Library and the mock keep covered characters and fold only the rest.

Regenerate after adding a book with new characters:

    python3 tools/font_prep.py --scan fixture/dist/the-lantern-keeper path/to/package ...

## Packer coverage report

`host/readalong_pack.py validate` and `pack`, and `tools/duet_pack.py`, count
the non-ASCII codepoints of a package and list the ones no font covers
(`glyphs.non_ascii` / `glyphs.uncovered` in the validate summary and in
alignment-report.json). Uncovered codepoints print a `warning:` line naming
each one; on the device they would draw as LVGL placeholder boxes. Tests:
`host/tests/test_glyphs.py`.

## Size

Device build (`readalong.reloc.elf` text, `.hbapp`), same tree before and
after F1:

| | text | .hbapp |
| --- | --- | --- |
| Before (Montserrat 14/16/20 built-ins) | 294,224 B | 305,776 B |
| After (Inter 14/16/20, Montserrat 16 stays as LV_FONT_DEFAULT) | 283,872 B | 295,480 B |

The app got about 10.3 KB smaller (this includes the RAFONT trace and the
`\uXXXX` decoding in the device JSON reader): Montserrat 14 and 20 carry their full
ASCII range plus about 60 FontAwesome symbols, while the Inter fonts carry
only the set above. Glyph bitmaps are 5,060 B (body16), 4,204 B (ui14) and
7,735 B (head20).

**Compression.** lv_font_conv's RLE would shrink the bitmaps to 4,091 /
3,528 / 5,918 B (about 3.5 KB in total), but the NanoApps liblvgl.a is
prebuilt with `LV_USE_FONT_COMPRESSED 0`. A compressed font would draw
garbage there, so the fonts are generated with `--no-compress --no-prefilter`.
font_prep.py reports both numbers on every run.

## Why no italic or bold body fonts

The fonts themselves would be cheap (about 7 KB each at 16 px for this set).
The data and the layout are not:

- **No style data in the packages.** chapters/chNN.txt is one plain sentence
  per line and its FNV text IDs hash those exact bytes. leaf-duet's book.json
  (the input of `tools/duet_pack.py`, which builds both real books) has plain
  paragraphs with no runs either. Emphasis would need a new EPUB pass that
  maps <em>/<i>/<strong>/<b> and CSS-class styles (Thinking in Systems uses
  ePub-I / SANS_Verlag_*Italic* classes on 495 spans) onto byte ranges of
  the packed sentences, plus a new sidecar file and its validation.
- **The reader is one lv_label per sentence.** LVGL labels take one font. A
  styled sentence would need an lv_spangroup, with its own pagination
  measurement (lv_spangroup_get_expand_height), highlight and tap handling,
  and checks that it measures exactly like the label path.

That is a packer plus reader feature of its own, so F1 ships the regular body
font and a SemiBold heading font; docs/goals.md scopes F1 that way and
moves emphasis to F5 (rich EPUB rendering).

## F5: synthetic styles, no new glyph data

F5 carries the styles in a sidecar (`chapters/chNN.rich`, see
package-format.md) and draws them from the fonts already shipped, so it adds
**0 bytes of glyph data** (an Inter-Italic plus a SemiBold body face would
have been about 14 KB per family, 28 KB for Inter and Vibes Mono).
`ui/ra_rich.c` wraps each body font in an `lv_font_t` with a
`get_glyph_dsc`/`get_glyph_bitmap` pair (6 static wrappers, one per body
font, no allocation):

- A styled character is stored in the row's composed label text as a private
  codepoint `0xF0000 + (style-1) * 0x3000 + cp` (styles 1..7: the i/b/c mixes,
  8 superscript, 9 subscript). Word-break characters (space , . ; : - _ ) ] })
  stay plain, so the label wraps exactly as LVGL wraps the plain text.
- The wrapper returns false for every plain codepoint, so LVGL's fallback (the
  base font itself) draws those unchanged.
- Transforms on the base glyph's A8 bitmap: **italic** shears 1:5 (top right),
  splitting each row's sub-pixel offset between two pixels; **bold** smears
  one pixel right (advance + 1); **small caps** draw the capital at 4/5 size;
  **sup/sub** draw at 5/8 size raised lh/3 or lowered lh/7.
- One lv_label per sentence remains. Only a styled row gets composed text (on
  bind, into the label's own buffer); pagination measures the same composed
  text with the row's font and width, so a styled sentence measures exactly
  like its label. Headings h1/h2 use `ra_font_head`.

Cost on the device build: about 3.5 KB of code (ra_rich.c + ra_rich_map.c),
17.9 KB of static map per loaded chapter view and two 4 KB compose buffers in
bss. Nothing is allocated at idle; a glyph is transformed only when LVGL
draws it.

## Vibes Mono (F8)

Source: github.com/petolofsson/vibes-mono at 4e3bb72 (2026-12-12),
`fonts/vibes-mono/VibesMono-Regular.ttf` and `VibesMono-Bold.ttf`, SIL Open
Font License 1.1 (`fonts/vibes-mono/OFL.txt`, shipped with the fonts, and
`AUTHORS.txt`). The font is monospaced: 9.1 px cells at 14 px, so the 176 px
text column holds 19 characters a line.

| Font | Source | Role | Falls back to |
| --- | --- | --- | --- |
| `ra_font_vibes14` | Vibes Mono Regular 14 px (line 17) | body: reader sentences, Contents rows, panel titles | `ra_font_ui14` |
| `ra_font_vibes_ui14` | same glyph data, its own `lv_font_t` | ui: bars, buttons, Library rows | `ra_font_ui14` |
| `ra_font_vibes20b` | Vibes Mono Bold 20 px (line 24) | head: Library header, hero title, monograms | `ra_font_head20` |

Each Vibes font carries only the glyphs Vibes Mono has (124 of the 129 in the
set). LVGL's font fallback chain (`lv_font_t.fallback`, patched in by
font_prep.py) draws the rest from the Inter font of the same role:
U+2010, U+2012, U+2015, U+2032, U+2033 and the FontAwesome LV_SYMBOLs
(▶ ❚❚ ‹ › ✓ and the gear). `ra_font_covers()` and `ra_fonts.json` "covered"
are unchanged: every codepoint in them draws in both families. The alias
`ra_font_vibes_ui14` exists so a family switch can tell a body label from
a UI label (both are Vibes 14, but Inter uses 16 for body and 14 for UI).

**Switching.** `ui/fonts/ra_font_family.c` holds the current family and three
role pointers (`ra_font_body`, `ra_font_ui`, `ra_font_head`); every widget
takes its font from them. The host reads settings.cfg before any widget
exists. A Settings tap calls `ra_ui_apply_fonts()` once: one walk of the
widget tree moves each local `text_font` to the same role in the new family.
Then the bound chapter is paginated again with the new metrics, and the
reader stays on the playhead page (or, while browsing, on the page of the
first sentence shown). The Library rebuilds its body on its next refresh. No
timer, no per-poll work: idle polls after a switch do 0 LVGL sets (selftest
step 23). The switch is one tap's work: on NanoEmu the loop that runs it takes
about 320 ms while narrating (repaginating the fixture chapter and rebuilding
the page), with no underrun (min lead 602 ms). A long chapter costs about as
much as opening it.

**Layout changes for a monospace font.**
- Settings: Theme and Font share the first line (two 46 x 44 segments
  each, 8 px apart), so six choices still fit 432 px.
- Top bar: "‹ Library" gets 4 px of left padding in an 86 px target and the
  Contents button is 94 px wide. If "Ch N · p/n" doesn't fit with a 10 px gap
  to Library, it falls back to "ChN·p/n", then "p/n". The text is measured only
  when it changes.
- Library rows: titles wrap at 15 columns, so short titles take two lines.
  Longer titles end with LVGL's dots after line two.

**Size.** Device build, same tree before and after F8:

| | text | .hbapp | ReadAlong.zip |
| --- | --- | --- | --- |
| Before (F7 tip 7b88914, Inter only) | 329,468 B | 342,960 B | 239,858 B |
| After (+ Vibes Mono 14 and Bold 20, family switch) | 347,684 B | 361,380 B | 250,819 B |

So F8 adds 18,420 B to the .hbapp (+5.4%) and 11.0 KB to the zip. Of that,
16,494 B is glyph bitmaps and descriptors. Glyph
bitmaps are 4,729 B (Vibes 14) and 9,765 B (Vibes Bold 20). RLE would make
them 3,925 / 7,215 B, but RLE is unusable here (see Compression above). The
alias costs one 40 B descriptor. Nothing is on the heap.

Regenerate the fonts the same way as for F1 (`python3 tools/font_prep.py`).
The Vibes TTFs must be in `fonts/vibes-mono/`.

## Evidence

- Mock selftest step 23 (F8): default family, monospace widths, the fallback
  resolves to Inter for U+2010/U+2032/LV_SYMBOLs, settings.cfg `font=` round
  trip, a live switch with no Vibes font left in the tree, same text on
  screen after repagination, 0 idle sets, and a relaunch with `font=inter`.
  Goldens: mock/evidence/59-69 and the sheet evidence/mock/f8-vibes-sheet.png.
- NanoEmu: evidence/emulator/F8 (Library, reader, Contents and Settings in
  light and dark, the RAFAM trace for the family and its live switch).
- Mock selftest step 19 (`make -C mock selftest`): all ASCII and book
  codepoints are in all three fonts, typography reaches the reader labels,
  Contents and the Library title unfolded, no page overflow, 0 LVGL sets
  per idle poll. Screenshots: evidence/mock/27-30.
- NanoEmu: evidence/emulator/F1 (typography package, RAFONT launch trace,
  reader pages, Contents, Library).
