#pragma once
typedef struct { int (*prepare_unload)(void); } hb_shared_t;
extern hb_shared_t *hb_shared;
