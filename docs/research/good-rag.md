# Good Rag for ReadAlong book text

Source: Good Rag by Jean Chen (<https://goodrag.design>, npm `good-rag`
0.4.2, MIT licence). Read: `goodrag.js` (its "Auto Rag" core, the panel's
`even` solver and the `rough` score), `README.md` and the site's
`SKILL.md` (rules, sections 1 to 21; sections 15 to 18 are the per-tool
notes). What follows paraphrases them; no code was copied. The C port in
`core/readalong.c` (`ra_rag_breaks`) and the lab `tools/rag_lab.py` are
our own implementations of the ideas, with credit in their comments.

## 1. The algorithm

Good Rag sets ragged (flush-left, never justified) text so the right edge is
close to a rectangle. It never changes words. It moves line breaks first,
then, within limits, word spacing and tracking, and it judges the whole
paragraph at once rather than line by line.

**Rules that never bend** (SKILL.md 1, 3, 8): no widow (a paragraph whose
last line is one word); the last line holds at least two words and at least
a quarter of the measure, and reads best between a third and three quarters;
never start a line with a dash; never leave an article or a lone letter at a
line end when it can be helped.

**Break classes** (goodrag.js `breakPenalty`, SKILL.md 7). Breaking after a
word costs by what it splits:

| Class | Words after which a break splits a phrase |
|---|---|
| strong (almost never) | articles, possessives, demonstratives (a an the my your his her its our their this these those every each no), honorifics and abbreviations (Mr. Dr. St. Fig. p. pp.), a number before its unit ("12 pt"), any single letter or "&", and any break before a dash |
| prep | of to in on at by for with from into onto upon about over under than via per like |
| medium | and or but nor as if so, pronouns, forms of "be", not very more most such |
| name | two capitalised words inside a sentence |
| good | after . ! ? (best), after , ; : (good) |

Trailing punctuation lifts a word out of its class ("of," may end a line).

**Whole-paragraph solver** (the panel's `even`, levels "natural" and
"meticulous"). For each candidate edge from the full measure down to 10 %
inside it, a dynamic programme over line ends finds the cheapest set of
breaks; the cheapest edge wins, with a small charge for every percent the
edge moves in (1.5 per %^2). One line (words a..b) reaching for the edge:

- It may tighten (if longer than the edge) or loosen (if shorter, not on the
  last line) by a share u in [-1, 1] of its allowance: word spaces by up to
  +-10 % (natural) or +-20 % (meticulous) of a space, tracking by up to
  +-10 or +-20 /1000 em per character. A line that still does not fit is
  impossible (a single word may overhang at a fixed cost).
- Cost = spacing used (K.space x t^2, t the tracking in units of the limit)
  + the gap left to the edge, d = % of the measure: d^2, plus K.dent x
  (d - 4)^2 past 4 % (a dent shows) + the break class weight (strong 25, prep
  14 or 5, medium 4 or 1, name 10 or 4 for natural or meticulous).
- Last line: + 9000 for a single word when the paragraph has more than three
  words, + 60 when it is under a quarter of the measure. The older core
  solver (`RAG.solve`) uses 2,000,000 for the lone word ("effectively
  never"), 1500 for a runt, a cubic short-line cost, 250 for three lines
  stepping the same way (a wedge or staircase), and bonds of 200000 / 20000
  / 900 / 1500.
- Neighbouring lines: K.jump x (t_i - t_{i-1})^2, so spacing does not jump
  from line to line (rivers and uneven colour come from uneven gaps).

Levels: natural = dent 3, space 80, jump 60, words +-10 %, tracking +-10;
meticulous = dent 8, space 16, jump 20, words +-20 %, tracking +-20.
Word spacing moves less than tracking (gaps that vary are what show);
hyphenation, when on, is only used to close a real hole.

**Rag score** (`rough`, lower is better): over all lines but the last, with
hi / lo the longest and shortest set lengths in % of the measure:
(hi - lo) + rms(hi - L_i) + 0.12 x the largest tracking jump between
neighbours (in 1/1000 em) + 6 per strong split and 1.5 per prep split + 10
for a last line under a quarter + 20 for a one-word last line.

Orphans in Good Rag's sense (a paragraph's first line alone at a column foot,
SKILL.md 11) do not apply to a scrolling column.

## 2. What is different on the iPod

- **The unit is a sentence row.** The reader (F12) draws every sentence as
  its own label starting at the left margin, so a "paragraph" for Good Rag is
  one sentence row; its last line is the sentence's last line. Rows of one
  line have no rag.
- **Narrow measures.** Text runs 200 px in portrait (`RA_UI_SENT_TEXT_W`,
  x 20..220) and 276 px in landscape (`docs/ux/landscape-spec.md` 2.2).
  LVGL rounds every glyph advance (kerning included) to whole pixels
  (`lv_font_fmt_txt.c`), so Vibes Mono 14 (9.125 px in the font) sets at
  9 px: 22 columns portrait, 30 landscape (Inter 16: about 35 characters
  in landscape).
- **Breaks only at spaces.** Swapping a break space for '\n' keeps every byte
  offset, so word timings, the spoken-word underline, search hits and taps
  keep working. LVGL also breaks after - , . ; : inside a word; the solver
  does not use those (a row that needs one keeps LVGL's wrap).
- **Same line count as LVGL.** Asking for exactly LVGL's number of lines
  keeps every row height, so pagination, scroll anchoring and follow do not
  move. On the corpus this costs little: only 0.4 to 1.2 % of rows found no
  balanced layout with that count.
- **Tracking breaks the monospace grid.** Vibes Mono is chosen for its even
  columns; tracking (and to a lesser degree word spacing) misaligns them, so
  variant (d) is Inter-only. LVGL labels also have one letter and no word
  spacing per label, so (c) and (d) would need a custom label draw.

## 3. Lab (`tools/rag_lab.py`)

Pillow, the repo fonts at device sizes and LVGL's integer advances; book
text from `private/*/package-rc4` (never committed, `--out` must be outside
the repository). Variants: (a) greedy = LVGL first fit; (b) balanced breaks
only (Knuth-Plass minimum raggedness with Good Rag's natural costs, LVGL's
line count); (c) (b) + word spacing +-20 % (meticulous costs); (d) (c) +
tracking +-20/1000 em, Inter only. The lone-word cost is the core solver's
2,000,000 in every variant (Good Rag rule 1). Red marks: the gap of every
non-last line to the row's longest line, a circle after a strong or prep
split, an underline under a one-word last line.

    python3 tools/rag_lab.py --out /tmp/rag            # 12 paragraphs, two PNGs + table
    python3 tools/rag_lab.py --out /tmp/rag --all      # score every candidate paragraph

Twelve paragraphs (six per book, 3 to 6 sentences each), mean rag per
paragraph (Good Rag `rough` over its multi-line rows):

| layout | font | variant | mean rag | rows | lone last word | stub | bad-break pts |
|---|---|---|---|---|---|---|---|
| portrait 200 | Vibes | a greedy | 53.5 | 52 | 20 | 3 | 355.5 |
| | | b balanced | 38.6 | 52 | 0 | 1 | 255.0 |
| | | c +words | 34.8 | 52 | 0 | 1 | 258.0 |
| | Inter | a greedy | 44.4 | 52 | 16 | 3 | 309.0 |
| | | b balanced | 31.1 | 52 | 0 | 0 | 280.5 |
| | | c +words | 28.2 | 52 | 0 | 0 | 282.0 |
| | | d +track | 24.6 | 52 | 0 | 0 | 273.0 |
| landscape 276 | Vibes | a greedy | 33.6 | 52 | 17 | 9 | 196.5 |
| | | b balanced | 22.6 | 52 | 1 | 1 | 159.0 |
| | | c +words | 18.2 | 52 | 0 | 1 | 196.5 |
| | Inter | a greedy | 28.0 | 51 | 12 | 7 | 214.5 |
| | | b balanced | 19.9 | 51 | 1 | 2 | 165.0 |
| | | c +words | 16.5 | 51 | 1 | 3 | 169.5 |
| | | d +track | 11.7 | 51 | 0 | 2 | 159.0 |

Every candidate paragraph of both books (`--all`, about 3,400 multi-line
rows per layout and font):

| layout | font | a greedy | b balanced | c +words | d +track | lone last word a -> b |
|---|---|---|---|---|---|---|
| portrait | Vibes | 57.1 | 40.2 | 36.4 | | 1449 -> 80 |
| portrait | Inter | 47.3 | 32.0 | 29.1 | 25.0 | 1191 -> 25 |
| landscape | Vibes | 36.8 | 23.4 | 19.4 | | 1043 -> 17 |
| landscape | Inter | 30.3 | 18.2 | 15.6 | 12.1 | 857 -> 9 |

**Judgement at 240 px.** (b) is the clear win: it removes almost every
one-word last line (the most visible flaw of the greedy wrap at 22 columns:
"temperature." / "plants." / "levers." alone under a full row), cuts the rag
score by about a third, never touches spacing and keeps the Vibes grid. (c)
buys another ~10 % of score, but at 9 px per character a +-20 % space is
+-2 px, and in a monospace face that shows as columns that no longer line up
from row to row; it also needs a custom label draw. (d) has the smoothest
edge in Inter, but integer glyph positions turn +-0.3 px of tracking into
visibly denser and looser lines on a 202 ppi screen. Recommendation: ship
(b) for both fonts; keep (c)/(d) out.

## 4. Cost

Per row, `ra_rag_breaks` measures each word once (`lv_text_get_width`, the
same glyph walk LVGL's wrap does) and runs a DP over at most 11 edges, each
pruned to the band between the farthest first fit and the latest start that
still fits the rest (usually 1 to 3 words per line), stopping at the first
edge that no longer fits the line count. Integer only, no divide in the inner
loop (ARM9). It runs once per sentence at chapter layout, inside the
existing slices; nothing per frame: a bound row only copies its sentence and
swaps the break spaces (one `lv_label_set_text`).

Host (mock, `RA_RAG=0/1 make -C mock book-pages`), Thinking in Systems,
4 font x figure passes: layout 12.5 to 14.0 ms per pass without, 27.0 to
29.3 ms with balancing (about 2.1x; before the band pruning it was 3.7x). On the device G2 measured LVGL's own wrap at about 445 us per
sentence (`docs/research/G2.md`, five sentences 2227 us), so balancing adds
roughly 0.4 to 0.5 ms per multi-line sentence: about 0.3 s more sliced work
for a 700-sentence chapter. A slice charges the extra measuring as that many
lines again, so a slice keeps its length and a chapter takes about twice as
many slices.

Memory: `ra_chapter_t` and `ra_pagination_t` +8,452 B each (break lengths
as one byte per break, `RA_MAX_LINE_BREAKS` 6144, plus first index and
count per sentence); the app's load job keeps the pagination in a union with
36 KB of cue text, so it does not grow; with two chapter views and the UI's
layout scratch about +25 KB, plus 13.5 KB of solver scratch (.bss). A chapter
that overflows the pool keeps LVGL's wrap for the rest.

**Offline alternative.** The packer could compute the breaks per layout
width and font (four layouts today) and ship them: one byte per break
(line length), about one break per 20 to 30 bytes of text at 22 columns,
so about 3 to 5 KB per 100 KB chapter per layout, 12 to 20 KB for all four.
That saves the device work but ties the package to the exact LVGL metrics,
widths and fonts of one app build (any font, margin or rounding change makes
them stale), so the device solver is the better fit; offline breaks would
only pay if layout time ever becomes the bottleneck.

## 5. In the code

- `core/readalong.c`: `ra_rag_breaks(text, max_w, lines, width, ctx, out)`,
  break classes, costs as above (natural level, units of (0.1 %)^2), tests
  in `core/tests/test_engine.c` (`rag_breaks`).
- `ui/ra_ui.c`: `rag_plan` after a plain sentence's lines are counted in
  `ra_ui_paginate_step`; `bind_row` applies the stored breaks to a copy;
  `ra_ui_set_rag(0)` turns it off (next layout). Styled (F5), figure and
  image rows keep LVGL's wrap.
- `mock/test_book.c` checks every balanced row lays out to the same height
  as the plain text (`RA_RAG=0` compares); `mock/test_contents.c` and
  `mock/selftest.c` compare row text modulo the break swap.
