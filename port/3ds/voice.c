/* Voice acting (optional): a dialogue line's recording, played while its window is up.
 *
 * FF9 has no voices; a voice pack adds them. port/game/voice_hook.c names each line the game shows (its text bank
 * and message number) and calls ctr_voice_line; when the chosen pack has a recording of it, it plays on its own NDSP
 * channel, the music ducked under it, until the line ends or its window closes. Decoding runs on a thread on the
 * second core. No pack, no cost. The packs:
 * - the PC release's voice mods, put in the program by the builder (builder/ff9builder/voice.py): romfs:/voice-<key>
 *   .bin (or the RomFS of ff9-full.3dsx beside a test build: the disc pack's), an index of {bank << 16 | message,
 *   offset, size} and the recordings, Ogg Vorbis (Tremor decodes them). The options' VOICE PACK picks one;
 * - a pack of one's own on the SD card, sdmc:/3ds/ff9/voice/<bank>/<message>.opus with a pack.txt beside them
 *   (docs/voice-packs.md), used when the program has none. */
#include "port_settings.h"
#include <3ds.h>
#include <opus/opusfile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tremor/ivorbisfile.h>

#include "ctr.h"
#include "psx_runtime.h"

const char *plat_disc_pack(void); /* platform.c: where the disc pack is (the voice packs are beside it) */
const char *plat_data_dir(void);

#define CHN 1
#define NBUF 6 /* (decoded ahead: 4 x 85 ms let the Old 3DS's game thread, above the decoder, starve a line) */
#define BUF_SAMPLES 4096 /* frames: 85 ms at 48 kHz */
#define FIRST_SAMPLES 1024 /* the first buffer's: 21 ms, the second twice that, both decoded before either plays (a
                             * recording sounds sooner; one short buffer alone ran out before the next was decoded) */
#define DUCK 0.45f       /* the music's volume under a voice */
#define VOICE_STACK (32 * 1024)

static ndspWaveBuf wbuf[NBUF];
static s16 *pcm;
static Thread thread;
static LightEvent kick;
static LightLock lock;
static volatile int quit, stop_req;
static int playing;
#ifdef PORT_VOICE_LOG
long VSync(long);
static volatile u64 asked_tick;
#define VMS(t) ((unsigned)((svcGetSystemTick() - (t)) / (SYSCLOCK_ARM11 / 1000))) /* (when the recording playing was asked for: its start's delay logged) */
#endif

/* ---- the packs ---- */
/* (the builder's order: voice.py PACKS; the options' VOICE PACK choices 1, 2 ...) */
static const char *const pack_keys[VOICE_PACKS] = {"kupomail", "echo-s9"};
typedef struct { u32 key, offset, size; char suffix[20]; } Entry; /* (voice.py: sorted by key, then suffix) */
static struct {
    FILE *f;
    Entry *index;
    u32 count, convention;
    u32 sect[4]; /* the rules' and the scripts' offset and size (voice.py) */
} packs[VOICE_PACKS];
static int scanned, sd_pack;

static void scan(void) {
    scanned = 1;
    LightEvent_Init(&kick, RESET_ONESHOT);
    LightLock_Init(&lock);
    const char *disc = plat_disc_pack(); /* "romfs:/discs.bin" or "full:/discs.bin": the packs are beside it */
    const char *slash = disc ? strrchr(disc, '/') : NULL;
    for (int i = 0; i < VOICE_PACKS; i++) {
        char path[64];
        snprintf(path, sizeof path, "%.*s/voice-%s.bin", slash ? (int)(slash - disc) : 6, slash ? disc : "romfs:", pack_keys[i]);
        FILE *f = fopen(path, "rb");
        if (!f) { /* (a test build without the full one: the data folder's, beside its discs.bin) */
            snprintf(path, sizeof path, "%s/voice-%s.bin", plat_data_dir(), pack_keys[i]);
            f = fopen(path, "rb");
        }
        if (!f) continue;
        setvbuf(f, NULL, _IONBF, 0); /* (whole recordings are read at once) */
        /* "FF9VOICE", version, count, name[32], version[32], convention, rules {offset, size}, scripts {offset,
         * size}, 3 spare words */
        u32 head[4], more[8];
        char name[33] = {0}, ver[33] = {0};
        if (fread(head, 4, 4, f) != 4 || memcmp(head, "FF9VOICE", 8) || head[2] != 2 || fread(name, 1, 32, f) != 32 ||
            fread(ver, 1, 32, f) != 32 || fread(more, 4, 8, f) != 8) {
            fclose(f);
            continue;
        }
        Entry *index = malloc(head[3] * sizeof *index);
        if (!index || fread(index, sizeof *index, head[3], f) != head[3]) {
            free(index);
            fclose(f);
            continue;
        }
        packs[i].f = f, packs[i].index = index, packs[i].count = head[3], packs[i].convention = more[0];
        memcpy(packs[i].sect, more + 1, sizeof packs[i].sect);
        port_log("voice: %s %s, %u recordings (%s)\n", name, ver, (unsigned)head[3], path);
    }
    int any = 0;
    for (int i = 0; i < VOICE_PACKS; i++) any |= packs[i].f != NULL;
    if (!any) {
        FILE *f = fopen("sdmc:/3ds/ff9/voice/pack.txt", "r");
        sd_pack = f != NULL;
        if (f) fclose(f), port_log("voice: the SD card's pack\n");
    }
}

/* which packs the program has: bit i for pack i + 1 (settings.c: the VOICE PACK choices that can be picked), and
 * bit VOICE_PACKS for the SD card's */
int port_voice_packs(void) {
    if (!scanned) scan();
    int m = sd_pack << VOICE_PACKS;
    for (int i = 0; i < VOICE_PACKS; i++) m |= packs[i].f ? 1 << i : 0;
    return m;
}

/* the pack in use: its index, -1 the SD card's, -2 none */
static int pack_in_use(void) {
    if (!port_setting_get(SET_VOICES)) return -2; /* (the voices' volume at 0: off) */
    if (!scanned) scan();
    int p = port_setting_get(SET_VOICEPACK) - 1; /* (settings.c: one the program has, or 0 for off) */
    if (p >= 0 && p < VOICE_PACKS && packs[p].f) return p;
    return sd_pack && !(port_voice_packs() & ((1 << VOICE_PACKS) - 1)) ? -1 : -2;
}

static int cmp_entry(u32 key, const char *suffix, const Entry *e) {
    if (key != e->key) return key < e->key ? -1 : 1;
    return strncmp(suffix, e->suffix, sizeof e->suffix);
}

/* A recording of line (bank, message) with a suffix (voice_hook.c: Memoria's names, "_id17", "_p0", "_2"...), in
 * the pack in use: a handle for ctr_voice_play, or 0. The SD card's pack has plain lines only. */
static char sd_path[64];
unsigned ctr_voice_find(unsigned bank, unsigned message, const char *suffix) {
    int p = pack_in_use();
    if (p == -1) {
        if (*suffix) return 0;
        snprintf(sd_path, sizeof sd_path, "sdmc:/3ds/ff9/voice/%u/%u.opus", bank, message);
        FILE *f = fopen(sd_path, "rb");
        if (f) fclose(f);
        return f ? 0x80000000u : 0;
    }
    if (p < 0) return 0;
    u32 key = (u32)bank << 16 | (message & 0xFFFF), lo = 0, hi = packs[p].count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (cmp_entry(key, suffix, &packs[p].index[mid]) > 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < packs[p].count && !cmp_entry(key, suffix, &packs[p].index[lo]) ? (u32)p << 24 | (lo + 1) : 0;
}

/* how the pack in use names a line's variants (voice_hook.c): 1 as Memoria did in 2023 ("_<object>", "_<page>"),
 * 2 as it does now ("_ID<object>", "_P<page>"); 0 none */
int ctr_voice_convention(void) {
    int p = pack_in_use();
    return p >= 0 ? (int)packs[p].convention : p == -1 ? 2 : 0;
}

/* ---- playing: a recording in memory (Vorbis) or a file (Opus), decoded a buffer ahead ---- */
typedef struct { const u8 *p; size_t n, at; } Mem;
static size_t mem_read(void *dst, size_t size, size_t count, void *src) {
    Mem *m = src;
    size_t want = size * count, left = m->n - m->at;
    if (want > left) want = left;
    memcpy(dst, m->p + m->at, want);
    m->at += want;
    return size ? want / size : 0;
}
static int mem_seek(void *src, ogg_int64_t off, int whence) {
    Mem *m = src;
    ogg_int64_t to = whence == SEEK_SET ? off : whence == SEEK_CUR ? (ogg_int64_t)m->at + off : (ogg_int64_t)m->n + off;
    if (to < 0 || to > (ogg_int64_t)m->n) return -1;
    m->at = (size_t)to;
    return 0;
}
static long mem_tell(void *src) { return (long)((Mem *)src)->at; }

typedef struct {
    OggVorbis_File vf;
    OggOpusFile *op;
    int channels;
} Stream;

/* frames of 16-bit PCM (the stream's channels) into out, up to max; 0 at the end */
static int stream_read(Stream *s, s16 *out, int max) {
    if (s->op) {
        int r = op_read_stereo(s->op, out, max * 2); /* (Opus: stereo whatever the file) */
        return r < 0 ? 0 : r;
    }
    int bitstream;
    long r = ov_read(&s->vf, (char *)out, max * 2 * s->channels, &bitstream);
    return r < 0 ? 0 : (int)(r / (2 * s->channels));
}

static void duck(int on) {
    float mix[12] = {on ? DUCK : 1.0f, on ? DUCK : 1.0f};
    ndspChnSetMix(0, mix); /* (audio.c's channel: the SPU's mix) */
}

static void play(Stream *s, float rate) {
    ndspChnReset(CHN);
    ndspChnSetInterp(CHN, NDSP_INTERP_LINEAR);
    ndspChnSetRate(CHN, rate);
    ndspChnSetFormat(CHN, s->channels == 1 ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
    float v = (float)port_setting_get(SET_VOICES) * 0.01f; /* (the options' voice volume, as the line starts) */
    float mix[12] = {v, v};
    ndspChnSetMix(CHN, mix);
    for (int i = 0; i < NBUF; i++) wbuf[i].status = NDSP_WBUF_DONE;
    playing = 1;
    duck(1);
    int ended = 0, next = 0, held = 0;
#ifdef PORT_VOICE_LOG
    int timed = 0;
    u64 dec_ticks = 0;
    u32 dec_frames = 0;
#endif
    while (!quit && !stop_req) {
#ifdef PORT_VOICE_LOG
        if (!timed && held == 2 && ndspChnGetSamplePos(CHN) > 0) { /* (queued first: before, the last line's place) */
            timed = 1;
            port_log("voice: sounding %u ms after asked, frame %ld\n",
                     (unsigned)((svcGetSystemTick() - asked_tick) / (SYSCLOCK_ARM11 / 1000)), VSync(-1));
        }
#endif
        ndspWaveBuf *b = &wbuf[next];
        if (b->status == NDSP_WBUF_DONE || b->status == NDSP_WBUF_FREE) {
            if (ended) {
                if (held == 1) held = 2, ndspChnWaveBufAdd(CHN, &wbuf[0]); /* (all of it in the first buffer) */
                int busy = 0;
                for (int i = 0; i < NBUF; i++) busy |= wbuf[i].status == NDSP_WBUF_QUEUED || wbuf[i].status == NDSP_WBUF_PLAYING;
                if (!busy) break;
                svcSleepThread(10000000);
                continue;
            }
            s16 *out = pcm + next * BUF_SAMPLES * 2;
            int n = 0, want = next == 0 && !held ? FIRST_SAMPLES : held == 1 ? 2 * FIRST_SAMPLES : BUF_SAMPLES;
#ifdef PORT_VOICE_LOG
            u64 d0 = svcGetSystemTick();
#endif
            while (n < want) {
                int r = stream_read(s, out + n * s->channels, want - n);
                if (r <= 0) { ended = 1; break; }
                n += r;
            }
#ifdef PORT_VOICE_LOG
            dec_ticks += svcGetSystemTick() - d0, dec_frames += (u32)n;
#endif
            if (n) {
                b->data_vaddr = out;
                b->nsamples = (u32)n;
                svcFlushProcessDataCache(CUR_PROCESS_HANDLE, (u32)out, (u32)n * 2 * s->channels); /* (the kernel's: audio.c) */
#ifdef PORT_VOICE_LOG
                if (held == 2) {
                    int live = 0;
                    for (int i = 0; i < NBUF; i++) live |= wbuf[i].status == NDSP_WBUF_QUEUED || wbuf[i].status == NDSP_WBUF_PLAYING;
                    if (timed && !live) port_log("voice: underrun (nothing queued), frame %ld\n", VSync(-1));
                }
#endif
                if (held == 0 && !ended) { /* (the first: held until the second is decoded too) */
                    held = 1, next = (next + 1) % NBUF;
                    continue;
                }
                if (held == 1) ndspChnWaveBufAdd(CHN, &wbuf[0]);
                held = 2;
                ndspChnWaveBufAdd(CHN, b);
#ifdef PORT_VOICE_LOG
                if (!timed && next <= 1) port_log("voice: first buffer queued %u ms after asked\n", VMS(asked_tick));
#endif
                next = (next + 1) % NBUF;
            }
        } else {
            LightEvent_WaitTimeout(&kick, 20000000);
        }
    }
    ndspChnReset(CHN);
#ifdef PORT_VOICE_LOG
    port_log("voice: %s, %u ms of sound decoded in %u ms\n", ended ? "played" : "stopped", (unsigned)(dec_frames / 48),
             (unsigned)(dec_ticks / (SYSCLOCK_ARM11 / 1000)));
#endif
    playing = 0;
    duck(0);
}

/* the line asked for: pack (-1: the SD card's) and its recording */
static struct { int pack; u32 offset, size; char path[64]; } want;
static int have_next;

static void play_next(int pack, u32 offset, u32 size, const char *path) {
    Stream s = {0};
    if (pack < 0) {
        int err = 0;
        s.op = op_open_file(path, &err);
        if (!s.op) { port_log("voice: %s: not Opus (%d)\n", path, err); return; }
        s.channels = 2;
        play(&s, 48000.0f);
        op_free(s.op);
        return;
    }
#ifdef PORT_VOICE_LOG
    u64 t0 = asked_tick;
    port_log("voice: woke %u ms after asked\n", VMS(t0));
#endif
    u8 *buf = malloc(size);
    if (!buf) return;
    LightLock_Lock(&lock); /* (ctr_voice_section reads the same file) */
    int ok = !fseek(packs[pack].f, (long)offset, SEEK_SET) && fread(buf, 1, size, packs[pack].f) == size;
    LightLock_Unlock(&lock);
#ifdef PORT_VOICE_LOG
    port_log("voice: read %u bytes, %u ms after asked\n", (unsigned)size, VMS(t0));
#endif
    if (!ok) {
        free(buf);
        return;
    }
    Mem m = {buf, size, 0};
    ov_callbacks cb = {mem_read, mem_seek, NULL, mem_tell};
    if (ov_open_callbacks(&m, &s.vf, NULL, 0, cb) == 0) {
        vorbis_info *vi = ov_info(&s.vf, -1);
        s.channels = vi && vi->channels == 1 ? 1 : 2;
#ifdef PORT_VOICE_LOG
        port_log("voice: opened (%d ch, %ld Hz), %u ms after asked\n", s.channels, vi ? vi->rate : 0, VMS(t0));
#endif
        if (vi && vi->channels <= 2) play(&s, (float)vi->rate);
        ov_clear(&s.vf);
    } else {
        port_log("voice: recording at %u: not Vorbis\n", (unsigned)offset);
    }
    free(buf);
}

#ifdef PORT_VOICE_LOG
/* the voice thread's stack use: its free part filled with a pattern at the start, the depth reached logged after a
 * recording (Tremor decodes with alloca) */
static volatile unsigned char *stack_top;
static void __attribute__((noinline)) stack_paint(void) {
    volatile unsigned char pad[VOICE_STACK - 2048];
    for (unsigned i = 0; i < sizeof pad; i++) pad[i] = 0xA5;
    stack_top = pad + sizeof pad;
}
static void stack_report(void) {
    unsigned used = 0;
    for (volatile unsigned char *p = stack_top - (VOICE_STACK - 2048); p < stack_top; p++)
        if (*p != 0xA5) { used = (unsigned)(stack_top - p); break; }
    port_log("voice: stack %u of %u bytes reached\n", used + 2048, VOICE_STACK);
}
#endif

static void voice_main(void *unused) {
    (void)unused;
#ifdef PORT_VOICE_LOG
    stack_paint();
#endif
    while (!quit) {
        LightEvent_Wait(&kick);
        if (quit) break;
        LightLock_Lock(&lock);
        int go = have_next, pack = want.pack;
        u32 offset = want.offset, size = want.size;
        char path[64];
        memcpy(path, want.path, sizeof path);
        have_next = 0;
        stop_req = 0;
        if (go) playing = 1; /* (busy from here: ctr_voice_busy) */
        LightLock_Unlock(&lock);
        if (go) play_next(pack, offset, size, path);
        playing = 0;
#ifdef PORT_VOICE_LOG
        if (go) stack_report();
#endif
    }
}

/* Play a recording (a handle from ctr_voice_find; one already playing gives way). */
void ctr_voice_play(unsigned h) {
    if (!h) return;
    if (!thread) {
        pcm = linearAlloc(NBUF * BUF_SAMPLES * 4);
        if (!pcm) return;
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        /* New 3DS: core 2, a whole one. Old 3DS: core 0 just below the game, in its waits for the VBlank: core 1 is
         * the scene walk's and the sound mixer's, above it (Old 3DS 2026-11-30, KupoMail: cries sounding 250 ms after
         * the hit, up to 2.2 s, and lines with gaps; on core 0, 100 ms, 137 at most, no gaps in battle) */
        int n3 = ctr_is_new3ds();
        int core = n3 ? 2 : 0, tprio = n3 ? prio - 1 : prio + 1;
#ifdef PORT_VOICE_LOG
        const char *vc = getenv("FF9_VOICE_CORE"); /* (a test knob: 1 = core 1 above the game, as before) */
        if (vc && *vc == '1' && !n3) core = 1, tprio = prio - 1;
        port_log("voice: thread on core %d, priority %d (the game's %d)\n", core, (int)tprio, (int)prio);
#endif
        thread = threadCreate(voice_main, NULL, VOICE_STACK, tprio, core, false);
        if (!thread) return;
    }
    LightLock_Lock(&lock);
    if (h & 0x80000000u) {
        want.pack = -1;
        memcpy(want.path, sd_path, sizeof sd_path);
    } else {
        const Entry *e = &packs[h >> 24].index[(h & 0xFFFFFF) - 1];
        want.pack = (int)(h >> 24), want.offset = e->offset, want.size = e->size;
    }
    have_next = 1;
#ifdef PORT_VOICE_LOG
    asked_tick = svcGetSystemTick();
#endif
    stop_req = playing; /* (a line already playing gives way) */
    LightLock_Unlock(&lock);
    LightEvent_Signal(&kick);
}

/* whether a recording is playing (or about to) */
int ctr_voice_busy(void) { return thread && (playing || have_next); }

/* A section of a pack (1, 2 ...: VOICE PACK's choice; 0 the pack in use), 1 the battle cries' rules or 2 the scripts,
 * read whole into a malloc'd buffer: NULL if it has none. */
void *ctr_voice_section(int pack, int which, unsigned *size) {
    if (!scanned) scan();
    int p = pack ? pack - 1 : pack_in_use();
    if (p < 0 || p >= VOICE_PACKS || !packs[p].f || which < 1 || which > 2 || !packs[p].sect[which * 2 - 1]) return NULL;
    u32 off = packs[p].sect[which * 2 - 2], n = packs[p].sect[which * 2 - 1];
    void *b = malloc(n);
    LightLock_Lock(&lock); /* (the voice thread reads the same file) */
    int ok = b && !fseek(packs[p].f, (long)off, SEEK_SET) && fread(b, 1, n, packs[p].f) == n;
    LightLock_Unlock(&lock);
    if (!ok) { free(b); return NULL; }
    *size = n;
    return b;
}

/* the size of a pack's section (as ctr_voice_section), 0 if it has none: nothing read */
unsigned ctr_voice_section_size(int pack, int which) {
    if (!scanned) scan();
    int p = pack ? pack - 1 : pack_in_use();
    if (p < 0 || p >= VOICE_PACKS || !packs[p].f || which < 1 || which > 2) return 0;
    return packs[p].sect[which * 2 - 1];
}

/* The line's window closed (or another without a recording opened). */
void ctr_voice_stop(void) {
    if (!thread || !playing) return;
    stop_req = 1;
    LightEvent_Signal(&kick);
}

void ctr_voice_exit(void) {
    if (!thread) return;
    quit = 1;
    stop_req = 1;
    LightEvent_Signal(&kick);
    threadJoin(thread, 1000000000ULL); /* (a second at most: closing must not hang) */
    threadFree(thread);
    thread = NULL;
}
