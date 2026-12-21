/* Parse the real app layout, overwrite the input, then follow the last cue. */
#include "ra_manifest.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static package_t pkg;
static char data[150000];

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 3);
    int expected = atoi(argv[1]);
    size_t size = fread(data, 1, sizeof data, stdin);
    assert(size > 0 && size < sizeof data);
    int ok = ra_manifest_parse(&pkg, data, (int)size);
    memset(data, '!', sizeof data);
    if (expected <= 0) {
        assert(!ok && pkg.too_many_chapters == (expected < 0));
        return 0;
    }
    assert(ok && pkg.chapter_count == expected);
    assert(pkg.files[0].duration_ms == 200000);
    assert(!strcmp(pkg.files[0].sha256, argc == 3 ? argv[2] : ""));
    assert(chapter_at(pkg.chapters, expected, 0, expected * 1000 - 1) == expected - 1);
    for (int i = 0; i < expected; ++i) {
        char id[16], path[72];
        snprintf(id, sizeof id, "ch%03d", i + 1);
        const chapter_meta_t *c = pkg.chapters + i;
        assert(!strcmp(c->id, id));
        assert(!strcmp(c->title, i ? "Curly \xe2\x80\x9cquotes\xe2\x80\x9d" : id));
        snprintf(path, sizeof path, "chapters/%s.txt", id);
        assert(!strcmp(c->text, path));
        snprintf(path, sizeof path, "chapters/%s.tsv", id);
        assert(!strcmp(c->cues, path));
        snprintf(path, sizeof path, "chapters/%s.figs", id);
        assert(!strcmp(c->figs, i % 2 ? path : ""));
        assert(!strcmp(c->audio_id, "main") && c->audio_duration_ms == 200000);
        assert(c->start_ms == (unsigned)i * 1000 && c->end_ms == (unsigned)(i + 1) * 1000);
    }
    return 0;
}
