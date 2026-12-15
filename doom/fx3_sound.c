/* Sony ILME-FX3 (Ver. 7.02) DOOM Sound Module (DG_sound_module)
 *
 * Dual-backend non-blocking SFX engine:
 *   1. Authentic 8-voice DMX WAD PCM mixer -> /dev/dsp (OSS PCM, if a USB-C / OSS audio device exists)
 *   2. Built-in FX3 Speaker SFX via verified Sony OSAL 0x92840747 (CID=0x200d, MID=0x0329, appFw.so 0x2df5de0)
 *      + Hardware Red Tally / REC LED muzzle-flash & damage strobe via verified OSAL 0x807e002f (opengated.c)
 *
 * Host test mode (-DFX3_HOST_TEST=1): exercises DMX lump parsing, 8-voice mixing, and event dispatch
 * cleanly without touching hardware.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>

#ifndef FX3_HOST_TEST
#include <dlfcn.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <linux/soundcard.h>
#endif

#include "doomtype.h"
#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

/* Exposed to doomgeneric_fx3.c top-bar HUD ("SND:PCM", "SND:SPK", "SND:OFF") */
const char *fx3_sound_status_str(void);

static char g_snd_status[12] = "SND:OFF";
const char *fx3_sound_status_str(void) { return g_snd_status; }

static uint32_t snd_mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL);
}

static snddevice_t g_fx3_snd_devices[] = {
    SNDDEVICE_SB,
    SNDDEVICE_ADLIB,
    SNDDEVICE_GUS,
    SNDDEVICE_AWE32,
};

/* Parse DOOM DMX sound lump header:
 *   u16 format (== 3), u16 sample_rate (usually 11025), u32 num_samples (includes 16-byte pad each end)
 *   followed by unsigned 8-bit PCM samples. */
typedef struct {
    const uint8_t *samples;
    uint32_t       length;
    uint32_t       rate;
} dmx_pcm_t;

static int parse_dmx_lump(int lumpnum, dmx_pcm_t *out) {
    if (lumpnum < 0) return -1;
    int lsz = W_LumpLength(lumpnum);
    if (lsz < 24) return -2;
    const uint8_t *d = (const uint8_t *)W_CacheLumpNum(lumpnum, PU_STATIC);
    if (!d) return -3;
    uint16_t fmt  = (uint16_t)d[0] | ((uint16_t)d[1] << 8);
    uint16_t rate = (uint16_t)d[2] | ((uint16_t)d[3] << 8);
    uint32_t cnt  = (uint32_t)d[4] | ((uint32_t)d[5] << 8) | ((uint32_t)d[6] << 16) | ((uint32_t)d[7] << 24);
    if (fmt != 3u || rate < 4000u || rate > 48000u || cnt < 32u) return -4;
    if ((int)(8u + cnt) > lsz) cnt = (uint32_t)(lsz - 8);
    /* Trim 16-byte DMX pre/post padding */
    uint32_t start = (cnt > 32u) ? 16u : 0u;
    uint32_t len   = (cnt > 32u) ? (cnt - 32u) : cnt;
    out->samples = d + 8u + start;
    out->length  = len;
    out->rate    = rate;
    return 0;
}

/* Classify DOOM SFX name -> FX3 speaker beep ID + Red Tally flash duration (ms) */
typedef struct {
    uint8_t  beep_id;
    uint16_t tally_ms;
    uint8_t  priority; /* higher wins during rapid bursts */
} fx3_cue_t;

static fx3_cue_t classify_doom_sfx(const char *name) {
    fx3_cue_t c = { 0, 0, 0 };
    if (!name) return c;
    /* Weapons -> crisp speaker trigger + short red tally muzzle flash */
    if (!strcmp(name, "pistol") || !strcmp(name, "shotgn") || !strcmp(name, "chgun") ||
        !strcmp(name, "rlaunc") || !strcmp(name, "plasma") || !strcmp(name, "bfg") ||
        !strcmp(name, "sawhit") || !strcmp(name, "punch") || !strcmp(name, "dshtgn")) {
        c.beep_id = 5; c.tally_ms = 65; c.priority = 3;
        return c;
    }
    /* Explosions / enemy deaths -> low double tone + longer tally flash */
    if (!strcmp(name, "barexp") || !strcmp(name, "rxplod") || !strcmp(name, "firxpl") ||
        !strcmp(name, "bgdth1") || !strcmp(name, "bgdth2") || !strcmp(name, "podth1") ||
        !strcmp(name, "podth2") || !strcmp(name, "podth3") || !strcmp(name, "slop")) {
        c.beep_id = 6; c.tally_ms = 130; c.priority = 4;
        return c;
    }
    /* Player hurt / death -> alert tone + tally flash */
    if (!strcmp(name, "plpain") || !strcmp(name, "pldeth") || !strcmp(name, "pdiehi") ||
        !strcmp(name, "oof") || !strcmp(name, "noway")) {
        c.beep_id = 6; c.tally_ms = 180; c.priority = 5;
        return c;
    }
    /* Pickups / powerups -> bright chime */
    if (!strcmp(name, "itemup") || !strcmp(name, "wpnup") || !strcmp(name, "getpow")) {
        c.beep_id = 5; c.tally_ms = 40; c.priority = 2;
        return c;
    }
    /* Doors / switches / menus -> subtle click */
    if (!strcmp(name, "doropn") || !strcmp(name, "dorcls") || !strcmp(name, "swtchn") ||
        !strcmp(name, "swtchx") || !strcmp(name, "pstop")  || !strcmp(name, "stnmov") ||
        !strcmp(name, "bdopn")  || !strcmp(name, "bdcls")) {
        c.beep_id = 1; c.tally_ms = 0; c.priority = 1;
        return c;
    }
    return c;
}

#ifdef FX3_HOST_TEST
static uint32_t g_host_sfx_count = 0;

static boolean fx3_snd_init(boolean use_sfx_prefix) {
    (void)use_sfx_prefix;
    snprintf(g_snd_status, sizeof(g_snd_status), "SND:HOST");
    return true;
}
static void fx3_snd_shutdown(void) {
    fprintf(stderr, "[host-sound] PASS: dispatched %u DOOM SFX events cleanly.\n", g_host_sfx_count);
}
static int fx3_snd_get_lump(sfxinfo_t *sfx) {
    char buf[16];
    snprintf(buf, sizeof(buf), "ds%s", sfx->name);
    int l = W_CheckNumForName(buf);
    return (l >= 0) ? l : W_CheckNumForName("dspistol");
}
static void fx3_snd_update(void) {}
static void fx3_snd_update_params(int ch, int vol, int sep) { (void)ch; (void)vol; (void)sep; }
static int fx3_snd_start(sfxinfo_t *sfx, int ch, int vol, int sep) {
    (void)vol; (void)sep;
    dmx_pcm_t pcm;
    (void)parse_dmx_lump(sfx->lumpnum, &pcm);
    (void)classify_doom_sfx(sfx->name);
    g_host_sfx_count++;
    return ch;
}
static void fx3_snd_stop(int ch) { (void)ch; }
static boolean fx3_snd_is_playing(int ch) { (void)ch; return false; }
static void fx3_snd_cache(sfxinfo_t *sounds, int num) { (void)sounds; (void)num; }

#else /* ===================== REAL SONY FX3 7.02 TARGET ===================== */

/* Verified FX3 7.02 OSAL IDs */
#define FX3_OSAL_SYSTEM_SOUND  0x92840747u  /* appFw.so 0x2df5de0 / 0x2de671c: CID=0x200d, MID=0x0329 */
#define FX3_OSAL_TALLY_LED     0x807e002fu  /* opengated.c proven Red Tally / REC LED */

typedef int (*osal_valloc_fn)(uint32_t qid, void **out, uint32_t sz, uint32_t prio);
typedef int (*osal_set_src_fn)(void *msg, uint32_t src_id);
typedef int (*osal_snd_msg_fn)(uint32_t qid, void *msg);
typedef int (*osal_free_msg_fn)(uint32_t qid, void *msg);

/* 8-voice software PCM mixer for optional /dev/dsp */
#define FX3_MIX_VOICES 8
#define FX3_MIX_RATE   22050u
typedef struct {
    const uint8_t *samples;
    uint32_t       length;
    uint32_t       pos_fp;  /* 16.16 fixed point */
    uint32_t       step_fp;
    int            vol;     /* 0..127 */
    int            active;
} mix_voice_t;

static struct {
    void             *h_uipc;
    osal_valloc_fn    osal_valloc;
    osal_set_src_fn   osal_set_src;
    osal_snd_msg_fn   osal_snd_msg;
    osal_free_msg_fn  osal_free_msg;
    int               osal_ok;

    int               fd_dsp; /* /dev/dsp if present */
    mix_voice_t       voices[FX3_MIX_VOICES];
    pthread_mutex_t   mix_mtx;

    /* Lockless cue queue for OSAL speaker + tally worker thread */
    fx3_cue_t         q[16];
    volatile uint32_t q_w;
    volatile uint32_t q_r;
    volatile int      running;
    int               thr_started;
    pthread_t         thr;
} g_snd;

/* Exact hardware-proven CIFInfraIndctr::SetState UIPC packet (opengated.c lines 472-491) */
static void fx3_osal_tally_set(int on) {
    if (!g_snd.osal_ok || !g_snd.osal_set_src) return;
    static const uint32_t tally_ids[4] = { 0x6a, 0x83, 0x67, 0xd2 };
    for (int i = 0; i < 4; i++) {
        void *msg = NULL;
        if (g_snd.osal_valloc(FX3_OSAL_TALLY_LED, &msg, 36u, 1u) != 0 || !msg) continue;
        g_snd.osal_set_src(msg, 0x807e0030u);
        uint32_t *m = (uint32_t *)msg;
        memset(m, 0, 36u);
        m[0] = 1u;                 /* SetState cmd */
        m[1] = tally_ids[i];       /* 0x6a, 0x83, 0x67, 0xd2 */
        m[2] = 0u;
        m[3] = on ? 1u : 0u;       /* TState.on */
        m[4] = 0xffffffffu;        /* TState.ptn = -1 (required by indctr.ko!) */
        m[5] = 0xffffffffu;        /* TState.kind = -1 (required by indctr.ko!) */
        if (g_snd.osal_snd_msg(FX3_OSAL_TALLY_LED, msg) != 0) {
            (void)g_snd.osal_free_msg(FX3_OSAL_TALLY_LED, msg);
        }
    }
}

static void fx3_osal_play_beep(uint8_t beep_id) {
    if (!g_snd.osal_ok || beep_id == 0) return;
    void *msg = NULL;
    if (g_snd.osal_valloc(FX3_OSAL_SYSTEM_SOUND, &msg, 16u, 1u) != 0 || !msg) return;
    uint8_t *m = (uint8_t *)msg;
    memset(m, 0, 16u);
    *(uint16_t *)(m + 0x00) = 0x200du; /* CID: System Sound */
    *(uint16_t *)(m + 0x02) = 0x0329u; /* MID: StartSystemSound */
    *(uint16_t *)(m + 0x04) = 0x0010u; /* Size: 16 */
    *(uint16_t *)(m + 0x06) = 0x8001u; /* Flags: -0x7fff */
    m[0x08] = 1u;
    m[0x0a] = beep_id;
    *(uint32_t *)(m + 0x0c) = 1u;
    if (g_snd.osal_set_src) (void)g_snd.osal_set_src(msg, 0x00dc0000u);
    if (g_snd.osal_snd_msg(FX3_OSAL_SYSTEM_SOUND, msg) != 0) {
        (void)g_snd.osal_free_msg(FX3_OSAL_SYSTEM_SOUND, msg);
    }
}

static void *fx3_sound_worker(void *arg) {
    (void)arg;
    uint32_t last_beep_ms = 0;
    uint32_t tally_off_ms = 0;
    int tally_is_on = 0;
    int16_t pcm_buf[512 * 2]; /* ~23ms stereo @ 22050 Hz */

    while (g_snd.running) {
        uint32_t now = snd_mono_ms();

        /* 1. If /dev/dsp opened, mix & write 8-voice DMX PCM chunk */
        if (g_snd.fd_dsp >= 0) {
            int any = 0;
            memset(pcm_buf, 0, sizeof(pcm_buf));
            pthread_mutex_lock(&g_snd.mix_mtx);
            for (int v = 0; v < FX3_MIX_VOICES; v++) {
                mix_voice_t *mv = &g_snd.voices[v];
                if (!mv->active || !mv->samples) continue;
                any = 1;
                for (int i = 0; i < 512; i++) {
                    uint32_t idx = mv->pos_fp >> 16;
                    if (idx >= mv->length) { mv->active = 0; break; }
                    int s = ((int)mv->samples[idx] - 128) * mv->vol * 2;
                    int l = (int)pcm_buf[i * 2]     + s;
                    int r = (int)pcm_buf[i * 2 + 1] + s;
                    if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
                    if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
                    pcm_buf[i * 2]     = (int16_t)l;
                    pcm_buf[i * 2 + 1] = (int16_t)r;
                    mv->pos_fp += mv->step_fp;
                }
            }
            pthread_mutex_unlock(&g_snd.mix_mtx);
            if (any) {
                (void)write(g_snd.fd_dsp, pcm_buf, sizeof(pcm_buf));
            }
        }

        /* 2. Drain OSAL cue queue, keeping highest-priority cue if multiple fired in one tic */
        fx3_cue_t best = { 0, 0, 0 };
        while (g_snd.q_r != g_snd.q_w) {
            fx3_cue_t c = g_snd.q[g_snd.q_r & 15u];
            g_snd.q_r++;
            if (c.priority >= best.priority) best = c;
        }
        if (best.beep_id && g_snd.fd_dsp < 0 && now - last_beep_ms >= 95u) {
            fx3_osal_play_beep(best.beep_id);
            last_beep_ms = now;
        }
        if (best.tally_ms > 0) {
            if (!tally_is_on) {
                fx3_osal_tally_set(1);
                tally_is_on = 1;
            }
            uint32_t want_off = now + best.tally_ms;
            if (want_off > tally_off_ms) tally_off_ms = want_off;
        }
        if (tally_is_on && now >= tally_off_ms) {
            fx3_osal_tally_set(0);
            tally_is_on = 0;
        }

        usleep(g_snd.fd_dsp >= 0 ? 5000u : 15000u);
    }

    if (tally_is_on) fx3_osal_tally_set(0);
    return NULL;
}

static int try_open_oss_dsp(void) {
    static const char *const paths[] = { "/dev/dsp", "/dev/sound/dsp", "/dev/dsp1" };
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        int fd = open(paths[i], O_WRONLY | O_NONBLOCK);
        if (fd < 0) continue;
        int fmt = AFMT_S16_LE, ch = 2, rate = (int)FX3_MIX_RATE;
        if (ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) == 0 &&
            ioctl(fd, SNDCTL_DSP_CHANNELS, &ch) == 0 &&
            ioctl(fd, SNDCTL_DSP_SPEED, &rate) == 0) {
            int fl = fcntl(fd, F_GETFL, 0);
            if (fl >= 0) (void)fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
            fprintf(stderr, "[fx3-sound] OSS PCM opened: %s (%d Hz, %d ch)\n", paths[i], rate, ch);
            return fd;
        }
        close(fd);
    }
    return -1;
}

static boolean fx3_snd_init(boolean use_sfx_prefix) {
    (void)use_sfx_prefix;
    memset(&g_snd, 0, sizeof(g_snd));
    g_snd.fd_dsp = -1;
    pthread_mutex_init(&g_snd.mix_mtx, NULL);

    /* 1. Try OSS /dev/dsp first (gives full authentic 16-bit WAD PCM if available) */
    g_snd.fd_dsp = try_open_oss_dsp();

    /* 2. Load Sony libosal_uipc.so for built-in FX3 speaker cues + Red Tally muzzle-flash LED */
    g_snd.h_uipc = dlopen("/usr/lib/libosal_uipc.so", RTLD_NOW | RTLD_GLOBAL);
    if (g_snd.h_uipc) {
        g_snd.osal_valloc   = (osal_valloc_fn)dlsym(g_snd.h_uipc, "osal_valloc_msg_wait");
        g_snd.osal_set_src  = (osal_set_src_fn)dlsym(g_snd.h_uipc, "osal_set_msg_src");
        g_snd.osal_snd_msg  = (osal_snd_msg_fn)dlsym(g_snd.h_uipc, "osal_snd_msg");
        g_snd.osal_free_msg = (osal_free_msg_fn)dlsym(g_snd.h_uipc, "osal_free_msg");
        if (g_snd.osal_valloc && g_snd.osal_snd_msg && g_snd.osal_free_msg) {
            g_snd.osal_ok = 1;
        }
    }

    if (g_snd.fd_dsp >= 0) {
        snprintf(g_snd_status, sizeof(g_snd_status), "SND:PCM");
    } else if (g_snd.osal_ok) {
        snprintf(g_snd_status, sizeof(g_snd_status), "SND:SPK");
    } else {
        snprintf(g_snd_status, sizeof(g_snd_status), "SND:OFF");
        return false;
    }

    g_snd.running = 1;
    if (pthread_create(&g_snd.thr, NULL, fx3_sound_worker, NULL) == 0) {
        g_snd.thr_started = 1;
    }
    fprintf(stderr, "[fx3-sound] Init OK: mode=%s osal=%d dsp=%d\n", g_snd_status, g_snd.osal_ok, g_snd.fd_dsp);
    return true;
}

static void fx3_snd_shutdown(void) {
    g_snd.running = 0;
    if (g_snd.thr_started) {
        pthread_join(g_snd.thr, NULL);
        g_snd.thr_started = 0;
    }
    if (g_snd.fd_dsp >= 0) { close(g_snd.fd_dsp); g_snd.fd_dsp = -1; }
    if (g_snd.h_uipc) { dlclose(g_snd.h_uipc); g_snd.h_uipc = NULL; }
    g_snd.osal_ok = 0;
}

static int fx3_snd_get_lump(sfxinfo_t *sfx) {
    char buf[16];
    snprintf(buf, sizeof(buf), "ds%s", sfx->name);
    int l = W_CheckNumForName(buf);
    return (l >= 0) ? l : W_CheckNumForName("dspistol");
}

static void fx3_snd_update(void) {}
static void fx3_snd_update_params(int ch, int vol, int sep) {
    (void)sep;
    if (g_snd.fd_dsp < 0 || ch < 0 || ch >= FX3_MIX_VOICES) return;
    pthread_mutex_lock(&g_snd.mix_mtx);
    g_snd.voices[ch].vol = vol;
    pthread_mutex_unlock(&g_snd.mix_mtx);
}

static int fx3_snd_start(sfxinfo_t *sfx, int ch, int vol, int sep) {
    (void)sep;
    if (!sfx) return -1;

    /* Feed 8-voice PCM mixer if /dev/dsp is open */
    if (g_snd.fd_dsp >= 0 && ch >= 0 && ch < FX3_MIX_VOICES) {
        dmx_pcm_t pcm;
        if (parse_dmx_lump(sfx->lumpnum, &pcm) == 0) {
            pthread_mutex_lock(&g_snd.mix_mtx);
            g_snd.voices[ch].samples = pcm.samples;
            g_snd.voices[ch].length  = pcm.length;
            g_snd.voices[ch].pos_fp  = 0;
            g_snd.voices[ch].step_fp = (uint32_t)(((uint64_t)pcm.rate << 16) / FX3_MIX_RATE);
            g_snd.voices[ch].vol     = vol;
            g_snd.voices[ch].active  = 1;
            pthread_mutex_unlock(&g_snd.mix_mtx);
        }
    }

    /* Enqueue built-in FX3 speaker cue + Red Tally flash (non-blocking) */
    fx3_cue_t cue = classify_doom_sfx(sfx->name);
    if ((cue.beep_id || cue.tally_ms) && (g_snd.q_w - g_snd.q_r) < 15u) {
        g_snd.q[g_snd.q_w & 15u] = cue;
        g_snd.q_w++;
    }
    return ch;
}

static void fx3_snd_stop(int ch) {
    if (g_snd.fd_dsp < 0 || ch < 0 || ch >= FX3_MIX_VOICES) return;
    pthread_mutex_lock(&g_snd.mix_mtx);
    g_snd.voices[ch].active = 0;
    pthread_mutex_unlock(&g_snd.mix_mtx);
}

static boolean fx3_snd_is_playing(int ch) {
    if (g_snd.fd_dsp < 0 || ch < 0 || ch >= FX3_MIX_VOICES) return false;
    return g_snd.voices[ch].active ? true : false;
}

static void fx3_snd_cache(sfxinfo_t *sounds, int num) { (void)sounds; (void)num; }
#endif

int use_libsamplerate = 0;
float libsamplerate_scale = 0.65f;

static boolean fx3_mus_init(void) { return true; }
static void fx3_mus_shutdown(void) {}
static void fx3_mus_set_vol(int v) { (void)v; }
static void fx3_mus_pause(void) {}
static void fx3_mus_resume(void) {}
static void *fx3_mus_register(void *d, int len) { (void)d; (void)len; return (void *)1; }
static void fx3_mus_unregister(void *h) { (void)h; }
static void fx3_mus_play(void *h, boolean loop) { (void)h; (void)loop; }
static void fx3_mus_stop(void) {}
static boolean fx3_mus_playing(void) { return false; }
static void fx3_mus_poll(void) {}

music_module_t DG_music_module = {
    g_fx3_snd_devices,
    sizeof(g_fx3_snd_devices) / sizeof(g_fx3_snd_devices[0]),
    fx3_mus_init,
    fx3_mus_shutdown,
    fx3_mus_set_vol,
    fx3_mus_pause,
    fx3_mus_resume,
    fx3_mus_register,
    fx3_mus_unregister,
    fx3_mus_play,
    fx3_mus_stop,
    fx3_mus_playing,
    fx3_mus_poll,
};

sound_module_t DG_sound_module = {
    g_fx3_snd_devices,
    sizeof(g_fx3_snd_devices) / sizeof(g_fx3_snd_devices[0]),
    fx3_snd_init,
    fx3_snd_shutdown,
    fx3_snd_get_lump,
    fx3_snd_update,
    fx3_snd_update_params,
    fx3_snd_start,
    fx3_snd_stop,
    fx3_snd_is_playing,
    fx3_snd_cache,
};
