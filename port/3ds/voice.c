/* Voice acting (optional): a dialogue line's recording, played while its window is up.
 *
 * FF9 has no voices; a voice pack adds them. port/game/voice_hook.c names each line the game shows (its text bank
 * and message number) and asks for it by its window; when the chosen pack has a recording of it, it plays on that
 * window's own NDSP channel (the music as it is: Memoria lowers nothing under a voice) until the line ends or its window closes. Lines in two windows
 * at once (two characters speaking together) both play; a new line in the same window replaces the last. One thread
 * decodes them all, a buffer each in turn. No pack, no cost. The packs:
 * - the PC release's voice mods, put in the program by the builder (builder/ff9builder/voice.py): romfs:/voice-<key>
 *   .bin (or the RomFS of ff9-full.3dsx beside a test build: the disc pack's), an index of {bank << 16 | message,
 *   offset, size} and the recordings, IMA ADPCM records the builder converted them to (version 3; a version 2 pack
 *   has the mods' Ogg Vorbis, which Tremor decodes). The options' VOICE PACK picks one;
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

#define SLOTS (VOICE_WINDOWS + 1) /* one per message window, and battle_voice.c's: each on its own NDSP channel */
#define CHN0 1             /* (the first; audio.c's is 0) */
#define NBUF 6 /* (decoded ahead: 4 x 85 ms let the Old 3DS's game thread, above the decoder, starve a line) */
#define BUF_SAMPLES 4096 /* frames: 85 ms at 48 kHz */
#define FIRST_SAMPLES 1024 /* the first buffer's: 21 ms, the second twice that, both decoded before either plays (a
                             * recording sounds sooner; one short buffer alone ran out before the next was decoded) */
#define VOICE_STACK (32 * 1024)

static Thread thread;
static s32 prio_low, prio_high; /* the voice thread's own priorities (prio_high: while a line starts) */
#ifdef PORT_VOICE_LOG
static unsigned boosts;
static u64 boosted;
#endif
static LightEvent kick;
static LightLock lock;      /* the slots' asks (the game's side, never held long) */
static LightLock file_lock; /* the packs' files (the voice thread's reads, ctr_voice_section): the game never waits on a read
                             * to ask for a line */
static volatile int quit;
#ifdef PORT_VOICE_LOG
long VSync(long);
#define VMS(t) ((unsigned)((svcGetSystemTick() - (t)) / (SYSCLOCK_ARM11 / 1000))) /* (since the recording was asked for) */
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
    LightLock_Init(&file_lock);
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
        if (fread(head, 4, 4, f) != 4 || memcmp(head, "FF9VOICE", 8) || head[2] < 2 || head[2] > 3 || fread(name, 1, 32, f) != 32 ||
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

/* A pack's record (builder/ff9builder/voice_codec.py): "FF9I", u32 rate, u32 frames, u16 channels (1), u16 block
 * bytes, then IMA ADPCM blocks as a WAV file has them (s16 sample, u8 step index, u8 0, then 4-bit codes, low nibble
 * first). Decoding it costs next to nothing, where the mods' Vorbis took the Old 3DS's game core a fifth of its time. */
typedef struct {
    const u8 *p, *code;
    u32 size, at, left, block, codes; /* (codes: still to come in the block) */
    int pred, idx, hi;
} Ima;
static const u16 ima_steps[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60,
    66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
    658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
    4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385,
    24623, 27086, 29794, 32767};
static const s8 ima_index[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

/* 1 if data is a record (its rate into *rate), its blocks set up in m */
static int ima_open(Ima *m, const u8 *data, u32 size, u32 *rate) {
    if (size < 16 || memcmp(data, "FF9I", 4)) return 0;
    u32 frames, block;
    memcpy(rate, data + 4, 4), memcpy(&frames, data + 8, 4);
    block = data[14] | data[15] << 8;
    if (data[12] != 1 || block < 5 || !*rate) return 0;
    *m = (Ima){data + 16, NULL, size - 16, 0, frames, block, 0, 0, 0, 0};
    return 1;
}
static int ima_read(Ima *m, s16 *out, int max) {
    int n = 0;
    while (n < max && m->left) {
        if (!m->codes) { /* (a block: its first sample as it is) */
            if (m->at + 4 > m->size) { m->left = 0; break; }
            const u8 *b = m->p + m->at;
            const u32 len = m->size - m->at < m->block ? m->size - m->at : m->block;
            m->pred = (s16)(b[0] | b[1] << 8), m->idx = b[2] > 88 ? 88 : b[2];
            m->code = b + 4, m->codes = (len - 4) * 2, m->hi = 0, m->at += len;
            out[n++] = (s16)m->pred, m->left--;
            continue;
        }
        const int c = m->hi ? *m->code++ >> 4 : *m->code & 15, step = ima_steps[m->idx];
        m->hi ^= 1, m->codes--;
        int diff = step >> 3;
        if (c & 4) diff += step;
        if (c & 2) diff += step >> 1;
        if (c & 1) diff += step >> 2;
        m->pred += c & 8 ? -diff : diff;
        m->pred = m->pred < -32768 ? -32768 : m->pred > 32767 ? 32767 : m->pred;
        m->idx += ima_index[c & 7];
        m->idx = m->idx < 0 ? 0 : m->idx > 88 ? 88 : m->idx;
        out[n++] = (s16)m->pred, m->left--;
    }
    return n;
}

typedef struct {
    OggVorbis_File vf;
    OggOpusFile *op;
    int ima; /* a record (Ima): no Vorbis */
    Ima m;
    int channels;
} Stream;

/* frames of 16-bit PCM (the stream's channels) into out, up to max; 0 at the end */
static int stream_read(Stream *s, s16 *out, int max) {
    if (s->ima) return ima_read(&s->m, out, max);
    if (s->op) {
        int r = op_read_stereo(s->op, out, max * 2); /* (Opus: stereo whatever the file) */
        return r < 0 ? 0 : r;
    }
    int bitstream;
    long r = ov_read(&s->vf, (char *)out, max * 2 * s->channels, &bitstream);
    return r < 0 ? 0 : (int)(r / (2 * s->channels));
}

/* A slot: one window's (or the battle cries') recording. The asking side (the game thread, under lock) sets asked /
 * stop and the recording wanted; the voice thread owns the rest. */
typedef struct {
    int asked, stop, pack;
    u32 offset, size;
    char path[64];
    volatile int playing; /* asked or sounding: ctr_voice_busy_on */
    int open, ended, next, held;
    Stream s;
    Mem m;
    u8 *buf;
    s16 *pcm; /* NBUF buffers of BUF_SAMPLES stereo frames, allocated at the slot's first recording */
    ndspWaveBuf wbuf[NBUF];
#ifdef PORT_VOICE_LOG
    u64 asked_tick, dec_ticks;
    u32 dec_frames, rate_hz;
    int timed;
#endif
} Slot;
static Slot slots[SLOTS];

static void slot_close(Slot *v, int i) {
    ndspChnReset(CHN0 + i);
    if (v->s.op) op_free(v->s.op);
    else if (!v->s.ima) ov_clear(&v->s.vf);
    free(v->buf);
    v->buf = NULL;
    memset(&v->s, 0, sizeof v->s);
#ifdef PORT_VOICE_LOG
    port_log("voice %d: %s, %u ms of sound decoded in %u ms, frame %ld\n", i, v->ended ? "played" : "stopped",
             (unsigned)(v->dec_frames * 1000ull / (v->rate_hz ? v->rate_hz : 48000)), (unsigned)(v->dec_ticks / (SYSCLOCK_ARM11 / 1000)), VSync(-1));
#endif
    v->open = 0;
    LightLock_Lock(&lock);
    if (!v->asked) v->playing = 0; /* (another asked meanwhile: busy still) */
    LightLock_Unlock(&lock);
}

/* the recording asked for into the slot, its channel set up: 0 if it can't be played */
static int slot_open(Slot *v, int i, int pack, u32 offset, u32 size, const char *path) {
    if (!v->pcm && !(v->pcm = linearAlloc(NBUF * BUF_SAMPLES * 4))) return 0;
    memset(&v->s, 0, sizeof v->s);
    float rate = 48000.0f;
    if (pack < 0) {
        int err = 0;
        v->s.op = op_open_file(path, &err);
        if (!v->s.op) { port_log("voice: %s: not Opus (%d)\n", path, err); return 0; }
        v->s.channels = 2;
    } else {
#ifdef PORT_VOICE_LOG
        port_log("voice %d: woke %u ms after asked\n", i, VMS(v->asked_tick));
#endif
        u8 *buf = malloc(size);
        if (!buf) return 0;
        LightLock_Lock(&file_lock); /* (ctr_voice_section reads the same file) */
        int ok = !fseek(packs[pack].f, (long)offset, SEEK_SET) && fread(buf, 1, size, packs[pack].f) == size;
        LightLock_Unlock(&file_lock);
        if (!ok) { free(buf); return 0; }
        u32 r;
        if (ima_open(&v->s.m, buf, size, &r)) { /* (a pack the builder converted: version 3) */
            v->s.ima = 1, v->s.channels = 1, rate = (float)r, v->buf = buf;
#ifdef PORT_VOICE_LOG
            port_log("voice %d: record of %u ms at %u Hz\n", i, (unsigned)(v->s.m.left * 1000ull / r), (unsigned)r);
#endif
            goto ready;
        }
        v->m = (Mem){buf, size, 0};
        ov_callbacks cb = {mem_read, mem_seek, NULL, mem_tell};
        if (ov_open_callbacks(&v->m, &v->s.vf, NULL, 0, cb) != 0) {
            port_log("voice: recording at %u: not Vorbis\n", (unsigned)offset);
            free(buf);
            return 0;
        }
        vorbis_info *vi = ov_info(&v->s.vf, -1);
        if (!vi || vi->channels > 2) { ov_clear(&v->s.vf); free(buf); return 0; }
        v->s.channels = vi->channels == 1 ? 1 : 2;
        rate = (float)vi->rate;
        v->buf = buf;
#ifdef PORT_VOICE_LOG
        port_log("voice %d: opened (%d ch, %ld Hz), %u ms after asked\n", i, v->s.channels, vi->rate, VMS(v->asked_tick));
#endif
    }
ready:
    const int c = CHN0 + i;
    ndspChnReset(c);
    ndspChnSetInterp(c, NDSP_INTERP_LINEAR);
    ndspChnSetRate(c, rate);
    ndspChnSetFormat(c, v->s.channels == 1 ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);
    float vol = (float)port_setting_get(SET_VOICES) * 0.01f; /* (the options' voice volume, as the line starts) */
    float mix[12] = {vol, vol};
    ndspChnSetMix(c, mix);
    for (int k = 0; k < NBUF; k++) v->wbuf[k].status = NDSP_WBUF_DONE;
    v->open = 1, v->ended = 0, v->next = 0, v->held = 0;
#ifdef PORT_VOICE_LOG
    v->timed = 0, v->dec_ticks = 0, v->dec_frames = 0, v->rate_hz = (u32)rate;
#endif
    return 1;
}

/* the slot's next buffer decoded and queued if it is free (1: decoded something), or the slot closed once all of it
 * has played */
static int slot_step(Slot *v, int i) {
    const int c = CHN0 + i;
#ifdef PORT_VOICE_LOG
    if (!v->timed && v->held == 2 && ndspChnGetSamplePos(c) > 0) { /* (queued first: before, the last line's place) */
        v->timed = 1;
        port_log("voice %d: sounding %u ms after asked, frame %ld\n", i, VMS(v->asked_tick), VSync(-1));
    }
#endif
    ndspWaveBuf *b = &v->wbuf[v->next];
    if (b->status != NDSP_WBUF_DONE && b->status != NDSP_WBUF_FREE) return 0;
    if (v->ended) {
        if (v->held == 1) v->held = 2, ndspChnWaveBufAdd(c, &v->wbuf[0]); /* (all of it in the first buffer) */
        int busy = 0;
        for (int k = 0; k < NBUF; k++) busy |= v->wbuf[k].status == NDSP_WBUF_QUEUED || v->wbuf[k].status == NDSP_WBUF_PLAYING;
        if (!busy) slot_close(v, i);
        return 0;
    }
    s16 *out = v->pcm + v->next * BUF_SAMPLES * 2;
    int n = 0, want = v->next == 0 && !v->held ? FIRST_SAMPLES : v->held == 1 ? 2 * FIRST_SAMPLES : BUF_SAMPLES;
#ifdef PORT_VOICE_LOG
    u64 d0 = svcGetSystemTick();
#endif
    while (n < want) {
        int r = stream_read(&v->s, out + n * v->s.channels, want - n);
        if (r <= 0) { v->ended = 1; break; }
        n += r;
    }
#ifdef PORT_VOICE_LOG
    v->dec_ticks += svcGetSystemTick() - d0, v->dec_frames += (u32)n;
#endif
    if (!n) return 1;
    b->data_vaddr = out;
    b->nsamples = (u32)n;
    svcFlushProcessDataCache(CUR_PROCESS_HANDLE, (u32)out, (u32)n * 2 * v->s.channels); /* (the kernel's: audio.c) */
#ifdef PORT_VOICE_LOG
    if (v->held == 2 && v->timed) {
        int live = 0;
        for (int k = 0; k < NBUF; k++) live |= v->wbuf[k].status == NDSP_WBUF_QUEUED || v->wbuf[k].status == NDSP_WBUF_PLAYING;
        if (!live) port_log("voice %d: underrun (nothing queued), frame %ld\n", i, VSync(-1));
    }
#endif
    if (v->held == 0 && !v->ended) { /* (the first: held until the second is decoded too) */
        v->held = 1, v->next = (v->next + 1) % NBUF;
        return 1;
    }
    if (v->held == 1) ndspChnWaveBufAdd(c, &v->wbuf[0]);
    v->held = 2;
    ndspChnWaveBufAdd(c, b);
#ifdef PORT_VOICE_LOG
    if (!v->timed && v->next <= 1) port_log("voice %d: first buffer queued %u ms after asked\n", i, VMS(v->asked_tick));
#endif
    v->next = (v->next + 1) % NBUF;
    return 1;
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

/* the slot's line is starting: its first two buffers not yet queued */
static int slot_starting(const Slot *v) { return v->held < 2 && !v->ended; }

/* the voice thread's priority: prio_high while a line is starting, prio_low otherwise (set by
 * the thread itself, and raised by ctr_voice_play_on as it asks, so the decoding starts at once) */
static volatile s32 prio_now;
static void set_prio(s32 p) {
    if (p == prio_now) return;
#ifdef PORT_VOICE_LOG
    static u64 since;
    if (p == prio_high) since = svcGetSystemTick(), boosts++;
    else boosted += svcGetSystemTick() - since;
#endif
    prio_now = p;
    svcSetThreadPriority(threadGetHandle(thread), p);
}

/* each slot in turn: a recording asked for opened (the one it had stopped), one stopped, a buffer decoded */
static void voice_main(void *unused) {
    (void)unused;
#ifdef PORT_VOICE_LOG
    stack_paint();
#endif
    int was_active = 0;
    while (!quit) {
        int active = 0, work = 0, short_of = 0;
        for (int i = 0; i < SLOTS; i++) {
            Slot *v = &slots[i];
            LightLock_Lock(&lock);
            int go = v->asked, stop = v->stop, pack = v->pack;
            u32 offset = v->offset, size = v->size;
            char path[64];
            if (go) memcpy(path, v->path, sizeof path);
            v->asked = 0, v->stop = 0;
            LightLock_Unlock(&lock);
            if ((go || stop) && v->open) slot_close(v, i);
            if (go && !slot_open(v, i, pack, offset, size, path)) {
                LightLock_Lock(&lock);
                if (!v->asked) v->playing = 0;
                LightLock_Unlock(&lock);
            }
            /* Old 3DS: below the game on its core, so as never to slow it, and above it only while a line starts
             * (its first two buffers): lines then sound 45-125 ms after asked, where the game keeps the core busy
             * too (the cargo ship, field 502 after the cockpit: up to 1.5 s before). Above it for the whole of a line
             * there, the voice was clean but the game ran up to 16% slow and the music crackled; below it, the voice
             * broke up (Old 3DS, 2026-12-01): a recording a pack has as Vorbis costs more than that core has there. */
            if (v->open) {
                if (slot_starting(v)) set_prio(prio_high), short_of = 1;
                work |= slot_step(v, i);
                active |= v->open;
            }
        }
        for (int i = 0; i < SLOTS; i++) short_of |= slots[i].asked; /* (asked meanwhile: ctr_voice_play_on raised it) */
        if (!short_of) set_prio(prio_low);
        if (active != was_active) {
            was_active = active;
#ifdef PORT_VOICE_LOG
            if (!active) {
                stack_report(); /* (all of them over) */
                port_log("voice: above the game %u times, %u ms in all\n", boosts, (unsigned)(boosted / (SYSCLOCK_ARM11 / 1000)));
            }
#endif
        }
        if (work) continue;
        if (active) LightEvent_WaitTimeout(&kick, 10000000);
        else LightEvent_Wait(&kick);
    }
    for (int i = 0; i < SLOTS; i++)
        if (slots[i].open) slot_close(&slots[i], i);
}

/* Play a recording (a handle from ctr_voice_find) in a slot (a message window, or VOICE_WINDOWS: the battle cries'):
 * the one the slot is playing gives way. */
void ctr_voice_play_on(int slot, unsigned h) {
    if (!h || slot < 0 || slot >= SLOTS) return;
    if (!thread) {
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        /* New 3DS: core 2, a whole one. Old 3DS: core 0 just below the game, in its waits for the VBlank: core 1 is
         * the scene walk's and the sound mixer's, above it (Old 3DS 2026-11-30, KupoMail: cries sounding 250 ms after
         * the hit, up to 2.2 s, and lines with gaps; on core 0, 100 ms, 137 at most, no gaps in battle) */
        int n3 = ctr_is_new3ds();
        int core = n3 ? 2 : 0, tprio = n3 ? prio - 1 : prio + 1;
        prio_low = tprio, prio_high = n3 ? tprio : prio - 1;
#ifdef PORT_VOICE_LOG
        const char *vc = getenv("FF9_VOICE_CORE"); /* (a test knob: 1 = core 1 above the game, as before) */
        if (vc && *vc == '1' && !n3) core = 1, tprio = prio - 1;
        const char *vp = getenv("FF9_VOICE_PRIO"); /* (a test knob: the priority above the game) */
        if (vp && *vp) prio_high = (s32)strtol(vp, NULL, 0);
        const char *vl = getenv("FF9_VOICE_PRIO_LOW"); /* (and the one otherwise) */
        if (vl && *vl) prio_low = (s32)strtol(vl, NULL, 0);
        port_log("voice: thread on core %d, priority %d (%d when short; the game's %d)\n", core, (int)tprio, (int)prio_high, (int)prio);
#endif
        prio_now = prio_low;
        thread = threadCreate(voice_main, NULL, VOICE_STACK, prio_low, core, false);
        if (!thread) return;
    }
    Slot *v = &slots[slot];
    LightLock_Lock(&lock);
    if (h & 0x80000000u) {
        v->pack = -1;
        memcpy(v->path, sd_path, sizeof sd_path);
    } else {
        const Entry *e = &packs[h >> 24].index[(h & 0xFFFFFF) - 1];
        v->pack = (int)(h >> 24), v->offset = e->offset, v->size = e->size;
    }
    v->asked = 1, v->stop = 0, v->playing = 1;
#ifdef PORT_VOICE_LOG
    v->asked_tick = svcGetSystemTick();
#endif
    LightLock_Unlock(&lock);
    set_prio(prio_high); /* (the line's start: decoded at once, above the game) */
    LightEvent_Signal(&kick);
}

/* whether the slot's recording is playing (or about to) */
int ctr_voice_busy_on(int slot) { return thread && slot >= 0 && slot < SLOTS && slots[slot].playing; }

/* The slot's line's window closed (or shows another without a recording). */
void ctr_voice_stop_on(int slot) {
    if (!thread || slot < 0 || slot >= SLOTS || !slots[slot].playing) return;
    Slot *v = &slots[slot];
    LightLock_Lock(&lock);
    v->asked = 0, v->stop = 1;
    LightLock_Unlock(&lock);
    LightEvent_Signal(&kick);
}

/* the battle cries' slot (battle_voice.c) */
void ctr_voice_play(unsigned h) { ctr_voice_play_on(VOICE_WINDOWS, h); }
int ctr_voice_busy(void) { return ctr_voice_busy_on(VOICE_WINDOWS); }
void ctr_voice_stop(void) { ctr_voice_stop_on(VOICE_WINDOWS); }

/* A section of a pack (1, 2 ...: VOICE PACK's choice; 0 the pack in use), 1 the battle cries' rules or 2 the scripts,
 * read whole into a malloc'd buffer: NULL if it has none. */
void *ctr_voice_section(int pack, int which, unsigned *size) {
    if (!scanned) scan();
    int p = pack ? pack - 1 : pack_in_use();
    if (p < 0 || p >= VOICE_PACKS || !packs[p].f || which < 1 || which > 2 || !packs[p].sect[which * 2 - 1]) return NULL;
    u32 off = packs[p].sect[which * 2 - 2], n = packs[p].sect[which * 2 - 1];
    void *b = malloc(n);
    LightLock_Lock(&file_lock); /* (the voice thread reads the same file) */
    int ok = b && !fseek(packs[p].f, (long)off, SEEK_SET) && fread(b, 1, n, packs[p].f) == n;
    LightLock_Unlock(&file_lock);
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

void ctr_voice_exit(void) {
    if (!thread) return;
    quit = 1;
    LightEvent_Signal(&kick);
    threadJoin(thread, 1000000000ULL); /* (a second at most: closing must not hang) */
    threadFree(thread);
    thread = NULL;
}
