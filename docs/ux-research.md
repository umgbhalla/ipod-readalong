# ReadAlong UX research and plan

Status: research synthesis, 2026-12-21. Nothing here has run on a device or in
QEMU. Facts marked (measured) come from pixel scans of stock screenshots and the
firmware dump; (static) means firmware strings or tables only; (assumed) means
memory or an estimate that a device test must confirm (section 4).

Base design: the "Stock Nano" proposal, which the three judges ranked first
(usability 8/7/8, native feel 9/8/8.5, audio safety 9/8/8). It is grafted with:
the safety-first release order, the gutter sentence bar, "Follow ‹ p 3",
honest disabled states and long-press marquee from "Quiet Page"; and the cost
budget, "no lv_anim while playing" rule and seek-on-release scan from
"Left-Edge State Rail". Two Stock Nano choices were overruled by all three
judges: the separate 27 px status bar (now one 44 px top bar) and swipe right =
Library (dropped, because Library stops audio).

Inputs: docs/expectation-spec.md, docs/goals.md, docs/research/U2.md, U12.md,
G4.md, F3.md, ui/ra_ui.c, ui/ra_library.c, app/readalong.c, the NanoEmu stock
captures under /Users/zeus/hub/NanoEmu, and the Apple engineering drawing.

---

## 1. What we learned

### 1.1 Native nano 7 conventions (RetailOS 1.1.2, 39A10023)

| Element | Stock measurement | Source |
|---|---|---|
| Top bar | 27 px (y0-26), never hidden. Light gradient RGB 240→183 plus a 1 px rule (82,83,84) at y26 in lists; black with centred clock in Home and Now Playing. Title Helvetica Bold, cap height about 12 px. Battery at x209-234. | A2-Settings.png, A2-Music.png (measured) |
| List rows | 58 px pitch: 57 px row + 1 px hairline #D8D8D8. Bold black title, cap height 14-15 px (about 20 px type), text starts x42 (x17 in grouped tables). Two-line row: bold title y42-54, grey subtitle y65-79. Grey chevron x200-234. | music-app-vnc.png, A2-Settings.png (measured) |
| Grouped tables | Blue-grey pinstripe 197,204,212; group border 157; 5 px inset, 10 px gap. | A2-Settings.png (measured) |
| Now Playing | Status bar 27 / metadata y27-85 (artist grey, title white bold, album grey) / art 240x240 at y87-326 / transport y328-395 with three equal cells, glyph centres x38, 120, 201 / slider y406-415. | session27/29 captures (measured) |
| Play state | A small glyph in the status bar (▶ at x192-201, y7-18) and on the transport button. Never words. | captures, art 229442082-085 (measured) |
| Volume feedback | Centred translucent 148x148 box at (46,142) with speaker and level bar. | A4-Music.png (measured); TVolumeOverlayUnveiler (static) |
| Play/Pause feedback | State change only. No overlay. | captures (measured) |
| Back gesture | Swipe right = back, taught by a first-run overlay "Swipe to the right to go back." | A2-Music.png, TSwipeHintOverlayCntlr (measured/static) |
| Long text | Marquee classes TAppleMarqueeView and TAppleTouchMarqueeView exist. Timing and whether list rows scroll are unknown. | firmware strings (static) |
| Audiobook model | Speed Faster/Normal/Slower, skip-back, chapter list, author rows; art for 1X/2X/½X, ↺30, chapter list, book placeholder. | strings and art ids 229443170-174 (static) |
| Home | 2x3 grid of about 62 px round icons, rows every 128 px, page dots y418-424. | A1-home.png (measured) |
| Type | Helvetica / Helvetica Bold, black on white or white on dark gradient. | extracted TTFs |

Physical keys sit on the LEFT edge. From the engineering drawing the button zone
spans display y≈3-226. Equal-thirds centres (assumed, not measured): Vol+ y≈40,
Play/Pause y≈115, Vol- y≈189.

ReadAlong today: Montserrat 14/16 on warm paper (COL_PAPER 0xF6F0E4), no status
bar, a 36 px top bar, play state as the words "Playing"/"Paused".

### 1.2 Hardware control feasibility

All physical-button gestures reach one dispatcher (stock global controller
vtable 0x087a8f24, slot 0x190 = 0x0823e521), the same hook point the
n7airpods resident uses (static). The OS classifies clicks and holds itself; the
app receives named gestures, not raw presses.

S = can sense the down/up level by polling (observe only, one-frame accuracy, may
race and read "not pressed"). A = gesture actions available. C = can be consumed.

| Control | S | A | C today | Policy |
|---|---|---|---|---|
| Side Play/Pause | yes (key 6) | up, delayedup, doubleclick, tripleclick, pressandhold, double/triple-click-and-hold | only "up" (HandlePlayPause) | Own the whole family while a book is open (R2) |
| 3.5 mm remote centre (mikey.center.*) | no | same family | no; hook must list it | Same map as side key, after device proof |
| Lightning EarPods centre | no | no (earpods.c drops it) | no | Out of scope |
| BT/AVRCP (audio.*, HandleRemote*) | no | play, next, prev, ff/rew | no; hook must list each family | Optional, last |
| Volume +/- (side, remote) | yes (GPIO PDAT5 bits 0/1) | Down/Up pairs | never | Stock. No ReadAlong volume UI |
| Home | yes (key 1) | up, double, triple | never | Stock |
| Sleep/Wake | yes (key 9) | down, up, hold, double, triple | never | Stock; frames stall while dark |

Limits of today's plumbing:
- The mailbox (sdk/hb_shared.h:50-61) has one action field ("1 = toggle") and a
  seq counter. app/ra_keys.h drops anything other than 1. Two gestures between
  frames overwrite each other. Richer gestures need mailbox v2: a small ring of
  {code, uptime_ms} with magic and version, and a clean fallback when the
  resident is old or has no hook.
- There is no Play/Pause "down" action (only a string). Volume has Down/Up.
- Unknown and decisive: whether "button.playpause.up" fires on every release
  (before doubleclick is recognized) or only for a true single press. If it fires
  every time, today's hook pauses and resumes during a double-press.
- Biggest existing risk: double, triple and hold presses in the Reader still go
  to stock and may skip or start the Music player or push Now Playing.

Latency: the hook runs inside the stock UI-task dispatcher (near zero); the app
acts on the next frame. Single "up" should feel instant. Double/triple/hold land
after the OS window, assumed 300-500 ms (not measured).

### 1.3 Audiobook and read-along patterns

| Pattern | Common practice | ReadAlong fit |
|---|---|---|
| Remote click grammar | 1 = play/pause, 2 = next, 3 = previous, 2/3 + hold = ff/rew (Apple remote, from memory) | Map to sentences |
| Previous rule | iPod: more than ~2 s into a track restarts it, otherwise previous | Apply per sentence |
| Skip back | Apple Books 15 s, Audible 30 s (memory, unchecked) | Sentence-granular is better here; RA_UI_BTN_REWIND15 exists but is hidden |
| Return to narration | Kindle/Storyteller/Apple Books show a persistent "return to position" chip | Follow with direction and page |
| Highlight | Strong tint or underline | Current tint is 1.21:1 against paper (invisible) |
| Speed, sleep timer | Core in Audible, Libby, Overcast | Not in spec; speed needs DSP budget (G2/G8) |
| Side-key feedback | iOS 13+ volume pill beside the keys; Watch crown feedback at the crown | Basis for the left-edge echo; not a stock nano idiom |

---

## 2. Current ReadAlong friction (ranked)

| # | Friction | Evidence |
|---|---|---|
| 1 | No feedback at the moment of a tap. Sentences have no PRESSED style; Play waits for the audio snapshot before anything changes. | ra_ui.c rebuild_page, ra_ui_on_play_pause |
| 2 | Physical Play/Pause flips a word at the bottom (far from the key) and nothing else. Double/triple/hold leak to stock Music. | app/readalong.c:1113-1118, U12 |
| 3 | "Where am I" is weak: no book or chapter title, "0:47 left" without scope, progress_bar is NULL. | build_header, build_progress |
| 4 | Follow state invisible. Prev/Next/swipe drop follow silently; audio-only gaps clear the highlight and look stalled. | ra_ui_refresh, ra_ui_browse |
| 5 | Top-bar targets 36 px (below 44); one tap on "‹ Library" stops audio. | build_chrome |
| 6 | Play target reads as a grey status word ("Paused" in ink_soft looks disabled). | ra_ui_refresh |
| 7 | Notices are small, 2 s, and replace time-left; "Wrong audio" gives no fix. | meta_label 116x18, notice_timer 2000 |
| 8 | Truncation with no way to read the rest (DOTS in Contents, Library). | ra_ui.c:511, ra_library.c:901-908 |
| 9 | Contrast: highlight 1.21:1, secondary text 3.37:1, dimmed arrows 1.71:1. | computed from palette |
| 10 | Contents: no numbers, durations or progress; back chevron swaps sides; silent 32-chapter cap; no loading state. | build_drawer, RA_UI_MAX_CHAPTER_BUTTONS |
| 11 | "Ch N of M" does not look tappable. | ra_ui_refresh |
| 12 | Hidden swipe paging (ra_ui.c:1232-1241) conflicts with the spec ("nothing needs a swipe") and with stock swipe-right = back; chrome_tick auto-hide leftovers. | gesture_event_cb, btn_event_cb |
| 13 | End of book looks like end of chapter. | chapter-end.png |
| 14 | Library: hero has no pressed state; long_press_book is defined but never wired; theme toggle displaces the book count. | ra_library.c:694-714, 1104-1134 |
| 15 | Wrong-audio / no-audio leaves Play looking live. | ra_ui_on_play_pause |
| 16 | Mock evidence 00-21 shows an older layout; any review from it judges the wrong design. | evidence/mock |

---

## 3. Recommended design

Rules that bind everything below:
- Borrow before inventing. The only non-stock element is the left-edge key
  echo, and it ships behind RA_KEYTAB until a user test shows it helps.
- Two-step feedback: change the control at once (PRESSED or pending), commit
  when the backend or OS confirms, revert after 1500 ms with a notice.
- The iPod never chokes: no looping animation, no fades, no lv_anim while
  st.playing, no marquee in the Reader while audio plays, fixed-size objects,
  zero invalidations per idle poll (S1).
- Keys keep stock meaning. Volume, Home, Sleep and single press-and-hold are
  never consumed. Play/Pause belongs to ReadAlong only while a book is open.
- Nothing is advertised (UI or docs) until the device trace proves it fires and
  is consumed.

### 3.1 Button map

Timings in the OS column are assumed until test D1 measures them.

| Input | Action (book open, Reader) | Feedback | Timing | Ships |
|---|---|---|---|---|
| Play/Pause single (button.playpause.up) | Play/pause, resume at the same word | Bottom button glyph flips at once at 60 % (pending), solid on snapshot; echo tile ❚❚/▶ 600 ms | Commit on "up" (~1 frame). If D1 shows "up" fires on every press of a double, commit on delayedup and cancel if doubleclick arrives | R1 (exists) |
| Play/Pause double | Next narrated sentence, Follow on; at chapter end, first cue of next chapter; at book end "The end", no seek | Echo »; meta cell "Next sentence" 1200 ms | OS window, ~300-500 ms (assumed) | R4 |
| Play/Pause triple | Back: >2.0 s into the sentence restarts it, else previous sentence; Follow on | Echo «; meta "Sentence start" / "Previous sentence" 1200 ms | ~2 windows, 0.6-1.2 s total (assumed) | R4 |
| Double/triple + hold | R2-R4: consume silently. R5: scan, highlight moves one sentence per 500 ms with no audio seek; seek once on release | Echo »» / «« held | OS hold threshold ~1 s (assumed); needs a release event | R2 / R5 |
| Press-and-hold (single) | Stock (likely VoiceOver) | None | | Never, unless D1 shows harm |
| Key 6 down level (polled) | Nothing (decoration) | Tab widens 4→8 px while held | per frame | R3 |
| Rapid gestures | Coalesce into one pending seek target per frame; never queue seeks | | | R4 |
| 3.5 mm remote centre | Same map as side key | Echo when the gesture lands (no down level) | | R5 after D3 |
| BT/AVRCP play/next/prev | Toggle / next sentence / back rule | Same echo | | R5, optional |
| Volume, Home, Sleep | Stock | None from ReadAlong | | Always |
| Lightning EarPods centre | None | | | Out of scope |
| Tap sentence | Seek and follow; unnarrated → "Not narrated" | PRESSED tint at once; highlight pending outline, then solid | | R1 |
| Swipe (any) | Nothing. Swipe paging removed. Swipe right = Library NOT added | | | R1 |
| Tap Reader title cell | One-shot marquee (paused only) | | | R2 |
| Long-press Library row 400 ms | One-shot marquee of that row (wire cbs.long_press_book) | | | R2 |

Multi-click on/off setting: if D1 forces commit on delayedup, add "Quick pause
(no double/triple)" so readers can choose instant pause.

### 3.2 Press-feedback design (the left edge)

Three layers, most stock-like first.

L1, stock state glyphs (always on, static).
- Bottom-left play target shows glyph + word in ink (≥4.5:1), using
  LV_SYMBOL_PLAY / LV_SYMBOL_PAUSE (already in Montserrat, no new font).
  Proposed text: "❚❚ Pause" / "▶ Play" (action, like stock buttons). The spec
  (line 33) names state words, so the owner must pick action or state before R1.
- Under wrong or missing audio: dimmed like disabled Prev/Next, reads "— No audio",
  and the paused tab is not shown.

L2, instant touch feedback. PRESSED fill on every target, including sentences,
the Library hero and rows, and Contents rows. Pending states as in 3.1.

L3, the left-edge key echo (behind RA_KEYTAB). Lives entirely in the 16 px text
gutter (RA_UI_TEXT_COL_X = 16), never over ink, never clickable, never reflows.

| State | Drawn | Size / place | Cost |
|---|---|---|---|
| Playing | nothing | | 0 |
| Paused, "waiting for your press" | static slate tab | 4x40 at x0-3, y95-135 (level with the key) | one redraw on state change, 0 idle |
| Key 6 held (polled) | tab widens | 8x40 | 2 redraws per press |
| Gesture resolved | tile with 12 px glyph ❚❚ ▶ » « »» «« | 16x56 at x0-15, y87-143 | show + hide, 2 redraws, 600 ms, no fade |
| Gesture claimed but unavailable | tile in ink_soft with "–", reason in meta cell | same | 2 redraws |
| Narrated sentence | 3 px accent bar beside it | x10-12, sentence height | same as today's highlight change |

The accent gutter bar (accent on paper 5.89:1) carries the WCAG 1.4.11 non-text
cue; the sentence tint cannot reach 3:1 against paper without hurting ink
contrast, so it stays secondary. Raise COL_INK_SOFT to ≥4.5:1 (about 0x6E6455,
verify) and dimmed arrows to ≥3:1.

Ruled out: a pulsing paused tab (non-stock motion, repeating invalidation), a
64x44 flag over text, "recognizing" dots (need raw per-press ups the dispatcher
does not deliver), our own volume HUD or ticks (stock owns volume; double
feedback risk), centred Play/Pause overlays (stock has none), the permanent rail
hairline, haptics and sounds.

Per-event budget: at most 2 rect invalidations of ≤16x56 px plus the action's own
redraw (highlight or page turn). Idle while playing: 0.

Other feedback fixes:
- Follow while browsing: bottom-right reads "Follow ‹ p 3" / "Follow › p 5";
  on the narrated page just "Follow".
- Audio-only gap: static LV_SYMBOL_AUDIO in the gutter at the last sentence and
  "Narration paused in text" in the meta cell, instead of a silent clear.
- Notices 2500 ms; error notices ("Wrong audio · re-pack book",
  "Could not load chapter") stay until the state is fixed.
- Time-left always scoped: "12:40 left·ch".
- End of book: meta "The end", play target dimmed "▶ Play", final text line
  "‹ Back to Library". No new screen.

### 3.3 Marquee rules

- Only overflowing labels: Reader title cell, Library row titles, the current
  Contents row. Everything else stays DOTS.
- Implementation: LONG_MODE_CLIP label in a fixed clipped box plus one lv_anim
  on x with repeat 0, deleted when done. LV_LABEL_LONG_MODE_SCROLL_CIRCULAR is
  banned (invalidates forever).
- Triggers: on screen entry, only the single most relevant label (last-read
  Library row, current Contents row); long-press a Library row 400 ms; tap the
  Reader title cell while paused.
- Timing (our choice; stock timing unmeasured, see D7): wait 1500 ms, scroll
  about 30-40 px/s in 2 px steps, hold 1000 ms at the end, snap back to DOTS,
  stop. Pass capped at 6 s.
- Guards: never in the Reader while playing; one marquee at a time; cancelled by
  any refill warning, stall signal or touch elsewhere; invalidated area is the
  label box only (≤160x20 px).
- Fallback: if RADRAW shows >2 ms per frame on device, drop to two-line wrap +
  "…".

### 3.4 Screens

Layout: top bar 44 + text 300 + page bar 44 + bottom bar 44 = 432. Chars are
about 8 px. Text column x16-223; gutter x0-15.

```
A. READER, PLAYING, FOLLOWING
+------------------------------+ y0
| ‹ Library    |  Ch 3/12 ≡    |  top 44: two 120x44 targets
+------------------------------+ y44
|  A system is a set of things |
|  interconnected in such a    |
| ▌[way that they produce     ]|  ▌ 3 px accent gutter bar + tint
| ▌[their own pattern of      ]|
| ▌[behavior over time.]       |
|  The system may be buffeted, |
|  constricted, triggered...   |  text 300 (about 11 lines, Montserrat 16)
+------------------------------+ y344
| ‹ Prev       3 / 9    Next › |  page 44: two 120x44, counter is plain text
+------------------------------+ y388
| ❚❚ Pause     | 12:40 left·ch |  bottom 44
+------------------------------+ y432
```

```
B. READER, PAUSED (key echo on: waiting for the key)
+------------------------------+
| ‹ Library    |  Ch 3/12 ≡    |
+------------------------------+
|  A system is a set of things |
|▐ interconnected in such a    |  ▐ 4x40 slate tab at y95-135,
|▐▌[way that they produce     ]|    level with the Play/Pause key
|▐▌[their own pattern of      ]|
|  ...                         |
+------------------------------+
| ‹ Prev       3 / 9    Next › |
+------------------------------+
| ▶ Play       | 12:40 left·ch |  ink, not grey
+------------------------------+
```

```
C. DOUBLE CLICK ON THE SIDE KEY (t = OS window + 1 frame, for 600 ms)
 key   +------------------------------+
 [+]   | ‹ Library    |  Ch 3/12 ≡    |
       +------------------------------+
       |  The system may be buffeted, |
 [❚▶]  |██ constricted, triggered, or |  16x56 tile at x0-15, y87-143: »
       |»» driven by outside forces.  |  (gutter only, no ink covered)
       |██                            |
       | ▌[A system's function is   ]|  highlight already on next sentence
 [-]   | ▌[not always obvious.]       |
       +------------------------------+
       | ‹ Prev       3 / 9    Next › |
       +------------------------------+
       | ❚❚ Pause     | Next sentence |  1200 ms, then "12:31 left·ch"
       +------------------------------+
 t0 key down -> tab widens (polled) ; ~t0+400 ms doubleclick -> tile » + seek
 Single: tile ❚❚/▶ and the bottom button flips, no words.
 Triple: tile «, "Sentence start" or "Previous sentence".
```

```
D. READER, BROWSING
+------------------------------+
| ‹ Library    |  Ch 3/12 ≡    |
+------------------------------+
|  A balancing feedback loop   |  no gutter bar: narration is elsewhere
|  opposes whatever direction  |
|  ...                         |
+------------------------------+
| ‹ Prev       5 / 9    Next › |
+------------------------------+
| ❚❚ Pause     |  Follow ‹ p 3 |  direction + page of the narration
+------------------------------+
```

```
E. LIBRARY (stock 58 px rows, one-shot marquee)
+------------------------------+ y0
| Library              3 books |  44
+------------------------------+
|[cv] Light on the Path: A Tr→ |  57 px row: 44x44 cover, bold title
|[44] Collins · Ch 4 · 61%     |  grey line ≥4.5:1: where you are
|------------------------------|  1 px #D8D8D8; last-read row marquees once
|[cv] The Art of Doing Scien…  |
|[44] Hamming · New            |
|------------------------------|
|[cv] Thinking in Systems      |
|[44] Meadows · Ch 3 · 2h10 left|
|------------------------------|
| Appearance            Light ›|  theme toggle as a settings-style row
+------------------------------+
 Tap = PRESSED fill, open. Long-press 400 ms = marquee that row, no open.
```

```
F. CONTENTS
+------------------------------+
| ‹ Back       |  Ch 3/12      |  back chevron on the left, like the Reader
+------------------------------+
| 2  The Basics                |
|    18:02 · ✓                 |
|------------------------------|
|▌3  A Brief Visit to the Sys→ |  current: accent bar + one-shot marquee
|    12:40 left · 22%          |
|------------------------------|
| 4  Why Systems Work So Well  |
|    Loading…                  |  after a tap, until CH_READY
+------------------------------+
 No 32-row cap (scrolling list).
```

Deferred, measured against this base: a stock-style 27 px status bar with the
play glyph (A/B in a later release if the 44 px top bar tests poorly for
"is it playing?"); Montserrat Bold for titles; Helvetica subsets only after
licensing and F1 heap/ROM review.

---

## 4. What needs device proof (next iPod session)

Run only with owner sign-off, after a full device backup, by a human operator.
D1-D3 use a pass-through logging build of the resident (logs every dispatcher
action name with uptime_ms, consumes nothing) with ReadAlong in front and a book
open. Log to the existing trace channel and pull with tools/trace_check.py.

| ID | Test | Steps | Records | Decides |
|---|---|---|---|---|
| D1 | Play/Pause gesture order and timing | 10 each: single, double, triple, press-and-hold 2 s, double+hold, triple+hold; then doubles at slow, normal, fast pace | Every action name + uptime_ms; gap from last press to doubleclick/delayedup; hold threshold | Commit on up vs delayedup; real window; whether a release ends a hold (scan feasible) |
| D2 | What leaks today | With the current up-only hook: 5 doubles, 5 triples, 5 holds in the Reader | Does Music skip/start, does Now Playing appear, does ReadAlong toggle twice | Urgency of R2 |
| D3 | Remotes reach the hook | 3.5 mm remote centre single/double/triple; BT play/next/prev if a headset is at hand; Lightning EarPods centre | Which actions arrive, if any | R5 scope |
| D4 | Key 6 poll | Log hb_button_pressed(PLAY_PAUSE) per frame alongside D1 | Down on press or after debounce; missed short presses out of 20 | Keep or drop the "held" echo state |
| D5 | Stock volume overlay over a NanoApp | Press Vol+/- in the Reader; photograph | Overlay drawn or not | Confirms "no ReadAlong volume UI" |
| D6 | Swipe right inside a NanoApp | Swipe right on text and in the gutter | Host closes app / LVGL gets it / nothing | Safety of removing or keeping any swipe |
| D7 | Stock marquee | Video Now Playing and a Music list with a long title | Start delay, px/s, loop or one-shot, list rows scroll? | Marquee constants |
| D8 | Key positions | Photo of the left edge beside the screen with a full-screen ruler image | Pixel y of each key centre | Tab and tile y (equal-thirds 40/115/189 is assumed) |
| D9 | Press-to-snapshot latency | Tap Play 10x and press the key 10x; log tap time and st.playing flip | ms distribution | How visible the pending state must be |
| D10 | Stock hold behaviour | Single press-and-hold in the Reader and in Music | What stock does (VoiceOver?) | Keep hold as stock |

---

## 5. Iterative UX plan

Every release passes the standing gates: S1 mock counter shows zero
invalidations per idle poll; S5 host stall test passes (add a key-mashing case
from R3); RAPERF/RADRAW/RAFLUSH no worse than the previous release; code review
rule "no lv_anim while st.playing". Emulator checks go through tools/gate, run
only when told, via trochia (one emulator machine-wide).

| Release | Contents | Measurable check |
|---|---|---|
| R0 Measure (no UI) | D1-D10. Regenerate mock evidence 00-21 for the current layout. | Trace file with action/uptime table committed to docs/research; goldens 00-21 regenerated and dated |
| R1 Calm, honest Reader (app only) | Glyph+word play target with pending state and 1500 ms revert; PRESSED on sentences, hero, rows; contrast (ink_soft ≥4.5:1, dimmed ≥3:1); 3 px gutter sentence bar; top bar 44 px with "Ch 3/12 ≡"; "Follow ‹ p N"; "left·ch"; "— No audio" disabled state; persistent error notices; remove swipe paging and chrome_tick. Needs spec edits (44 px bar, play target wording). | Mock goldens: reader-playing, reader-paused, reader-browsing, reader-no-audio, pressed-sentence (light and dark). Unit check of contrast ratios from the palette. S1 = 0. NanoEmu scenario: open book, tap play, tap sentence, browse, follow; trace shows snapshot confirm within 1500 ms |
| R2 Stop the leak + native lists (resident + app) | Resident consumes the whole HandlePlayPause* family as silent no-ops while a book is open; mailbox v2 ring {code, uptime_ms} with magic/version; old resident falls back to today. Library and Contents on 58 px rows with grey second line; theme toggle row; 32-chapter cap removed; "Loading…" on chapter pick; one-shot marquee; long_press_book wired; "The end" state. | Device: repeat D2, zero Music skips or Now Playing pushes in 15 multi-presses. Host test: mailbox v1/v2/no-hook fallbacks. Goldens: library, library-marquee-mid, contents-current, contents-loading, contents-40-chapters. NanoEmu: RADRAW during a Library marquee shows no underrun |
| R3 Left-edge echo, single press (app only, RA_KEYTAB) | Static paused tab; polled key-down widening (if D4 passes); 600 ms tile for single press; unavailable tile. | Goldens: tab-paused, tile-pause, tile-play. RADRAW per key event ≤2 rects of ≤16x56. S5 with key-mashing. User test (5+ nano users, tab on vs off): "pause without looking", "is it paused from 1 m", "did your press register?" Ship default-on only if confidence improves and idle cost is 0 |
| R4 Narration by thumb (app on R2 mailbox) | Double = next sentence, triple = back rule (2.0 s); echo » «; 1200 ms meta words; gesture coalescing; commit mode from D1; "Quick pause" setting if delayedup is required. | Host test: 2.0 s rule and chapter-boundary cases; coalescing (3 gestures in one frame → 1 seek). Device: 20 gestures x 5 users ≥95 % intended action, zero stock leaks. Time to visible echo ≤1 frame after gesture arrival |
| R5 Remotes and scan (each behind its own flag, after D3/D1) | 3.5 mm remote centre map; double/triple+hold scan moving the highlight silently, one seek on release; optional AVRCP. | Device: remote gestures produce the same trace codes as the side key; scan produces exactly 1 seek per hold in the trace; S5 passes during scan |
| R6 Audiobook extras (separate experiments) | Visible ↺ back-a-sentence control only if R4 tests show hardware back is not found; sleep timer "End of chapter"; speed 1X/½X/2X only after the G2/G8 time-stretch budget is proven; optional 27 px status bar A/B. | Each: its own golden set, S1/S5 gates, and a 5-user task test; speed additionally needs a CPU-load trace within G8 |

Owner decisions needed before R1: play target wording (action "▶ Play" vs
state "▶ Paused"), 44 px top bar (spec change), removal of swipe paging. Before
R2: sign-off for the resident (n7airpods silver_resident.c) change.
