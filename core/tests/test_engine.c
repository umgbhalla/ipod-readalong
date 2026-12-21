/*
 * test_engine.c — acceptance tests for the portable ReadAlong chapter engine.
 *
 * Plain C99 harness: each check prints nothing on success, failures print
 * FAIL with the source line, each test prints PASS/FAIL, and the process
 * exits non-zero if any check failed.
 */
#include "../readalong.h"

#include <stdio.h>
#include <string.h>
#include <stdint.h>

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond)                                                           \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
        } else {                                                              \
            g_fail++;                                                         \
            printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);          \
        }                                                                     \
    } while (0)

/* ---- Shared fixture chapter --------------------------------------------- */

/*
 * Chapter ch01, audio "main" duration 60000, range [1000, 50000).
 * 8 sentences, 7 narrated on 3 pages:
 *   page 0: s0, s1
 *   page 1: s2, s3, s4
 *   page 2: s5, s6, s7   (s7 is never narrated)
 *
 * Cue table:
 *   0  gap        1000-2000
 *   1  text s0    2000-5000
 *   2  text s1    5000-9000
 *   3  unmatched  9000-11000
 *   4  text s2   11000-16000
 *   5  gap       16000-18000
 *   6  text s3   18000-22000
 *   7  text s4   22000-26000
 *   8  text s5   26000-30000
 *   9  text s6   30000-34000
 *   (implicit gap 34000-36000)
 *  10  unmatched 36000-40000
 *   (implicit gap 40000-42000)
 *  11  gap       42000-44000
 *   (implicit gap 44000-50000)
 */
static ra_chapter_t g_fix;

static int fix_cue(ra_chapter_t *ch, ra_cue_kind_t kind, int sentence,
                   uint32_t start_ms, uint32_t end_ms, int expect)
{
    const char *id = "-";
    int rc;
    if (kind == RA_CUE_TEXT) {
        id = ch->text_id[sentence];
    }
    rc = ra_chapter_add_cue(ch, id, start_ms, end_ms, kind);
    if (rc != expect) {
        printf("  fixture: cue at %u expected %d got %d\n",
               (unsigned)start_ms, expect, rc);
        g_fail++;
        return -1;
    }
    return 0;
}

static int build_main_chapter(ra_chapter_t *ch)
{
    static const char *lines[] = {
        "The Lantern Keeper   stood  still.",
        "  A   SECOND   line  ",
        "Punctuation, kept! Ünïcode stays.",
        "Fourth sentence.",
        "Fifth sentence.",
        "Sixth sentence.",
        "Seventh sentence.",
        "Eighth sentence, never narrated."
    };
    uint16_t pages[3];
    int i;

    if (ra_chapter_init(ch, "ch01", "The Lantern Keeper", "main",
                        60000u, 1000u, 50000u) != 0) {
        return -1;
    }
    for (i = 0; i < 8; i++) {
        if (ra_chapter_add_sentence(ch, lines[i]) != i) {
            return -1;
        }
    }
    pages[0] = 0;
    pages[1] = 2;
    pages[2] = 5;
    if (fix_cue(ch, RA_CUE_GAP, -1, 1000u, 2000u, 0)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 0, 2000u, 5000u, 1)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 1, 5000u, 9000u, 2)) return -1;
    if (fix_cue(ch, RA_CUE_UNMATCHED, -1, 9000u, 11000u, 3)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 2, 11000u, 16000u, 4)) return -1;
    if (fix_cue(ch, RA_CUE_GAP, -1, 16000u, 18000u, 5)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 3, 18000u, 22000u, 6)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 4, 22000u, 26000u, 7)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 5, 26000u, 30000u, 8)) return -1;
    if (fix_cue(ch, RA_CUE_TEXT, 6, 30000u, 34000u, 9)) return -1;
    if (fix_cue(ch, RA_CUE_UNMATCHED, -1, 36000u, 40000u, 10)) return -1;
    if (fix_cue(ch, RA_CUE_GAP, -1, 42000u, 44000u, 11)) return -1;
    if (ra_chapter_finish(ch) != 0) {
        return -1;
    }
    if (ra_chapter_set_pages(ch, pages, 3) != 0) {
        return -1;
    }
    return 0;
}

/* ---- Text normalization, FNV-1a and text IDs ---------------------------- */

static void test_text_ids(void)
{
    char buf[128];
    char id[RA_TEXT_ID_CAP];
    char expected[RA_TEXT_ID_CAP];
    size_t n;
    uint32_t h;

    n = ra_normalize_text("  Hello\t\tWORLD\n", buf, sizeof(buf));
    CHECK(n == strlen("hello world"));
    CHECK(strcmp(buf, "hello world") == 0);

    n = ra_normalize_text(" \t\n\v\f\r Foo \r\n\v\f\t BAR \t", buf, sizeof(buf));
    CHECK(n == strlen("foo bar"));
    CHECK(strcmp(buf, "foo bar") == 0);

    n = ra_normalize_text("Punctuation, kept! Ünïcode stays.",
                          buf, sizeof(buf));
    CHECK(strcmp(buf, "punctuation, kept! Ünïcode stays.") == 0);
    CHECK(n == strlen(buf));

    /* Only ASCII A-Z are lowercased; non-ASCII bytes are kept verbatim. */
    n = ra_normalize_text("ÄBC É", buf, sizeof(buf));
    CHECK(strcmp(buf, "Äbc É") == 0);
    CHECK(n == strlen(buf));

    n = ra_normalize_text("", buf, sizeof(buf));
    CHECK(n == 0 && buf[0] == '\0');
    n = ra_normalize_text("   \t\r\n\v\f  ", buf, sizeof(buf));
    CHECK(n == 0 && buf[0] == '\0');

    buf[0] = 'x';
    CHECK(ra_normalize_text(NULL, buf, sizeof(buf)) == 0 && buf[0] == 'x');
    CHECK(ra_normalize_text("abc", NULL, 10) == 0);
    CHECK(ra_normalize_text("abc", buf, 0) == 0);

    /* Overflow: need room for NUL; out is emptied on failure. */
    memset(buf, 'Z', sizeof(buf));
    CHECK(ra_normalize_text("abc", buf, 3) == 0);
    CHECK(buf[0] == '\0');
    memset(buf, 'Z', sizeof(buf));
    CHECK(ra_normalize_text("abc", buf, 4) == 3);
    CHECK(strcmp(buf, "abc") == 0);
    memset(buf, 'Z', sizeof(buf));
    CHECK(ra_normalize_text("ab cd", buf, 4) == 0);
    CHECK(buf[0] == '\0');

    /* Known FNV-1a 32-bit vectors. */
    CHECK(ra_fnv1a32("", 0) == 0x811c9dc5u);
    CHECK(ra_fnv1a32("a", 1) == 0xe40c292cu);
    CHECK(ra_fnv1a32("foobar", 6) == 0xbf9cf968u);
    CHECK(ra_fnv1a32("a", 0) == 0x811c9dc5u);

    /* make_text_id: chapter_id + "-" + lowercase hex of normalized hash. */
    CHECK(ra_make_text_id("ch01", "A", id) == 0);
    CHECK(strcmp(id, "ch01-e40c292c") == 0);
    CHECK(ra_make_text_id("ch01", "  FOOBAR \t", id) == 0);
    CHECK(strcmp(id, "ch01-bf9cf968") == 0);
    CHECK(ra_make_text_id("ch01", "  a  ", id) == 0);
    CHECK(strcmp(id, "ch01-e40c292c") == 0);

    /* Determinism and agreement with normalize + fnv1a32. */
    n = ra_normalize_text("The Lantern Keeper   stood  still.", buf,
                          sizeof(buf));
    h = ra_fnv1a32(buf, n);
    snprintf(expected, sizeof(expected), "ch01-%08x", (unsigned)h);
    CHECK(strcmp(g_fix.text_id[0], expected) == 0);
    {
        char id2[RA_TEXT_ID_CAP];
        CHECK(ra_make_text_id("ch01", "The Lantern Keeper   stood  still.",
                              id) == 0);
        CHECK(ra_make_text_id("ch01", " the lantern keeper stood still. ",
                              id2) == 0);
        CHECK(strcmp(id, id2) == 0);
        CHECK(strcmp(id, g_fix.text_id[0]) == 0);
    }
    /* Sentence text IDs in the fixture use the same rule. */
    CHECK(strcmp(g_fix.text_id[1], ra_make_text_id("ch01", "a second line",
                                                   id) == 0 ? id : "") == 0);

    CHECK(ra_make_text_id(NULL, "A", id) != 0);
    CHECK(ra_make_text_id("ch01", NULL, id) != 0);
    CHECK(ra_make_text_id("ch01", "A", NULL) != 0);
    CHECK(ra_make_text_id("", "A", id) != 0);
    CHECK(ra_make_text_id("ch01", "", id) != 0);
    CHECK(ra_make_text_id("ch01", "  \t\n ", id) != 0);
    /* 14 chars + "-" + 8 hex = 23 chars + NUL fits RA_TEXT_ID_CAP (24). */
    CHECK(ra_make_text_id("abcdefghijklmn", "A", id) == 0);
    CHECK(strlen(id) == RA_TEXT_ID_CAP - 1);
    CHECK(strcmp(id, "abcdefghijklmn-e40c292c") == 0);
    /* 15 chars would need 25 bytes including NUL: rejected, not truncated. */
    CHECK(ra_make_text_id("abcdefghijklmno", "A", id) != 0);
}

/* ---- Chapter construction ------------------------------------------------ */

static ra_chapter_t g_tc1;
static ra_chapter_t g_tc2;
static ra_chapter_t g_tc3;
static ra_chapter_t g_tc4;

static void test_chapter_init_and_sentences(void)
{
    char longtitle[RA_TITLE_CAP + 1];
    char longaudio[RA_AUDIO_ID_CAP + 1];
    char line[32];
    int i;
    int ok;
    int rc;

    ra_chapter_t *c = &g_tc1;

    CHECK(ra_chapter_init(NULL, "ch01", "t", "main", 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, NULL, "t", "main", 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", NULL, "main", 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", "t", NULL, 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "", "t", "main", 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", "t", "", 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "abcdefghijklmno", "t", "main", 60000u, 1000u,
                          50000u) == RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", "t", "main", 60000u, 5000u, 5000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", "t", "main", 60000u, 6000u, 5000u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", "t", "main", 60000u, 1000u, 60001u) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_init(c, "ch01", "t", "main", 0u, 0u, 1u) == RA_ERR_ARG);

    memset(longtitle, 'T', sizeof(longtitle));
    longtitle[RA_TITLE_CAP] = '\0';
    CHECK(ra_chapter_init(c, "ch01", longtitle, "main", 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);
    memset(longaudio, 'a', sizeof(longaudio));
    longaudio[RA_AUDIO_ID_CAP] = '\0';
    CHECK(ra_chapter_init(c, "ch01", "t", longaudio, 60000u, 1000u, 50000u) ==
          RA_ERR_ARG);

    longtitle[RA_TITLE_CAP - 1] = '\0';
    CHECK(ra_chapter_init(c, "ch01", longtitle, "main", 60000u, 1000u, 50000u) ==
          0);
    CHECK(strcmp(c->id, "ch01") == 0);
    CHECK(strcmp(c->title, longtitle) == 0);
    CHECK(strcmp(c->audio_id, "main") == 0);
    CHECK(c->audio_duration_ms == 60000u);
    CHECK(c->start_ms == 1000u && c->end_ms == 50000u);
    CHECK(c->sentence_count == 0 && c->cue_count == 0 && c->page_count == 0);
    CHECK(c->sentence_cue[0] == -1);
    CHECK(c->sentence_cue[RA_MAX_SENTENCES - 1] == -1);
    CHECK(c->sentence_page[0] == 0xffffu);

    /* Sentence IDs and duplicate rejection. */
    CHECK(ra_chapter_add_sentence(NULL, "A") == RA_ERR_ARG);
    CHECK(ra_chapter_add_sentence(c, NULL) == RA_ERR_ARG);
    CHECK(ra_chapter_add_sentence(c, "A") == 0);
    CHECK(strcmp(c->text_id[0], "ch01-e40c292c") == 0);
    CHECK(c->sentence_cue[0] == -1);
    CHECK(ra_chapter_add_sentence(c, "  a  ") == RA_ERR_DUPLICATE);
    CHECK(ra_chapter_add_sentence(c, "a") == RA_ERR_DUPLICATE);
    CHECK(c->sentence_count == 1);
    CHECK(ra_chapter_add_sentence(c, "  FOOBAR  ") == 1);
    CHECK(strcmp(c->text_id[1], "ch01-bf9cf968") == 0);
    CHECK(ra_chapter_add_sentence(c, "   \t\n ") == RA_ERR_ARG);
    CHECK(ra_chapter_add_sentence(c, "") == RA_ERR_ARG);
    CHECK(c->sentence_count == 2);
    CHECK(ra_chapter_add_sentence(c, "\tfoo\r\nbar ") == 2);
    CHECK(strcmp(c->text_id[2], ra_make_text_id("ch01", "foo bar", line) == 0
                                  ? line : "?") == 0);

    /* Re-init resets everything (no stale sentences/cues/pages). */
    CHECK(ra_chapter_init(c, "ch01", "t", "main", 60000u, 1000u, 50000u) == 0);
    CHECK(c->sentence_count == 0 && c->cue_count == 0 && c->page_count == 0);
    CHECK(c->sentence_cue[0] == -1 && c->sentence_page[0] == 0xffffu);
    CHECK(ra_chapter_add_sentence(c, "A") == 0);

    /* Sentence capacity. */
    CHECK(ra_chapter_init(&g_tc2, "chcap", "t", "main", 60000u, 0u, 50000u) ==
          0);
    ok = 1;
    for (i = 0; i < RA_MAX_SENTENCES; i++) {
        snprintf(line, sizeof(line), "line %d", i);
        rc = ra_chapter_add_sentence(&g_tc2, line);
        if (rc != i) {
            ok = 0;
        }
    }
    CHECK(ok);
    CHECK(g_tc2.sentence_count == RA_MAX_SENTENCES);
    CHECK(ra_chapter_add_sentence(&g_tc2, "one too many") == RA_ERR_FULL);
    CHECK(g_tc2.sentence_count == RA_MAX_SENTENCES);
    uint16_t starts[RA_MAX_SENTENCES];
    for (i = 0; i < RA_MAX_SENTENCES; ++i) starts[i] = (uint16_t)i;
    CHECK(ra_chapter_set_pages(&g_tc2, starts, RA_MAX_SENTENCES) == 0);
    CHECK(g_tc2.page_count == RA_MAX_SENTENCES);
    CHECK(ra_chapter_page_for_sentence(&g_tc2, RA_MAX_SENTENCES - 1) == RA_MAX_SENTENCES - 1);
}

static void test_chapter_cues_and_finish(void)
{
    ra_chapter_t *c = &g_tc3;
    uint16_t bad[3];
    uint16_t pf97[RA_MAX_PAGES + 1];
    int i;
    int ok;
    int rc;

    CHECK(ra_chapter_init(c, "ch03", "t", "main", 20000u, 1000u, 15000u) == 0);
    CHECK(ra_chapter_add_sentence(c, "one") == 0);
    CHECK(ra_chapter_add_sentence(c, "two") == 1);
    CHECK(ra_chapter_add_sentence(c, "three") == 2);

    CHECK(ra_chapter_add_cue(NULL, NULL, 1000u, 2000u, RA_CUE_GAP) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_add_cue(c, NULL, 1000u, 2000u, (ra_cue_kind_t)0) ==
          RA_ERR_KIND);
    CHECK(ra_chapter_add_cue(c, NULL, 1000u, 2000u, (ra_cue_kind_t)4) ==
          RA_ERR_KIND);
    CHECK(ra_chapter_add_cue(c, "ch03-deadbeef", 1000u, 2000u, RA_CUE_TEXT) ==
          RA_ERR_UNKNOWN_ID);
    CHECK(ra_chapter_add_cue(c, NULL, 1000u, 2000u, RA_CUE_TEXT) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_add_cue(c, "foo", 1000u, 2000u, RA_CUE_GAP) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_add_cue(c, "", 1000u, 2000u, RA_CUE_UNMATCHED) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_add_cue(c, c->text_id[0], 5000u, 5000u, RA_CUE_TEXT) ==
          RA_ERR_RANGE);
    CHECK(ra_chapter_add_cue(c, c->text_id[0], 5000u, 4000u, RA_CUE_TEXT) ==
          RA_ERR_RANGE);
    CHECK(ra_chapter_add_cue(c, c->text_id[0], 999u, 2000u, RA_CUE_TEXT) ==
          RA_ERR_RANGE);
    CHECK(ra_chapter_add_cue(c, c->text_id[0], 1000u, 15001u, RA_CUE_TEXT) ==
          RA_ERR_RANGE);
    CHECK(ra_chapter_add_cue(c, "-", 20000u, 20001u, RA_CUE_GAP) ==
          RA_ERR_RANGE);
    CHECK(ra_chapter_add_cue(c, "-", 0u, 1001u, RA_CUE_GAP) == RA_ERR_RANGE);
    CHECK(c->cue_count == 0);

    /* 0: gap [1000,2000) */
    CHECK(fix_cue(c, RA_CUE_GAP, -1, 1000u, 2000u, 0) == 0);
    /* 1: text s0 [3000,4000) */
    CHECK(fix_cue(c, RA_CUE_TEXT, 0, 3000u, 4000u, 1) == 0);
    CHECK(c->sentence_cue[0] == 1);

    /* Ordering / overlap failures must not change state. */
    CHECK(ra_chapter_add_cue(c, "-", 2500u, 2800u, RA_CUE_GAP) ==
          RA_ERR_ORDER);
    CHECK(c->cue_count == 2);
    CHECK(ra_chapter_add_cue(c, "-", 3500u, 4500u, RA_CUE_GAP) ==
          RA_ERR_OVERLAP);
    CHECK(c->cue_count == 2);
    CHECK(ra_chapter_add_cue(c, "-", 3000u, 4000u, RA_CUE_GAP) ==
          RA_ERR_OVERLAP);
    CHECK(c->cue_count == 2);
    CHECK(ra_chapter_add_cue(c, c->text_id[1], 3000u, 4000u, RA_CUE_TEXT) ==
          RA_ERR_OVERLAP);
    CHECK(c->cue_count == 2);
    CHECK(c->sentence_cue[0] == 1);
    CHECK(c->sentence_cue[1] == -1);

    /* 2: adjacent gap [4000,5000) is allowed. */
    CHECK(fix_cue(c, RA_CUE_GAP, -1, 4000u, 5000u, 2) == 0);
    /* 3: text s1 [5000,6000) */
    CHECK(fix_cue(c, RA_CUE_TEXT, 1, 5000u, 6000u, 3) == 0);
    CHECK(c->sentence_cue[1] == 3);
    /* Repeated sentence cues are covered separately in test_repeated_cues. */
    CHECK(c->cue_count == 4);
    CHECK(c->sentence_cue[1] == 3);
    /* 4: gap [6000,7000) */
    CHECK(fix_cue(c, RA_CUE_GAP, -1, 6000u, 7000u, 4) == 0);
    /* 5: gap with explicit "-" [7000,7100) */
    CHECK(fix_cue(c, RA_CUE_GAP, -1, 7000u, 7100u, 5) == 0);
    /* 6: unmatched with "-" [7100,7200) */
    CHECK(fix_cue(c, RA_CUE_UNMATCHED, -1, 7100u, 7200u, 6) == 0);
    /* 7: unmatched with NULL id [7200,7300) */
    CHECK(ra_chapter_add_cue(c, NULL, 7200u, 7300u, RA_CUE_UNMATCHED) == 7);
    CHECK(c->cues[7].sentence == -1 && c->cues[6].sentence == -1);
    CHECK(c->cues[0].sentence == -1 && c->cues[5].sentence == -1);
    CHECK(c->cues[1].sentence == 0 && c->cues[3].sentence == 1);
    CHECK(c->cues[1].kind == RA_CUE_TEXT && c->cues[0].kind == RA_CUE_GAP);
    CHECK(c->cues[6].kind == RA_CUE_UNMATCHED);
    /* More rejected rows leave cue_count and sentence_cue untouched. */
    CHECK(ra_chapter_add_cue(c, "", 7300u, 7400u, RA_CUE_GAP) == RA_ERR_ARG);
    CHECK(ra_chapter_add_cue(c, "nope", 7300u, 7400u, RA_CUE_UNMATCHED) ==
          RA_ERR_ARG);
    CHECK(ra_chapter_add_cue(c, "ch03-00000000", 7300u, 7400u, RA_CUE_TEXT) ==
          RA_ERR_UNKNOWN_ID);
    CHECK(c->cue_count == 8);
    CHECK(c->sentence_cue[2] == -1);
    /* 8: text s2 up to chapter end [14000,15000) */
    CHECK(fix_cue(c, RA_CUE_TEXT, 2, 14000u, 15000u, 8) == 0);
    CHECK(c->sentence_cue[2] == 8);
    CHECK(ra_chapter_add_cue(c, "-", 14999u, 15001u, RA_CUE_GAP) ==
          RA_ERR_RANGE);
    CHECK(ra_chapter_add_cue(c, "-", 15000u, 16000u, RA_CUE_GAP) ==
          RA_ERR_RANGE);
    CHECK(c->cue_count == 9);

    CHECK(ra_chapter_finish(NULL) == RA_ERR_ARG);
    CHECK(ra_chapter_finish(c) == 0);
    CHECK(c->sentence_cue[0] == 1);
    CHECK(c->sentence_cue[1] == 3);
    CHECK(c->sentence_cue[2] == 8);
    CHECK(c->page_count == 1);
    CHECK(c->sentence_page[0] == 0 && c->sentence_page[1] == 0 &&
          c->sentence_page[2] == 0);
    CHECK(ra_chapter_page_for_sentence(c, 0) == 0);
    CHECK(ra_chapter_page_for_sentence(c, 2) == 0);
    CHECK(ra_chapter_page_for_sentence(c, -1) == -1);
    CHECK(ra_chapter_page_for_sentence(c, 3) == -1);
    CHECK(ra_chapter_page_for_sentence(NULL, 0) == -1);

    /* set_pages validation; every failure leaves the old layout intact. */
    CHECK(ra_chapter_set_pages(NULL, bad, 1) == RA_ERR_ARG);
    CHECK(ra_chapter_set_pages(c, NULL, 1) == RA_ERR_ARG);
    bad[0] = 0;
    CHECK(ra_chapter_set_pages(c, bad, 0) == RA_ERR_ARG);
    CHECK(ra_chapter_set_pages(c, bad, -1) == RA_ERR_ARG);
    bad[0] = 1; bad[1] = 2;
    CHECK(ra_chapter_set_pages(c, bad, 2) == RA_ERR_RANGE);
    CHECK(c->page_count == 1 && c->sentence_page[0] == 0);
    bad[0] = 0; bad[1] = 2; bad[2] = 1;
    CHECK(ra_chapter_set_pages(c, bad, 3) == RA_ERR_RANGE);
    bad[0] = 0; bad[1] = 0;
    CHECK(ra_chapter_set_pages(c, bad, 2) == RA_ERR_RANGE);
    bad[0] = 0; bad[1] = 3;
    CHECK(ra_chapter_set_pages(c, bad, 2) == RA_ERR_RANGE);
    bad[0] = 0; bad[1] = 4;
    CHECK(ra_chapter_set_pages(c, bad, 2) == RA_ERR_RANGE);
    bad[0] = 0; bad[1] = 2; bad[2] = 3;
    CHECK(ra_chapter_set_pages(c, bad, 3) == RA_ERR_RANGE);
    for (i = 0; i <= RA_MAX_PAGES; i++) {
        pf97[i] = (uint16_t)i;
    }
    CHECK(ra_chapter_set_pages(c, pf97, RA_MAX_PAGES + 1) == RA_ERR_FULL);
    CHECK(c->page_count == 1);
    CHECK(c->sentence_page[0] == 0 && c->sentence_page[1] == 0 &&
          c->sentence_page[2] == 0);

    bad[0] = 0; bad[1] = 2;
    CHECK(ra_chapter_set_pages(c, bad, 2) == 0);
    CHECK(c->page_count == 2);
    CHECK(c->sentence_page[0] == 0 && c->sentence_page[1] == 0 &&
          c->sentence_page[2] == 1);
    CHECK(ra_chapter_page_for_sentence(c, 0) == 0);
    CHECK(ra_chapter_page_for_sentence(c, 1) == 0);
    CHECK(ra_chapter_page_for_sentence(c, 2) == 1);
    CHECK(ra_chapter_page_for_sentence(c, 3) == -1);
    CHECK(ra_chapter_page_for_sentence(c, -1) == -1);

    bad[0] = 0; bad[1] = 1; bad[2] = 2;
    CHECK(ra_chapter_set_pages(c, bad, 3) == 0);
    CHECK(c->page_count == 3);
    CHECK(ra_chapter_page_for_sentence(c, 0) == 0);
    CHECK(ra_chapter_page_for_sentence(c, 1) == 1);
    CHECK(ra_chapter_page_for_sentence(c, 2) == 2);
    /* 0xffff sentinel is "no page". */
    c->sentence_page[1] = 0xffffu;
    CHECK(ra_chapter_page_for_sentence(c, 1) == -1);
    c->sentence_page[1] = 1;

    /* finish resets to the default single-page layout. */
    CHECK(ra_chapter_finish(c) == 0);
    CHECK(c->page_count == 1);
    CHECK(c->sentence_page[0] == 0 && c->sentence_page[1] == 0 &&
          c->sentence_page[2] == 0);

    /* Cue capacity. */
    CHECK(ra_chapter_init(&g_tc4, "chcapc", "t", "main", 5000u, 0u, 5000u) ==
          0);
    ok = 1;
    for (i = 0; i < RA_MAX_CUES; i++) {
        rc = ra_chapter_add_cue(&g_tc4, "-", (uint32_t)(i * 2),
                                (uint32_t)(i * 2 + 1), RA_CUE_GAP);
        if (rc != i) {
            ok = 0;
        }
    }
    CHECK(ok);
    CHECK(g_tc4.cue_count == RA_MAX_CUES);
    CHECK(ra_chapter_add_cue(&g_tc4, "-", 3000u, 3001u, RA_CUE_GAP) ==
          RA_ERR_FULL);
    CHECK(g_tc4.cue_count == RA_MAX_CUES);
    CHECK(ra_chapter_finish(&g_tc4) == 0);
    CHECK(g_tc4.page_count == 0);
}

static void test_pages(void)
{
    static ra_chapter_t c;
    static const char *lines[5] = {"p0", "p1", "p2", "p3", "p4"};
    uint16_t pf[5];
    int i;

    CHECK(ra_chapter_init(&c, "pgch", "t", "main", 60000u, 0u, 60000u) == 0);
    for (i = 0; i < 5; i++) {
        CHECK(ra_chapter_add_sentence(&c, lines[i]) == i);
    }
    CHECK(ra_chapter_finish(&c) == 0);
    CHECK(c.page_count == 1);
    for (i = 0; i < 5; i++) {
        CHECK(c.sentence_page[i] == 0);
        CHECK(ra_chapter_page_for_sentence(&c, i) == 0);
    }

    pf[0] = 0; pf[1] = 2; pf[2] = 4;
    CHECK(ra_chapter_set_pages(&c, pf, 3) == 0);
    CHECK(c.page_count == 3);
    CHECK(ra_chapter_page_for_sentence(&c, 0) == 0);
    CHECK(ra_chapter_page_for_sentence(&c, 1) == 0);
    CHECK(ra_chapter_page_for_sentence(&c, 2) == 1);
    CHECK(ra_chapter_page_for_sentence(&c, 3) == 1);
    CHECK(ra_chapter_page_for_sentence(&c, 4) == 2);
    CHECK(ra_chapter_page_for_sentence(&c, 5) == -1);
    CHECK(ra_chapter_page_for_sentence(&c, -1) == -1);

    for (i = 0; i < 5; i++) {
        pf[i] = (uint16_t)i;
    }
    CHECK(ra_chapter_set_pages(&c, pf, 5) == 0);
    for (i = 0; i < 5; i++) {
        CHECK(ra_chapter_page_for_sentence(&c, i) == i);
    }

    /* Non-increasing and out-of-range first-sentence values. */
    pf[0] = 1; pf[1] = 2; pf[2] = 3;
    CHECK(ra_chapter_set_pages(&c, pf, 3) < 0);
    CHECK(c.page_count == 5);
    CHECK(ra_chapter_page_for_sentence(&c, 3) == 3);
    pf[0] = 0; pf[1] = 2; pf[2] = 2;
    CHECK(ra_chapter_set_pages(&c, pf, 3) < 0);
    pf[0] = 0; pf[1] = 5; pf[2] = 6;
    CHECK(ra_chapter_set_pages(&c, pf, 3) < 0);
    CHECK(c.page_count == 5);
    CHECK(ra_chapter_page_for_sentence(&c, 0) == 0);
}

/* ---- Line-filled pages (F10): a sentence continued on the next page ----- */

static void set_split_layout(ra_chapter_t *ch, const uint16_t *sp, int pages,
                             const uint32_t *off, const uint16_t *frac)
{
    int i;
    for (i = 0; i < ch->sentence_count; i++) {
        ch->sentence_page[i] = sp[i];
    }
    for (i = 0; i < pages; i++) {
        ch->page_offset[i] = off[i];
        ch->page_frac[i] = frac[i];
    }
    ch->page_count = pages;
}

static void test_split_pages(void)
{
    static ra_chapter_t c;
    ra_state_t st;
    int32_t target = 0;
    uint32_t ch;
    /* s2 (cue 11000-16000) starts on page 0 and continues on page 1 from
     * half its bytes; s3, s4 follow on page 1; s5..s7 fill page 2. */
    static const uint16_t sp[8] = {0, 0, 0, 1, 1, 2, 2, 2};
    static const uint32_t off[3] = {0, 10, 0};
    static const uint16_t frac[3] = {0, 32768, 0};
    /* s2 over three pages: page 1 from 40%, page 2 from 80% of it. */
    static const uint16_t sp3[8] = {0, 0, 0, 2, 2, 3, 3, 3};
    static const uint32_t off3[4] = {0, 8, 16, 0};
    static const uint16_t frac3[4] = {0, 26214, 52429, 0};

    CHECK(build_main_chapter(&c) == 0);
    set_split_layout(&c, sp, 3, off, frac);
    CHECK(ra_chapter_first_sentence_on_page(&c, 0) == 0);
    CHECK(ra_chapter_last_sentence_on_page(&c, 0) == 2);
    CHECK(ra_chapter_first_sentence_on_page(&c, 1) == 2);
    CHECK(ra_chapter_last_sentence_on_page(&c, 1) == 4);
    CHECK(ra_chapter_first_sentence_on_page(&c, 2) == 5);
    CHECK(ra_chapter_last_sentence_on_page(&c, 2) == 7);
    CHECK(ra_chapter_first_sentence_on_page(&c, 3) == -1);
    CHECK(ra_chapter_last_sentence_on_page(&c, -1) == -1);
    CHECK(ra_chapter_page_for_sentence(&c, 2) == 0);

    /* The page of the spoken part: bytes and narration share one scale. */
    CHECK(ra_chapter_page_at(&c, 2, 10000) == 0);   /* before its cue */
    CHECK(ra_chapter_page_at(&c, 2, 11000) == 0);
    CHECK(ra_chapter_page_at(&c, 2, 13499) == 0);
    CHECK(ra_chapter_page_at(&c, 2, 13500) == 1);   /* half of 11000-16000 */
    CHECK(ra_chapter_page_at(&c, 2, 15999) == 1);
    CHECK(ra_chapter_page_at(&c, 2, 17000) == 1);   /* the gap after it */
    CHECK(ra_chapter_page_at(&c, 1, 20000) == 0);   /* not split */
    CHECK(ra_chapter_page_at(&c, 3, 0) == 1);
    CHECK(ra_chapter_page_at(&c, 8, 0) == -1);

    /* Following narration turns the page inside the sentence, with no
     * highlight change; a gap keeps the page. */
    CHECK(ra_state_open_chapter(&st, &c, 12000, "main", 1, 1) == 0);
    CHECK(st.page == 0 && st.active_sentence == 2);
    ch = ra_state_update(&st, "main", 13400, 1);
    CHECK(ch == RA_CHANGE_NONE && st.page == 0);
    ch = ra_state_update(&st, "main", 13600, 1);
    CHECK(ch == RA_CHANGE_PAGE && st.page == 1 && st.active_sentence == 2);
    ch = ra_state_update(&st, "main", 16500, 1);
    CHECK(st.page == 1 && st.active_sentence == -1);
    ch = ra_state_update(&st, "main", 19000, 1);
    CHECK(st.page == 1 && st.active_sentence == 3);
    /* Resume inside the second part opens on page 1. */
    CHECK(ra_state_open_chapter(&st, &c, 14000, "main", 0, 1) == 0);
    CHECK(st.page == 1);
    /* Browsing away and Follow return to the spoken part's page. */
    CHECK(ra_state_browse(&st, -1) == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 0 && !st.follow);
    CHECK(ra_state_follow_now(&st) == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow);
    /* A tap on either part seeks to the sentence and shows where it starts. */
    CHECK(ra_state_tap_sentence(&st, 2, &target) == 1);
    CHECK(target == 11000 && st.page == 0 && st.follow);

    /* Three parts: the page follows each share in turn. */
    set_split_layout(&c, sp3, 4, off3, frac3);
    CHECK(ra_chapter_first_sentence_on_page(&c, 1) == 2);
    CHECK(ra_chapter_last_sentence_on_page(&c, 1) == 2);
    CHECK(ra_chapter_first_sentence_on_page(&c, 2) == 2);
    CHECK(ra_chapter_last_sentence_on_page(&c, 2) == 4);
    CHECK(ra_chapter_page_at(&c, 2, 12999) == 0);
    CHECK(ra_chapter_page_at(&c, 2, 13000) == 1);
    CHECK(ra_chapter_page_at(&c, 2, 14999) == 1);
    CHECK(ra_chapter_page_at(&c, 2, 15001) == 2);   /* 80% = 52429/65536 */
    CHECK(ra_chapter_page_at(&c, 3, 19000) == 2);

    /* set_pages starts every page at a sentence again. */
    {
        uint16_t pf[3] = {0, 2, 5};
        CHECK(ra_chapter_set_pages(&c, pf, 3) == 0);
        CHECK(c.page_offset[1] == 0 && c.page_frac[1] == 0);
        CHECK(ra_chapter_page_at(&c, 2, 15000) == 1);
        CHECK(ra_chapter_first_sentence_on_page(&c, 1) == 2);
    }
}

/* ---- Cue lookup --------------------------------------------------------- */

static void test_cue_lookup(void)
{
    int i;
    char id[RA_TEXT_ID_CAP];

    CHECK(ra_cue_at(NULL, 1000) == -1);
    CHECK(ra_cue_at(&g_fix, -1) == -1);
    CHECK(ra_cue_at(&g_fix, 0) == -1);
    CHECK(ra_cue_at(&g_fix, 999) == -1);
    CHECK(ra_cue_at(&g_fix, 1000) == 0);
    CHECK(ra_cue_at(&g_fix, 1999) == 0);
    CHECK(ra_cue_at(&g_fix, 2000) == 1);
    CHECK(ra_cue_at(&g_fix, 4999) == 1);
    CHECK(ra_cue_at(&g_fix, 5000) == 2);
    CHECK(ra_cue_at(&g_fix, 8999) == 2);
    CHECK(ra_cue_at(&g_fix, 9000) == 3);
    CHECK(ra_cue_at(&g_fix, 10999) == 3);
    CHECK(ra_cue_at(&g_fix, 11000) == 4);
    CHECK(ra_cue_at(&g_fix, 15999) == 4);
    CHECK(ra_cue_at(&g_fix, 16000) == 5);
    CHECK(ra_cue_at(&g_fix, 17999) == 5);
    CHECK(ra_cue_at(&g_fix, 18000) == 6);
    CHECK(ra_cue_at(&g_fix, 21999) == 6);
    CHECK(ra_cue_at(&g_fix, 22000) == 7);
    CHECK(ra_cue_at(&g_fix, 25999) == 7);
    CHECK(ra_cue_at(&g_fix, 26000) == 8);
    CHECK(ra_cue_at(&g_fix, 29999) == 8);
    CHECK(ra_cue_at(&g_fix, 30000) == 9);
    CHECK(ra_cue_at(&g_fix, 33999) == 9);
    CHECK(ra_cue_at(&g_fix, 34000) == -1);  /* c9 end excluded, gap after */
    CHECK(ra_cue_at(&g_fix, 35000) == -1);  /* implicit gap */
    CHECK(ra_cue_at(&g_fix, 35999) == -1);
    CHECK(ra_cue_at(&g_fix, 36000) == 10);
    CHECK(ra_cue_at(&g_fix, 39999) == 10);
    CHECK(ra_cue_at(&g_fix, 40000) == -1);  /* implicit gap */
    CHECK(ra_cue_at(&g_fix, 41000) == -1);
    CHECK(ra_cue_at(&g_fix, 41999) == -1);
    CHECK(ra_cue_at(&g_fix, 42000) == 11);
    CHECK(ra_cue_at(&g_fix, 43999) == 11);
    CHECK(ra_cue_at(&g_fix, 44000) == -1);  /* after last cue */
    CHECK(ra_cue_at(&g_fix, 45000) == -1);
    CHECK(ra_cue_at(&g_fix, 49999) == -1);
    CHECK(ra_cue_at(&g_fix, 50000) == -1);
    CHECK(ra_cue_at(&g_fix, 60000) == -1);
    CHECK(ra_cue_at(&g_fix, 0x7fffffff) == -1);
    CHECK(ra_cue_at(&g_fix, (-2147483647 - 1)) == -1);

    /* Explicit gap/unmatched rows are still cues (highlight stays clear). */
    CHECK(g_fix.cues[ra_cue_at(&g_fix, 1000)].kind == RA_CUE_GAP);
    CHECK(g_fix.cues[ra_cue_at(&g_fix, 10000)].kind == RA_CUE_UNMATCHED);
    CHECK(g_fix.cues[ra_cue_at(&g_fix, 17000)].kind == RA_CUE_GAP);

    /* Systematic boundary check over every cue row. */
    for (i = 0; i < g_fix.cue_count; i++) {
        const ra_cue_t *c = &g_fix.cues[i];
        int32_t s = (int32_t)c->start_ms;
        int32_t e = (int32_t)c->end_ms;
        int exp_prev = (i > 0 && g_fix.cues[i - 1].end_ms == c->start_ms)
                           ? i - 1 : -1;
        int exp_next;
        CHECK(ra_cue_at(&g_fix, s) == i);
        CHECK(ra_cue_at(&g_fix, s - 1) == exp_prev);
        CHECK(ra_cue_at(&g_fix, e - 1) == i);
        exp_next = (i + 1 < g_fix.cue_count &&
                    g_fix.cues[i + 1].start_ms == c->end_ms) ? i + 1 : -1;
        CHECK(ra_cue_at(&g_fix, e) == exp_next);
    }

    CHECK(ra_chapter_find_sentence(&g_fix, g_fix.text_id[0]) == 0);
    CHECK(ra_chapter_find_sentence(&g_fix, g_fix.text_id[3]) == 3);
    CHECK(ra_chapter_find_sentence(&g_fix, g_fix.text_id[7]) == 7);
    CHECK(ra_chapter_find_sentence(&g_fix, "ch01-deadbeef") == -1);
    CHECK(ra_chapter_find_sentence(&g_fix, "") == -1);
    CHECK(ra_chapter_find_sentence(&g_fix, NULL) == -1);
    CHECK(ra_chapter_find_sentence(NULL, "x") == -1);

    CHECK(ra_make_text_id("ch01", "Line not present", id) == 0);
    CHECK(ra_chapter_find_sentence(&g_fix, id) == -1);
}

/* ---- Opening a chapter and resume helper -------------------------------- */

static void test_open_and_resume(void)
{
    ra_state_t st;
    ra_position_t pos;

    ra_state_init(&st);
    CHECK(st.chapter == NULL);
    CHECK(st.media_ms == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.page == 0 && st.follow == 0 && st.playing == 0);
    CHECK(st.audio_ok == 0 && st.chapter_ended == 0 && st.has_audio == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);
    CHECK(ra_state_active_text_id(NULL)[0] == '\0');

    CHECK(ra_state_open_chapter(NULL, &g_fix, 3000, "main", 0, 1) ==
          RA_ERR_ARG);
    CHECK(ra_state_open_chapter(&st, NULL, 3000, "main", 0, 1) ==
          RA_ERR_ARG);
    {
        ra_chapter_t empty;
        memset(&empty, 0, sizeof(empty));
        CHECK(ra_state_open_chapter(&st, &empty, 3000, "main", 0, 1) ==
              RA_ERR_ARG);
    }

    /* Wrong audio id: no follow, no highlight, not ended. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "other", 1, 1) == 0);
    CHECK(st.chapter == &g_fix);
    CHECK(st.media_ms == 12000 && st.playing == 1 && st.has_audio == 1);
    CHECK(st.audio_ok == 0 && st.follow == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.page == 0 && st.chapter_ended == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0');
    CHECK(strcmp(pos.chapter_id, "ch01") == 0 && pos.media_ms == 12000);

    /* NULL audio id behaves the same way. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, NULL, 0, 1) == 0);
    CHECK(st.audio_ok == 0 && st.follow == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 0);

    /* Matching audio in a gap: cue 0 active, no highlight, follow as asked. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 1000, "main", 0, 1) == 0);
    CHECK(st.audio_ok == 1 && st.has_audio == 1 && st.playing == 0);
    CHECK(st.follow == 1);
    CHECK(st.active_cue == 0 && st.active_sentence == -1);
    CHECK(st.page == 0 && st.chapter_ended == 0 && st.media_ms == 1000);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);

    /* Matching audio in text. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 3000, "main", 0, 1) == 0);
    CHECK(st.audio_ok == 1 && st.follow == 1);
    CHECK(st.active_cue == 1 && st.active_sentence == 0);
    CHECK(st.page == 0 && st.chapter_ended == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[0]) == 0);

    /* Opening while following snaps the page to the active sentence. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 0, 1) == 0);
    CHECK(st.active_cue == 4 && st.active_sentence == 2);
    CHECK(st.page == 1 && st.follow == 1 && st.chapter_ended == 0);
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    CHECK(st.active_cue == 9 && st.active_sentence == 6);
    CHECK(st.page == 2 && st.follow == 1);

    /* Not following: highlight still reflects the clock, page stays 0. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 0, 0) == 0);
    CHECK(st.follow == 0 && st.page == 0);
    CHECK(st.active_cue == 4 && st.active_sentence == 2);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[2]) == 0);

    /* Open before start, at end and after end. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 0, "main", 0, 1) == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.chapter_ended == 0 && st.follow == 1 && st.page == 0);
    CHECK(ra_state_open_chapter(&st, &g_fix, 50000, "main", 0, 1) == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.chapter_ended == 1 && st.page == 0 && st.media_ms == 50000);
    CHECK(ra_state_open_chapter(&st, &g_fix, 59999, "main", 0, 1) == 0);
    CHECK(st.chapter_ended == 1 && st.active_cue == -1);
    CHECK(ra_state_open_chapter(&st, &g_fix, -500, "main", 1, 1) == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.chapter_ended == 0 && st.media_ms == -500 && st.playing == 1);

    /* Resume helper: before start -> start; at/after end -> end. */
    CHECK(ra_chapter_resume_ms(NULL, 1234) == 0);
    CHECK(ra_chapter_resume_ms(&g_fix, (-2147483647 - 1)) == 1000);
    CHECK(ra_chapter_resume_ms(&g_fix, -500) == 1000);
    CHECK(ra_chapter_resume_ms(&g_fix, 0) == 1000);
    CHECK(ra_chapter_resume_ms(&g_fix, 999) == 1000);
    CHECK(ra_chapter_resume_ms(&g_fix, 1000) == 1000);
    CHECK(ra_chapter_resume_ms(&g_fix, 1001) == 1001);
    CHECK(ra_chapter_resume_ms(&g_fix, 34999) == 34999);
    CHECK(ra_chapter_resume_ms(&g_fix, 35000) == 35000);
    CHECK(ra_chapter_resume_ms(&g_fix, 49999) == 49999);
    CHECK(ra_chapter_resume_ms(&g_fix, 50000) == 50000);
    CHECK(ra_chapter_resume_ms(&g_fix, 60000) == 50000);
    CHECK(ra_chapter_resume_ms(&g_fix, 0x7fffffff) == 50000);

    /* Save in text, restore in text. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 0, 1) == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 1 && strcmp(pos.text_id, g_fix.text_id[2]) == 0);
    CHECK(strcmp(pos.chapter_id, "ch01") == 0 && pos.media_ms == 12000);
    CHECK(ra_state_open_chapter(&st, &g_fix,
                                ra_chapter_resume_ms(&g_fix, pos.media_ms),
                                "main", 0, 1) == 0);
    CHECK(st.active_sentence == 2 && st.page == 1 && st.chapter_ended == 0);

    /* Save in a gap (35000), restore at the gap. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 35000, "main", 0, 1) == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0');
    CHECK(pos.media_ms == 35000);
    CHECK(ra_chapter_resume_ms(&g_fix, pos.media_ms) == 35000);
    CHECK(ra_state_open_chapter(&st, &g_fix,
                                ra_chapter_resume_ms(&g_fix, pos.media_ms),
                                "main", 0, 1) == 0);
    CHECK(st.media_ms == 35000 && st.active_sentence == -1);
    CHECK(st.active_cue == -1 && st.page == 0 && st.follow == 1);

    /* Restore at/after the end resumes ended. */
    CHECK(ra_chapter_resume_ms(&g_fix, 60000) == 50000);
    CHECK(ra_state_open_chapter(&st, &g_fix, 50000, "main", 0, 1) == 0);
    CHECK(st.chapter_ended == 1 && st.active_sentence == -1);
    CHECK(st.page == 0 && st.follow == 1);
}

/* ---- Follow-mode timeline, boundaries, pause/play idempotence ----------- */

static void test_follow_boundaries_and_end(void)
{
    ra_state_t st;
    ra_position_t pos;
    uint32_t chg;

    CHECK(ra_state_open_chapter(&st, &g_fix, 1000, "main", 0, 1) == 0);
    CHECK(st.active_cue == 0 && st.active_sentence == -1 && st.page == 0);

    /* Same gap, only playing flag changes: no state-change bits. */
    chg = ra_state_update(&st, "main", 1500, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(st.playing == 1 && st.page == 0 && st.follow == 1);
    chg = ra_state_update(&st, "main", 1999, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 1999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* start included: 2000 enters cue 1 (s0, page 0). */
    chg = ra_state_update(&st, "main", 2000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 1 && st.active_sentence == 0);
    CHECK(st.page == 0 && st.follow == 1);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[0]) == 0);

    chg = ra_state_update(&st, "main", 4999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* Pause / resume at the same clock: no bits, no page flapping. */
    chg = ra_state_update(&st, "main", 4999, 0);
    CHECK(chg == RA_CHANGE_NONE && st.playing == 0 && st.page == 0);
    chg = ra_state_update(&st, "main", 4999, 0);
    CHECK(chg == RA_CHANGE_NONE && st.playing == 0 && st.page == 0);
    chg = ra_state_update(&st, "main", 4999, 1);
    CHECK(chg == RA_CHANGE_NONE && st.playing == 1 && st.page == 0);

    /* end excluded: 5000 moves to cue 2 (s1), same page -> no PAGE. */
    chg = ra_state_update(&st, "main", 5000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 2 && st.active_sentence == 1 && st.page == 0);
    chg = ra_state_update(&st, "main", 8999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 9000: unmatched cue clears highlight, page stays 0. */
    chg = ra_state_update(&st, "main", 9000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 3 && st.active_sentence == -1);
    CHECK(st.page == 0 && st.follow == 1);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 9000);
    chg = ra_state_update(&st, "main", 10999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 11000: s2 is on page 1 -> page crosses exactly here. */
    chg = ra_state_update(&st, "main", 11000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 4 && st.active_sentence == 2 && st.page == 1);
    chg = ra_state_update(&st, "main", 15999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 16000: explicit gap clears highlight but does not change page. */
    chg = ra_state_update(&st, "main", 16000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 5 && st.active_sentence == -1);
    CHECK(st.page == 1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 17999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* s3, s4 both on page 1: cue+highlight changes, no PAGE. */
    chg = ra_state_update(&st, "main", 18000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 6 && st.active_sentence == 3 && st.page == 1);
    chg = ra_state_update(&st, "main", 21999, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 22000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 7 && st.active_sentence == 4 && st.page == 1);
    chg = ra_state_update(&st, "main", 25999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 26000: s5 on page 2 -> PAGE. s6 also page 2 -> no PAGE. */
    chg = ra_state_update(&st, "main", 26000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 8 && st.active_sentence == 5 && st.page == 2);
    chg = ra_state_update(&st, "main", 29999, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 30000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 9 && st.active_sentence == 6 && st.page == 2);
    chg = ra_state_update(&st, "main", 33999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 34000: implicit gap after last text cue clears highlight, no PAGE. */
    chg = ra_state_update(&st, "main", 34000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.page == 2 && st.follow == 1);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' &&
          pos.media_ms == 34000);
    chg = ra_state_update(&st, "main", 34000, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 36000: unmatched cue (-1 -> 10), highlight already clear: CUE only. */
    chg = ra_state_update(&st, "main", 36000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 10 && st.active_sentence == -1 && st.page == 2);
    chg = ra_state_update(&st, "main", 39999, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* 40000: implicit gap: CUE only. 42000: gap cue: CUE only. */
    chg = ra_state_update(&st, "main", 40000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 2);
    chg = ra_state_update(&st, "main", 42000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 11 && st.active_sentence == -1 && st.page == 2);
    chg = ra_state_update(&st, "main", 44000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 2);

    /* 50000: media_ms >= end_ms -> chapter_ended, highlight stays clear. */
    chg = ra_state_update(&st, "main", 50000, 1);
    CHECK(chg == RA_CHANGE_ENDED);
    CHECK(st.chapter_ended == 1 && st.active_cue == -1 &&
          st.active_sentence == -1 && st.page == 2 && st.follow == 1);
    chg = ra_state_update(&st, "main", 50000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 55555, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(st.chapter_ended == 1 && st.page == 2);

    /* Walking back below end clears the ended flag; crossing again sets it. */
    chg = ra_state_update(&st, "main", 49999, 1);
    CHECK(chg == RA_CHANGE_ENDED);
    CHECK(st.chapter_ended == 0 && st.follow == 1 && st.page == 2);
    chg = ra_state_update(&st, "main", 55000, 1);
    CHECK(chg == RA_CHANGE_ENDED);
    CHECK(st.chapter_ended == 1 && st.active_cue == -1 && st.page == 2);

    /* Separate check of PAUSED pause repeated and end boundary from 49999. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 49999, "main", 1, 1) == 0);
    CHECK(st.chapter_ended == 0 && st.active_cue == -1 && st.page == 0);
    chg = ra_state_update(&st, "main", 49999, 1);
    CHECK(chg == RA_CHANGE_NONE && st.chapter_ended == 0);
    chg = ra_state_update(&st, "main", 50000, 1);
    CHECK(chg == RA_CHANGE_ENDED && st.chapter_ended == 1);
    chg = ra_state_update(&st, "main", 50000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 59999, 1);
    CHECK(chg == RA_CHANGE_NONE && st.chapter_ended == 1);
}

/* ---- Gaps, unmatched ranges and backwards seeks ------------------------- */

static void test_gaps_unmatched_and_backwards(void)
{
    ra_state_t st;
    ra_position_t pos;
    uint32_t chg;

    /* Beyond chapter end (also beyond audio duration): flag ended. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    CHECK(st.active_cue == 9 && st.active_sentence == 6 && st.page == 2);
    chg = ra_state_update(&st, "main", 55000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_ENDED));
    CHECK(st.chapter_ended == 1 && st.active_cue == -1 &&
          st.active_sentence == -1 && st.page == 2 && st.follow == 1);
    chg = ra_state_update(&st, "main", 90000, 1);
    CHECK(chg == RA_CHANGE_NONE && st.chapter_ended == 1);

    /* Backward seek: earlier cue, earlier sentence, earlier page. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 4 && st.active_sentence == 2 && st.page == 1);
    chg = ra_state_update(&st, "main", 3000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 1 && st.active_sentence == 0 && st.page == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 1 && pos.media_ms == 3000);
    CHECK(strcmp(pos.text_id, g_fix.text_id[0]) == 0);
    /* Back into the opening gap: page 0 unchanged. */
    chg = ra_state_update(&st, "main", 1000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 0 && st.active_sentence == -1 && st.page == 0);
    chg = ra_state_update(&st, "main", 3100, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 1 && st.active_sentence == 0 && st.page == 0);
    CHECK(st.follow == 1);

    /* Unmatched and gaps while following: highlight clears, page stays 0. */
    chg = ra_state_update(&st, "main", 9000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 3 && st.active_sentence == -1 &&
          st.page == 0 && st.follow == 1);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 9000);
    chg = ra_state_update(&st, "main", 9000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 10000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 17000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 5 && st.active_sentence == -1 && st.page == 0);
    chg = ra_state_update(&st, "main", 34000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == -1 && st.page == 0 && st.follow == 1);
    chg = ra_state_update(&st, "main", 35000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 37000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 10 && st.active_sentence == -1 && st.page == 0);
    chg = ra_state_update(&st, "main", 42500, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 11 && st.page == 0);
    chg = ra_state_update(&st, "main", 45000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == -1 && st.page == 0 && st.follow == 1);

    /* Gap while on page 2: page is not forced back to an earlier page. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    CHECK(st.page == 2);
    chg = ra_state_update(&st, "main", 17000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 2 && st.follow == 1);
    chg = ra_state_update(&st, "main", 17000, 1);
    CHECK(chg == RA_CHANGE_NONE && st.page == 2);
    chg = ra_state_update(&st, "main", 18500, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_sentence == 3 && st.page == 1);
    chg = ra_state_update(&st, "main", 34500, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 1);
    chg = ra_state_update(&st, "main", 35000, 1);
    CHECK(chg == RA_CHANGE_NONE && st.page == 1);
    chg = ra_state_update(&st, "main", 36500, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 10 && st.active_sentence == -1 && st.page == 1);
    chg = ra_state_update(&st, "main", 42500, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 11 && st.page == 1);
    chg = ra_state_update(&st, "main", 45000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == -1 && st.page == 1 && st.follow == 1);
}

/* ---- Audio identity mismatch / re-match --------------------------------- */

static void test_audio_mismatch(void)
{
    ra_state_t st;
    ra_position_t pos;
    uint32_t chg;

    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    CHECK(st.audio_ok == 1 && st.follow == 1);
    CHECK(st.active_cue == 9 && st.active_sentence == 6 && st.page == 2);

    /* Wrong audio: disable follow, clear highlight, never adopt its clock. */
    chg = ra_state_update(&st, "other", 2000, 1);
    CHECK(chg == (RA_CHANGE_AUDIO | RA_CHANGE_FOLLOW |
                  RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.audio_ok == 0 && st.follow == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.page == 2 && st.media_ms == 31000 && st.chapter_ended == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0');
    CHECK(strcmp(pos.chapter_id, "ch01") == 0 && pos.media_ms == 31000);

    chg = ra_state_update(&st, "other", 2000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(st.page == 2 && st.media_ms == 31000);
    chg = ra_state_update(&st, NULL, 3000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "", 3000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);

    /* Re-match: audio_ok returns, highlight appears, follow stays off. */
    chg = ra_state_update(&st, "main", 3000, 1);
    CHECK(chg == (RA_CHANGE_AUDIO | RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.audio_ok == 1 && st.follow == 0);
    CHECK(st.active_cue == 1 && st.active_sentence == 0);
    CHECK(st.page == 2 && st.media_ms == 3000 && st.chapter_ended == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[0]) == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 1 && strcmp(pos.text_id, g_fix.text_id[0]) == 0);
    CHECK(pos.media_ms == 3000);

    chg = ra_state_update(&st, "main", 3000, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* Clock advances while unfollowed: highlight follows, page does not. */
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 4 && st.active_sentence == 2);
    CHECK(st.page == 2 && st.follow == 0);

    /* Follow restores the playhead page and following. */
    chg = ra_state_follow_now(&st);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 27000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 8 && st.active_sentence == 5 && st.page == 2);

    /* Mismatch while already in a gap: only AUDIO|FOLLOW bits. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 35000, "main", 0, 1) == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 35000, 0);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "other", 35000, 0);
    CHECK(chg == (RA_CHANGE_AUDIO | RA_CHANGE_FOLLOW));
    CHECK(st.audio_ok == 0 && st.follow == 0 && st.page == 0);
    chg = ra_state_update(&st, "other", 35000, 0);
    CHECK(chg == RA_CHANGE_NONE);
    chg = ra_state_update(&st, "main", 35000, 1);
    CHECK(chg == RA_CHANGE_AUDIO);
    CHECK(st.audio_ok == 1 && st.follow == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 0);
    chg = ra_state_update(&st, "main", 35000, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* Open with wrong audio, then matching snapshot arrives. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 3000, "other", 0, 1) == 0);
    CHECK(st.audio_ok == 0 && st.follow == 0 && st.has_audio == 1);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 0);
    chg = ra_state_update(&st, "main", 3000, 0);
    CHECK(chg == (RA_CHANGE_AUDIO | RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.audio_ok == 1 && st.follow == 0);
    CHECK(st.active_cue == 1 && st.active_sentence == 0 && st.page == 0);
    chg = ra_state_update(&st, "main", 26000, 0);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_sentence == 5 && st.page == 0 && st.follow == 0);
    chg = ra_state_follow_now(&st);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 2 && st.follow == 1);
    chg = ra_state_update(&st, "main", 9000, 0);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 3 && st.active_sentence == -1 && st.page == 2);
    chg = ra_state_update(&st, "main", 2000, 0);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 1 && st.active_sentence == 0 && st.page == 0);
}

/* ---- Browsing, goto, Follow --------------------------------------------- */

static void test_browse_and_follow_now(void)
{
    ra_state_t st;
    uint32_t chg;

    ra_state_init(&st);
    CHECK(ra_state_browse(&st, 1) == RA_CHANGE_NONE);
    CHECK(ra_state_browse(NULL, 1) == RA_CHANGE_NONE);
    CHECK(ra_state_goto_page(&st, 0) == RA_CHANGE_NONE);
    CHECK(ra_state_goto_page(NULL, 0) == RA_CHANGE_NONE);
    CHECK(ra_state_follow_now(&st) == RA_CHANGE_NONE);
    CHECK(ra_state_follow_now(NULL) == RA_CHANGE_NONE);

    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 0, 1) == 0);
    CHECK(st.page == 1 && st.follow == 1 && st.active_sentence == 2);

    chg = ra_state_browse(&st, 0);
    CHECK(chg == RA_CHANGE_NONE && st.page == 1 && st.follow == 1);

    /* Browsing to another page clears follow. */
    chg = ra_state_browse(&st, 1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 2 && st.follow == 0);
    /* Clamped move at the edge is not a page change: follow already 0. */
    chg = ra_state_browse(&st, 1);
    CHECK(chg == RA_CHANGE_NONE && st.page == 2 && st.follow == 0);
    chg = ra_state_browse(&st, -1);
    CHECK(chg == RA_CHANGE_PAGE);
    CHECK(st.page == 1 && st.follow == 0);
    chg = ra_state_browse(&st, 1000);
    CHECK(chg == RA_CHANGE_PAGE);
    CHECK(st.page == 2 && st.follow == 0);

    /* goto_page: same page is a no-op; another page changes and unfollows. */
    chg = ra_state_goto_page(&st, 2);
    CHECK(chg == RA_CHANGE_NONE && st.page == 2 && st.follow == 0);
    chg = ra_state_goto_page(&st, 0);
    CHECK(chg == RA_CHANGE_PAGE);
    CHECK(st.page == 0 && st.follow == 0);
    chg = ra_state_goto_page(&st, -1);
    CHECK(chg == RA_CHANGE_NONE && st.page == 0);
    chg = ra_state_goto_page(&st, 3);
    CHECK(chg == RA_CHANGE_NONE && st.page == 0);
    chg = ra_state_goto_page(&st, 100);
    CHECK(chg == RA_CHANGE_NONE && st.page == 0);

    /* While browsing, the clock updates highlight but never flips the page. */
    chg = ra_state_update(&st, "main", 31000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 0 && st.follow == 0 && st.active_sentence == 6);
    chg = ra_state_update(&st, "main", 31000, 1);
    CHECK(chg == RA_CHANGE_NONE);

    /* follow_now returns to the playhead page and re-enables follow. */
    chg = ra_state_follow_now(&st);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 2 && st.follow == 1);
    chg = ra_state_follow_now(&st);
    CHECK(chg == RA_CHANGE_NONE && st.page == 2 && st.follow == 1);

    /* goto_page to the current page while following keeps follow on. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    CHECK(st.page == 2 && st.follow == 1);
    CHECK(ra_state_goto_page(&st, 2) == RA_CHANGE_NONE);
    CHECK(st.page == 2 && st.follow == 1);
    chg = ra_state_goto_page(&st, 1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 0);
    chg = ra_state_update(&st, "main", 12000, 0);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 1 && st.follow == 0 && st.active_sentence == 2);
    /* follow_now here: page already the playhead page, only FOLLOW changes. */
    chg = ra_state_follow_now(&st);
    CHECK(chg == RA_CHANGE_FOLLOW);
    CHECK(st.page == 1 && st.follow == 1);

    chg = ra_state_browse(&st, 0);
    CHECK(chg == RA_CHANGE_NONE && st.page == 1 && st.follow == 1);
    chg = ra_state_browse(&st, 999);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 2 && st.follow == 0);
    chg = ra_state_browse(&st, -999);
    CHECK(chg == RA_CHANGE_PAGE);
    CHECK(st.page == 0 && st.follow == 0);

    /* follow_now in a gap: page unchanged (no active sentence), follow on. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    chg = ra_state_update(&st, "main", 17000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 2 && st.follow == 1);
    chg = ra_state_browse(&st, -1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 0);
    chg = ra_state_follow_now(&st);
    CHECK(chg == RA_CHANGE_FOLLOW);
    CHECK(st.page == 1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 17000, 1);
    CHECK(chg == RA_CHANGE_NONE && st.page == 1);
    /* Active sentence returns on a page that already matches: no PAGE. */
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 1 && st.follow == 1 && st.active_sentence == 2);

    /* follow_now in an unmatched range: same rule. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 31000, "main", 0, 1) == 0);
    chg = ra_state_update(&st, "main", 9000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 2 && st.follow == 1 && st.active_sentence == -1);
    chg = ra_state_browse(&st, -1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 0);
    chg = ra_state_follow_now(&st);
    CHECK(chg == RA_CHANGE_FOLLOW);
    CHECK(st.page == 1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 9000, 1);
    CHECK(chg == RA_CHANGE_NONE && st.page == 1);
}

/* ---- Tap sentence ------------------------------------------------------- */

static void test_tap_sentence(void)
{
    ra_state_t st;
    ra_position_t pos;
    int32_t target;
    uint32_t chg;

    ra_state_init(&st);
    target = -123;
    CHECK(ra_state_tap_sentence(&st, 0, &target) == 0);
    CHECK(target == -123);
    CHECK(ra_state_tap_sentence(NULL, 0, &target) == 0);
    CHECK(target == -123);

    /* Open at s0, page 0, following; then browse to page 1 (unfollows). */
    CHECK(ra_state_open_chapter(&st, &g_fix, 3000, "main", 0, 1) == 0);
    chg = ra_state_browse(&st, 1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 0);
    CHECK(st.active_cue == 1 && st.active_sentence == 0);
    CHECK(st.media_ms == 3000 && st.chapter_ended == 0);

    /* Tap s5 (cue 8 starts at 26000, page 2): request only, no optimistic
     * highlight or clock change. */
    target = -123;
    CHECK(ra_state_tap_sentence(&st, 5, &target) == 1);
    CHECK(target == 26000);
    CHECK(st.follow == 1 && st.page == 2);
    CHECK(st.active_cue == 1 && st.active_sentence == 0);
    CHECK(st.media_ms == 3000 && st.chapter_ended == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[0]) == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 1 && pos.media_ms == 3000);
    CHECK(strcmp(pos.text_id, g_fix.text_id[0]) == 0);

    /* Authoritative readback at the requested time completes the seek. */
    chg = ra_state_update(&st, "main", target, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 8 && st.active_sentence == 5);
    CHECK(st.page == 2 && st.follow == 1 && st.media_ms == 26000);

    /* Invalid sentences: no change. */
    target = -123;
    CHECK(ra_state_tap_sentence(&st, -1, &target) == 0);
    CHECK(ra_state_tap_sentence(&st, 8, &target) == 0);
    CHECK(ra_state_tap_sentence(&st, 100, &target) == 0);
    CHECK(target == -123);
    CHECK(st.follow == 1 && st.page == 2 && st.active_sentence == 5);
    CHECK(st.media_ms == 26000);

    /* Unmatched sentence s7: no seek, state untouched (including follow). */
    chg = ra_state_browse(&st, -1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 0);
    target = -777;
    CHECK(ra_state_tap_sentence(&st, 7, &target) == 0);
    CHECK(target == -777);
    CHECK(st.follow == 0 && st.page == 1);
    CHECK(st.active_cue == 8 && st.active_sentence == 5);
    CHECK(st.media_ms == 26000);

    /* Tapping from a gap: page shows the sentence, highlight waits. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 35000, "main", 0, 1) == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1 && st.page == 0);
    chg = ra_state_browse(&st, 2);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 2 && st.follow == 0);
    target = -123;
    CHECK(ra_state_tap_sentence(&st, 2, &target) == 1);
    CHECK(target == 11000);
    CHECK(st.follow == 1 && st.page == 1);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.media_ms == 35000);
    chg = ra_state_update(&st, "main", 11000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 4 && st.active_sentence == 2 && st.page == 1);

    /* Tapping after chapter end requests a seek and clears ended on readback. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 50000, "main", 0, 1) == 0);
    CHECK(st.chapter_ended == 1 && st.page == 0 && st.active_cue == -1);
    target = -123;
    CHECK(ra_state_tap_sentence(&st, 5, &target) == 1);
    CHECK(target == 26000);
    CHECK(st.follow == 1 && st.page == 2);
    CHECK(st.active_sentence == -1 && st.media_ms == 50000);
    CHECK(st.chapter_ended == 1);
    chg = ra_state_update(&st, "main", target, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_ENDED));
    CHECK(st.chapter_ended == 0 && st.active_cue == 8 &&
          st.active_sentence == 5 && st.page == 2);

    /* NULL target output: still performs the request. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 3000, "main", 0, 1) == 0);
    CHECK(ra_state_tap_sentence(&st, 5, NULL) == 1);
    CHECK(st.follow == 1 && st.page == 2);
    CHECK(st.active_sentence == 0 && st.media_ms == 3000);
}

/* ---- Rewind 15 seconds -------------------------------------------------- */

static void test_rewind_15(void)
{
    ra_state_t st;
    int32_t target;
    uint32_t chg;

    ra_state_init(&st);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 0);
    CHECK(target == -123);
    CHECK(ra_state_rewind_15(NULL, &target) == 0);
    CHECK(target == -123);

    /* 30000 -> 15000; state is a request: clock/highlight/page wait. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 30000, "main", 0, 1) == 0);
    CHECK(st.active_cue == 9 && st.active_sentence == 6 && st.page == 2);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 15000);
    CHECK(st.follow == 1 && st.page == 2);
    CHECK(st.media_ms == 30000 && st.active_cue == 9 &&
          st.active_sentence == 6 && st.chapter_ended == 0);
    chg = ra_state_update(&st, "main", target, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.active_cue == 4 && st.active_sentence == 2 && st.page == 1);
    CHECK(st.media_ms == 15000);

    /* Rewind while browsing re-enables follow; page updates on readback. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 30000, "main", 0, 1) == 0);
    chg = ra_state_browse(&st, -1);
    CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
    CHECK(st.page == 1 && st.follow == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 15000 && st.follow == 1 && st.page == 1);
    CHECK(st.active_sentence == 6 && st.media_ms == 30000);
    chg = ra_state_update(&st, "main", target, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.active_cue == 4 && st.active_sentence == 2 && st.page == 1);

    /* Clamping to zero. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 5000, "main", 0, 0) == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 0 && st.follow == 1);
    CHECK(ra_state_open_chapter(&st, &g_fix, 15000, "main", 0, 0) == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 0);
    CHECK(ra_state_open_chapter(&st, &g_fix, 15001, "main", 0, 0) == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 1);
    CHECK(ra_state_open_chapter(&st, &g_fix, 0, "main", 0, 0) == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 0);
    CHECK(ra_state_open_chapter(&st, &g_fix, -2000, "main", 0, 0) == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 0);
    CHECK(st.media_ms == -2000 && st.chapter_ended == 0);

    /* After chapter end, rewind uses the last authoritative position. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 50000, "main", 0, 0) == 0);
    CHECK(st.chapter_ended == 1);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 35000 && st.follow == 1);
    CHECK(st.media_ms == 50000 && st.chapter_ended == 1 && st.page == 0);
    CHECK(ra_state_open_chapter(&st, &g_fix, 60000, "main", 0, 0) == 0);
    target = -123;
    CHECK(ra_state_rewind_15(&st, &target) == 1);
    CHECK(target == 45000 && st.follow == 1);

    /* NULL target pointer is allowed when a chapter exists. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 30000, "main", 0, 0) == 0);
    CHECK(ra_state_rewind_15(&st, NULL) == 1);
    CHECK(st.follow == 1 && st.page == 0 && st.media_ms == 30000);
}

/* ---- Position snapshot, active text, idempotence ------------------------ */

static void test_position_and_active_text(void)
{
    ra_state_t st;
    ra_position_t pos;
    uint32_t chg;

    ra_state_init(&st);
    CHECK(ra_state_position(&st, &pos) < 0);
    CHECK(ra_state_position(NULL, &pos) < 0);
    CHECK(ra_state_position(&st, NULL) < 0);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);

    CHECK(ra_state_open_chapter(&st, &g_fix, 3000, "main", 0, 1) == 0);
    CHECK(ra_state_position(NULL, &pos) < 0);
    CHECK(ra_state_position(&st, NULL) < 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(strcmp(pos.chapter_id, "ch01") == 0);
    CHECK(pos.has_text == 1 && pos.media_ms == 3000);
    CHECK(strcmp(pos.text_id, g_fix.text_id[0]) == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[0]) == 0);

    /* In text on another page. */
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.page == 1);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 1 && pos.media_ms == 12000);
    CHECK(strcmp(pos.text_id, g_fix.text_id[2]) == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), g_fix.text_id[2]) == 0);

    /* In explicit gap: no text, media_ms still the playhead. */
    chg = ra_state_update(&st, "main", 17000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(strcmp(pos.chapter_id, "ch01") == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 17000);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);

    /* In unmatched range: cue index changes, highlight was already clear. */
    chg = ra_state_update(&st, "main", 9500, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == 3 && st.active_sentence == -1);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 9500);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);

    /* In implicit gap: cue index changes, highlight already clear. */
    chg = ra_state_update(&st, "main", 35000, 1);
    CHECK(chg == RA_CHANGE_CUE);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 35000);
    chg = ra_state_update(&st, "main", 52000, 1);
    CHECK(chg == RA_CHANGE_ENDED);
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 52000);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);

    /* Snapshot never encodes the page: browsing leaves it untouched. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 3000, "main", 0, 1) == 0);
    CHECK(ra_state_position(&st, &pos) == 0);
    {
        ra_position_t before = pos;
        chg = ra_state_browse(&st, 1);
        CHECK(chg == (RA_CHANGE_PAGE | RA_CHANGE_FOLLOW));
        CHECK(st.page == 1);
        CHECK(ra_state_position(&st, &pos) == 0);
        CHECK(memcmp(&before, &pos, sizeof(pos)) == 0);
    }

    /* Mismatched audio clears text from the snapshot. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 0, 1) == 0);
    chg = ra_state_update(&st, "other", 45000, 1);
    CHECK(chg == (RA_CHANGE_AUDIO | RA_CHANGE_FOLLOW |
                  RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(ra_state_position(&st, &pos) == 0);
    CHECK(pos.has_text == 0 && pos.text_id[0] == '\0' && pos.media_ms == 12000);
    CHECK(strcmp(pos.chapter_id, "ch01") == 0);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);
}

static void test_idempotent_feed(void)
{
    ra_state_t st;
    ra_state_t copy;
    uint32_t chg;

    /* Feeding the identical snapshot repeatedly changes nothing. */
    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 1, 1) == 0);
    CHECK(st.active_cue == 4 && st.active_sentence == 2 && st.page == 1);
    copy = st;
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);

    /* Pausing at the same millisecond twice: no bits, no state drift. */
    chg = ra_state_update(&st, "main", 12000, 0);
    CHECK(chg == RA_CHANGE_NONE);
    copy = st;
    CHECK(st.playing == 0 && st.page == 1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 12000, 0);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);
    chg = ra_state_update(&st, "main", 12000, 0);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);

    /* Playing again at the same ms also produces no spurious change. */
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    copy = st;
    CHECK(st.playing == 1 && st.page == 1 && st.follow == 1);
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);

    /* Replaying the same seek result twice: first changes, second is a no-op. */
    chg = ra_state_update(&st, "main", 27000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.page == 2 && st.active_sentence == 5);
    copy = st;
    chg = ra_state_update(&st, "main", 27000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);

    /* Gap repeated: highlight cleared once, page stays, replays are no-ops. */
    chg = ra_state_update(&st, "main", 34500, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.page == 2 && st.follow == 1 && st.active_sentence == -1);
    copy = st;
    for (int i = 0; i < 3; i++) {
        chg = ra_state_update(&st, "main", 34500, 1);
        CHECK(chg == RA_CHANGE_NONE);
        CHECK(memcmp(&st, &copy, sizeof(st)) == 0);
    }

    /* Replaying a backwards seek: second identical snapshot is a no-op. */
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.page == 1);
    copy = st;
    chg = ra_state_update(&st, "main", 12000, 1);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);
    CHECK(st.page == 1 && st.follow == 1);

    /* Pause/resume re-anchor at a new position is just the next snapshot. */
    chg = ra_state_update(&st, "main", 18500, 0);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT));
    CHECK(st.playing == 0 && st.active_sentence == 3 && st.page == 1);
    copy = st;
    chg = ra_state_update(&st, "main", 18500, 0);
    CHECK(chg == RA_CHANGE_NONE);
    CHECK(memcmp(&st, &copy, sizeof(st)) == 0);
    chg = ra_state_update(&st, "main", 26500, 1);
    CHECK(chg == (RA_CHANGE_CUE | RA_CHANGE_HIGHLIGHT | RA_CHANGE_PAGE));
    CHECK(st.playing == 1 && st.active_sentence == 5 && st.page == 2);
}

static void test_state_clear(void)
{
    ra_state_t st;
    ra_position_t pos;

    CHECK(ra_state_open_chapter(&st, &g_fix, 12000, "main", 1, 1) == 0);
    ra_state_clear(&st);
    CHECK(st.chapter == NULL);
    CHECK(st.media_ms == 0);
    CHECK(st.active_cue == -1 && st.active_sentence == -1);
    CHECK(st.page == 0 && st.follow == 0 && st.playing == 0);
    CHECK(st.audio_ok == 0 && st.chapter_ended == 0 && st.has_audio == 0);
    CHECK(ra_state_position(&st, &pos) < 0);
    CHECK(strcmp(ra_state_active_text_id(&st), "") == 0);
    CHECK(ra_state_update(&st, "main", 3000, 1) == RA_CHANGE_NONE);
    ra_state_clear(NULL);
    ra_state_init(NULL);
}

static void test_repeated_cues(void)
{
    static ra_chapter_t c;
    ra_state_t st;
    int32_t target = -1;

    /* leaf-duet moved/repeated passages: the same sentence can be narrated again
     * later. It must be accepted, select the sentence at the later cue, and keep
     * the first chronological cue as the tap-to-seek target. */
    CHECK(ra_chapter_init(&c, "rep", "Repeated", "main", 10000u, 0u, 10000u) == 0);
    CHECK(ra_chapter_add_sentence(&c, "First repeated line.") == 0);
    CHECK(ra_chapter_add_sentence(&c, "Second line.") == 1);
    CHECK(ra_chapter_finish(&c) == 0);
    CHECK(ra_chapter_add_cue(&c, c.text_id[0], 1000u, 2000u, RA_CUE_TEXT) == 0);
    CHECK(ra_chapter_add_cue(&c, c.text_id[1], 2000u, 3000u, RA_CUE_TEXT) == 1);
    CHECK(ra_chapter_add_cue(&c, c.text_id[0], 5000u, 6000u, RA_CUE_TEXT) == 2);
    CHECK(ra_chapter_add_cue(&c, "-", 6000u, 6500u, RA_CUE_GAP) == 3);
    CHECK(ra_chapter_add_cue(&c, c.text_id[0], 7000u, 8000u, RA_CUE_TEXT) == 4);
    CHECK(ra_chapter_finish(&c) == 0);
    CHECK(c.cue_count == 5);
    CHECK(c.cues[0].sentence == 0 && c.cues[2].sentence == 0 && c.cues[4].sentence == 0);
    CHECK(c.sentence_cue[0] == 0);   /* first chronological cue */
    CHECK(ra_cue_at(&c, 5500) == 2);
    CHECK(ra_cue_at(&c, 7500) == 4);

    CHECK(ra_state_open_chapter(&st, &c, 5200, "main", 1, 1) == 0);
    CHECK(st.active_cue == 2 && st.active_sentence == 0);
    CHECK(st.page == 0);
    CHECK(ra_state_tap_sentence(&st, 0, &target) == 1 && target == 1000);
    /* fade through gap -> highlight clears; later repeat highlights again */
    CHECK((ra_state_update(&st, "main", 6200, 1) & RA_CHANGE_HIGHLIGHT) != 0);
    CHECK(st.active_cue == 3 && st.active_sentence == -1);
    CHECK((ra_state_update(&st, "main", 7200, 1) & RA_CHANGE_HIGHLIGHT) != 0);
    CHECK(st.active_cue == 4 && st.active_sentence == 0);
}

/* ---- Runner ------------------------------------------------------------- */

typedef struct {
    const char *name;
    void (*fn)(void);
} test_case_t;

static void test_words(void)
{
    static const char *lines[] = {
        "The Lantern Keeper   stood  still.",
        "  A   SECOND   line  ",
        "Punctuation, kept! \xc3\x9c" "n\xc3\xaf" "code stays.",
        "Fourth sentence.",
        "Fifth sentence.",
        "Sixth sentence.",
        "Seventh sentence.",
        "Eighth sentence, never narrated."
    };
    static ra_chapter_t ch;
    uint32_t s = 0, e = 0;

    /* Words: runs of non-ASCII-whitespace bytes. */
    CHECK(ra_word_count(lines[0]) == 5);
    CHECK(ra_word_count(lines[1]) == 3);
    CHECK(ra_word_count("") == 0);
    CHECK(ra_word_count(NULL) == 0);
    CHECK(ra_word_span(lines[0], 3, &s, &e) == 1 && s == 21 && e == 26);
    CHECK(ra_word_span(lines[1], 0, &s, &e) == 1 && s == 2 && e == 3);
    CHECK(ra_word_span(lines[0], 5, &s, &e) == 0);

    /* No package words: the cue is shared by length. The(4) Lantern(8)
     * Keeper(7) stood(6) still.(10) = 35 over cue 1 (2000..5000). */
    memcpy(&ch, &g_fix, sizeof ch);
    CHECK(ra_word_start_ms(&ch, 1, lines[0], 0) == 2000);
    CHECK(ra_word_start_ms(&ch, 1, lines[0], 1) == 2000 + 4 * 3000 / 35);
    CHECK(ra_word_start_ms(&ch, 1, lines[0], 4) == 2000 + 25 * 3000 / 35);
    CHECK(ra_word_start_ms(&ch, 1, lines[0], 5) == -1);
    CHECK(ra_word_at(&ch, 1, lines[0], 2000) == 0);
    CHECK(ra_word_at(&ch, 1, lines[0], 2342) == 1);
    CHECK(ra_word_at(&ch, 1, lines[0], 2341) == 0);
    CHECK(ra_word_at(&ch, 1, lines[0], 4999) == 4);
    CHECK(ra_word_at(&ch, 1, lines[0], 5000) == -1);
    CHECK(ra_word_at(&ch, 1, lines[0], 1999) == -1);
    CHECK(ra_word_at(&ch, 0, lines[0], 1500) == -1);    /* gap cue */
    CHECK(ra_word_at(&ch, 3, lines[0], 9500) == -1);    /* unmatched */
    /* UTF-8: a lead byte counts as one letter, punctuation adds a pause. */
    CHECK(ra_word_at(&ch, 4, lines[2], 11000) == 0);
    CHECK(ra_word_at(&ch, 4, lines[2], 15999) == 3);

    /* Package words: 0,200,400,800,1000 ms after the cue start. */
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 2000u, "000a0a140a") == 1);
    CHECK(ch.word_used == 5 && ch.cue_word[1] == 1);
    CHECK(ra_word_start_ms(&ch, 1, lines[0], 3) == 2800);
    CHECK(ra_word_at(&ch, 1, lines[0], 2199) == 0);
    CHECK(ra_word_at(&ch, 1, lines[0], 2200) == 1);
    CHECK(ra_word_at(&ch, 1, lines[0], 2799) == 2);
    CHECK(ra_word_at(&ch, 1, lines[0], 2800) == 3);
    CHECK(ra_word_at(&ch, 1, lines[0], 4999) == 4);
    /* A late first word: word 0 until it starts (never -1 inside the cue). */
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 5000u, "1E0505") == 2);
    CHECK(ra_word_at(&ch, 2, lines[1], 5100) == 0);
    CHECK(ra_word_at(&ch, 2, lines[1], 5700) == 1);
    /* Rejections leave the table as it was. */
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 2000u, "000a0a140a") == RA_ERR_DUPLICATE);
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 2001u, "00") == RA_ERR_UNKNOWN_ID);
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 1000u, "00") == RA_ERR_UNKNOWN_ID);
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 11000u, "0000") == RA_ERR_ARG);
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 11000u, "00zz0000") == RA_ERR_ARG);
    CHECK(ra_chapter_add_words(&ch, (const char *const *)lines, 11000u, "00ffffff") == RA_ERR_RANGE);
    CHECK(ch.word_used == 8 && ch.cue_word[4] == 0);
    CHECK(ra_word_at(&ch, 4, lines[2], 11000) == 0);    /* still shared by length */
    /* A fresh chapter carries no words. */
    CHECK(g_fix.word_used == 0 && g_fix.cue_word[1] == 0);
}

/* ---- Balanced line breaks ---------------------------------------------- */

/* A monospace label: 9 px per character (UTF-8 lead bytes). */
static int32_t mono9(const char *s, uint32_t len, void *ctx)
{
    int32_t w = 0;
    (void)ctx;
    for (uint32_t i = 0; i < len; i++)
        if (((uint8_t)s[i] & 0xC0) != 0x80) w += 9;
    return w;
}

/* First-fit line count at spaces, like the label's own wrap. */
static int greedy_lines(const char *t, int32_t max_w, int32_t *sq_gap)
{
    int lines = 1;
    uint32_t a = 0, i = 0, last_end = 0;
    *sq_gap = 0;
    for (;;) {
        uint32_t e = i;
        while (t[e] && t[e] != ' ') e++;
        if (mono9(t + a, e - a, NULL) > max_w && last_end > a) {
            int32_t g = max_w - mono9(t + a, last_end - a, NULL);
            *sq_gap += g * g;
            lines++;
            a = i;
        }
        last_end = e;
        if (!t[e]) break;
        i = e + 1;
    }
    return lines;
}

static void test_rag_breaks(void)
{
    static const char *const rows[] = {
        "The function of a thermostat-furnace system is to keep a building at a given temperature.",
        "We\xe2\x80\x99re always on the alert to see where delays occur in systems, how long they are, whether they are delays in information streams or in physical processes.",
        "And we are aware that some delays can be powerful policy levers.",
        ("Dana died quite unexpectedly in 2001\xe2\x80\x94" "before she completed this book."),
    };
    const int32_t W = 198;   /* 22 columns of Vibes Mono 14 */
    for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++) {
        const char *t = rows[r];
        int32_t sq_greedy, sq = 0;
        int k = greedy_lines(t, W, &sq_greedy);
        uint16_t br[RA_RAG_MAX_LINES];
        int n = ra_rag_breaks(t, W, k, mono9, NULL, br);
        CHECK(n == k - 1);
        if (n != k - 1) continue;
        uint32_t a = 0;
        for (int j = 0; j <= n; j++) {
            uint32_t e = j < n ? br[j] : (uint32_t)strlen(t);
            if (j < n) CHECK(t[e] == ' ' && e > a);
            CHECK(mono9(t + a, e - a, NULL) <= W);
            if (j < n) sq += (W - mono9(t + a, e - a, NULL)) * (W - mono9(t + a, e - a, NULL));
            if (j == n) CHECK(memchr(t + a, ' ', e - a) != NULL);   /* never one word alone */
            a = e + 1;
        }
        (void)sq;
    }
    /* The greedy wrap leaves "temperature." alone; the balanced one does not
     * and keeps five lines. */
    {
        uint16_t br[8];
        int32_t g;
        const char *t = rows[0];
        CHECK(greedy_lines(t, W, &g) == 5);
        CHECK(ra_rag_breaks(t, W, 5, mono9, NULL, br) == 4);
        CHECK(strcmp(t + br[3] + 1, "given temperature.") == 0);
    }
    /* Inputs it leaves to the label. */
    {
        uint16_t br[8];
        CHECK(ra_rag_breaks("one line", W, 1, mono9, NULL, br) == 0);
        CHECK(ra_rag_breaks("two  spaces here and there and more words to wrap", W, 3, mono9, NULL, br) == -1);
        CHECK(ra_rag_breaks("a line\nbreak inside and some more words here", W, 3, mono9, NULL, br) == -1);
        CHECK(ra_rag_breaks("supercalifragilisticexpialidocious word", W, 2, mono9, NULL, br) == -1);
        CHECK(ra_rag_breaks("too few words", W, 5, mono9, NULL, br) == -1);
        CHECK(ra_rag_breaks(" leading space and more words", W, 2, mono9, NULL, br) == -1);
        CHECK(ra_rag_breaks(NULL, W, 2, mono9, NULL, br) == -1);
    }
}

int main(void)
{
    static const test_case_t tests[] = {
        {"text_ids", test_text_ids},
        {"split_pages", test_split_pages},
        {"chapter_init_and_sentences", test_chapter_init_and_sentences},
        {"chapter_cues_and_finish", test_chapter_cues_and_finish},
        {"pages", test_pages},
        {"cue_lookup", test_cue_lookup},
        {"open_and_resume", test_open_and_resume},
        {"follow_boundaries_and_end", test_follow_boundaries_and_end},
        {"gaps_unmatched_and_backwards", test_gaps_unmatched_and_backwards},
        {"audio_mismatch", test_audio_mismatch},
        {"browse_and_follow_now", test_browse_and_follow_now},
        {"tap_sentence", test_tap_sentence},
        {"rewind_15", test_rewind_15},
        {"position_and_active_text", test_position_and_active_text},
        {"idempotent_feed", test_idempotent_feed},
        {"state_clear", test_state_clear},
        {"repeated_cues", test_repeated_cues},
        {"words", test_words},
        {"rag_breaks", test_rag_breaks}
    };
    size_t i;

    if (build_main_chapter(&g_fix) != 0) {
        printf("FATAL: could not build the fixture chapter\n");
        return 2;
    }

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        int pass_before = g_pass;
        int fail_before = g_fail;
        tests[i].fn();
        if (g_fail == fail_before) {
            printf("PASS %s (%d checks)\n", tests[i].name,
                   g_pass - pass_before);
        } else {
            printf("FAIL %s (%d checks failed, %d passed)\n", tests[i].name,
                   g_fail - fail_before, g_pass - pass_before);
        }
    }

    printf("\n%d checks passed, %d failed\n", g_pass, g_fail);
    if (g_fail != 0) {
        printf("RESULT: FAIL\n");
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
