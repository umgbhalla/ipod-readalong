/* Force-included (-include) into app/ra_audio.c and app/ra_audio_out.c for
 * the host test: routes the firmware access points to the simulated SFX
 * voice engine / stdio reader in test_audio_host.c and charges simulated
 * decode time. Not used by the device build. */
#ifndef RA_HOST_HOOKS_H
#define RA_HOST_HOOKS_H
#include <stdint.h>

void     host_sfx_ctor(void *d);
void     host_sfx_dtor(void *d);
void    *host_sfx_inst(void);
void     host_sfx_play(void *player, void *desc);
uint32_t host_ptr32(const void *p);
uint32_t host_voice_rd32(uint32_t v, uint32_t off);
void     host_busy_wait(void);

#define RA_SFX_CTOR(d)           host_sfx_ctor(d)
#define RA_SFX_DTOR(d)           host_sfx_dtor(d)
#define RA_SFX_PLAYER_INST()     host_sfx_inst()
#define RA_SFX_PLAY(p, d)        host_sfx_play((p), (d))
#define RA_PTR32(p)              host_ptr32(p)
#define RA_VOICE_RD32(v, off)    host_voice_rd32((v), (off))
#define RA_BUSY_WAIT_HOOK()      host_busy_wait()

void host_fobj_open(void *o, const char *path, int a2, int a3, uint32_t a4, uint32_t a5, void *a6);
void host_fobj_close(void *o);
int  host_fobj_ready(void *o);
int  host_fobj_read(void *o, uint32_t n, void *buf, uint32_t *got);
#define RA_FOBJ_OPEN  host_fobj_open
#define RA_FOBJ_CLOSE host_fobj_close
#define RA_FOBJ_READY host_fobj_ready
#define RA_FOBJ_READ  host_fobj_read

/* ra_audio.c's decode calls go through a wrapper that charges device time. */
#define mp3dec_decode_frame host_mp3dec_decode_frame
#endif
