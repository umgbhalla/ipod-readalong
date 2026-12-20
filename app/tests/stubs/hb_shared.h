#ifndef HB_SHARED_H
#define HB_SHARED_H
typedef struct hb_shared {
    int (*prepare_unload)(void);
} hb_shared_t;
extern hb_shared_t *hb_shared;
#endif
