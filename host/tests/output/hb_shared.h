#pragma once
#include <stdint.h>
#define HB_RA_MEDIA_MAGIC 0x52414d44u
typedef struct {
    int (*prepare_unload)(void);
    struct { volatile uint32_t magic, seq, action, claim; } ra_media;
} hb_shared_t;
extern hb_shared_t *hb_shared;
