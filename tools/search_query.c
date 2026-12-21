/*
 * search_query.c — run a query against a package's search.idx with the
 * reader's own code (ui/ra_search_idx.c), for tests and for checking a book
 * on the Mac:
 *
 *   cc -O2 -Iui -o build/search_query tools/search_query.c ui/ra_search_idx.c
 *   build/search_query <package>/search.idx "lantern keep"
 *
 * Prints "<total>" then one "<chapter> <line>" row per hit (book order).
 */
#include "ra_search_idx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    if(argc < 3) {
        fprintf(stderr, "usage: %s search.idx QUERY...\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if(!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc((size_t)n);
    if(!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "read failed\n"); return 2; }
    fclose(f);
    ra_sx_t x;
    int rc = ra_sx_open(&x, buf, (uint32_t)n);
    if(rc != 0) { fprintf(stderr, "bad index (%d)\n", rc); return 1; }
    uint32_t wb = 2 * ra_sx_bitmap_bytes(&x);
    uint8_t *work = malloc(wb ? wb : 1);
    int cap = (int)x.lines;
    uint32_t *hits = malloc(sizeof(uint32_t) * (size_t)(cap ? cap : 1));
    for(int a = 2; a < argc; a++) {
        char q[RA_SX_QUERY_MAX + 1];
        ra_sx_normalize(argv[a], q, sizeof q);
        ra_sx_stats_t st;
        int total = ra_sx_query(&x, q, work, wb, hits, cap, &st);
        printf("%d\n", total);
        for(int i = 0; i < total && i < cap; i++) {
            int c = -1, l = -1;
            ra_sx_locate(&x, hits[i], &c, &l);
            printf("%d %d\n", c, l);
        }
    }
    return 0;
}
