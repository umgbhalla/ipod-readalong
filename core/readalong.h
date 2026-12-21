/*
 * readalong.h — portable ReadAlong chapter engine (no OS or UI dependencies).
 *
 * The engine never invents a playhead. The platform gives it an authoritative
 * media clock (audio file id, position in ms, playing flag) on every update.
 * It selects a cue by that clock, highlights only mapped text, and keeps page
 * following separate from manual browsing.
 */
#ifndef READALONG_H
#define READALONG_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RA_MAX_SENTENCES       768
#define RA_MAX_CUES           1536
/* ra_chapter_set_pages accepts one distinct start per sentence. The UI's
 * line-filled layout (F10) may hold more pages than sentence starts: a page
 * can begin inside a sentence that started on an earlier page. */
#define RA_MAX_PAGES           RA_MAX_SENTENCES
#define RA_MAX_CHAPTERS        128
#define RA_CHAPTER_ID_CAP       16
#define RA_TEXT_ID_CAP          24
#define RA_AUDIO_ID_CAP         16
#define RA_TITLE_CAP            96
#define RA_AUTHOR_CAP           96
#define RA_BOOK_ID_CAP          64
/* Word timings (package `.words`, docs/package-format.md): at most this many
 * timed words per chapter; cues past it share their time by word length. */
#define RA_MAX_WORDS        12288
#define RA_WORD_UNIT_MS        20
/* Column items one chapter layout keeps (paragraph flow): every line of
 * flowed book text plus every block row. The longest packaged chapter
 * (Thinking in Systems ch12, about 3,300 lines at 22 columns) fits. */
#define RA_MAX_LINES         4096

/* Column item flags (ra_chapter_t.line_flags). */
#define RA_LINE_FIRST   0x01u   /* first line of its block (top padding above it) */
#define RA_LINE_LAST    0x02u   /* last line of its block (bottom padding and gap below) */
#define RA_LINE_BLOCK   0x04u   /* a whole row of its own: a figure or an inline image */
#define RA_LINE_PARA    0x08u   /* the block opens a paragraph (paragraph spacing above) */

typedef enum {
    RA_CUE_TEXT = 1,        /* mapped to one chapter sentence */
    RA_CUE_UNMATCHED = 2,   /* narration with no matching text */
    RA_CUE_GAP = 3          /* explicit silence / non-narrated span */
} ra_cue_kind_t;

typedef struct {
    uint32_t start_ms;      /* inclusive, absolute media time in audio file */
    uint32_t end_ms;        /* exclusive */
    int16_t sentence;       /* sentence index, or -1 for unmatched/gap */
    uint8_t kind;           /* ra_cue_kind_t */
    uint8_t reserved;
} ra_cue_t;

typedef struct {
    char id[RA_CHAPTER_ID_CAP];
    char title[RA_TITLE_CAP];
    char audio_id[RA_AUDIO_ID_CAP];
    uint32_t audio_duration_ms;
    uint32_t start_ms;      /* chapter range in the audio file, inclusive */
    uint32_t end_ms;        /* exclusive */
    int sentence_count;
    int cue_count;
    int page_count;
    char text_id[RA_MAX_SENTENCES][RA_TEXT_ID_CAP];
    int16_t sentence_cue[RA_MAX_SENTENCES];   /* cue index or -1 */
    uint16_t sentence_page[RA_MAX_SENTENCES];  /* first display page or 0xffff */
    /* Pages fill by line (F10): a sentence that does not fit continues on the
     * next page. page_offset[p] is the byte offset inside the sentence page p
     * begins with (0: page p begins at the start of a sentence, the one whose
     * sentence_page is p). page_frac[p] is the same point as a fraction of
     * that sentence's bytes in 1/65536 (0 when page_offset[p] is 0); follow
     * turns to page p once that share of the sentence's narration is spoken. */
    uint32_t page_offset[RA_MAX_PAGES];
    uint16_t page_frac[RA_MAX_PAGES];
    /* F12 scrolling reader: the height of the box a sentence's text spans
     * in the continuous chapter column (px, from the top of its first line's
     * item to the bottom of its last, padding included), written by the UI
     * layout pass with the page map; 0 until a layout ran. Sentences that
     * share a line overlap. */
    uint32_t sentence_h[RA_MAX_SENTENCES];
    /* Paragraph flow: the column's items, top to bottom, written by the UI
     * layout pass. Sentences of one paragraph run together, so an item is
     * one line of flowed text that starts in sentence line_s[k] at byte
     * line_off[k] (of the plain text) and runs to where item k + 1 starts
     * (a start at byte 0 of a later sentence: to the end of the sentence
     * before it); a block item (RA_LINE_BLOCK) is a whole figure or image
     * row. line_h[k] is the item's height in px, padding and the gap below
     * a block included, so the items tile the column. */
    uint16_t line_count;
    uint16_t line_s[RA_MAX_LINES];
    uint16_t line_off[RA_MAX_LINES];
    uint8_t line_h[RA_MAX_LINES];
    uint8_t line_flags[RA_MAX_LINES];
    ra_cue_t cues[RA_MAX_CUES];
    /* Word timings (optional): cue_word[c] is 1 + the index in word_dt of
     * text cue c's first word, 0 when the package gave none for that cue (the
     * reader then shares the cue over its words by length, ra_word_at).
     * word_dt[k] is word k's start after the previous word's start (after
     * the cue start for a cue's first word) in RA_WORD_UNIT_MS units. */
    uint16_t cue_word[RA_MAX_CUES];
    uint16_t word_used;
    uint8_t word_dt[RA_MAX_WORDS];
} ra_chapter_t;

/* Scratch for a page map in progress. The published chapter stays
 * readable until its entire replacement map is ready. */
typedef struct {
    int sentence, rows, page, used_px, max_px;
    uint32_t byte_offset;
    uint32_t part_start;         /* byte where the sentence's part on this page begins */
    uint32_t text_len;           /* current sentence's bytes, 0 until a split needs it */
    const uint8_t *figure_slot;  /* borrowed for this pass, NULL for plain text */
    const struct ra_inline_map *inline_map;  /* image rows (ui/ra_inline.h), NULL for none */
    const struct ra_rich_map *rich;          /* F5 styled rows (ui/ra_rich_map.h), NULL for none */
    uint16_t starts[RA_MAX_SENTENCES];
    uint32_t heights[RA_MAX_SENTENCES];   /* F12 column row heights */
    uint32_t offsets[RA_MAX_PAGES];
    uint16_t fracs[RA_MAX_PAGES];
    int32_t col_y;                         /* column height laid out so far */
    uint16_t line_count;                   /* column items, as in ra_chapter_t */
    uint16_t line_s[RA_MAX_LINES];
    uint16_t line_off[RA_MAX_LINES];
    uint8_t line_h[RA_MAX_LINES];
    uint8_t line_flags[RA_MAX_LINES];
} ra_pagination_t;

typedef struct {
    ra_chapter_t *chapter;   /* borrowed; NULL means no chapter loaded */
    int32_t media_ms;        /* last authoritative position observed */
    int16_t active_cue;      /* cue index at media_ms, or -1 */
    int16_t active_sentence; /* highlighted sentence, or -1 */
    int16_t page;            /* displayed page */
    uint8_t follow;          /* 1 = page follows the playhead, 0 = browsing */
    uint8_t playing;         /* last observed backend playing flag */
    uint8_t audio_ok;        /* last observed audio id matches this chapter */
    uint8_t chapter_ended;   /* media_ms reached the chapter end */
    uint8_t has_audio;       /* at least one valid non-stale snapshot seen */
} ra_state_t;

typedef struct {
    char chapter_id[RA_CHAPTER_ID_CAP];
    char text_id[RA_TEXT_ID_CAP]; /* empty if the playhead is in a gap */
    int32_t media_ms;
    uint8_t has_text;
} ra_position_t;

#define RA_CHANGE_NONE      0u
#define RA_CHANGE_CUE       (1u << 0)
#define RA_CHANGE_HIGHLIGHT (1u << 1)
#define RA_CHANGE_PAGE      (1u << 2)
#define RA_CHANGE_FOLLOW    (1u << 3)
#define RA_CHANGE_AUDIO     (1u << 4)
#define RA_CHANGE_ENDED     (1u << 5)

/* Error codes returned by chapter construction (negative). */
#define RA_ERR_ARG         (-1)
#define RA_ERR_FULL        (-2)
#define RA_ERR_DUPLICATE   (-3)
#define RA_ERR_ORDER       (-4)
#define RA_ERR_RANGE       (-5)
#define RA_ERR_OVERLAP     (-6)
#define RA_ERR_UNKNOWN_ID  (-7)
#define RA_ERR_KIND        (-8)

/* ---- Text IDs ----------------------------------------------------------- */

/* Normalize text per docs/package-format.md into out (UTF-8 bytes, NUL
 * terminated). Returns length excluding NUL, or 0 on bad arguments/overflow. */
size_t ra_normalize_text(const char *text, char *out, size_t out_cap);
uint32_t ra_fnv1a32(const void *data, size_t len);
/* Derive "<chapter_id>-<fnv8>". Returns 0 on success. */
int ra_make_text_id(const char *chapter_id, const char *text,
                    char out[RA_TEXT_ID_CAP]);

/* ---- Chapter lifecycle -------------------------------------------------- */

/* Reset a chapter and set its metadata. Returns RA_ERR_ARG for invalid values. */
int ra_chapter_init(ra_chapter_t *ch, const char *chapter_id, const char *title,
                    const char *audio_id, uint32_t audio_duration_ms,
                    uint32_t start_ms, uint32_t end_ms);

/* Add one non-empty sentence line in reading order. Derives its stable ID and
 * rejects duplicates. Returns sentence index (>=0) or negative error. */
int ra_chapter_add_sentence(ra_chapter_t *ch, const char *text_utf8);

/* Add one cue row. Cues must arrive sorted by start_ms and non-overlapping;
 * each cue must lie inside [start_ms, end_ms) and [0, audio_duration_ms].
 * kind==RA_CUE_TEXT resolves text_id to a sentence already added (so add all
 * sentences first); other kinds require text_id NULL or "-" and store -1.
 * Returns cue index (>=0) or negative error. */
int ra_chapter_add_cue(ra_chapter_t *ch, const char *text_id, uint32_t start_ms,
                       uint32_t end_ms, ra_cue_kind_t kind);

/* Finalize after all sentences and cues are added. Builds sentence_cue and
 * validates cue/sentence invariants. Default page layout puts all sentences on
 * page 0. Calling set_pages afterwards replaces that layout. */
int ra_chapter_finish(ra_chapter_t *ch);

/* Assign display pages. page_first[i] is the first sentence index on page i,
 * strictly increasing, page_first[0] == 0, and each value < sentence_count.
 * Sentences on page i are [page_first[i], page_first[i+1]) with the last page
 * ending at sentence_count. Returns 0 or negative error. */
int ra_chapter_set_pages(ra_chapter_t *ch, const uint16_t *page_first,
                         int page_count);

/* Cue lookup by authoritative media time: [start_ms, end_ms). Returns cue
 * index or -1 when media time is in a gap or outside every cue. */
int ra_cue_at(const ra_chapter_t *ch, int32_t media_ms);

/* Sentence index for a text ID in this chapter, or -1. */
int ra_chapter_find_sentence(const ra_chapter_t *ch, const char *text_id);

/* Page containing a sentence's first line, or -1 if sentence invalid. */
int ra_chapter_page_for_sentence(const ra_chapter_t *ch, int sentence);

/* First / last sentence with text on page (a split sentence is on both of
 * its pages), or -1 for an invalid page. */
int ra_chapter_first_sentence_on_page(const ra_chapter_t *ch, int page);
int ra_chapter_last_sentence_on_page(const ra_chapter_t *ch, int page);

/* Page showing the spoken part of `sentence` at media_ms. For a sentence
 * split over pages the narration of its cue(s) is shared over its bytes
 * (line-level interpolation): the page turns once the spoken share reaches
 * the share of bytes before the page break (page_frac). Otherwise, and
 * before the sentence starts, the page of its first line. -1 if invalid. */
int ra_chapter_page_at(const ra_chapter_t *ch, int sentence, int32_t media_ms);

/* Clamp a saved media position into the chapter range. Values before start
 * resume at start; values at/after end resume at end (end of chapter). */
int32_t ra_chapter_resume_ms(const ra_chapter_t *ch, int32_t saved_ms);

/* ---- Words inside a sentence ------------------------------------------- */

/* A word is a maximal run of bytes that are not ASCII whitespace (the same
 * rule on the Mac and the device). Count of words in text (0 for NULL). */
int ra_word_count(const char *text);

/* Byte range [*start, *end) of word k of text. Returns 1, or 0 when text has
 * no word k. */
int ra_word_span(const char *text, int k, uint32_t *start, uint32_t *end);

/* Attach one `.words` row: the text cue that starts at start_ms gets the
 * word starts in hex (two lowercase or uppercase hex digits per word of its
 * sentence, see docs/package-format.md). lines[s] is sentence s's text.
 * Returns the cue index, or a negative error: RA_ERR_UNKNOWN_ID (no text cue
 * starts there), RA_ERR_ARG (bad hex or a word count that differs from the
 * sentence), RA_ERR_RANGE (a word starts at or after the cue end),
 * RA_ERR_FULL (RA_MAX_WORDS reached), RA_ERR_DUPLICATE (the cue has words). */
int ra_chapter_add_words(ra_chapter_t *ch, const char *const *lines,
                         uint32_t start_ms, const char *hex);

/* The word of text cue `cue` spoken at media_ms, text being the cue's
 * sentence: an index into ra_word_span, or -1 (not a text cue, no words,
 * media_ms outside the cue). With package timings, the last word whose start
 * is at or before media_ms (word 0 until the first starts). Without, the cue
 * is shared over the words by length: letters + 1 per word, plus a pause
 * after , ; : (2) and . ! ? (4). Pure arithmetic on at most the sentence's
 * bytes: no allocation, no state. */
int ra_word_at(const ra_chapter_t *ch, int cue, const char *text, int32_t media_ms);

/* Start of word k of text cue `cue` in media ms (as ra_word_at reads it),
 * or -1. For tests and tools. */
int32_t ra_word_start_ms(const ra_chapter_t *ch, int cue, const char *text, int k);

/* ---- Balanced line breaks (Good Rag, docs/research/good-rag.md) -------- */

/* Paragraphs longer than this keep the greedy wrap (the back pointers are
 * one byte: at most 255 words). */
#define RA_RAG_MAX_WORDS      255
#define RA_RAG_MAX_LINES       72

/* Width in px of bytes [s, s + len) as the label draws them (one line). */
typedef int32_t (*ra_text_width_fn)(const char *s, uint32_t len, void *ctx);

/* Choose where `text` breaks into exactly `lines` lines no wider than
 * max_w, looking at the whole row at once (Knuth-Plass minimum raggedness
 * with Good Rag's costs): lines that stop short of the edge cost the square
 * of the gap, more past 4 %; a break that splits "a | party", "of | the" or
 * a name costs extra; a one-word last line is never chosen; the edge may
 * sit up to 10 % inside max_w when that evens the rag. Spacing is never
 * changed and breaks fall only on single spaces, so a caller can swap those
 * spaces for '\n' and keep every byte offset. Keeping the caller's line
 * count keeps row heights. Writes lines - 1 ascending byte offsets of the
 * break spaces to out. Returns lines - 1 (0 for one line), or -1 when there
 * is no such layout or the row is outside the limits above (keep the
 * label's own wrap). Static scratch: one call at a time. */
int ra_rag_breaks(const char *text, int32_t max_w, int lines,
                  ra_text_width_fn width, void *ctx, uint16_t *out);

/* ---- Session state ------------------------------------------------------ */

void ra_state_init(ra_state_t *st);
void ra_state_clear(ra_state_t *st);

/* Open a chapter at an authoritative position. If audio_id is NULL or does not
 * match ch->audio_id, follow is disabled and no cue is highlighted. */
int ra_state_open_chapter(ra_state_t *st, ra_chapter_t *ch, int32_t media_ms,
                          const char *audio_id, int playing,
                          int start_following);

/* Feed one authoritative snapshot. Re-anchors on play, pause, seek, chapter
 * change and wake. Returns a bitmask of RA_CHANGE_* values. Never advances the
 * clock itself. */
uint32_t ra_state_update(ra_state_t *st, const char *audio_id, int32_t media_ms,
                         int playing);

/* Browse pages without seeking. delta is +1/-1 (or larger); clamped. On a
 * successful page change follow becomes 0. Returns RA_CHANGE_* bits. */
uint32_t ra_state_browse(ra_state_t *st, int delta);

/* Jump a browsing reader directly to a page (e.g. page strip tap). */
uint32_t ra_state_goto_page(ra_state_t *st, int page);

/* Return to the playhead page and re-enable following. If the playhead is in
 * a gap/unmatched range, the page is unchanged but follow is re-enabled. */
uint32_t ra_state_follow_now(ra_state_t *st);

/* Request a seek by tapping sentence `sentence`. If the sentence has a text
 * cue, returns 1, writes its start_ms to *out_target_ms, re-enables follow and
 * displays that sentence's page (the highlight updates only when the backend
 * reports its new authoritative position). Returns 0 and does not seek for an
 * unmatched sentence or gap. */
int ra_state_tap_sentence(ra_state_t *st, int sentence, int32_t *out_target_ms);

/* Rewind 15 seconds from the last authoritative media position. Writes the
 * requested target (never below 0) to *out_target_ms and re-enables follow.
 * Returns 1 for a valid chapter/clock request, else 0. */
int ra_state_rewind_15(ra_state_t *st, int32_t *out_target_ms);

/* Snapshot the listening/reading position keyed by chapter and text, never by
 * page. Returns 0 on success, negative if there is no chapter. */
int ra_state_position(const ra_state_t *st, ra_position_t *out);

/* Active sentence text ID, or "" when no sentence is highlighted. */
const char *ra_state_active_text_id(const ra_state_t *st);

#ifdef __cplusplus
}
#endif
#endif /* READALONG_H */
