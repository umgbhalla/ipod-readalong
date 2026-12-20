# Book fonts (F1)

ReadAlong draws every screen with three Inter 4.1 bitmap fonts made by
`tools/font_prep.py` (lv_font_conv 1.5.3, 4 bpp, kerning kept):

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
moves emphasis to F5 (rich EPUB rendering). When emphasis is added, generate
`Inter-Italic` 16 / `Inter-SemiBold` 16 with the same glyph set (add them
to FONTS in font_prep.py) and render only styled sentences as span groups.

## Evidence

- Mock selftest step 19 (`make -C mock selftest`): all ASCII and book
  codepoints are in all three fonts, typography reaches the reader labels,
  Contents and the Library title unfolded, no page overflow, 0 LVGL sets
  per idle poll. Screenshots: evidence/mock/27-30.
- NanoEmu: evidence/emulator/F1 (typography package, RAFONT launch trace,
  reader pages, Contents, Library).
