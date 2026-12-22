#include "vxstream.h"
#include "vxengine.h"
#include "vxphonemes.h"
#include "mt/mtengine.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdarg.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(__ANDROID__)
#include <sys/resource.h>
#endif

#define RING_FRAMES (1u << 20)  // ~47 s at 22.05 kHz
// How far the engine may run ahead of playback. Enhanced voices make a long
// text's audio many times faster than real time, in silent unit searches
// for one sentence after another; a stop that lands in one waits for it.
// Kept this close, the engine mostly waits for playback, where a stop is
// immediate, and its searches (well under a second) still never run dry. A
// reader that isn't playing in real time (it stops reading for a second)
// lifts the limit.
#define LEAD_FRAMES (3u * 22050u)
#define WORD_RING 1024u          // word positions kept for the reader
#define MARK_RING 1024u          // bookmarks kept for the reader
#ifndef MAX_ENGINES
#define MAX_ENGINES 3
#endif

// Recompiled engine code (build/gen*/) is linked in when available; each table
// is weak so a build without it falls back to the interpreter.
#include "thumb.h"
#ifndef VX_NO_STATIC_NATIVE  // the released Mac app has only the loaded kind (Mach-O can't leave weak symbols undefined)
#define NATIVE_TABLE(b) \
    extern const NativeEntry vx_native_##b[] __attribute__((weak)); \
    extern const size_t vx_native_##b##_count __attribute__((weak));
NATIVE_TABLE(ios3)
NATIVE_TABLE(ios4)
NATIVE_TABLE(ios5)
NATIVE_TABLE(ios6)
NATIVE_TABLE(ios7)
NATIVE_TABLE(ios70)
NATIVE_TABLE(ios8)
NATIVE_TABLE(ios9)
NATIVE_TABLE(ios10)
#endif

// The engine build install_native was last given on this thread: which fast
// code an engine takes (open_engine may pick 7.0.6's for a 7.1.2 voice).
static __thread char g_native_build[16];

static void install_native(Vx *vx, const char *build) {
    snprintf(g_native_build, sizeof g_native_build, "%s", build);
#ifdef VX_DYNAMIC_NATIVE
    // Windows: recompiled code arrives as per-firmware DLLs built on the
    // user's machine (nvda/build_native.py) rather than linked in.
    extern int vx_try_native_dll(Vx *vx, const char *build);
    if (vx_try_native_dll(vx, build)) return;
#endif
#ifndef VX_NO_STATIC_NATIVE
    struct { const char *name; const NativeEntry *t; const size_t *n; } tabs[] = {
        {"ios3", vx_native_ios3, &vx_native_ios3_count}, {"ios4", vx_native_ios4, &vx_native_ios4_count},
        {"ios5", vx_native_ios5, &vx_native_ios5_count}, {"ios6", vx_native_ios6, &vx_native_ios6_count},
        {"ios7", vx_native_ios7, &vx_native_ios7_count}, {"ios70", vx_native_ios70, &vx_native_ios70_count},
        {"ios8", vx_native_ios8, &vx_native_ios8_count}, {"ios9", vx_native_ios9, &vx_native_ios9_count},
        {"ios10", vx_native_ios10, &vx_native_ios10_count},
    };
    for (size_t i = 0; i < sizeof tabs / sizeof tabs[0]; i++)
        if (strcmp(build, tabs[i].name) == 0 && tabs[i].t && tabs[i].n)
            vx_set_native(vx, tabs[i].t, *tabs[i].n);
#else
    (void)vx; (void)build;
#endif
}

#define OUT_RATE 22050

typedef struct {
    char key[96];  // "<build>/<lang>" ("ios3/en-US") or "<mac era>/<voice>" ("mac107/KarenCompact")
    char pack[1024];  // pronunciation pack loaded into it (vxs_set_rules_pack), or empty
    char build[16];   // the engine it runs on, for its fast code ("ios70")
    Vx *vx;
    uint64_t last_used;
    int failures;  // utterances in a row the engine refused
    char ldir[1200];       // the voice's folder (its phoneme table)
    char *sym[256];        // phoneme code -> L&H+ symbol, read when first needed (sym_read)
    int sym_read;
    struct { char ch[8]; char *lhp; } *spelled;  // characters as this voice spells them (spelled_lhp)
    int nspelled, spelled_cap;
    int spelled_read;   // the saved ones read from the cache folder (spelled_load); 2: that file is out of date
    int dots_said;  // a syllable mark (.) in phonetic input: 0 not yet tried, 1 taken as one, 2 read as punctuation
    struct { char word[64]; size_t stem; char *lhp; } spliced[32];  // word endings as this voice says them
    int nspliced;  // (spliced_suffix; a ring once full)
    struct { char word[32]; int ends; } abbrev[64];  // words before a period: does the voice end a sentence there?
    int nabbrev;   // (period_ends_sentence; a ring once full)
} EngineSlot;

static void slot_forget(EngineSlot *e) {   // what was learnt about the voice, when another takes the slot
    for (int i = 0; i < 256; i++) { free(e->sym[i]); e->sym[i] = NULL; }
    for (int i = 0; i < e->nspelled; i++) free(e->spelled[i].lhp);
    free(e->spelled); e->spelled = NULL;
    e->nspelled = e->spelled_cap = e->spelled_read = 0;
    for (int i = 0; i < 32 && i < e->nspliced; i++) free(e->spliced[i].lhp);
    e->nspliced = 0;
    e->nabbrev = 0;
    e->sym_read = 0;
    e->dots_said = 0;
}

struct VxStream {
    char root[1024];        // holds <build>/voiced and <build>/TTSResources/<lang>
    char asset_root[1024];  // downloaded (enhanced) voices: <build>/<lang>/broker.hdr.asset
    char cache_dir[1024];   // where what's learnt about a voice is kept between sessions (vxs_set_cache_dir), or empty

    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int quit;

    // pending job (guarded by mu)
    int has_job;
    char job_lang[96];
    char job_fallback[96];  // compact voice for pitch changes (see speak_segmented), or empty
    char *job_text;
    int job_rate, job_pitch, job_volume, job_pause;
    int job_lead;   // a pause the request starts with: ms of leading silence to keep (LEAD_WHOLE: all of it), or 0
    char preload_lang[96];
    char next_pack[1024];     // vxs_set_rules_pack: for the next vxs_start / vxs_preload
    char job_pack[1024], preload_pack[1024];
    char cur_pack[1024];      // worker: the pack of the utterance being spoken

    // worker state
    EngineSlot engines[MAX_ENGINES];
    uint64_t tick;
    MtEngine *mt;      // MacinTalk: one generation loaded at a time
    char mt_gen[16];   // e.g. "mt105"

    // ring buffer: worker writes, render thread reads
    float *ring;
    _Atomic uint64_t write_pos, read_pos;
    _Atomic int producing;   // worker is still generating the current utterance
    pthread_mutex_t rmu;     // vxs_wait: a reader waiting for samples
    pthread_cond_t rcv;
    _Atomic int waiters;
    _Atomic int cancel;      // ask the worker to stop the current utterance
    Vx *speaking;            // the engine in vx_speak now (under mu): a cancel stops it at once
    _Atomic int mt_keep_commands;  // vxs_set_mt_reset(0)
    _Atomic int mt_12_hour;        // vxs_set_mt_24_hour(0)
    _Atomic int mt_modern_rate;    // vxs_set_mt_modern_rate(1)
    _Atomic int apple_tone;        // vxs_set_apple_tone(1)
    _Atomic int pauses_shorten;    // vxs_set_steady_pauses(0)
    _Atomic int spelling_pauses;   // vxs_set_spelling_pauses(1)
    _Atomic int spell_lowercase;   // vxs_set_spell_lowercase(1)
    _Atomic int no_paren_pauses;   // vxs_set_paren_pauses(0)
    _Atomic int sentence_pause;    // vxs_set_sentence_pause: the engines' wait factor plus 1 (0: the engine's own, 1)
    _Atomic int period_ends;       // vxs_set_period_ends_sentence(1)
    _Atomic uint64_t generation;

    // where each word of the current utterance starts (vxs_read_words)
    VxsWord words[WORD_RING];
    _Atomic uint32_t word_w, word_r;
    // and each bookmark (vxs_read_marks)
    VxsMark marks[MARK_RING];
    _Atomic uint32_t mark_w, mark_r;

    double first_ms, synth_ms, audio_ms;
    char err[256];

    // Voices that didn't open, and what speaks for them (stand_in): tried
    // again after STAND_IN_RETRY_MS, reported once (worker only).
    struct { char key[96], with[96]; double at; int reported; } failed[8];
    char good_key[96];  // the last voice that opened here (worker only)
    char safe_key[96];  // vxs_set_safe_voice (under mu)
    // what went wrong, for the program's log (vxs_take_notice; under mu)
    char notices[4][512];
    unsigned notice_w, notice_r;
};

// The last voice that opened in any stream: a known working one
static pthread_mutex_t g_good_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_good_key[96];

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

// Requested pitch (percent of normal) -> engine pitch (1..100, 50 = normal).
// Measured F0 ratios for engine values; interpolate inversely.
int vxs_engine_pitch(int percent) {
    static const double val[] = {1, 25, 50, 60, 75, 100};
    static const double ratio[] = {0.557, 0.760, 1.000, 1.130, 1.304, 1.581};
    double r = percent / 100.0;
    if (r <= ratio[0]) return 1;
    for (int i = 1; i < 6; i++)
        if (r <= ratio[i]) return (int)(val[i - 1] + (r - ratio[i - 1]) / (ratio[i] - ratio[i - 1]) * (val[i] - val[i - 1]) + 0.5);
    return 100;
}

// Which firmware's engine runs a voice key. Mac OS X voices use the iOS engine
// of the same Vocalizer generation: Lion and Mountain Lion voices are 5.2.3
// bet2 (iOS 6); Mavericks compacts are bet3 with the newer pipeline (iOS 7);
// Mavericks premium voices also need the vssq5 decoder, which iOS 7 dropped,
// so they run on iOS 10's engine. Writes e.g. "ios6" into out ("ios7" for a
// Mavericks compact means either iOS 7 engine: open_engine picks).
static void engine_build(const char *key, char *out, size_t cap) {
    const char *slash = strchr(key, '/');
    size_t bl = slash ? (size_t)(slash - key) : strlen(key);
    if (strncmp(key, "mac101", 6) == 0 || strncmp(key, "ios10m/", 7) == 0) {
        snprintf(out, cap, "ios10");  // Yosemite, El Capitan, Sierra and iOS 10's Mac-style voices
    } else if (strncmp(key, "mac109/", 7) == 0) {
        size_t n = strlen(key);
        int compact = n >= 7 && strcmp(key + n - 7, "Compact") == 0;
        snprintf(out, cap, "%s", compact ? "ios7" : "ios10");
    } else if (strncmp(key, "mac", 3) == 0) {
        snprintf(out, cap, "ios6");
    } else if (strncmp(key, "siri8/", 6) == 0) {
        snprintf(out, cap, "ios8");   // iOS 8's Siri voices: its own engine
    } else if (strncmp(key, "siri9/", 6) == 0) {
        snprintf(out, cap, "ios9");
    } else if (strncmp(key, "siri10/", 7) == 0) {
        snprintf(out, cap, "ios10");
    } else if (strncmp(key, "siri7/", 6) == 0) {
        snprintf(out, cap, "ios7");  // iOS 7's Siri voices: Vocalizer 5.2.3, 7.1.2's engine (open_engine)
    } else {
        if (bl && key[bl - 1] == 'e') bl--;  // "ios6e" = enhanced voice for the iOS 6 engine
        // "ios70": the iOS 7.0 voices on iOS 7.0.6's own engine ("ios7" is
        // 7.1.2's, which runs the Mavericks compacts)
        snprintf(out, cap, "%.*s", (int)bl, key);
    }
}

// Voice keys: "ios6/en-US" is a built-in voice; "ios6e/en-US" ("ios70e/en-US")
// is a downloaded enhanced voice for that firmware's engine. "mac107/KarenCompact" is a Mac
// OS X voice: <root>/mac107/KarenCompact if bundled, else downloaded into
// <asset_root>/mac107/KarenCompact; its common data is <root>/mac107/common.
// "siri7/Aaron" ("siri7/AaronCompact") is an iOS 7 Siri voice, downloaded into
// <asset_root>/siri7/Aaron; it runs on 7.1.2's engine with that firmware's
// common data (the 7.1 premium voices and Mandarin need it), or on 7.0.6's
// where only that one was imported.
// The voice folder open_engine last opened (its phoneme table: spelled_lhp)
static _Thread_local char g_open_ldir[1200];

// Recordings iOS 8 and 10 changed (Apple's CustomVoice compatibility 3 and 5 against 1/2, by the zips' CRCs):
// every other Siri voice of those releases is iOS 7's download (Gordon in iOS 10 is iOS 8's). iOS 9.3.5 asks
// for compatibility 1-5 and takes the newest, so its Siri voices are iOS 10's recordings (Apple no longer
// lists the compatibility 4 ones), said with iOS 9's engine; they have no download of their own.
const char *vxs_siri_folder(const char *release, const char *folder) {
    static const char *const new8[] = {"Gordon", "GordonCompact", "MartinCompact", "Nicky", "NickyCompact", NULL};
    static const char *const new10[] = {"MartinCompact", "Nicky", "NickyCompact", NULL};
    int r10 = !strcmp(release, "siri10") || !strcmp(release, "siri9"), r8 = !strcmp(release, "siri8");
    for (int i = 0; r10 && new10[i]; i++) if (!strcmp(folder, new10[i])) return "siri10";
    for (int i = 0; (r8 || r10) && new8[i]; i++) if (!strcmp(folder, new8[i])) return "siri8";
    return "siri7";
}

#include "mac_sources.h"

// The release whose download holds a later release's voice ("mac1011/Samantha" -> "mac1011", or "mac109" when
// El Capitan kept Mavericks' recording; iOS 10's Mac-style "ios10m/Ava" likewise); the key's own when it's new.
const char *vxs_mac_source(const char *key) {
    for (size_t i = 0; i < sizeof kMacSources / sizeof kMacSources[0]; i++)
        if (!strcmp(kMacSources[i].key, key)) return kMacSources[i].source;
    return NULL;
}

static Vx *open_engine(const char *root, const char *asset_root, const char *key, char *err, size_t errlen) {
    char build[16], lang[80];
    const char *slash = strchr(key, '/');
    if (!slash || slash - key >= (long)sizeof build || strchr(slash + 1, '/') || strstr(key, "..")) {
        snprintf(err, errlen, "bad voice key %s", key);
        return NULL;
    }
    snprintf(build, sizeof build, "%.*s", (int)(slash - key), key);
    snprintf(lang, sizeof lang, "%s", slash + 1);
    char voiced[1100], ldir[1200], cdir[1100];
    if (strcmp(build, "siri8") == 0 || strcmp(build, "siri9") == 0 || strcmp(build, "siri10") == 0) {
        const char *eng = build[4] == '8' ? "ios8" : build[4] == '9' ? "ios9" : "ios10";
        snprintf(voiced, sizeof voiced, "%s/%s/voiced", root, eng);
        snprintf(ldir, sizeof ldir, "%s/%s/%s", asset_root, vxs_siri_folder(build, lang), lang);
        snprintf(cdir, sizeof cdir, "%s/%s/TTSResources/common", root, eng);
        snprintf(g_open_ldir, sizeof g_open_ldir, "%s", ldir);
        Vx *vx = vx_open(voiced, ldir, cdir, err, errlen);
        if (vx) install_native(vx, eng);
        return vx;
    }
    if (strcmp(build, "siri7") == 0) {
        const char *eng = "ios7";
        snprintf(voiced, sizeof voiced, "%s/ios7/voiced", root);
        if (access(voiced, R_OK) != 0) {
            eng = "ios70";
            snprintf(voiced, sizeof voiced, "%s/ios70/voiced", root);
        }
        snprintf(ldir, sizeof ldir, "%s/siri7/%s", asset_root, lang);
        snprintf(cdir, sizeof cdir, "%s/%s/TTSResources/common", root, eng);
        snprintf(g_open_ldir, sizeof g_open_ldir, "%s", ldir);
        Vx *vx = vx_open(voiced, ldir, cdir, err, errlen);
        if (vx) install_native(vx, eng);
        return vx;
    }
    if (strncmp(build, "mac101", 6) == 0 || strcmp(build, "ios10m") == 0) {
        // Yosemite, El Capitan, Sierra, iOS 10: on iOS 10's engine, with the Mavericks common data; the
        // recording from the release that brought it
        const char *src = vxs_mac_source(key);
        if (!src) src = build;
        snprintf(voiced, sizeof voiced, "%s/ios10/voiced", root);
        snprintf(ldir, sizeof ldir, "%s/%s/%s/broker.hdr", root, src, lang);
        if (access(ldir, R_OK) == 0) snprintf(ldir, sizeof ldir, "%s/%s/%s", root, src, lang);
        else snprintf(ldir, sizeof ldir, "%s/%s/%s", asset_root, src, lang);
        snprintf(cdir, sizeof cdir, "%s/mac109/common", root);
        snprintf(g_open_ldir, sizeof g_open_ldir, "%s", ldir);
        Vx *vx = vx_open(voiced, ldir, cdir, err, errlen);
        if (vx) install_native(vx, "ios10");
        return vx;
    }
    if (strncmp(build, "mac", 3) == 0) {
        char eng[16];
        engine_build(key, eng, sizeof eng);
        snprintf(voiced, sizeof voiced, "%s/%s/voiced", root, eng);
        // Mavericks compacts: iOS 7.1.2's engine if it was imported, else
        // 7.0.6's (34 of 37 voices sound identical on both; Mei-Jia, Sin-Ji
        // and Milena pick some different units on 7.1.2)
        if (strcmp(eng, "ios7") == 0 && access(voiced, R_OK) != 0) {
            snprintf(eng, sizeof eng, "ios70");
            snprintf(voiced, sizeof voiced, "%s/%s/voiced", root, eng);
        }
        snprintf(ldir, sizeof ldir, "%s/%s/%s/broker.hdr", root, build, lang);
        if (access(ldir, R_OK) == 0) snprintf(ldir, sizeof ldir, "%s/%s/%s", root, build, lang);
        else snprintf(ldir, sizeof ldir, "%s/%s/%s", asset_root, build, lang);
        snprintf(cdir, sizeof cdir, "%s/%s/common", root, build);
        snprintf(g_open_ldir, sizeof g_open_ldir, "%s", ldir);
        Vx *vx = vx_open(voiced, ldir, cdir, err, errlen);
        if (vx) install_native(vx, eng);
        return vx;
    }
    size_t bl = strlen(build);
    int enhanced = bl >= 5 && build[bl - 1] == 'e';
    if (enhanced) build[bl - 1] = 0;
    snprintf(voiced, sizeof voiced, "%s/%s/voiced", root, build);
    if (enhanced) {
        snprintf(ldir, sizeof ldir, "%s/%s/%s", asset_root, build, lang);
        // iOS 10's enhanced voices are iOS 9's own files (format 7, the same posting): one download, in
        // Downloads/ios9, said with either engine
        if (!strcmp(build, "ios10") && access(ldir, R_OK) != 0) snprintf(ldir, sizeof ldir, "%s/ios9/%s", asset_root, lang);
    } else {
        snprintf(ldir, sizeof ldir, "%s/%s/TTSResources/%s", root, build, lang);
    }
    snprintf(cdir, sizeof cdir, "%s/%s/TTSResources/common", root, build);
    snprintf(g_open_ldir, sizeof g_open_ldir, "%s", ldir);
    Vx *vx = vx_open(voiced, ldir, cdir, err, errlen);
    if (vx) install_native(vx, build);
    return vx;
}

// The engine for a voice key, opened if need be. `keep` names an engine that
// must stay open (the voice being spoken while its compact fallback loads);
// with evict == 0 nothing else is closed to make room either.
// Apple's pronunciation pack for a language (a VoiceResources asset's
// AssetData): its dictionary goes into the engine, as iOS 12 loaded it. Its
// rule sets are applied to the text beforehand with the voice's own rules
// (cv_rules_for_voice_pack, PronunciationRules.swift, Rules.java): inside
// these engines thousands of rules cost 20-120 ms on every utterance, and
// outside, with a pre-check (vxrules.h), next to nothing. The domain rules
// (SMS, music, addresses) were for Siri's requests and are left out.
static void load_pack(Vx *vx, const char *key, const char *dir) {
    static const char *const files[][2] = {
        {"vocalizer-user-dict.dat", "application/edct-bin-dictionary"},
    };
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        char path[1200];
        snprintf(path, sizeof path, "%s/%s", dir, files[i][0]);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *data = n > 0 ? malloc((size_t)n) : NULL;
        size_t got = data ? fread(data, 1, (size_t)n, f) : 0;
        fclose(f);
        if (data && got == (size_t)n && vx_load_resource(vx, files[i][1], data, got))
            os_log_error(OS_LOG_DEFAULT, "CLASSICVOICES %{public}s: %{public}s", key, vx_last_error(vx));
        free(data);
    }
}

static Vx *engine_for_opt(VxStream *s, const char *key, const char *pack, int evict, const char *keep) {
    EngineSlot *lru = NULL;
    for (int i = 0; i < MAX_ENGINES; i++) {
        EngineSlot *e = &s->engines[i];
        if (e->vx && strcmp(e->key, key) == 0) {
            if (strcmp(e->pack, pack) == 0) {
                e->last_used = ++s->tick;
#ifdef VX_DYNAMIC_NATIVE
                // Opened before its fast code was built (the Mac app builds it
                // while the voices are in use): take it now, between utterances.
                if (!vx_has_native(e->vx) && e->build[0]) install_native(e->vx, e->build);
#endif
                return e->vx;
            }
            // The pack was switched on or off: this engine starts again with it.
            vx_close(e->vx); e->vx = NULL; e->key[0] = 0; e->pack[0] = 0;
        }
        if (e->vx && keep && strcmp(e->key, keep) == 0) continue;
        if (!lru || !e->vx || (lru->vx && e->last_used < lru->last_used)) lru = e;
    }
    if (!lru) return NULL;
    if (lru->vx) { vx_close(lru->vx); lru->vx = NULL; lru->key[0] = 0; }
    Vx *vx = open_engine(s->root, s->asset_root, key, s->err, sizeof s->err);
    if (!vx) {
        if (!evict) return NULL;
        // Devices with 3 GB of RAM let a process map only ~1.3 GB: one
        // Vocalizer engine (1 GB) at a time, and no MacinTalk beside it. Make
        // room and try once more.
        int freed = 0;
        for (int i = 0; i < MAX_ENGINES; i++) {
            if (!s->engines[i].vx || (keep && strcmp(s->engines[i].key, keep) == 0)) continue;
            vx_close(s->engines[i].vx); s->engines[i].vx = NULL; s->engines[i].key[0] = 0; freed = 1;
        }
        if (s->mt) { mte_close(s->mt); s->mt = NULL; s->mt_gen[0] = 0; freed = 1; }
        if (!freed) return NULL;
        os_log_info(OS_LOG_DEFAULT, "CLASSICVOICES %{public}s: %{public}s; retrying with the other engines closed", key, s->err);
        vx = open_engine(s->root, s->asset_root, key, s->err, sizeof s->err);
        if (!vx) return NULL;
    }
    if (pack[0]) load_pack(vx, key, pack);
    slot_forget(lru);
    snprintf(lru->ldir, sizeof lru->ldir, "%s", g_open_ldir);
    snprintf(lru->build, sizeof lru->build, "%s", g_native_build);
    snprintf(lru->key, sizeof lru->key, "%s", key);
    snprintf(lru->pack, sizeof lru->pack, "%s", pack);
    lru->vx = vx;
    lru->failures = 0;
    lru->last_used = ++s->tick;
    return vx;
}

static Vx *engine_for(VxStream *s, const char *key, const char *pack) { return engine_for_opt(s, key, pack, 1, NULL); }

// ---- resampling (iOS 3 voices are 16 kHz; the audio unit runs at 22.05 kHz)
// Windowed-sinc interpolation, 32 taps, 512 sub-sample phases.
#define RS_HALF 16
#define RS_TAPS (2 * RS_HALF)
#define RS_PHASES 512
static float rs_table[RS_PHASES + 1][RS_TAPS];
static pthread_once_t rs_once = PTHREAD_ONCE_INIT;
static void rs_init(void) {
    for (int p = 0; p <= RS_PHASES; p++) {
        double frac = (double)p / RS_PHASES;
        for (int j = 0; j < RS_TAPS; j++) {
            double x = frac - (j - (RS_HALF - 1));  // distance from input sample i0 + j - 15
            double sinc = fabs(x) < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x);
            double wx = x / RS_HALF;  // Blackman window over |x| <= RS_HALF
            double win = fabs(wx) >= 1 ? 0 : 0.42 + 0.5 * cos(M_PI * wx) + 0.08 * cos(2 * M_PI * wx);
            rs_table[p][j] = (float)(sinc * win);
        }
    }
}

// ---- Apple's playback tone (vxs_set_apple_tone)
// iOS and macOS play this 22,050 Hz audio through their sample-rate converter
// at medium quality (iOS 6's voiced hands the engine's samples straight to an
// AudioQueue), which rolls off the top of the band: -0.8 dB at 9 kHz, -2.7 at
// 9.5, -6.8 at 10, -13.9 at 10.5, -20 at 11. Windows, Linux and Android keep
// that band, so the voices sound brighter there. This is that curve as a
// minimum-phase FIR (tools/apple_tone_filter.py measures it and makes the
// table): within 0.01 dB of it, delaying speech by 0.1 sample.
#define TONE_TAPS 24
static const float kAppleTone[TONE_TAPS] = {
    8.311052010e-01f, 3.001374993e-01f, -2.248910108e-01f, 1.532074443e-01f,
    -9.101876783e-02f, 4.232292616e-02f, -8.632606384e-03f, -1.095426160e-02f,
    1.914661622e-02f, -1.955016181e-02f, 1.574656137e-02f, -1.060687171e-02f,
    5.965699051e-03f, -2.645854214e-03f, 7.203244611e-04f, 1.414137467e-04f,
    -3.749018655e-04f, 3.177920527e-04f, -2.121212671e-04f, 1.034157117e-04f,
    -3.479455302e-05f, 6.896106760e-06f, -4.374024280e-07f, -0.000000000e+00f,
};

// Silence trimming: the engine pads every utterance with ~40-110 ms of
// leading and ~200-250 ms of trailing silence. We drop the leading run (keeping
// a short preroll so onsets aren't clipped) and cap the trailing run, then add
// any explicit trailing pause the request asked for.
#define QUIET_LEVEL 160                 // |sample| below this counts as silence
#define PREROLL_FRAMES 110              // ~5 ms kept before the first sound
#define TAIL_KEEP_FRAMES 660            // ~30 ms kept after the last sound
#define TAIL_JOINED_FRAMES 110          // ~5 ms when another voice goes straight on (language switching)
#define QUIET_FLUSH_FRAMES (22050 * 2)  // don't hold more than 2 s of silence
#define LEAD_WHOLE 5000                 // job_lead: keep the engine's whole leading silence (up to 5 s)

typedef struct {
    VxStream *s;
    double t0;
    int got_first;   // first audible sample seen
    uint64_t frames; // frames pushed to the ring
    int16_t *quiet;  // pending silent run (or leading preroll window)
    size_t nquiet, capquiet;
    int rate;        // engine sample rate
    float *rin;      // resampler input history
    size_t nrin, caprin;
    double rpos;     // next output position, in input samples relative to rin[0]
    size_t cap_quiet; // if nonzero, the next silent run is shortened to this (segment joins)
    int lead_ms;      // a pause the request starts with: this much of the leading silence stays (NVDA's 1 s
                      // before a character's description, sent as its own utterance)
    // diagnostics: silent runs (>= 40 ms) inside the output, as heard
    uint64_t out_pos, quiet_out, heard;
    char gaplog[256];
    int tone;                    // Apple's playback tone, latched when the utterance starts
    float tone_in[TONE_TAPS];    // its last inputs, newest at tone_at
    unsigned tone_at;
    // LEAD_FRAMES: where the reader was when the engine got that far ahead
    int lead_set;
    uint64_t lead_r;
    double lead_t;
    // Word positions. The engine says which sample of its call a word starts
    // at; that sample may be trimmed, held in a silent run that is shortened
    // later, or resampled, so a word waits here until its sample is placed.
    uint64_t pushed_in;     // engine-rate frames pushed since the utterance began
    uint32_t call_in;       // samples of the current engine call seen so far
    const int32_t *map;     // UTF-16 unit of the call's text -> byte in the request (map_n + 1 entries)
    size_t map_n;
    const char *text;       // the request
    int32_t last_pos;       // the last word placed, so a word reported twice counts once
    // A word or bookmark waits here (mark set: a bookmark, pos its id).
    struct { uint32_t sample; int32_t pos, len; int held, mark; size_t q; } pend[256];
    size_t npend;
    // The bookmarks of the current engine call, in the order written: where
    // each is in the request, and its id. Each is placed when the engine
    // reports any place at or past it (the engines lose some bookmarks).
    struct { int32_t at; uint32_t id; } *cmark;
    size_t ncmark, icmark, capcmark;
    uint32_t mark_sample;   // the last bookmark's sample in this call: they stay in order
} Sink;

// ---- word positions

static void word_out(Sink *k, int32_t pos, int32_t len, int mark, uint64_t frame_in) {
    VxStream *s = k->s;
    uint32_t frame = (uint32_t)((frame_in * OUT_RATE + (uint64_t)k->rate / 2) / (uint64_t)k->rate);
    if (mark) {
        uint32_t w = atomic_load_explicit(&s->mark_w, memory_order_relaxed);
        if (w - atomic_load_explicit(&s->mark_r, memory_order_acquire) >= MARK_RING) return;
        s->marks[w % MARK_RING] = (VxsMark){frame, (uint32_t)pos};
        atomic_store_explicit(&s->mark_w, w + 1, memory_order_release);
        return;
    }
    uint32_t w = atomic_load_explicit(&s->word_w, memory_order_relaxed);
    if (w - atomic_load_explicit(&s->word_r, memory_order_acquire) >= WORD_RING) return;  // reader isn't reading
    VxsWord *o = &s->words[w % WORD_RING];
    o->frame = frame;
    o->text_pos = pos;
    o->text_len = len;
    atomic_store_explicit(&s->word_w, w + 1, memory_order_release);
}

static void word_add(Sink *k, uint32_t sample, int32_t pos, int32_t len, int mark) {
    if (k->npend == sizeof k->pend / sizeof k->pend[0]) {
        if (!mark) return;  // a word can be lost; a bookmark someone waits for can't
        k->npend--;
        for (size_t i = k->npend; i-- > 0;)  // drop the last word instead
            if (!k->pend[i].mark) { memmove(k->pend + i, k->pend + i + 1, (k->npend - i) * sizeof k->pend[0]); break; }
    }
    k->pend[k->npend].sample = sample;
    k->pend[k->npend].pos = pos;
    k->pend[k->npend].len = len;
    k->pend[k->npend].held = 0;
    k->pend[k->npend].mark = mark;
    k->npend++;
}

// The bookmarks of this call written at or before request byte `at` are
// reached at `sample`.
static void marks_reach(Sink *k, int32_t at, uint32_t sample) {
    for (; k->icmark < k->ncmark && k->cmark[k->icmark].at <= at; k->icmark++) {
        if (sample < k->mark_sample) sample = k->mark_sample;
        k->mark_sample = sample;
        word_add(k, sample, (int32_t)k->cmark[k->icmark].id, 0, 1);
    }
}

// The bookmarks in seg (an engine call's text; src: where each byte came
// from in the request), for marks_reach.
static void marks_find(Sink *k, const char *seg, const int32_t *src, size_t m) {
    static const char kMrk[] = "\x1b\\mrk=";
    k->ncmark = k->icmark = 0;
    k->mark_sample = 0;
    for (const char *q = seg; (q = strstr(q, kMrk)) && (size_t)(q - seg) < m; q += sizeof kMrk - 1) {
        if (k->ncmark == k->capcmark) {
            k->capcmark = k->capcmark ? k->capcmark * 2 : 16;
            k->cmark = realloc(k->cmark, k->capcmark * sizeof *k->cmark);
        }
        k->cmark[k->ncmark].at = src[q - seg];
        k->cmark[k->ncmark].id = (uint32_t)strtoul(q + sizeof kMrk - 1, NULL, 10);
        k->ncmark++;
    }
}

// The first word in text[from, to): its start, and its length in *len (-1: none).
static int32_t first_word(const char *text, int32_t from, int32_t to, int32_t *len) {
    while (from < to && (text[from] == ' ' || text[from] == '\x1b')) {
        if (text[from] == '\x1b' && text[from + 1] == '/') {  // ESC/+ (phonetic input, iOS 4)
            from += text[from + 2] ? 3 : 2;
        } else if (text[from] == '\x1b') {  // an ESC\...\ command isn't a word
            const char *e = strchr(text + from + 2, '\\');
            from = e ? (int32_t)(e - text) + 1 : to;
        } else from++;
    }
    int32_t e = from;
    while (e < to && text[e] != ' ' && text[e] != '\x1b') e++;
    *len = e > from ? e - from : -1;
    return from;
}

static void on_word(void *ctx, uint32_t kind, uint32_t pos, uint32_t len, uint32_t sample) {
    Sink *k = ctx;
    if (!k->map || pos >= k->map_n) return;
    size_t end = pos + len < k->map_n ? pos + len : k->map_n;
    int32_t p = k->map[pos], e = k->map[end], n = e > p ? e - p : 0;
    if (kind == VX_MARK_WORD) marks_reach(k, p, sample);
    else {  // a bookmark or a sentence: and the bookmarks right after it, before any text
        int32_t q = p;
        while (k->text[q] == ' ' || (k->text[q] == 0x1b && k->text[q + 1] == '\\')) {
            if (k->text[q] == ' ') { q++; continue; }
            const char *c = strchr(k->text + q + 2, '\\');
            if (!c) break;
            q = (int32_t)(c - k->text) + 1;
        }
        marks_reach(k, q > p ? q - 1 : p, sample);
    }
    if (kind == VX_MARK_BOOKMARK) return;
    if (kind == VX_MARK_SENTENCE) p = first_word(k->text, p, e, &n);  // its first word
    if (n <= 0 || p <= k->last_pos) return;  // already there
    k->last_pos = p;
    word_add(k, sample, p, n, 0);
}

// Words whose sample (counted in this call) is at or before `at` and lands
// in the silent run being held, at index q of it.
static void words_hold(Sink *k, uint32_t at, size_t q) {
    for (size_t i = 0; i < k->npend; i++)
        if (!k->pend[i].held && k->pend[i].sample <= at) { k->pend[i].held = 1; k->pend[i].q = q; }
}

static void words_drop_front(Sink *k, size_t n) {  // the held run lost its first n samples
    for (size_t i = 0; i < k->npend; i++)
        if (k->pend[i].held) k->pend[i].q = k->pend[i].q > n ? k->pend[i].q - n : 0;
}

static void words_resolve(Sink *k, int held_only, uint32_t upto, uint32_t run_start, size_t dropped, size_t kept) {
    size_t j = 0;
    for (size_t i = 0; i < k->npend; i++) {
        uint64_t at;
        if (k->pend[i].held) {  // the held run is pushed now, without its first `dropped`
            size_t q = k->pend[i].q > dropped ? k->pend[i].q - dropped : 0;
            at = k->pushed_in + (q < kept ? q : kept);
        } else if (!held_only && k->pend[i].sample <= upto) {  // inside the loud run pushed now
            at = k->pushed_in + (k->pend[i].sample > run_start ? k->pend[i].sample - run_start : 0);
        } else {
            k->pend[j++] = k->pend[i];
            continue;
        }
        word_out(k, k->pend[i].pos, k->pend[i].len, k->pend[i].mark, at);
    }
    k->npend = j;
}

// A reader in vxs_wait goes on: samples came, or the utterance ended.
static void wake_readers(VxStream *s) {
    atomic_thread_fence(memory_order_seq_cst);  // the samples or the end before the look at waiters
    if (!atomic_load(&s->waiters)) return;
    pthread_mutex_lock(&s->rmu);
    pthread_cond_broadcast(&s->rcv);
    pthread_mutex_unlock(&s->rmu);
}

static float tone_step(Sink *k, float x) {
    k->tone_at = (k->tone_at + TONE_TAPS - 1) % TONE_TAPS;
    k->tone_in[k->tone_at] = x;
    float y = 0;
    for (unsigned j = 0, i = k->tone_at; j < TONE_TAPS; j++, i = i + 1 == TONE_TAPS ? 0 : i + 1)
        y += kAppleTone[j] * k->tone_in[i];
    return y;
}

// Write output-rate samples to the ring buffer. Returns 1 if cancelled.
static int ring_write(Sink *k, const float *out, size_t n) {
    VxStream *s = k->s;
    size_t i = 0;
    while (i < n) {
        if (atomic_load_explicit(&s->cancel, memory_order_relaxed)) return 1;
        uint64_t w = atomic_load_explicit(&s->write_pos, memory_order_relaxed);
        uint64_t r = atomic_load_explicit(&s->read_pos, memory_order_acquire);
        size_t space = RING_FRAMES - (size_t)(w - r);
        int ahead = w - r >= LEAD_FRAMES;
        if (ahead && (!k->lead_set || r != k->lead_r)) { k->lead_set = 1; k->lead_r = r; k->lead_t = now_ms(); }
        if (space == 0 || (ahead && now_ms() - k->lead_t < 1000)) {  // wait for playback to catch up
            struct timespec ts = {0, 2000000};
            nanosleep(&ts, NULL);
            continue;
        }
        size_t chunk = n - i < space ? n - i : space;
        for (size_t j = 0; j < chunk; j++) {
            float v = out ? out[i + j] : 0.0f;
            if (k->tone) v = tone_step(k, v);
            s->ring[(w + j) & (RING_FRAMES - 1)] = v;
            if (fabsf(v) < 0.003f) {
                k->quiet_out++;
            } else {
                if (k->heard && k->quiet_out >= OUT_RATE / 25) {
                    size_t l = strlen(k->gaplog);
                    snprintf(k->gaplog + l, sizeof k->gaplog - l, " %llums@%llums",
                             (unsigned long long)(k->quiet_out * 1000 / OUT_RATE),
                             (unsigned long long)((k->out_pos - k->quiet_out) * 1000 / OUT_RATE));
                }
                k->quiet_out = 0;
                k->heard = 1;
            }
            k->out_pos++;
        }
        atomic_store_explicit(&s->write_pos, w + chunk, memory_order_release);
        wake_readers(s);
        i += chunk;
    }
    k->frames += n;
    return 0;
}

// Resample everything that has enough lookahead (or all of it when flushing).
static int resample_run(Sink *k, int flush) {
    if (flush) {
        for (int i = 0; i < RS_HALF + 1; i++) {
            if (k->nrin == k->caprin) { k->caprin = k->caprin * 2 + 64; k->rin = realloc(k->rin, k->caprin * sizeof(float)); }
            k->rin[k->nrin++] = 0;
        }
    }
    const double step = (double)k->rate / OUT_RATE;
    float out[512];
    size_t nout = 0;
    while ((size_t)k->rpos + RS_HALF + 1 < k->nrin) {
        size_t i0 = (size_t)k->rpos;
        double frac = k->rpos - i0;
        int ph = (int)(frac * RS_PHASES + 0.5);
        const float *h = rs_table[ph], *x = k->rin + i0 - (RS_HALF - 1);
        float acc = 0;
        for (int j = 0; j < RS_TAPS; j++) acc += x[j] * h[j];
        out[nout++] = acc;
        if (nout == 512) { if (ring_write(k, out, nout)) return 1; nout = 0; }
        k->rpos += step;
    }
    if (nout && ring_write(k, out, nout)) return 1;
    size_t keep_from = (size_t)k->rpos - (RS_HALF - 1);  // drop consumed history
    if (keep_from > 0 && keep_from <= k->nrin) {
        memmove(k->rin, k->rin + keep_from, (k->nrin - keep_from) * sizeof(float));
        k->nrin -= keep_from;
        k->rpos -= keep_from;
    }
    return 0;
}

// Push engine-rate samples (NULL = silence). Returns 1 if cancelled.
static int push(Sink *k, const int16_t *pcm, size_t n) {
    k->pushed_in += n;
    if (k->rate == OUT_RATE) {
        float buf[1024];
        for (size_t i = 0; i < n;) {
            size_t c = n - i < 1024 ? n - i : 1024;
            for (size_t j = 0; j < c; j++) buf[j] = pcm ? pcm[i + j] * (1.0f / 32768.0f) : 0.0f;
            if (ring_write(k, buf, c)) return 1;
            i += c;
        }
        return 0;
    }
    if (!k->rin) {  // start with RS_HALF-1 zeros of history so output 0 aligns with input 0
        pthread_once(&rs_once, rs_init);
        k->caprin = 8192;
        k->rin = calloc(k->caprin, sizeof(float));
        k->nrin = RS_HALF - 1;
        k->rpos = RS_HALF - 1;
    }
    if (k->nrin + n > k->caprin) {
        while (k->nrin + n > k->caprin) k->caprin *= 2;
        k->rin = realloc(k->rin, k->caprin * sizeof(float));
    }
    for (size_t i = 0; i < n; i++) k->rin[k->nrin++] = pcm ? pcm[i] * (1.0f / 32768.0f) : 0.0f;
    return resample_run(k, 0);
}

static void hold_quiet(Sink *k, int16_t v) {
    if (k->nquiet == k->capquiet) {
        k->capquiet = k->capquiet ? k->capquiet * 2 : 4096;
        k->quiet = realloc(k->quiet, k->capquiet * sizeof(int16_t));
    }
    k->quiet[k->nquiet++] = v;
}

static int on_pcm(void *ctx, const int16_t *pcm, size_t n) {
    Sink *k = ctx;
    VxStream *s = k->s;
    uint32_t base = k->call_in;
    k->call_in += (uint32_t)n;
    for (size_t i = 0; i < n; i++) {
        int loud = pcm[i] > QUIET_LEVEL || pcm[i] < -QUIET_LEVEL;
        uint32_t at = base + (uint32_t)i;
        if (!k->got_first) {
            size_t win = PREROLL_FRAMES + (size_t)k->lead_ms * (size_t)k->rate / 1000;   // + a requested pause
            if (!loud) {
                if (k->npend) words_hold(k, at, k->nquiet);
                hold_quiet(k, pcm[i]);
                if (k->nquiet > win * 4) {  // keep only the last preroll window
                    memmove(k->quiet, k->quiet + k->nquiet - win, win * sizeof(int16_t));
                    if (k->npend) words_drop_front(k, k->nquiet - win);
                    k->nquiet = win;
                }
                continue;
            }
            k->got_first = 1;
            s->first_ms = now_ms() - k->t0;
            size_t pre = k->nquiet < win ? k->nquiet : win;
            if (k->npend) words_resolve(k, 1, 0, 0, k->nquiet - pre, pre);
            if (push(k, k->quiet + k->nquiet - pre, pre)) return 1;
            k->nquiet = 0;
        }
        if (!loud) {
            if (k->npend) words_hold(k, at, k->nquiet);
            hold_quiet(k, pcm[i]);
            if (k->nquiet >= QUIET_FLUSH_FRAMES) {
                if (k->npend) words_resolve(k, 1, 0, 0, 0, k->nquiet);
                if (push(k, k->quiet, k->nquiet)) return 1;
                k->nquiet = 0;
            }
            continue;
        }
        if (k->nquiet) {
            size_t keep = k->nquiet;
            if (k->cap_quiet && keep > k->cap_quiet) keep = k->cap_quiet;
            k->cap_quiet = 0;
            if (k->npend) words_resolve(k, 1, 0, 0, k->nquiet - keep, keep);
            if (push(k, k->quiet + k->nquiet - keep, keep)) return 1;
            k->nquiet = 0;
        }
        size_t j = i;  // push the run of loud-or-short-quiet samples in one go
        while (j < n && (pcm[j] > QUIET_LEVEL || pcm[j] < -QUIET_LEVEL)) j++;
        if (k->npend) words_resolve(k, 0, base + (uint32_t)j - 1, at, 0, 0);
        if (push(k, pcm + i, j - i)) return 1;
        i = j - 1;
    }
    return atomic_load_explicit(&s->cancel, memory_order_relaxed) ? 1 : 0;
}

// After an engine call: words it placed past its last sample, and bookmarks
// it never reached, belong at the end of what is held.
static void words_end_call(Sink *k) {
    marks_reach(k, INT32_MAX, UINT32_MAX);
    words_hold(k, UINT32_MAX, k->nquiet);
    k->call_in = 0;
    k->map = NULL;
}

// End of utterance: keep a short tail, then any requested trailing pause
// (pause_ms < 0: another voice goes straight on, so only ~5 ms of tail).
static void finish(Sink *k, int pause_ms) {
    size_t keep = pause_ms < 0 ? TAIL_JOINED_FRAMES : TAIL_KEEP_FRAMES;
    size_t tail = k->nquiet < keep ? k->nquiet : keep;
    if (k->npend) words_resolve(k, 1, 0, 0, 0, k->got_first ? tail : 0);
    if (k->got_first) push(k, k->quiet, tail);
    if (pause_ms > 0) push(k, NULL, (size_t)pause_ms * (size_t)k->rate / 1000);
    if (k->rin) resample_run(k, 1);
    free(k->quiet);
    free(k->rin);
    free(k->cmark);
}

// Speak the way the original VoiceOver did (verified in iOS 3.1.3's and 6.1.6's
// VoiceOverTouch). Its speech component (`_handlePerformAction:`) sent every
// piece of an element's description -- label, value, each trait, each added
// with its own addString: -- to the engine as a separate utterance, so the
// break between "Settings" and "Active" is the engine's own end-of-utterance
// silence and each piece gets utterance-final intonation. So each ESC\eos=1\
// boundary from VoiceOver's <s> elements becomes its own engine call with the
// natural silence between them kept (no punctuation is added).
// Engines that understand ESC\pitch\ (iOS 6) keep it inline; older ones
// ignore it, so a pitch change starts a new call, joined with <= 100 ms.
// The iOS 7 (7.0.6 and 7.1.2), 8, 9 and 10 engines take pitch as percent of normal (50-200,
// 100 = normal; measured linear in F0) instead of 1-100 with 50 = normal.
// Text arrives with the 1-100 scale; convert an engine value to percent.
static int pitch_value_to_percent(int v) {
    static const double val[] = {1, 25, 50, 60, 75, 100};
    static const double ratio[] = {0.557, 0.760, 1.000, 1.130, 1.304, 1.581};
    if (v <= 1) return 56;
    for (int i = 1; i < 6; i++)
        if (v <= val[i])
            return (int)(100 * (ratio[i - 1] + (v - val[i - 1]) / (val[i] - val[i - 1]) * (ratio[i] - ratio[i - 1])) + 0.5);
    return 158;
}

// For one engine call: the request byte each UTF-16 unit of seg came from,
// counting units the way vx_speak_utf8 does, plus one entry for the end.
static int32_t *word_map(const char *seg, const int32_t *src, size_t m, int32_t end, int ios7, size_t *units) {
    int32_t *map = malloc((m * 2 + 1) * sizeof *map);
    size_t u = 0;
    for (size_t i = 0; i < m;) {
        unsigned c = (unsigned char)seg[i];
        int len = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
        map[u++] = src[i];
        if (len == 4 && !ios7) map[u++] = src[i];  // a surrogate pair
        i += (size_t)len;
    }
    map[u] = end;
    *units = u;
    return map;
}

// With a fallback key, every segment whose pitch isn't normal (engine value
// 50) is spoken by that voice instead: VoiceOver on iOS 5 and 6 did this,
// since an enhanced voice can't change pitch (the compact one can). The
// fallback engine must share the primary's sample rate; it loads when first
// needed, and warm_fallback() keeps it ready for the next time.
//
// Rate, volume and spelling commands (ESC\rate=N\, ESC\vol=N\, ESC\tn=spell\)
// last until changed. The iOS 3 and 4 engines ignore rate and volume inside
// the text (inline_prosody 0), so those split it too and become parameters
// for the pieces after them; and whatever is in effect when the text is split
// starts the next piece again, since each piece is its own engine call.
// ---- a character spelled inside other speech
//
// MathCAT sends each letter of an expression as <say-as interpret-as='characters'>x</say-as>, which NVDA passes
// as a CharacterModeCommand: ESC\tn=spell\x ESC\tn=normal\ in the middle of "x squared plus 2 x minus 5".
// Going into spelling and out again is a phrase break each time (~200 ms of silence before and after the
// letter). So a single character spelled among other words is said with the phonemes the voice spells it with,
// as L&H+ input (ESC\toi=lhp\), and the sentence goes on. The voice is asked once per character (it spells it,
// silently, and its phoneme markers say what it said); the answer stays with the engine.

static const unsigned char *find_tag(const unsigned char *d, size_t n, size_t from, const unsigned char *w) {
    for (size_t i = from; i + 4 <= n; i++) if (!memcmp(d + i, w, 4)) return d + i;
    return NULL;
}
static unsigned le16(const unsigned char *p) { return p[0] | p[1] << 8; }
static unsigned le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }

// The voice's phoneme codes -> L&H+ symbols: its STMC/STMF tables (names XOR 0xA9) where # is 35, in
// phonmap_*.dat (iOS 3/4, Lion) or clc_<lang>_<voice>_cfg*.dat. The input table (with ') wins over the
// engine's own phone table; a Siri voice's phone table prefixes each phone with a letter ("et%{" = t%{).
static void load_symbols(EngineSlot *e) {
    int pri[256];
    for (int i = 0; i < 256; i++) pri[i] = 1 << 30;
    DIR *dir = opendir(e->ldir);
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir))) {
        const char *n = de->d_name;
        // the voice's own clc_<lang>_<voice>_cfg; the language's clc_<lang>_cfg only for codes the voice's leaves out
        // (iOS 6 Karen's has no t&S or d&Z, so "search" had no phonemes)
        int general = !strncmp(n, "clc_", 4) && strstr(n, "_cfg") == n + 7;
        if (strncmp(n, "phonmap_", 8) && (strncmp(n, "clc_", 4) || !strstr(n + 4, "_cfg"))) continue;
        char path[1400];
        snprintf(path, sizeof path, "%s/%s", e->ldir, n);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        unsigned char *d = size > 0 && size < (32 << 20) ? malloc((size_t)size) : NULL;
        size_t len = d ? fread(d, 1, (size_t)size, f) : 0;
        fclose(f);
        unsigned char stmc[4], stmf[4];
        for (int i = 0; i < 4; i++) { stmc[i] = (unsigned char)("STMC"[i] ^ 0xA9); stmf[i] = (unsigned char)("STMF"[i] ^ 0xA9); }
        for (const unsigned char *c = d ? find_tag(d, len, 0, stmc) : NULL; c; c = find_tag(d, len, (size_t)(c - d) + 4, stmc)) {
            size_t at = (size_t)(c - d);
            if (at + 16 > len) continue;
            unsigned k = le16(c + 10), v = le16(c + 12), count = le16(c + 14);
            const unsigned char *t = find_tag(d, len, at + 8, stmf);
            if (!k || !v || !t || (size_t)(t - d) + 8 + (size_t)count * (k + v) > len || le32(t + 4) != count * (k + v)) continue;
            int quote = 0, hash = 0;
            for (unsigned j = 0; j < count; j++) {
                const unsigned char *key = t + 8 + (size_t)j * (k + v);
                if (key[0] == '\'' && (k == 1 || !key[1])) quote = 1;
                if (key[0] == '#' && (k == 1 || !key[1]) && key[k] == 35 && (v == 1 || !key[k + 1])) hash = 1;
            }
            if (!hash) continue;
            for (unsigned j = 0; j < count; j++) {
                const unsigned char *key = t + 8 + (size_t)j * (k + v), *val = key + k;
                const char *ks = (const char *)key;
                size_t kl = strnlen(ks, k);
                if (kl && (!val[0] || (v > 1 && val[1]))) continue;
                // iOS 7.0's Tessa (and Kyoko, zh-CN, Kanya): 4 stray bytes after m shift the rest of this table, so
                // its later names read empty or as bits of codes (":67" for u); the code table beside it names them
                if (!kl) break;
                if (!quote && kl >= 2 && ks[0] >= 'a' && ks[0] <= 'z' && ((ks[1] >= 'a' && ks[1] <= 'z') || strchr("$@^", ks[1]))) {
                    ks++;
                    kl--;
                }
                // of symbols for one code, the one spelled as the code's own letter (Czech m over M, its allophone)
                int p = (general ? 1000 : 0) + (quote ? 0 : 100) + (int)kl * 2 - (kl == 1 && (unsigned char)ks[0] == val[0]);
                if (e->sym[val[0]] && pri[val[0]] <= p) continue;
                free(e->sym[val[0]]);
                e->sym[val[0]] = strndup(ks, kl);
                pri[val[0]] = p;
            }
        }
        free(d);
    }
    closedir(dir);
}

typedef struct { uint32_t code[32]; int n; } PhonemeList;
static void collect_phoneme(void *ctx, uint32_t code, uint32_t sample) {
    (void)sample;
    PhonemeList *l = ctx;
    if (l->n < 32) l->code[l->n++] = code;
}
static int discard_pcm(void *ctx, const int16_t *x, size_t n) { (void)ctx; (void)x; (void)n; return 0; }
static void collect_phoneme_64(void *ctx, uint32_t code, uint32_t sample) {
    (void)sample;
    struct { uint32_t code[64]; int n; } *l = ctx;
    if (l->n < 64) l->code[l->n++] = code;
    else l->n = 64;
}

static char *spliced_word(EngineSlot *e, const char *start, size_t len, const char *rest);
// A word's marks: where each of its syllables starts (the symbol), which is stressed, each one's tone.
typedef struct Marks {
    int n;                  // symbols
    char sym[96][16];
    unsigned char word[96]; // a word starts at this symbol
    int nn;                 // syllables, by their vowels
    int nuc[48], start[48], lo[48];
    int stress[48];         // 1 on the stressed syllable of its word
    int merged[48];         // a vowel right after another taken into its syllable (a diphthong's second part)
    int tone[48];           // index into the voice's tones, -1 none
    char tones[12][4];
    int ntone;
    int nodots;             // the voice reads a syllable mark aloud (dots_said_aloud): none written
} Marks;
static int voice_marks(VxStream *s, EngineSlot *e, Vx *vx, const char *target, const char *syms, int budget, Marks *mp,
                       char *out, size_t cap);
static const char *marks_before(const Marks *m, int i);

// Whether this voice reads a syllable mark in phonetic input as punctuation: some Mac OS X voices do (Diego, Monica,
// Javier and Paulina say "punto", Anna and Yannick "Punkt", Ellen and Xander "punt"; Alexandros, Melina and Milena
// stop there; Nico), where the iPhone's take it as a syllable's start. Told once, by the sounds of 'a.ba against
// 'aba.
static int plain_phonemes(EngineSlot *e, Vx *vx, const char *text, char *out, size_t cap, int *n);
static int dots_said_aloud(EngineSlot *e, Vx *vx) {
    if (!e->dots_said) {
        char a[512], b[512];
        int na = 0, nb = 0;
        if (!e->sym_read) { load_symbols(e); e->sym_read = 1; }
        int ok = plain_phonemes(e, vx, "\x1b\\toi=lhp\\'a.ba\x1b\\toi=orth\\", a, sizeof a, &na) &&
                 plain_phonemes(e, vx, "\x1b\\toi=lhp\\'aba\x1b\\toi=orth\\", b, sizeof b, &nb);
        e->dots_said = ok && strcmp(a, b) ? 2 : 1;
    }
    return e->dots_said == 2;
}

// Takes the syllable marks out of a segment's phonetic input (ESC\toi=lhp\ ... ESC\toi=orth\, ESC/+ ... ESC/+),
// with their places in the text (src); returns the segment's new length.
static size_t strip_phonetic_dots(char *seg, int32_t *src, size_t m) {
    size_t o = 0;
    int in = 0;
    for (size_t i = 0; i < m;) {
        size_t l = !strncmp(seg + i, "\x1b\\toi=lhp\\", 10) ? 10 : !strncmp(seg + i, "\x1b\\toi=orth\\", 11) ? 11
                 : !strncmp(seg + i, "\x1b/+", 3) ? 3 : 0;
        if (l) {
            in = l == 10 ? 1 : l == 11 ? 0 : !in;
            memmove(seg + o, seg + i, l);
            memmove(src + o, src + i, l * sizeof *src);
            o += l; i += l;
            continue;
        }
        if (in && seg[i] == '.') { i++; continue; }
        seg[o] = seg[i];
        src[o++] = src[i++];
    }
    seg[o] = 0;
    return o;
}


// Spelled characters are kept between sessions in the cache folder, one file per voice ("spelled-ios6_en-US.txt"):
// working one out takes the voice saying it a dozen or more times (0.2 s each with fast code, seconds without),
// and the answer depends only on the voice, its pronunciation pack and this code. A header line names those; a
// file whose header differs is written again. Each line after it is the character in hex, a tab, its L&H+
// (nothing: spelled as before) and a tab. Several processes may share the file (VoiceOver's and the app's), so each new
// line is appended in one write, and a line that doesn't read (cut short) is skipped.
// SPELLED_VERSION: raise it whenever spelled_lhp, voice_marks or what they call could give another answer.
#define SPELLED_VERSION 1
#define SPELLED_MAX 4096

static int spelled_room(EngineSlot *e) {
    if (e->nspelled < e->spelled_cap) return 1;
    if (e->spelled_cap >= SPELLED_MAX) return 0;
    int cap = e->spelled_cap ? e->spelled_cap * 2 : 64;
    void *p = realloc(e->spelled, (size_t)cap * sizeof *e->spelled);
    if (!p) return 0;
    e->spelled = p;
    e->spelled_cap = cap;
    return 1;
}

static int spelled_file(const VxStream *s, const EngineSlot *e, char *path, size_t cap, char *head, size_t hcap) {
    if (!s->cache_dir[0] || !e->key[0]) return 0;
    char key[sizeof e->key];
    snprintf(key, sizeof key, "%s", e->key);
    for (char *c = key; *c; c++) if (*c == '/' || *c == '\\' || *c == ':') *c = '_';
    if ((size_t)snprintf(path, cap, "%s/spelled-%s.txt", s->cache_dir, key) >= cap) return 0;
    const char *pack = e->pack;
    for (const char *c = e->pack; *c; c++) if ((*c == '/' || *c == '\\') && c[1]) pack = c + 1;
    snprintf(head, hcap, "classicvoices spelled %d %s %s\n", SPELLED_VERSION, e->key, pack[0] ? pack : "-");
    return 1;
}

static void spelled_load(VxStream *s, EngineSlot *e) {
    char path[1200], head[1200], line[1024];
    e->spelled_read = 1;
    if (!spelled_file(s, e, path, sizeof path, head, sizeof head)) return;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    if (!fgets(line, sizeof line, f) || strcmp(line, head)) { e->spelled_read = 2; fclose(f); return; }
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t'), *nl = strchr(line, '\n');
        // whole lines end in a tab: one cut short doesn't, even with a line break written after it
        if (!tab || !nl || nl < tab + 2 || nl[-1] != '\t' || strchr(tab + 1, '\t') != nl - 1 || (tab - line) % 2 ||
            tab == line || (size_t)(tab - line) / 2 >= sizeof e->spelled[0].ch) continue;
        char ch[sizeof e->spelled[0].ch] = {0};
        int bad = 0;
        for (char *h = line; h < tab; h += 2) {
            unsigned v;
            if (!isxdigit((unsigned char)h[0]) || !isxdigit((unsigned char)h[1]) || sscanf(h, "%2x", &v) != 1 || !v) { bad = 1; break; }
            ch[(h - line) / 2] = (char)v;
        }
        if (bad) continue;
        nl[-1] = 0;
        int dup = 0;
        for (int i = 0; i < e->nspelled && !dup; i++) dup = !strcmp(e->spelled[i].ch, ch);
        if (dup || !spelled_room(e)) continue;
        memcpy(e->spelled[e->nspelled].ch, ch, sizeof ch);
        e->spelled[e->nspelled++].lhp = tab[1] ? strdup(tab + 1) : NULL;
    }
    fclose(f);
}

static void spelled_line(FILE *f, const EngineSlot *e, int i, int newline) {
    const char *lhp = e->spelled[i].lhp ? e->spelled[i].lhp : "";
    if (strpbrk(lhp, "\t\n\r")) return;
    char line[1024];
    size_t o = newline ? (size_t)snprintf(line, sizeof line, "\n") : 0;   // after a line cut short
    for (const char *c = e->spelled[i].ch; *c; c++) o += (size_t)snprintf(line + o, sizeof line - o, "%02x", (unsigned char)*c);
    if ((size_t)snprintf(line + o, sizeof line - o, "\t%s\t\n", lhp) >= sizeof line - o) return;
    fwrite(line, 1, strlen(line), f);
    fflush(f);
}

static void spelled_save(VxStream *s, EngineSlot *e, int i) {
    char path[1200], head[1200];
    if (!spelled_file(s, e, path, sizeof path, head, sizeof head)) return;
    FILE *f = NULL;
    int cut = 0;
    if (e->spelled_read != 2 && (f = fopen(path, "rb"))) {
        cut = fseek(f, -1, SEEK_END) == 0 && getc(f) != '\n';
        fclose(f);
        f = fopen(path, "ab");
    }
    if (f) { setvbuf(f, NULL, _IOFBF, 1024); spelled_line(f, e, i, cut); fclose(f); return; }
    // none yet, or one for another version: everything known goes in a new one
    if (!(f = fopen(path, "wb"))) return;
    fputs(head, f);
    for (int j = 0; j <= i; j++) spelled_line(f, e, j, 0);
    fclose(f);
    e->spelled_read = 1;
}

// The character as this voice spells it, in L&H+, as one word with its syllables marked ("'d^.bl%).ju:" for w: a
// letter of several syllables said as one run falls in pitch, as phonemes without marks do), or NULL if it
// can't be told.
static const char *spelled_lhp(VxStream *s, Vx *vx, const char *ch, size_t len) {
    EngineSlot *e = NULL;
    for (int i = 0; i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) e = &s->engines[i];
    if (!e || len >= sizeof e->spelled[0].ch) return NULL;
    if (!e->spelled_read) spelled_load(s, e);
    for (int i = 0; i < e->nspelled; i++)
        if (strlen(e->spelled[i].ch) == len && !memcmp(e->spelled[i].ch, ch, len)) return e->spelled[i].lhp;
    if (!spelled_room(e)) return NULL;
    if (!e->sym_read) { load_symbols(e); e->sym_read = 1; }
    char text[32];
    snprintf(text, sizeof text, "\x1b\\tn=spell\\%.*s", (int)len, ch);
    PhonemeList l = {{0}, 0};
    vx_set_phoneme_callback(vx, collect_phoneme, &l);
    int rc = vx_speak_utf8(vx, text, discard_pcm, NULL);
    vx_set_phoneme_callback(vx, NULL, NULL);
    // A capital: the voice says "capital" and the letter. Where the small letter's sounds start, a new word
    // (said as one, "capital A" had one stress, on "cap"; Nico)
    int split = -1;
    if (!rc && len == 1 && ch[0] >= 'A' && ch[0] <= 'Z') {
        PhonemeList sm = {{0}, 0};
        snprintf(text, sizeof text, "\x1b\\tn=spell\\%c", ch[0] - 'A' + 'a');
        vx_set_phoneme_callback(vx, collect_phoneme, &sm);
        int rc2 = vx_speak_utf8(vx, text, discard_pcm, NULL);
        vx_set_phoneme_callback(vx, NULL, NULL);
        int a = l.n, b = sm.n;  // compare from the end, silences left out
        while (!rc2 && b > 0) {
            while (a > 0 && e->sym[l.code[a - 1] & 255] && (!strcmp(e->sym[l.code[a - 1] & 255], "#") || !strcmp(e->sym[l.code[a - 1] & 255], "_"))) a--;
            while (b > 0 && e->sym[sm.code[b - 1] & 255] && (!strcmp(e->sym[sm.code[b - 1] & 255], "#") || !strcmp(e->sym[sm.code[b - 1] & 255], "_"))) b--;
            if (!b) break;
            if (!a || (l.code[a - 1] & 255) != (sm.code[b - 1] & 255)) { a = -1; break; }
            a--; b--;
        }
        if (!rc2 && a > 0 && b == 0) split = a;
        // or the letter first ("ese mayúscula", "S majuscule"): a new word where the small letter's sounds end
        if (!rc2 && split < 0 && sm.n > 0) {
            int i = 0, j = 0;
            for (;;) {
                while (i < l.n && e->sym[l.code[i] & 255] && (!strcmp(e->sym[l.code[i] & 255], "#") || !strcmp(e->sym[l.code[i] & 255], "_"))) i++;
                while (j < sm.n && e->sym[sm.code[j] & 255] && (!strcmp(e->sym[sm.code[j] & 255], "#") || !strcmp(e->sym[sm.code[j] & 255], "_"))) j++;
                if (j == sm.n || i == l.n || (l.code[i] & 255) != (sm.code[j] & 255)) break;
                i++; j++;
            }
            if (j == sm.n && i > 0 && i < l.n) split = i;
        }
    }
    char lhp[256] = "'";
    size_t o = 1;
    int said = 0, ok = !rc, gap = 0;
    for (int i = 0; i < l.n && ok; i++) {
        const char *y = e->sym[l.code[i] & 255];
        if (!y) { ok = 0; break; }
        if (i == split) gap = said;
        if (!strcmp(y, "#") || !strcmp(y, "_")) { gap = gap || said; continue; }   // silence
        // p{ t{ k{ as reported, written back, are said unaspirated ("alt + p": 14 ms to the vowel against the
        // engine's own spelling's 54; Nico): the plain p t k, which a stressed syllable aspirates
        int unasp = strchr("ptk", y[0]) && y[1] == '{' && !y[2];
        o += (size_t)snprintf(lhp + o, sizeof lhp - o, "%s%.*s", gap ? "\t" : said ? " " : "", unasp ? 1 : (int)strlen(y), y);
        said = 1;
        gap = 0;
        if (o >= sizeof lhp - 1) ok = 0;
    }
    snprintf(e->spelled[e->nspelled].ch, sizeof e->spelled[0].ch, "%.*s", (int)len, ch);
    // each word its own ("capital A" as one word had one stress, on "cap"; Nico), with the stress, syllables and
    // tones the voice gives it (voice_marks: "ese mayúscula" is 'e.se_ma.'Jus.ku.la; Nico)
    char *joined = NULL;
    if (ok && said) {
        char marked[640];
        snprintf(text, sizeof text, "\x1b\\tn=spell\\%.*s", (int)len, ch);
        if (voice_marks(s, e, vx, text, lhp + 1, 16, NULL, marked, sizeof marked) == 1) joined = strdup(marked);
    }
    if (!joined && ok && said) {
        joined = calloc(1, 640);
        for (char *w = lhp + 1, *next; w && joined; w = next) {  // the symbols after the stress mark
            next = strchr(w, '\t');
            if (next) *next++ = 0;
            char *one = spliced_word(e, "'", 1, w);
            if (one && strlen(joined) + strlen(one) + 2 < 640) {
                if (*joined) strcat(joined, " ");
                strcat(joined, one);
            } else { free(joined); joined = NULL; }
            free(one);
        }
    }
    if (!joined && ok && said) for (char *c = lhp; *c; c++) if (*c == '\t') *c = ' ';
    e->spelled[e->nspelled].lhp = joined ? joined : ok && said ? strdup(lhp) : NULL;   // (NULL: spell it as before)
    if (!rc) spelled_save(s, e, e->nspelled);   // (an engine that refused may say it another time)
    return e->spelled[e->nspelled++].lhp;
}

// The voice's phonemes for text said plainly, silences left out: L&H+ symbols into out (space-separated), their
// number into *n; 0 if they can't all be told. Said at the fastest rate: the same phonemes (checked on a set of
// words), about a third of the time (the audio is thrown away).
static int plain_phonemes(EngineSlot *e, Vx *vx, const char *text, char *out, size_t cap, int *n) {
    struct { uint32_t code[64]; int n; } l = {{0}, 0};
    char t[160];
    snprintf(t, sizeof t, "\x1b\\rate=400\\\x1b\\tn=normal\\%s", text);
    vx_set_phoneme_callback(vx, collect_phoneme_64, &l);
    int rc = vx_speak_utf8(vx, t, discard_pcm, NULL);
    vx_set_phoneme_callback(vx, NULL, NULL);
    if (rc || l.n >= 64) return 0;
    size_t o = 0;
    *n = 0;
    out[0] = 0;
    for (int i = 0; i < l.n; i++) {
        const char *y = e->sym[l.code[i] & 255];
        if (!y) return 0;
        if (!strcmp(y, "#") || !strcmp(y, "_")) continue;
        o += (size_t)snprintf(out + o, o < cap ? cap - o : 0, "%s%s", *n ? " " : "", y);
        if (o >= cap) return 0;
        (*n)++;
    }
    return 1;
}

// Phonetic input starting at p: the switch's length, and the switch back to text (ESC\toi=lhp\ ... ESC\toi=orth\;
// iOS 4: ESC/+ ... ESC/+). 0 if there's none.
static size_t phonetic_in(const char *p, const char **out) {
    if (!strncmp(p, "\x1b\\toi=lhp\\", 10)) { *out = "\x1b\\toi=orth\\"; return 10; }
    if (!strncmp(p, "\x1b/+", 3)) { *out = "\x1b/+"; return 3; }
    return 0;
}

// Space-separated L&H+ symbols into an array (pointers into buf, which is changed); their number.
static int split_syms(char *buf, char **out, int cap) {
    int n = 0;
    for (char *t = strtok(buf, " "); t && n < cap; t = strtok(NULL, " ")) out[n++] = t;
    return n;
}

static int lhp_vowel(const char *y);

// The same sound, aspirated or not, syllabic or not (k{ alone, k in the word; l%) at a word's end, l before -ed).
static int sym_same(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la > 1 && a[la - 1] == '{') la--;
    if (lb > 1 && b[lb - 1] == '{') lb--;
    if (la > 2 && !memcmp(a + la - 2, "%)", 2)) la -= 2;
    if (lb > 2 && !memcmp(b + lb - 2, "%)", 2)) lb -= 2;
    return la == lb && !memcmp(a, b, la);
}

static int vowel_count(const char *syms) {
    char buf[512], *t[64];
    snprintf(buf, sizeof buf, "%s", syms);
    int n = split_syms(buf, t, 64), v = 0;
    for (int i = 0; i < n; i++) v += lhp_vowel(t[i]) != 0;
    return v;
}

// Whether the voice says these letters alone as a word, not letter by letter ("sk" as "ess kay"; Czech's krk is a
// word): their phonemes said plainly aren't those of spelling them. 1 if it can't be told. A lone letter is always
// said as its name, so that can't tell a vowel's from a consonant's (British "r" is just A): one is a vowel letter
// or any non-ASCII one, as before.
static int sayable(EngineSlot *e, Vx *vx, const char *t, size_t n, const char *plain) {
    char text[80], spelled[512];
    int ns = 0;
    unsigned char c0 = (unsigned char)t[0];
    if (n == 1 || (c0 >= 0xC0 && n <= (c0 >= 0xF0 ? 4u : c0 >= 0xE0 ? 3u : 2u)))
        return c0 >= 0x80 || strchr("aeiouyAEIOUY", c0) != NULL;
    if (n + 16 > sizeof text) return 1;
    // spelled in lowercase: a capital's name has "capital" too ("C majuscule")
    size_t o = (size_t)snprintf(text, sizeof text, "\x1b\\tn=spell\\");
    for (size_t i = 0; i < n; i++) text[o++] = t[i] >= 'A' && t[i] <= 'Z' ? t[i] + 32 : t[i];
    text[o] = 0;
    if (!plain_phonemes(e, vx, text, spelled, sizeof spelled, &ns)) return 1;
    // read plainly, a run the voice spells has a vowel for each letter's name, as spelling it does (German reads
    // "pr" p e: ? ER, spelled p e: ER; "ss" E s t s E t); read as a word, fewer ("evious" 3, spelled 6)
    int vp = vowel_count(plain), vs = vowel_count(spelled);
    if (getenv("CV_SPLICEDEBUG")) fprintf(stderr, "sayable %.*s: [%s] %d, spelled [%s] %d\n", (int)n, t, plain, vp,
                                          spelled, vs);
    return vp < vs;
}

// How well two runs of L&H+ symbols line up, in order: 2 for each the same, 1 for a vowel against a vowel (a
// word's "a" said alone as $, in it as @).
static int align_score(char **x, int nx, char **y, int ny) {
    int d[65][65];
    for (int i = 0; i <= nx; i++)
        for (int j = 0; j <= ny; j++) {
            if (!i || !j) { d[i][j] = 0; continue; }
            int m = sym_same(x[i - 1], y[j - 1]) ? 2 : lhp_vowel(x[i - 1]) && lhp_vowel(y[j - 1]) ? 1 : 0;
            int best = d[i - 1][j - 1] + m;
            if (d[i - 1][j] > best) best = d[i - 1][j];
            if (d[i][j - 1] > best) best = d[i][j - 1];
            d[i][j] = best;
        }
    return d[nx][ny];
}

// Where `word` is cut at byte `cut`, as a count of the voice's phonemes for the whole word (whole, nw of them):
// how many of them its first `cut` letters make. The letters before the cut and those after it are each said
// alone, and the cut goes where the two line up best with the whole word ("r" | "ugged": a lone "r" is the
// letter's name, A R+, and "ugged" alone ^ g d; in the word, R+ ^ g I d, so the cut is after R+); of cuts as good,
// the one nearest their counts. -1 if neither side can be said.
static int cut_phonemes(EngineSlot *e, Vx *vx, const char *word, size_t cut, char **whole, int nw) {
    size_t wl = strlen(word);
    if (!cut) return 0;
    if (cut >= wl) return nw;
    char a[512], b[512], head[64], *ta[64], *tb[64];
    int na = 0, nb = 0;
    snprintf(head, sizeof head, "%.*s", (int)cut, word);
    int oka = plain_phonemes(e, vx, head, a, sizeof a, &na), okb = plain_phonemes(e, vx, word + cut, b, sizeof b, &nb);
    // a side the voice spells when it's said alone ("r" as "ar") is no help, unless both are
    int say_a = !oka || sayable(e, vx, word, cut, a), say_b = !okb || sayable(e, vx, word + cut, wl - cut, b);
    na = oka && na ? split_syms(a, ta, 64) : 0;
    nb = okb && nb ? split_syms(b, tb, 64) : 0;
    if (say_a != say_b) { if (!say_a) na = 0; else nb = 0; }
    if (!na && !nb) return -1;
    int best = -1, best_score = -1, best_share = -1, best_empty = 0, best_off = 0;
    for (int k = 0; k <= nw; k++) {
        int sa = align_score(ta, na, whole, k), sb = align_score(tb, nb, whole + k, nw - k), sc = sa + sb;
        // of cuts as good: the one where each side's match is the larger share of its own sounds ("ssy" alone is
        // spelled out: many sounds, few of them the word's), then one leaving no letters without sounds, then the
        // one nearest their counts
        int share = !na ? sb : !nb ? sa : sa * nb + sb * na;
        int empty = (k == 0) + (k == nw);
        int off = (na ? abs(na - k) : 0) + (nb ? abs(nb - (nw - k)) : 0);
        if (sc > best_score || (sc == best_score && (share > best_share || (share == best_share &&
            (empty < best_empty || (empty == best_empty && off < best_off)))))) {
            best = k; best_score = sc; best_share = share; best_empty = empty; best_off = off;
        }
    }
    if (getenv("CV_SPLICEDEBUG")) {
        fprintf(stderr, "cut %s|%s whole=", head, word + cut);
        for (int i = 0; i < nw; i++) fprintf(stderr, "%s ", whole[i]);
        fprintf(stderr, " a=");
        for (int i = 0; i < na; i++) fprintf(stderr, "%s ", ta[i]);
        fprintf(stderr, " b=");
        for (int i = 0; i < nb; i++) fprintf(stderr, "%s ", tb[i]);
        fprintf(stderr, " -> %d\n", best);
    }
    return best;
}

// The same consonant, the voice's aspirated or flapped one for it: British t%{ for t; American English's flap r6
// for t or d ("download|ed" is d a&U n l o&U r6 I d).
static int same_or_flap(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la > 2 && !strcmp(a + la - 2, "%{")) la -= 2;
    if (lb > 2 && !strcmp(b + lb - 2, "%{")) lb -= 2;
    if (la == lb && !memcmp(a, b, la)) return 1;
    if (la == 2 && !memcmp(a, "r6", 2)) { const char *t = a; a = b; b = t; la = lb; lb = 2; }
    return lb == 2 && !memcmp(b, "r6", 2) && (a[0] == 't' || a[0] == 'd') && (la == 1 || a[1] == '{');
}

// Where phonemes standing for a word's first letters (before: L&H+, as a dictionary gives them) end in the voice's
// own phonemes for the whole word (nw of them): just past the last of the voice's they line up with. They're those
// letters' real sounds, where the letters said alone often aren't ("reconfigur" alone is R+ I k A n f I g E0, and
// its "e" alone i took reconfigure's u R+ for the e, said again after the phonemes; Nico). -1 if they can't be
// read as the voice's symbols, or don't line up with the word well (another pronunciation: the letters decide).
static int phonemes_end(EngineSlot *e, const char *before, size_t len, char **whole, int nw) {
    char *tok[64], buf[64][16];
    int n = 0;
    for (size_t i = 0; i < len;) {
        if (strchr("'.\"_", before[i])) {
            i += before[i] == '\'' && i + 1 < len && before[i + 1] == '2' ? 2 : 1;
            continue;
        }
        size_t best = 0;
        for (int c = 0; c < 256; c++) {
            const char *y = e->sym[c];
            size_t l = y ? strlen(y) : 0;
            if (l > best && l <= len - i && l < 16 && !strncmp(before + i, y, l) && strcmp(y, "#") && strcmp(y, "_"))
                best = l;
        }
        if (!best || n >= 64) {
            if (getenv("CV_SPLICEDEBUG")) fprintf(stderr, "phonemes_end %.*s: no symbol at %zu\n", (int)len, before, i);
            return -1;
        }
        memcpy(buf[n], before + i, best);
        buf[n][best] = 0;
        tok[n] = buf[n];
        n++;
        i += best;
    }
    if (!n) return -1;
    // lined up with the word's first k sounds, all of them (2 the same, 1 a vowel for a vowel, -1 any other or
    // one left out on either side: the r6 r6 of an r can't skip "rugged" to its d); the first k that lines up best
    // (none of the word's sounds after it is theirs)
    static int d[65][65];
    if (nw > 64) return -1;
    for (int i = 0; i <= n; i++)
        for (int j = 0; j <= nw; j++) {
            if (!i || !j) { d[i][j] = -(i + j); continue; }
            int m = sym_same(tok[i - 1], whole[j - 1]) || same_or_flap(tok[i - 1], whole[j - 1]) ? 2
                  : lhp_vowel(tok[i - 1]) && lhp_vowel(whole[j - 1]) ? 1 : -1;
            int best = d[i - 1][j - 1] + m;
            if (d[i - 1][j] - 1 > best) best = d[i - 1][j] - 1;
            if (d[i][j - 1] - 1 > best) best = d[i][j - 1] - 1;
            d[i][j] = best;
        }
    int top = -1000, at = -1;
    for (int k = 0; k <= nw; k++)
        if (d[n][k] > top) { top = d[n][k]; at = k; }
    if (getenv("CV_SPLICEDEBUG")) fprintf(stderr, "phonemes_end %.*s: %d symbols, score %d at %d of %d\n", (int)len, before, n, top, at, nw);
    // as many points as symbols (2 for each the voice's own, 1 a vowel for a vowel; British k%{ isn't k)
    return top >= n ? at : -1;
}

// How this voice says the letters of `word` from byte `from` to byte `to`, in L&H+ (space-separated), as it says
// them in the whole word ("boosted", 5..7 -> "I d"; "round", 1..5 -> "aU n d"; "asterisk", 2..6 -> "t E r I").
// NULL if that can't be told, "" if they're silent (rewrit|e). Cached by word, from and to. (A community
// dictionary's phonetic span with letters before, after or between them: cv_dict.h.)
static const char *spliced_letters(VxStream *s, Vx *vx, const char *word, size_t from, size_t to, const char *before,
                                   size_t blen) {
    EngineSlot *e = NULL;
    for (int i = 0; i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) e = &s->engines[i];
    size_t wl = strlen(word), key = from << 16 | to;
    uint64_t bh = 1469598103934665603ULL;
    for (size_t i = 0; before && i < blen; i++) bh = (bh ^ (unsigned char)before[i]) * 1099511628211ULL;
    if (before) key ^= (size_t)(bh << 32);
    if (!e || from >= to || to > wl || (!from && to == wl) || wl >= sizeof e->spliced[0].word) return NULL;
    int have = e->nspliced < 32 ? e->nspliced : 32;
    for (int i = 0; i < have; i++)
        if (e->spliced[i].stem == key && !strcmp(e->spliced[i].word, word)) return e->spliced[i].lhp;
    if (!e->sym_read) { load_symbols(e); e->sym_read = 1; }
    char whole[512], *tw[64];
    int nw = 0;
    char *lhp = NULL;
    if (plain_phonemes(e, vx, word, whole, sizeof whole, &nw) && nw > 0) {
        nw = split_syms(whole, tw, 64);
        int k0 = before ? phonemes_end(e, before, blen, tw, nw) : -1;
        if (k0 < 0) k0 = cut_phonemes(e, vx, word, from, tw, nw);
        int k1 = cut_phonemes(e, vx, word, to, tw, nw);
        if (k0 >= 0 && k1 >= 0) {
            if (k1 < k0) k1 = k0;
            size_t len = 1;
            for (int i = k0; i < k1; i++) len += strlen(tw[i]) + 1;
            lhp = calloc(1, len);
            for (int i = k0; i < k1; i++) {
                if (i > k0) strcat(lhp, " ");
                strcat(lhp, tw[i]);
            }
        }
    }
    int slot = e->nspliced++ % 32;
    if (e->nspliced > 32) free(e->spliced[slot].lhp);
    snprintf(e->spliced[slot].word, sizeof e->spliced[slot].word, "%s", word);
    e->spliced[slot].stem = key;
    e->spliced[slot].lhp = lhp;
    return lhp;
}

// How this voice ends `word` past its first `stem` bytes ("boosted", 5 -> "I d"); NULL if that can't be told, ""
// if the ending is silent (rewrit|e, Levi: "rewrite e").
static const char *spliced_suffix(VxStream *s, Vx *vx, const char *word, size_t stem) {
    return stem ? spliced_letters(s, vx, word, stem, strlen(word), NULL, 0) : NULL;
}

// How this voice starts `word` with its first `pre` bytes, as one word: no spaces ("decompile", 1 -> "d"). NULL
// if that can't be told.
static const char *spliced_prefix(VxStream *s, Vx *vx, const char *word, size_t pre) {
    EngineSlot *e = NULL;
    for (int i = 0; i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) e = &s->engines[i];
    const char *l = pre ? spliced_letters(s, vx, word, 0, pre, NULL, 0) : NULL;
    if (!l || !*l || !e) return NULL;
    // kept unspaced in the cache's own string (a second ask finds it already joined)
    for (int i = 0; i < 32 && i < e->nspliced; i++)
        if (e->spliced[i].lhp == l) for (char *c = e->spliced[i].lhp; *c; c++) if (*c == ' ') memmove(c, c + 1, strlen(c));
    return l;
}

// L&H+ symbols a syllable is built on (vowels start with one of these), and the consonants a syllable may begin
// with in pairs (pl, tR+, sk ...).
static int lhp_vowel(const char *y) { return strchr("aeiouyAEIOUY$@^", y[0]) != NULL || strstr(y, "%)") != NULL; }  // (%): syllabic)
static int lhp_stop(const char *y) { return strchr("pbtdkg", y[0]) && (!y[1] || y[1] == '{'); }
static int lhp_glide(const char *y) { return !strcmp(y, "R+") || !strcmp(y, "l") || !strcmp(y, "w") || !strcmp(y, "j"); }
static int lhp_onset(char **c, int k) {
    if (k <= 1) return 1;
    if (k == 2) return ((lhp_stop(c[0]) || c[0][0] == 'f' || c[0][0] == 'T' || c[0][0] == 'S') && lhp_glide(c[1])) ||
                       (c[0][0] == 's' && !c[0][1] && (lhp_stop(c[1]) || c[1][0] == 'm' || c[1][0] == 'n'));
    return k == 3 && c[0][0] == 's' && !c[0][1] && lhp_stop(c[1]) && lhp_glide(c[2]);
}

// The dictionary's phonemes for a word's start (L&H+, marked as vxphonemes writes them) and the voice's own
// for its rest ("I d", spliced_suffix), as one word: no spaces (Vocalizer would phrase each piece apart), and
// syllable marks from the start's last vowel on, before each vowel's onset. malloc'd; NULL if the start can't be
// read as this voice's symbols.
static char *spliced_word(EngineSlot *e, const char *start, size_t len, const char *rest) {
    char *tok[160];
    int n = 0, start_n;
    for (size_t i = 0; i < len && n < 120;) {  // the start, longest symbols first
        size_t best = 0;
        if (start[i] == '\'' || start[i] == '.' || start[i] == '_' || start[i] == ':')
            best = start[i] == '\'' && start[i + 1] == '2' ? 2 : 1;
        if (!best)
            for (int c = 0; c < 256; c++) {
                const char *y = e->sym[c];
                size_t l = y ? strlen(y) : 0;
                if (l > best && l <= len - i && !strncmp(start + i, y, l) && strcmp(y, "#") && strcmp(y, "_")) best = l;
            }
        if (!best) { for (int k = 0; k < n; k++) free(tok[k]); return NULL; }
        tok[n++] = strndup(start + i, best);
        i += best;
    }
    start_n = n;
    for (const char *r = rest; *r && n < 158;) {
        const char *sp = strchr(r, ' ');
        size_t l = sp ? (size_t)(sp - r) : strlen(r);
        if (l) tok[n++] = strndup(r, l);
        r += l;
        while (*r == ' ') r++;
    }
    // English voices: vxphonemes marks u's length (Samantha would read a syllabified "bu." as in "book")
    int long_u = (strstr(e->ldir, "/en-") != NULL || strstr(e->key, "/en-") != NULL) &&
                 strncmp(e->key, "ios3", 4) && strncmp(e->key, "ios4", 4) && strncmp(e->key, "ios5", 4);  // (they drop a u:)
    for (size_t i = 0; i + 1 < len && !long_u; i++) long_u = start[i] == 'u' && start[i + 1] == ':';
    int from = 0;  // the start's last vowel
    for (int i = 0; i < start_n; i++) if (lhp_vowel(tok[i])) from = i;
    char *out = malloc(len + strlen(rest) * 2 + 64);
    size_t o = 0;
    int last_vowel = -1;
    for (int i = 0; i < n; i++) {
        int mark = tok[i][0] == '\'' || tok[i][0] == '.' || tok[i][0] == '_' || tok[i][0] == ':';
        if (!mark && lhp_vowel(tok[i]) && i > from && i >= start_n && last_vowel >= 0) {
            // the consonants since the last vowel, unless a mark already starts this syllable
            int k = 0, marked = 0;
            char *c[16];
            for (int j = last_vowel + 1; j < i; j++) {
                if (tok[j][0] == '\'' || tok[j][0] == '.' || tok[j][0] == '_') marked = 1;
                else if (tok[j][0] == ':') continue;
                else if (k < 16) c[k++] = tok[j];
            }
            if (!marked) {
                int onset = k;
                while (onset > 0 && lhp_onset(c + onset - 1, k - onset + 1)) onset--;
                size_t back = 0;  // the onset's symbols are already written: put the mark before them
                for (int j = onset; j < k; j++) back += strlen(c[j]);
                memmove(out + o - back + 1, out + o - back, back);
                out[o - back] = '.';
                o++;
            }
        }
        size_t l = strlen(tok[i]);
        memcpy(out + o, tok[i], l);
        o += l;
        if (long_u && i >= start_n && !strcmp(tok[i], "u")) out[o++] = ':';
        if (!mark && lhp_vowel(tok[i])) last_vowel = i;
    }
    out[o] = 0;
    for (int i = 0; i < n; i++) free(tok[i]);
    return out;
}

// ---------------------------------------------------------------- the voice's own stress, syllables and tones

// Vocalizer reports each phoneme it says, but not its stress, syllables or tone; its audio has them. A word said as
// phonemes sounds exactly as the word said as text when, and only when, they're the voice's own (iOS 6 Monica:
// mayúscula is ma.'Jus.ku.la, every other stress or syllable break sounds different; Samantha's banana b$.'n@.n$;
// Ting-Ting's 妈 ma55). So they're found by trying them until the two sound the same, nearer ones first: the
// phonemes' lengths and pitch tell which tries come closer. Said at the top rate, as plain_phonemes does (the same
// holds there). CV_MARKSDEBUG=1 prints each search, 2 each try.

typedef struct {
    uint64_t hash;
    int16_t *pcm;
    size_t frames, cap;
    int n;                 // phonemes, silences left out
    uint32_t code[96], at[96], end[96];
    float f0[96][3];       // pitch (Hz) at a quarter, half and three quarters of each; 0 unvoiced
} Probe;

static int probe_pcm(void *ctx, const int16_t *x, size_t n) {
    Probe *p = ctx;
    for (size_t i = 0; i < n; i++) p->hash = (p->hash ^ (uint16_t)x[i]) * 1099511628211ULL;
    if (p->frames + n > p->cap) {
        size_t c = (p->frames + n) * 2;
        int16_t *q = realloc(p->pcm, c * sizeof *q);
        if (!q) return 1;
        p->pcm = q;
        p->cap = c;
    }
    memcpy(p->pcm + p->frames, x, n * sizeof *x);
    p->frames += n;
    return 0;
}

typedef struct { uint32_t code[96], at[96]; int n; } ProbeMarks;
static void probe_phoneme(void *ctx, uint32_t code, uint32_t sample) {
    ProbeMarks *m = ctx;
    if (m->n < 96) { m->code[m->n] = code; m->at[m->n++] = sample; }
}

// The pitch around sample `at` (Hz), 0 where it's unvoiced: the lag of the best normalised autocorrelation over
// 75-400 Hz, the shortest one nearly as good (not an octave down).
static float probe_pitch(const Probe *p, size_t at) {
    enum { WIN = 360, LO = 55, HI = 294 };
    if (p->frames < WIN + HI + 2) return 0;
    size_t s = at > WIN / 2 ? at - WIN / 2 : 0;
    if (s + WIN + HI > p->frames) s = p->frames - WIN - HI;
    const int16_t *x = p->pcm + s;
    double e0 = 0, r[HI + 1];
    for (int i = 0; i < WIN; i++) e0 += (double)x[i] * x[i];
    if (e0 < WIN * 200.0 * 200.0) return 0;
    double best = 0;
    for (int lag = LO; lag <= HI; lag++) {
        double c = 0, e1 = 0;
        for (int i = 0; i < WIN; i++) { c += (double)x[i] * x[i + lag]; e1 += (double)x[i + lag] * x[i + lag]; }
        r[lag] = c / sqrt(e0 * e1 + 1);
        if (r[lag] > best) best = r[lag];
    }
    if (best < 0.6) return 0;
    for (int lag = LO + 1; lag < HI; lag++)
        if (r[lag] >= best * 0.9 && r[lag] >= r[lag - 1] && r[lag] >= r[lag + 1]) return 22050.0f / (float)lag;
    return 0;
}

// Says text (engine text) at the top rate into p; 0 if the engine refused it.
static int probe(EngineSlot *e, Vx *vx, const char *text, Probe *p) {
    size_t tl = strlen(text) + 16;
    char *t = malloc(tl);
    if (!t) return 0;
    snprintf(t, tl, "\x1b\\rate=400\\%s", text);
    ProbeMarks m = {{0}, {0}, 0};
    p->hash = 1469598103934665603ULL;
    p->frames = 0;
    p->n = 0;
    vx_set_phoneme_callback(vx, probe_phoneme, &m);
    int rc = vx_speak_utf8(vx, t, probe_pcm, p);
    vx_set_phoneme_callback(vx, NULL, NULL);
    free(t);
    if (rc || !p->frames || m.n >= 96) return 0;
    for (int i = 0; i < m.n; i++) {
        const char *y = e->sym[m.code[i] & 255];
        if (y && (!strcmp(y, "#") || !strcmp(y, "_"))) continue;
        p->code[p->n] = m.code[i] & 255;
        p->at[p->n] = m.at[i];
        p->end[p->n] = i + 1 < m.n ? m.at[i + 1] : (uint32_t)p->frames;
        if (p->end[p->n] < p->at[p->n]) p->end[p->n] = p->at[p->n];
        for (int q = 0; q < 3; q++)
            p->f0[p->n][q] = probe_pitch(p, p->at[p->n] + (size_t)(p->end[p->n] - p->at[p->n]) * (size_t)(q + 1) / 4);
        p->n++;
    }
    return 1;
}

// How far apart two probes sound: their phonemes' lengths and pitch (a semitone's difference counts as much as
// a quarter longer), and each that isn't the same. A different number of them: far.
static double probe_distance(const Probe *a, const Probe *b) {
    if (a->n != b->n) return 1e9;
    double d = fabs(log((a->frames + 1.0) / (b->frames + 1.0)));
    for (int i = 0; i < a->n; i++) {
        if (a->code[i] != b->code[i]) d += 1;
        d += fabs(log((a->end[i] - a->at[i] + 20.0) / (b->end[i] - b->at[i] + 20.0)));
        for (int q = 0; q < 3; q++) {
            float fa = a->f0[i][q], fb = b->f0[i][q];
            if (fa > 0 && fb > 0) d += fabs(log(fa / fb)) * 4;
            else if ((fa > 0) != (fb > 0)) d += 0.1;
        }
    }
    return d;
}


// As L&H+: words apart by _, syllables by ., ' before the stressed one, tones written in.
static void marks_text(const Marks *m, VxStream *s, const char *key, char *out, size_t cap) {
    size_t o = 0;
    int k = 0;
    out[0] = 0;
    for (int i = 0; i < m->n && o + 24 < cap; i++) {
        if (m->word[i] && i) out[o++] = '_';
        while (k < m->nn && m->nuc[k] < i) k++;
        for (int j = 0; j < m->nn; j++)
            if (m->start[j] == i && !m->merged[j]) {
                if (!m->word[i] && !m->nodots) out[o++] = '.';
                if (m->stress[j]) out[o++] = '\'';
            }
        const char *y = m->sym[i];
        char toned[16];
        for (int j = 0; j < m->nn; j++)
            if (m->nuc[j] == i && m->tone[j] >= 0 && !m->merged[j] &&
                vx_tone_symbol(s->root, s->asset_root, key, y, m->tones[m->tone[j]], toned)) y = toned;
        o += (size_t)snprintf(out + o, cap - o, "%s", y);
    }
    out[o < cap ? o : cap - 1] = 0;
}

// The X-SAMPA marks before symbol i: . where a syllable starts within a word, " where the stressed one does.
static const char *marks_before(const Marks *m, int i) {
    for (int j = 0; j < m->nn; j++)
        if (m->start[j] == i && !m->merged[j]) return m->word[i] ? (m->stress[j] ? "\"" : "") : m->stress[j] ? ".\"" : ".";
    return "";
}

// The marks for these symbols (space-separated, a tab before each word but the first) that sound as `target`
// (engine text) does, as L&H+ into out ("'e.se_ma.'Jus.ku.la") and into *mp (may be NULL), trying at most about
// `budget` of them: 1 if they sound exactly the same, 0 if none did (out is then the nearest found: tones in words of
// several syllables can be wrong there, Mandarin's 北京), -1 if they can't be tried. First tries: the syllable whose
// vowel the voice holds longest stressed in each word, a syllable starting with the longest onset (lhp_onset), no
// tones.
static int voice_marks(VxStream *s, EngineSlot *e, Vx *vx, const char *target, const char *syms, int budget, Marks *mp,
                       char *out, size_t cap) {
    Marks m;
    memset(&m, 0, sizeof m);
    out[0] = 0;
    int first = 1;
    for (const char *p = syms; *p && m.n < 96;) {
        if (*p == '\t') { first = 1; p++; continue; }
        if (*p == ' ') { p++; continue; }
        size_t l = strcspn(p, " \t");
        if (l >= sizeof m.sym[0]) return -1;
        memcpy(m.sym[m.n], p, l);
        m.sym[m.n][l] = 0;
        m.word[m.n++] = (unsigned char)first;
        first = 0;
        p += l;
    }
    if (!m.n) return -1;
    m.ntone = vx_voice_tones(s->root, s->asset_root, e->key, m.tones, 12);
    m.nodots = dots_said_aloud(e, vx);
    // iOS 3 and 4 take phonemes between ESC/+ (iOS 4 reads ESC\toi=lhp\ input out as text)
    int old = !strncmp(e->key, "ios3/", 5) || !strncmp(e->key, "ios4/", 5);
    // syllables: each vowel (a word without one: its last sound, Mandarin's ʐ̩)
    for (int ws = 0; ws < m.n;) {
        int we = ws + 1;
        while (we < m.n && !m.word[we]) we++;
        int any = 0;
        for (int i = ws; i < we && m.nn < 48; i++)
            if (lhp_vowel(m.sym[i])) {
                m.nuc[m.nn] = i;
                // a syllable after another starts after its vowel, at the longest onset a word can start with
                if (any) {
                    int prev = m.nuc[m.nn - 1], k = i - prev - 1, onset = k;
                    char *c[16];
                    for (int j = 0; j < k && j < 16; j++) c[j] = m.sym[prev + 1 + j];
                    if (k <= 16) while (onset > 0 && lhp_onset(c + onset - 1, k - onset + 1)) onset--;
                    m.lo[m.nn] = prev + 1;
                    m.start[m.nn] = prev + 1 + onset;
                } else m.lo[m.nn] = m.start[m.nn] = ws;
                m.stress[m.nn] = !any;
                m.tone[m.nn++] = -1;
                any = 1;
            }
        if (!any && m.nn < 48) {
            m.nuc[m.nn] = we - 1;
            m.lo[m.nn] = m.start[m.nn] = ws;
            m.stress[m.nn] = 1;
            m.tone[m.nn++] = -1;
        }
        ws = we;
    }
    Probe want = {0}, got = {0};
    char *text = malloc(cap + 32);
    int result = -1, tries = 0;
    double best = 1e18;
    if (!text || !probe(e, vx, target, &want)) goto done;
    // each one said is remembered: the search comes back to some
    enum { MEMO = 256 };
    uint64_t memo_h[MEMO];
    double memo_d[MEMO];
    int nmemo = 0, seen;
#define TRY() do { \
        marks_text(&m, s, e->key, out, cap); \
        uint64_t h_ = 1469598103934665603ULL; \
        for (const char *q_ = out; *q_; q_++) h_ = (h_ ^ (unsigned char)*q_) * 1099511628211ULL; \
        seen = 0; \
        for (int i_ = 0; i_ < nmemo && !seen; i_++) if (memo_h[i_] == h_) { d = memo_d[i_]; seen = 1; } \
        if (seen) break; \
        snprintf(text, cap + 32, old ? "\x1b/+%s\x1b/+" : "\x1b\\toi=lhp\\%s\x1b\\toi=orth\\", out); \
        tries++; \
        if (!probe(e, vx, text, &got)) d = 1e12; \
        else if (got.hash == want.hash && got.frames == want.frames) { result = 1; goto done; } \
        else d = probe_distance(&want, &got); \
        if (getenv("CV_MARKSDEBUG") && atoi(getenv("CV_MARKSDEBUG")) > 1) { \
            fprintf(stderr, "  %.3f %s [", d, out); \
            for (int q_ = 0; q_ < got.n; q_++) fprintf(stderr, "%s ", e->sym[got.code[q_]] ? e->sym[got.code[q_]] : "?"); \
            fprintf(stderr, "] want ["); \
            for (int q_ = 0; q_ < want.n; q_++) fprintf(stderr, "%s ", e->sym[want.code[q_]] ? e->sym[want.code[q_]] : "?"); \
            fprintf(stderr, "]\n"); \
        } \
        if (nmemo < MEMO) { memo_h[nmemo] = h_; memo_d[nmemo++] = d; } \
    } while (0)
    double d;
    TRY();
    // A sound the voice names one way in its report but takes back as another (English's aspirated t{, which it
    // aspirates itself where a stressed syllable starts: written, it's a plain t; Mandarin's U+): written without
    // its last mark, when that brings it back as reported
    if (got.n == want.n) {
        char was[96][16];
        int miss = 0, fixed = 0;
        memcpy(was, m.sym, sizeof was);
        for (int i = 0; i < m.n && i < got.n; i++) {
            size_t l = strlen(m.sym[i]);
            if (got.code[i] == want.code[i]) continue;
            miss++;
            if (l >= 2 && strchr("{+", m.sym[i][l - 1])) m.sym[i][l - 1] = 0, fixed = 1;
        }
        if (fixed) {
            double d0 = d;
            TRY();
            int now = got.n == want.n ? 0 : miss + 1;
            for (int i = 0; i < got.n && got.n == want.n; i++) now += got.code[i] != want.code[i];
            if (now >= miss) { memcpy(m.sym, was, sizeof was); d = d0; }  // no better: as reported
        }
    }
    best = d;
    result = 0;
    // For each word in turn, each stress it can have (or none), and with it the syllable breaks and tones that come
    // nearest, one by one until none comes nearer (a stress on the wrong syllable sounds further off than none, so
    // the stress isn't settled first); the nearest of those is kept.
    // each word's stress first set to its nearest, the others' as they are (one wrong in another word throws the
    // search off: "ese mayúscula")
    for (int ws = 0, nw_ = 0; ws < m.nn && nw_ < 2 && tries < budget;) {
        int we = ws;
        while (we + 1 < m.nn && !m.word[m.start[we + 1]]) we++;
        if (ws == 0 && we + 1 >= m.nn) break;  // one word: the search does it
        Marks base = m;
        int at = -2;
        double bd = d;
        for (int c = ws; c <= we && tries < budget; c++) {
            m = base;
            for (int j = ws; j <= we; j++) m.stress[j] = j == c;
            TRY();
            if (d < bd) { bd = d; at = c; }
        }
        m = base;
        if (at > -2) for (int j = ws; j <= we; j++) m.stress[j] = j == at;
        d = bd;
        ws = we + 1;
        if (ws >= m.nn) { ws = 0; nw_++; }
    }
    best = d;
    Marks keep = m, keep2 = m;
    for (int pass = 0, better = 1; better && pass < 2 && tries < budget; pass++) {
        better = 0;
        for (int ws = 0; ws < m.nn;) {
            int we = ws;
            while (we + 1 < m.nn && !m.word[m.start[we + 1]]) we++;
            // each stress tried once as the syllables are, and searched from the nearest of them; then none (which
            // can come nearer than the right one while the syllables are wrong: mayúscula)
            int order[50], no = 0;
            double near[50];
            for (int c = ws; c <= we + 1 && tries < budget; c++) {
                int to = c > we ? -1 : c;
                m = keep;
                for (int j = ws; j <= we; j++) m.stress[j] = j == to;
                TRY();
                int at = no++;
                while (at > 0 && to >= 0 && near[at - 1] > d) {  // none (tried last) stays last
                    near[at] = near[at - 1]; order[at] = order[at - 1]; at--;
                }
                near[at] = d;
                order[at] = to;
            }
            for (int c = 0; c < no && tries < budget; c++) {
                m = keep;
                int to = order[c];
                for (int j = ws; j <= we; j++) m.stress[j] = j == to;
                double here = near[c];
                if (here < best) { best = here; keep2 = m; better = 1; }
                for (int round = 0, closer = 1; closer && round < 3 && tries < budget; round++) {
                    closer = 0;
                    for (int k = 0; k < m.nn; k++) {
                        int wk = k;  // the first syllable of k's word starts at the word
                        while (wk > 0 && !m.word[m.start[wk]]) wk--;
                        if (k > wk && !m.nodots) {
                            int was = m.start[k];
                            for (int st = m.lo[k]; st <= m.nuc[k]; st++) {
                                if (st == was) continue;
                                m.start[k] = st;
                                TRY();
                                if (d < here) { here = d; was = st; closer = 1; }
                            }
                            m.start[k] = was;
                            if (m.lo[k] == m.nuc[k] && !m.stress[k]) {  // two vowels: one syllable, or two
                                m.merged[k] = !m.merged[k];
                                TRY();
                                if (d < here) { here = d; closer = 1; }
                                else m.merged[k] = !m.merged[k];
                            }
                        }
                        if (m.ntone && !m.merged[k]) {
                            int was = m.tone[k];
                            for (int t = -1; t < m.ntone; t++) {
                                char toned[16];
                                if (t == was || (t >= 0 && !vx_tone_symbol(s->root, s->asset_root, e->key,
                                                                           m.sym[m.nuc[k]], m.tones[t], toned)))
                                    continue;
                                m.tone[k] = t;
                                TRY();
                                if (d < here) { here = d; was = t; closer = 1; }
                            }
                            m.tone[k] = was;
                        }
                    }
                }
                if (here < best) { best = here; keep2 = m; better = 1; }
            }
            keep = keep2;
            ws = we + 1;
        }
    }
    m = keep;
    marks_text(&m, s, e->key, out, cap);
#undef TRY
done:
    if (mp) *mp = m;
    if (getenv("CV_MARKSDEBUG"))
        fprintf(stderr, "marks %s: %s after %d tries (%s)\n", syms, out, tries, result == 1 ? "same" : result ? "none" : "nearest");
    free(text);
    free(want.pcm);
    free(got.pcm);
    return result;
}

// Is anything said outside spelling (words a spelled character sits among)?
static int plain_text_beyond_spelling(const char *t) {
    int spelling = 0;
    for (const char *p = t; *p;) {
        if (p[0] == 0x1b && p[1] == '\\') {
            const char *e = strchr(p + 2, '\\');
            if (!e) break;
            if (!strncmp(p + 2, "tn=spell\\", 9)) spelling = 1;
            else if (!strncmp(p + 2, "tn=", 3)) spelling = 0;
            p = e + 1;
            continue;
        }
        if (!spelling && (isalnum((unsigned char)*p) || (unsigned char)*p >= 0x80)) return 1;
        p++;
    }
    return 0;
}

static size_t utf8_char_len(const char *c) {
    unsigned char b = (unsigned char)*c;
    size_t n = b < 0x80 ? 1 : b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 0;
    for (size_t i = 1; i < n; i++) if (((unsigned char)c[i] & 0xC0) != 0x80) return 0;
    return n;
}

static uint32_t lower_same_length(uint32_t c);

// The code point at c (UTF-8), its length in *len (0 if there isn't one).
static uint32_t utf8_at(const char *c, size_t *len) {
    size_t n = utf8_char_len(c);
    *len = n;
    if (n <= 1) return n ? (unsigned char)*c : 0;
    uint32_t cp = (unsigned char)c[0] & (0x7F >> n);
    for (size_t i = 1; i < n; i++) cp = cp << 6 | ((unsigned char)c[i] & 0x3F);
    return cp;
}

static size_t utf8_put(char *o, uint32_t cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

// A lowercase letter's capital (among lower_same_length's letters); 0 for anything else: a capital, a letter
// without case, punctuation.
static uint32_t upper_same_length(uint32_t c) {
    const uint32_t cand[] = {c - 32, c - 80, c - 1, c + 1, 0x178};
    for (size_t i = 0; i < sizeof cand / sizeof cand[0]; i++)
        if (cand[i] != c && cand[i] < 0x10000 && lower_same_length(cand[i]) == c) return cand[i];
    return 0;
}

// Does the segment so far end with a letter or digit (spaces after it allowed)? Not after punctuation or a
// command.
static int ends_with_word(const char *seg, size_t m) {
    while (m && seg[m - 1] == ' ') m--;
    if (!m) return 0;
    unsigned char b = (unsigned char)seg[m - 1];
    if (b < 0x80) return isalnum(b);
    size_t i = m - 1, n;
    while (i && ((unsigned char)seg[i] & 0xC0) == 0x80 && m - i < 4) i--;
    uint32_t cp = utf8_at(seg + i, &n);
    if (!n || i + n != m) return 0;
    return !(cp < 0xC0 || cp == 0xD7 || cp == 0xF7 || cp == 0x60C || cp == 0x61B || cp == 0x61F ||
             (cp >= 0x66A && cp <= 0x66D) || (cp >= 0x2000 && cp <= 0x2BFF) || (cp >= 0x3000 && cp <= 0x303F) ||
             (cp >= 0xFE10 && cp <= 0xFE6F) || (cp >= 0xFF01 && cp <= 0xFF0F) || (cp >= 0xFF1A && cp <= 0xFF20) ||
             (cp >= 0xFF3B && cp <= 0xFF40) || cp >= 0xFF5B);
}

typedef struct { uint32_t after; int ends, known; } SentenceProbe;

// The next sentence reported at the next word, or that word reported without one: known, and the rest isn't said
static void probe_sentence(void *ctx, uint32_t kind, uint32_t pos, uint32_t len, uint32_t sample) {
    SentenceProbe *p = ctx;
    (void)len; (void)sample;
    if (p->known || pos < p->after) return;
    if (kind == VX_MARK_SENTENCE) p->ends = p->known = 1;
    else if (kind == VX_MARK_WORD) p->known = 1;
}

static int probe_sentence_pcm(void *ctx, const int16_t *x, size_t n) {
    (void)x; (void)n;
    return ((SentenceProbe *)ctx)->known;
}

// Does the voice end a sentence at a period after this word, when the next word starts with a capital? The voice
// knows its own language's abbreviations: "Mr. Smith", "e.g. The" and "z.B. Das" go on, "etc. The" ends. Asked
// once per word (the next word is the one in the text, capitalised) and remembered for the voice.
static int voice_ends_sentence(EngineSlot *e, Vx *vx, const char *word, size_t wl, const char *next) {
    if (wl >= sizeof e->abbrev[0].word) return 1;  // (no abbreviation is that long)
    int have = e->nabbrev < 64 ? e->nabbrev : 64;
    for (int i = 0; i < have; i++)
        if (strlen(e->abbrev[i].word) == wl && !memcmp(e->abbrev[i].word, word, wl)) return e->abbrev[i].ends;
    static const char kPre[] = "\x1b\\rate=400\\\x1b\\tn=normal\\";
    char t[sizeof kPre + 32 + 2 + 40];
    size_t o = sizeof kPre - 1, cl;
    memcpy(t, kPre, o);
    memcpy(t + o, word, wl);
    o += wl;
    t[o++] = '.';
    // the next sentence is reported from the space after the period (counted in UTF-16 units: at least the
    // characters)
    SentenceProbe pr = {0, 0, 0};
    for (size_t i = 0; i < o; i += utf8_char_len(t + i) ? utf8_char_len(t + i) : 1) pr.after++;
    t[o++] = ' ';
    uint32_t c = utf8_at(next, &cl), up = cl ? upper_same_length(c) : 0;
    if (!up) return 1;
    o += utf8_put(t + o, up);
    for (const char *n = next + cl; *n && *n != ' ' && *n != 0x1b && o < sizeof t - 5;) {
        size_t l = utf8_char_len(n);
        if (!l) break;
        memcpy(t + o, n, l);
        o += l;
        n += l;
    }
    t[o] = 0;
    vx_set_word_callback(vx, probe_sentence, &pr);
    int rc = vx_speak_utf8(vx, t, probe_sentence_pcm, &pr);
    vx_set_word_callback(vx, NULL, NULL);
    int ends = pr.known || !rc ? pr.ends : 1;
    int at = e->nabbrev++ % 64;
    memcpy(e->abbrev[at].word, word, wl);
    e->abbrev[at].word[wl] = 0;
    e->abbrev[at].ends = ends;
    return ends;
}

// A period that ends a sentence even before a lowercase word (vxs_set_period_ends_sentence), at p: after a word
// (not "..."), then spaces, then a lowercase letter, where the voice doesn't take the word for an abbreviation and
// the word has no period of its own (abbreviations of several words, which some voices let end a sentence).
static int period_ends_sentence(VxStream *s, Vx *vx, const char *text, const char *p) {
    if (*p != '.' || p == text || p[-1] == '.' || p[-1] == ' ' || (p[1] != ' ' && p[1] != '\n' && p[1] != '\t'))
        return 0;
    const char *n = p + 1;
    while (*n == ' ' || *n == '\n' || *n == '\t') n++;
    size_t cl;
    uint32_t c = utf8_at(n, &cl);
    if (!cl || !upper_same_length(c)) return 0;
    const char *w = p;
    while (w > text && w[-1] != ' ' && w[-1] != '\n' && w[-1] != '\t' && w[-1] != '\\') w--;
    if (w == p || memchr(w, '.', (size_t)(p - w))) return 0;  // a period inside the word: "z.B.", "e.g."
    EngineSlot *e = NULL;
    for (int i = 0; i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) e = &s->engines[i];
    return !e || voice_ends_sentence(e, vx, w, (size_t)(p - w), n);
}

static int speak_segmented(VxStream *s, Vx *vx, const char *primary_key, const char *fallback_key, int rate, int volume,
                           Sink *k, const char *text, int pitch, int inline_pitch, int percent_pitch, int inline_prosody) {
    static const char kEos[] = "\x1b\\eos=1\\", kPitch[] = "\x1b\\pitch=";
    static const char *const kSticky[] = {"\x1b\\rate=", "\x1b\\vol=", "\x1b\\tn="};
    enum { STICKY_RATE, STICKY_VOL, STICKY_TN, NSTICKY };
    char sticky[NSTICKY][40] = {{0}};  // the command of each kind in effect, as written
    // The segment buffer grows as needed: rescaled pitch commands (below) and
    // the sticky commands starting a piece can be longer than the text's own.
    size_t cap = strlen(text) + 1;
    char *seg = malloc(cap);
    int32_t *src = malloc(cap * sizeof *src);  // where each byte of seg came from in text
    size_t m = 0;
    int rc = 0;
    const char *p = text;
    Vx *fb = NULL;
    int fb_tried = 0;
    // a character spelled among other words: said inline (spelled_lhp); not on iOS 3 and 4 (no ESC\toi=lhp\),
    // nor where pitch changes go to a compact fallback (it would spell it in its own way)
    static const char kSpellOn[] = "\x1b\\tn=spell\\", kSpellOff[] = "\x1b\\tn=normal\\";
    static const char kSplice[] = "\x1b\\cvsp=";
    const char *pout = NULL;  // the switch back to text after phonetic input (phonetic_in)
    static const char kPrefix[] = "\x1b\\cvpp=";
    // a word's start as this voice says it (ESC\cvpp=), waiting for the phonemes it goes in front of
    const char *pending_pre = NULL;
    size_t pending_at = 0;
#define PUT_PENDING_PREFIX(next) do { \
        if (pending_pre) { \
            SEG_PUT(pending_pre, strlen(pending_pre), pending_at); \
            int vowel_ = 0; \
            for (const char *c_ = pending_pre; *c_ && !vowel_; c_++) vowel_ = strchr("aeiouyAEIOUY$@^", *c_) != NULL; \
            if (vowel_ && *(next) != '\'' && *(next) != '.' && *(next) != '"') SEG_PUT(".", 1, pending_at); \
            pending_pre = NULL; \
        } \
    } while (0)
    int inline_spell = inline_prosody && !(fallback_key && pitch != 50) && strstr(text, kSpellOn) &&
                       plain_text_beyond_spelling(text);
    // An opening parenthesis or bracket after a word pauses as a comma does (vxs_set_paren_pauses): the voices
    // pause there after most words, but not after some ("for (uint i)", "call foo (x)"), and with the comma the
    // audio is the same as where they do
    int paren_pauses = !atomic_load(&s->no_paren_pauses);
    int period_ends = atomic_load(&s->period_ends), sp = atomic_load(&s->sentence_pause);
    int phon = 0;  // inside phonetic input (its '.' is a syllable mark)
    const char *forced_eos = NULL;  // a sentence ends here (period_ends_sentence)
#define SEG_PUT(str, len, from) do { \
        if (m + (size_t)(len) + 1 > cap) { \
            cap = (m + (size_t)(len) + 1) * 2; \
            seg = realloc(seg, cap); \
            src = realloc(src, cap * sizeof *src); \
        } \
        memcpy(seg + m, (str), (size_t)(len)); \
        for (size_t i_ = 0; i_ < (size_t)(len); i_++) src[m + i_] = (int32_t)(from); \
        m += (size_t)(len); \
    } while (0)
    for (;;) {
        int at_end = *p == 0;
        int is_eos = !at_end && strncmp(p, kEos, sizeof kEos - 1) == 0;
        int is_pitch = !inline_pitch && !at_end && strncmp(p, kPitch, sizeof kPitch - 1) == 0;
        int sticky_kind = -1;
        for (int i = 0; i < NSTICKY && !at_end; i++)
            if (strncmp(p, kSticky[i], strlen(kSticky[i])) == 0) sticky_kind = i;
        int forced = !at_end && p == forced_eos;
        int is_prosody = !inline_prosody && (sticky_kind == STICKY_RATE || sticky_kind == STICKY_VOL);
        if (at_end || is_eos || forced || is_pitch || is_prosody) {
            seg[m] = 0;
            int has_text = 0;  // anything but spaces and commands
            for (size_t i = 0; i < m; i++) {
                if (seg[i] == 0x1b && seg[i + 1] == '\\') {
                    const char *e = strchr(seg + i + 2, '\\');
                    if (e) { i = (size_t)(e - seg); continue; }
                }
                if (seg[i] != ' ') { has_text = 1; break; }
            }
            if (has_text) {
                Vx *use = vx;
                if (fallback_key && pitch != 50) {
                    if (!fb && !fb_tried) {
                        fb_tried = 1;
                        fb = engine_for_opt(s, fallback_key, s->cur_pack, 1, primary_key);
                        if (fb && vx_sample_rate(fb) != vx_sample_rate(vx)) fb = NULL;
                        if (fb) {
                            vx_set_param(fb, 3, (uint32_t)rate);
                            vx_set_param(fb, 2, (uint32_t)volume);
                            vx_set_param(fb, 5, (uint32_t)(sp ? sp - 1 : 1));
                        }
                        else os_log_info(OS_LOG_DEFAULT, "CLASSICVOICES no compact fallback %{public}s for %{public}s: %{public}s",
                                         fallback_key, primary_key, s->err);
                    }
                    if (fb) use = fb;
                }
                if (!inline_prosody) {
                    vx_set_param(use, 3, (uint32_t)rate);
                    vx_set_param(use, 2, (uint32_t)volume);
                }
                int prc = vx_set_param(use, 4, (uint32_t)(percent_pitch ? pitch_value_to_percent(pitch) : pitch));
                // a voice that reads syllable marks as punctuation gets its phonemes without them
                if ((strstr(seg, "\x1b\\toi=lhp\\") || strstr(seg, "\x1b/+")) && memchr(seg, '.', m)) {
                    EngineSlot *ue = NULL;
                    for (int i = 0; i < MAX_ENGINES; i++) if (s->engines[i].vx == use) ue = &s->engines[i];
                    if (ue && dots_said_aloud(ue, use)) m = strip_phonetic_dots(seg, src, m);
                }
                if (getenv("VX_SEGDEBUG")) fprintf(stderr, "segment pitch=%d rate=%d vol=%d rc=%x %s [%s]\n", pitch, rate, volume, prc, use == fb ? "(fallback)" : "", seg);
                int32_t *map = word_map(seg, src, m, (int32_t)(p - text), strncmp(vx_build_name(use), "iOS 7", 5) == 0,
                                        &k->map_n);
                k->map = map;
                k->text = text;
                marks_find(k, seg, src, m);
                on_word(k, VX_MARK_SENTENCE, 0, (uint32_t)k->map_n, 0);  // the first word, reported or not
                vx_set_word_callback(use, on_word, k);
                pthread_mutex_lock(&s->mu);
                s->speaking = use;
                if (atomic_load(&s->cancel)) vx_request_stop(use);
                pthread_mutex_unlock(&s->mu);
                rc = vx_speak_utf8(use, seg, on_pcm, k);
                pthread_mutex_lock(&s->mu);
                s->speaking = NULL;
                pthread_mutex_unlock(&s->mu);
                vx_set_word_callback(use, NULL, NULL);
                words_end_call(k);
                free(map);
                if (rc) break;
                // between utterances keep the engine's natural silence; inside a
                // sentence (a pitch, rate or volume change only) join tightly
                k->cap_quiet = is_pitch || is_prosody ? (size_t)k->rate / 10 : 0;
            } else {  // nothing to say: its bookmarks are reached where the audio is now
                marks_find(k, seg, src, m);
                marks_reach(k, INT32_MAX, UINT32_MAX);
                words_hold(k, UINT32_MAX, k->nquiet);
            }
            m = 0;
            if (at_end) break;
            if (is_eos) p += sizeof kEos - 1;
            else if (forced) forced_eos = NULL;
            else {
                const char *num = p + (is_pitch ? sizeof kPitch - 1 : strlen(kSticky[sticky_kind]));
                int v = atoi(num);
                if (is_pitch) pitch = v;
                else if (sticky_kind == STICKY_RATE) rate = v < 50 ? 50 : v > 400 ? 400 : v;
                else volume = v < 0 ? 0 : v > 100 ? 100 : v;
                p = num;
                while (*p && *p != '\\') p++;
                if (*p) p++;
            }
            for (int i = 0; i < NSTICKY; i++)  // what's in effect starts the next piece
                if (sticky[i][0]) SEG_PUT(sticky[i], strlen(sticky[i]), p - text);
            continue;
        }
        if (inline_spell && !strncmp(p, kSpellOn, sizeof kSpellOn - 1)) {
            const char *c = p + sizeof kSpellOn - 1;
            while (*c == ' ') c++;
            size_t cl = *c && *c != 0x1b && *c != ' ' ? utf8_char_len(c) : 0;
            const char *z = c + cl;
            while (cl && *z == ' ') z++;
            const char *lhp = cl && !strncmp(z, kSpellOff, sizeof kSpellOff - 1) ? spelled_lhp(s, vx, c, cl) : NULL;
            if (lhp) {
                static const char kIn[] = " \x1b\\toi=lhp\\", kOut[] = "\x1b\\toi=orth\\ ";
                SEG_PUT(kIn, sizeof kIn - 1, c - text);
                SEG_PUT(lhp, strlen(lhp), c - text);
                SEG_PUT(kOut, sizeof kOut - 1, c - text);
                p = z + sizeof kSpellOff - 1;
                continue;
            }
        }
        if (!strncmp(p, kPrefix, sizeof kPrefix - 1)) {
            // ESC\cvpp=<word>|<its first letters>\ before phonemes: the letters as the voice says them at the start
            // of the word, joined to the phonemes (cv_dict.h); else said as letters, as they were
            const char *at = p, *w = p + sizeof kPrefix - 1, *bar = strchr(w, '|'), *we = bar ? strchr(bar, '\\') : NULL;
            p = we ? we + 1 : p + strlen(p);
            if (!bar || !we || bar - w >= 63 || we - bar - 1 >= 47 || we == bar + 1) continue;
            char word[64], letters[48];
            snprintf(word, sizeof word, "%.*s", (int)(bar - w), w);
            snprintf(letters, sizeof letters, "%.*s", (int)(we - bar - 1), bar + 1);
            size_t pl = strlen(letters);
            int starts = pl < strlen(word);
            for (size_t i = 0; starts && i < pl; i++) starts = tolower((unsigned char)word[i]) == tolower((unsigned char)letters[i]);
            const char *pre = starts &&
                (phonetic_in(p, &pout) || !strncmp(p, kSplice, sizeof kSplice - 1))
                ? spliced_prefix(s, vx, word, pl) : NULL;
            if (pre) { pending_pre = pre; pending_at = (size_t)(at - text); }
            else SEG_PUT(letters, pl, at - text);
            continue;
        }
        size_t pin;
        // phonemes right after phonemes, nothing between (pieces of one word, cv_dict.h): one phonetic run, so the
        // engine says one word
        if ((pin = phonetic_in(p, &pout)) && m >= strlen(pout) && !memcmp(seg + m - strlen(pout), pout, strlen(pout))) {
            m -= strlen(pout);
            p += pin;
            phon = 1;
            continue;
        }
        if (pending_pre && (pin = phonetic_in(p, &pout))) {
            SEG_PUT(p, pin, pending_at);
            p += pin;
            phon = 1;
            PUT_PENDING_PREFIX(p);
            continue;
        }
        if (!strncmp(p, kSplice, sizeof kSplice - 1)) {
            // ESC\cvsp=<word>|<stem bytes>\ ESC\toi=lhp\<phonemes>ESC\toi=orth\<rest of word>: the phonemes stand
            // for the word's start, and its rest is said as the voice says it in the whole word (cv_dict.h).
            // The command itself never reaches the engine.
            const char *w = p + sizeof kSplice - 1, *bar = strchr(w, '|'), *we = strchr(w, '\\');
            p = we ? we + 1 : p + strlen(p);
            if (!bar || !we || bar > we || bar - w >= 63) continue;
            char word[64];
            snprintf(word, sizeof word, "%.*s", (int)(bar - w), w);
            // <stem bytes>, or <from>,<to> for letters between this word's phonetic spans
            size_t stem = (size_t)atoi(bar + 1), wl = strlen(word), upto = wl;
            const char *comma = memchr(bar, ',', (size_t)(we - bar));
            if (comma) upto = (size_t)atoi(comma + 1);
            size_t in_len = phonetic_in(p, &pout);
            const char *in_at = p, *x = p + in_len, *xe = in_len ? strstr(x, pout) : NULL;
            if (!xe || stem >= upto || upto > wl) continue;
            const char *rest = xe + strlen(pout);
            size_t rl = upto - stem;
            int same = 1;
            for (size_t i = 0; i < rl && same; i++)
                same = tolower((unsigned char)rest[i]) == tolower((unsigned char)word[stem + i]);
            if (!same) continue;
            // (the phonemes are the word's start when nothing comes before them)
            const char *suffix = spliced_letters(s, vx, word, stem, upto, comma || pending_pre ? NULL : x,
                                                 (size_t)(xe - x));
            if (!suffix) continue;
            // The ending starts with the consonant the phonemes end with: once ("propell" + "ed": the voice says
            // "propell" alone as p r Q p l=, one sound fewer than in "propelled", so its ending came out "l d")
            {
                size_t fl = strcspn(suffix, " ");
                const char *xend = xe;
                while (xend > x && strchr("'.\"%", xend[-1])) xend--;
                if (fl && fl <= (size_t)(xend - x) && !lhp_vowel(suffix) && !memcmp(xend - fl, suffix, fl))
                    suffix += fl + (suffix[fl] == ' ');
                // or an affricate begun by that consonant ("architect" + "ure": t, then t&S in "architecture"): the
                // phonemes' t is the affricate's
                else if (fl > 2 && suffix[1] == '&' && xend > x && xend[-1] == suffix[0] && strchr("td", suffix[0]) &&
                         (xend - 1 == x || xend[-2] != '&'))
                    xe = xend - 1;
            }
            EngineSlot *slot = NULL;
            for (int i = 0; i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) slot = &s->engines[i];
            // a silent ending: the phonemes as written, the letters left out
            char *joined = !*suffix ? strndup(x, (size_t)(xe - x)) : slot ? spliced_word(slot, x, (size_t)(xe - x), suffix) : NULL;
            if (m >= strlen(pout) && !memcmp(seg + m - strlen(pout), pout, strlen(pout))) m -= strlen(pout);  // one run
            else SEG_PUT(in_at, in_len, pending_pre ? pending_at : (size_t)(p - text));
            PUT_PENDING_PREFIX(joined ? joined : x);
            if (joined) {
                SEG_PUT(joined, strlen(joined), x - text);
                // the engine's word ends at the switch back to text: there, the word's end (a word event spans
                // the whole word)
                SEG_PUT(pout, strlen(pout), rest + rl - text);
                free(joined);
            } else {
                SEG_PUT(x, xe - x, x - text);
                SEG_PUT(" ", 1, rest - text);
                SEG_PUT(suffix, strlen(suffix), rest - text);
                SEG_PUT(pout, strlen(pout), rest - text);
            }
            p = rest + rl;
            phon = 0;
            continue;
        }
        if (sticky_kind >= 0) {  // inline: keep it, and remember it for the next piece
            const char *e = strchr(p + 2, '\\');
            size_t len = e ? (size_t)(e - p) + 1 : strlen(p);
            snprintf(sticky[sticky_kind], sizeof sticky[sticky_kind], "%.*s", (int)len, p);
            if (sticky_kind == STICKY_TN && !strcmp(sticky[STICKY_TN], "\x1b\\tn=normal\\")) sticky[STICKY_TN][0] = 0;
            SEG_PUT(p, len, p - text);
            p += len;
            continue;
        }
        if (percent_pitch && strncmp(p, kPitch, sizeof kPitch - 1) == 0) {  // inline, rescaled
            const char *cmd_at = p;
            p += sizeof kPitch - 1;
            int v = atoi(p);
            while (*p && *p != '\\') p++;
            if (*p) p++;
            char cmd[32];
            int len = snprintf(cmd, sizeof cmd, "%s%d\\", kPitch, pitch_value_to_percent(v));
            SEG_PUT(cmd, len, cmd_at - text);
            continue;
        }
        if (!strncmp(p, "\x1b\\toi=", 6)) phon = !strncmp(p, "\x1b\\toi=lhp\\", 10);
        else if (!strncmp(p, "\x1b/+", 3)) phon = !phon;  // (iOS 4: the same switch both ways)
        int plain = !phon && !sticky[STICKY_TN][0];  // (not spelled, nor another text mode)
        if (plain && paren_pauses && (*p == '(' || *p == '[') && ends_with_word(seg, m)) SEG_PUT(",", 1, p - text);
        SEG_PUT(p, 1, p - text);
        if (plain && period_ends && *p == '.' && period_ends_sentence(s, vx, text, p)) forced_eos = p + 1;
        p++;
    }
#undef SEG_PUT
#undef PUT_PENDING_PREFIX
    free(seg);
    free(src);
    return rc;
}

// Timing check on a device: while <asset_root>/.latlog exists, each
// utterance appends its voice, first-audio and synthesis times to it.
static void lat_log(VxStream *s, const char *key, unsigned long long audio_ms, double done_ms) {
    char p[1100];
    if (!s->asset_root[0]) return;
    snprintf(p, sizeof p, "%s/.latlog", s->asset_root);
    if (access(p, F_OK) != 0) return;
    FILE *f = fopen(p, "a");
    if (!f) return;
    fprintf(f, "%s first %.0f done %.0f audio %llu\n", key, s->first_ms, done_ms, audio_ms);
    long size = ftell(f);
    fclose(f);
    if (size > 64 * 1024) unlink(p);  // a forgotten check doesn't grow for ever (and ends here)
}

// ---- MacinTalk (Mac OS X 10.4-10.6): keys "mt104/Fred", "mt105/Alex" ...
static int is_mt_key(const char *key) { return key[0] == 'm' && key[1] == 't' && key[2] >= '0' && key[2] <= '9'; }

// A MacinTalk engine comes with the app (<root>/<gen>/MacinTalk) or was
// added from the user's own Mac OS X files (<asset_root>/<gen>/MacinTalk).
static void mt_engine_dir(const char *root, const char *asset_root, const char *gen, char *out, size_t cap) {
    snprintf(out, cap, "%s/%s/MacinTalk", root, gen);
    if (access(out, R_OK) != 0 && asset_root) snprintf(out, cap, "%s/%s", asset_root, gen);
    else snprintf(out, cap, "%s/%s", root, gen);
}

static MtEngine *mt_for(VxStream *s, const char *key) {
    const char *slash = strchr(key, '/');
    if (!slash) return NULL;
    char gen[16];
    snprintf(gen, sizeof gen, "%.*s", (int)(slash - key), key);
    if (s->mt && !strcmp(s->mt_gen, gen) && !mte_broken(s->mt)) return s->mt;
    if (s->mt) { mte_close(s->mt); s->mt = NULL; s->mt_gen[0] = 0; }
    // A MacinTalk engine reserves 2 GB of address space; an audio-unit
    // extension has little to spare, so release the cached Vocalizer engines
    // (1 GB each, reopened in milliseconds when next needed).
    for (int i = 0; i < MAX_ENGINES; i++)
        if (s->engines[i].vx) { vx_close(s->engines[i].vx); s->engines[i].vx = NULL; s->engines[i].key[0] = 0; }
    char root[1100];
    mt_engine_dir(s->root, s->asset_root, gen, root, sizeof root);
#ifdef VX_MT_DYNAMIC_NATIVE
    extern void cv_mt_native_refresh(void);  // ports/apple/mt_native_dl.c: fast code built since
    cv_mt_native_refresh();
#endif
    s->mt = mte_open(root, s->err, sizeof s->err);
    if (s->mt) {
        snprintf(s->mt_gen, sizeof s->mt_gen, "%s", gen);
        char extra[1100];  // voices copied onto the device: <asset_root>/<gen>/Voices
        snprintf(extra, sizeof extra, "%s/%s/Voices", s->asset_root, gen);
        mte_set_extra_voices(s->mt, extra);
    }
    else os_log_error(OS_LOG_DEFAULT, "CLASSICVOICES MacinTalk %{public}s: %{public}s", gen, s->err);
    return s->mt;
}

// A MacinTalk bookmark, reported between the pieces of text around it: it is
// reached where the audio is now.
static void mt_mark(void *ctx, unsigned id) {
    Sink *k = ctx;
    word_add(k, k->call_in, (int32_t)id, 0, 1);
    words_hold(k, UINT32_MAX, k->nquiet);
}

static int mt_pcm(void *ctx, const float *pcm, size_t n) {
    int16_t buf[1024];
    for (size_t i = 0; i < n;) {
        size_t c = n - i < 1024 ? n - i : 1024;
        for (size_t j = 0; j < c; j++) {
            float v = pcm[i + j] * 32767.0f;
            buf[j] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        if (on_pcm(ctx, buf, c)) return 1;
        i += c;
    }
    return 0;
}

// ---- a voice that won't open: another speaks for it
// A voice can fail to open where it works elsewhere: Mavericks premium
// voices need more memory than some 32-bit programs can spare in one piece,
// files can be missing or damaged, an engine's firmware not imported. Then
// rather than silence: its compact version, else the last voice that worked
// (in any stream), else the program's safe voice (vxs_set_safe_voice). The
// program hears of it through vxs_take_notice, once per voice.
#define STAND_IN_RETRY_MS (5 * 60 * 1000.0)

static void add_notice(VxStream *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void add_notice(VxStream *s, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    os_log_error(OS_LOG_DEFAULT, "CLASSICVOICES %{public}s", msg);
    pthread_mutex_lock(&s->mu);
    if (s->notice_w - s->notice_r == 4) s->notice_r++;  // full: the oldest goes
    snprintf(s->notices[s->notice_w++ % 4], sizeof s->notices[0], "%s", msg);
    pthread_mutex_unlock(&s->mu);
}

size_t vxs_take_notice(VxStream *s, char *out, size_t cap) {
    size_t n = 0;
    pthread_mutex_lock(&s->mu);
    if (s->notice_r != s->notice_w) {
        const char *m = s->notices[s->notice_r++ % 4];
        n = strlen(m);
        if (out && cap) snprintf(out, cap, "%s", m);
    }
    pthread_mutex_unlock(&s->mu);
    return n;
}

void vxs_set_safe_voice(VxStream *s, const char *key) {
    pthread_mutex_lock(&s->mu);
    snprintf(s->safe_key, sizeof s->safe_key, "%s", key && !is_mt_key(key) ? key : "");
    pthread_mutex_unlock(&s->mu);
}

// The compact version of an enhanced, premium or Siri voice ("mac109/Ava" ->
// "mac109/AvaCompact", "ios6e/en-US" -> "ios6/en-US"); "" for a compact.
static void compact_of(const char *key, char *out, size_t cap) {
    out[0] = 0;
    const char *slash = strchr(key, '/');
    if (!slash) return;
    size_t bl = (size_t)(slash - key), n = strlen(key);
    if (!strncmp(key, "mac", 3) || !strncmp(key, "siri", 4)) {
        if (n < 7 || strcmp(key + n - 7, "Compact")) snprintf(out, cap, "%sCompact", key);
    } else if (bl >= 5 && key[bl - 1] == 'e') {
        snprintf(out, cap, "%.*s%s", (int)(bl - 1), key, slash);
    }
}

static void remember_good(VxStream *s, const char *key) {
    if (!strcmp(s->good_key, key)) return;
    snprintf(s->good_key, sizeof s->good_key, "%s", key);
    pthread_mutex_lock(&g_good_mu);
    snprintf(g_good_key, sizeof g_good_key, "%s", key);
    pthread_mutex_unlock(&g_good_mu);
}

// The engine for voice key `lang` (96 bytes), or for the voice speaking for
// it, whose key then replaces it in lang; NULL when none opens.
static Vx *engine_or_stand_in(VxStream *s, char *lang, const char *pack) {
    int slot = -1;
    double now = now_ms();
    for (int i = 0; i < 8; i++)
        if (s->failed[i].key[0] && !strcmp(s->failed[i].key, lang)) slot = i;
    if (slot >= 0 && now - s->failed[slot].at < STAND_IN_RETRY_MS) {
        // known not to open: straight to what spoke for it
        Vx *vx = s->failed[slot].with[0] ? engine_for(s, s->failed[slot].with, pack) : NULL;
        if (vx) {
            snprintf(lang, 96, "%s", s->failed[slot].with);
            return vx;
        }
    } else {
        Vx *vx = engine_for(s, lang, pack);
        if (vx) {
            if (slot >= 0) {
                add_notice(s, "%s opens again", lang);
                s->failed[slot].key[0] = 0;
            }
            remember_good(s, lang);
            return vx;
        }
    }
    char why[256];
    snprintf(why, sizeof why, "%s", s->err[0] ? s->err : "unknown error");
    char cand[4][96];
    compact_of(lang, cand[0], sizeof cand[0]);
    snprintf(cand[1], sizeof cand[1], "%s", s->good_key);
    pthread_mutex_lock(&g_good_mu);
    snprintf(cand[2], sizeof cand[2], "%s", g_good_key);
    pthread_mutex_unlock(&g_good_mu);
    pthread_mutex_lock(&s->mu);
    snprintf(cand[3], sizeof cand[3], "%s", s->safe_key);
    pthread_mutex_unlock(&s->mu);
    Vx *vx = NULL;
    const char *with = "";
    for (int i = 0; i < 4 && !vx; i++) {
        if (!cand[i][0] || !strcmp(cand[i], lang) || is_mt_key(cand[i])) continue;
        int tried = 0;
        for (int j = 0; j < i; j++) tried |= !strcmp(cand[j], cand[i]);
        if (tried) continue;
        vx = engine_for(s, cand[i], pack);
        if (vx) with = cand[i];
    }
    if (slot < 0) {  // a new one; else the same voice failed again
        slot = 0;
        for (int i = 0; i < 8; i++) {
            if (!s->failed[i].key[0]) { slot = i; break; }
            if (s->failed[i].at < s->failed[slot].at) slot = i;
        }
        snprintf(s->failed[slot].key, sizeof s->failed[slot].key, "%s", lang);
        s->failed[slot].reported = 0;
    }
    snprintf(s->failed[slot].with, sizeof s->failed[slot].with, "%s", with);
    s->failed[slot].at = now;
    if (!s->failed[slot].reported) {
        s->failed[slot].reported = 1;
        if (vx) add_notice(s, "%s could not be loaded (%s); speaking with %s instead", lang, why, with);
        else add_notice(s, "%s could not be loaded (%s), and no other voice could be loaded instead", lang, why);
    }
    if (vx) snprintf(lang, 96, "%s", with);
    return vx;
}

// The speaking thread goes before ordinary work (a fast code build, a busy
// program), so speech keeps ahead of playback while the computer is loaded.
// macOS and iOS: its QoS class, set where it is created.
static void speech_priority(void) {
#if defined(_WIN32)
    vx_win_speech_priority();
#elif defined(__ANDROID__)
    setpriority(PRIO_PROCESS, (id_t)gettid(), -4);  // ANDROID_PRIORITY_DISPLAY: before apps' work, not their UI
#endif
}

static void *worker(void *arg) {
    VxStream *s = arg;
    speech_priority();
    pthread_mutex_lock(&s->mu);
    for (;;) {
        while (!s->quit && !s->has_job && !s->preload_lang[0]) pthread_cond_wait(&s->cv, &s->mu);
        if (s->quit) break;
        if (s->preload_lang[0] && !s->has_job) {
            char lang[96], pack[1024];
            snprintf(lang, sizeof lang, "%s", s->preload_lang);
            snprintf(pack, sizeof pack, "%s", s->preload_pack);
            s->preload_lang[0] = 0;
            pthread_mutex_unlock(&s->mu);
            if (is_mt_key(lang)) {
                MtEngine *mt = mt_for(s, lang);
                if (mt) mte_prepare(mt, strchr(lang, '/') + 1);
            } else engine_or_stand_in(s, lang, pack);  // lang: a copy
            pthread_mutex_lock(&s->mu);
            continue;
        }
        char lang[96], fallback[96];
        snprintf(lang, sizeof lang, "%s", s->job_lang);
        snprintf(fallback, sizeof fallback, "%s", s->job_fallback);
        snprintf(s->cur_pack, sizeof s->cur_pack, "%s", s->job_pack);
        char *text = s->job_text;
        int rate = s->job_rate, pitch = s->job_pitch, volume = s->job_volume, pause = s->job_pause, lead = s->job_lead;
        s->job_text = NULL;
        s->has_job = 0;
        pthread_mutex_unlock(&s->mu);

        Sink k = {.s = s, .t0 = now_ms(), .rate = OUT_RATE, .last_pos = -1, .tone = atomic_load(&s->apple_tone), .lead_ms = lead};
        if (is_mt_key(lang)) {
            MtEngine *mt = mt_for(s, lang);
            if (mt && !atomic_load(&s->cancel)) {
                const char *voice = strchr(lang, '/') + 1;
                mte_set_reset_commands(mt, !atomic_load(&s->mt_keep_commands));
                mte_set_24_hour(mt, !atomic_load(&s->mt_12_hour));
                mte_set_modern_rate(mt, atomic_load(&s->mt_modern_rate));
                mte_set_mark_callback(mt, mt_mark);
                if (mte_speak(mt, voice, text, rate, pitch, volume, mt_pcm, &k) < 0 && !atomic_load(&s->cancel)) {
                    snprintf(s->err, sizeof s->err, "%s", mte_error(mt));
                    os_log_error(OS_LOG_DEFAULT, "CLASSICVOICES MacinTalk speak failed: %{public}s", s->err);
                }
                // It shut itself down after a fault or a hang: the next
                // utterance opens a fresh one rather than every voice going quiet.
                if (mte_broken(mt)) {
                    os_log_error(OS_LOG_DEFAULT, "CLASSICVOICES MacinTalk %{public}s restarting", s->mt_gen);
                    mte_close(mt);
                    s->mt = NULL;
                    s->mt_gen[0] = 0;
                    // Open it again now, voice and all, unless the next
                    // utterance is already waiting (it opens it itself).
                    pthread_mutex_lock(&s->mu);
                    if (!s->has_job && !s->preload_lang[0]) {
                        snprintf(s->preload_lang, sizeof s->preload_lang, "%s", lang);
                        s->preload_pack[0] = 0;
                    }
                    pthread_mutex_unlock(&s->mu);
                }
            }
            if (!atomic_load(&s->cancel)) finish(&k, pause);
            else { free(k.quiet); free(k.rin); free(k.cmark); }
            lat_log(s, lang, (unsigned long long)(k.out_pos * 1000 / OUT_RATE), now_ms() - k.t0);
            os_log(OS_LOG_DEFAULT, "CLASSICVOICES output %{public}s: %llums, gaps:%{public}s, tail %llums, first audio %.0fms, done %.0fms",
                   lang, (unsigned long long)(k.out_pos * 1000 / OUT_RATE), k.gaplog[0] ? k.gaplog : " none",
                   (unsigned long long)(k.quiet_out * 1000 / OUT_RATE), s->first_ms, now_ms() - k.t0);
            s->synth_ms = now_ms() - k.t0;
            s->audio_ms = k.frames * 1000.0 / OUT_RATE;
            free(text);
            pthread_mutex_lock(&s->mu);
            atomic_store(&s->producing, 0);
            wake_readers(s);
            pthread_cond_broadcast(&s->cv);
            continue;
        }
        if (rate < 50) rate = 50;
        char asked[96];
        snprintf(asked, sizeof asked, "%s", lang);
        Vx *vx = engine_or_stand_in(s, lang, s->cur_pack);
        if (strcmp(asked, lang)) fallback[0] = 0;  // another voice speaks for it: all of the text
        if (vx) k.rate = vx_sample_rate(vx);
        if (vx && !atomic_load(&s->cancel)) {
            vx_set_param(vx, 3, (uint32_t)rate);
            vx_set_param(vx, 2, (uint32_t)volume);
            // the pause after a sentence (vxs_set_sentence_pause); the engine's own is 1
            int sp = atomic_load(&s->sentence_pause);
            vx_set_param(vx, 5, (uint32_t)(sp ? sp - 1 : 1));
            // iOS 5-7 engines (Vocalizer 5.2.3) understand inline pitch commands
            char eb[16];
            engine_build(lang, eb, sizeof eb);
            // iOS 7 on (7.0.6, 7.1.2, 8, 9, 10) take pitch as percent of normal
            int percent = strcmp(eb, "ios7") == 0 || strcmp(eb, "ios70") == 0 || strcmp(eb, "ios8") == 0 ||
                          strcmp(eb, "ios9") == 0 || strcmp(eb, "ios10") == 0;
            // With a fallback voice, pitch commands split the text so each
            // piece can go to the right engine.
            int inline_pitch = (percent || strcmp(eb, "ios5") == 0 || strcmp(eb, "ios6") == 0) && !fallback[0];
            // and the iOS 3 and 4 engines ignore rate and volume commands
            int inline_prosody = strcmp(eb, "ios3") != 0 && strcmp(eb, "ios4") != 0;
            int rc = speak_segmented(s, vx, lang, fallback[0] ? fallback : NULL, rate, volume, &k, text,
                                     vxs_engine_pitch(pitch), inline_pitch, percent, inline_prosody);
            // One refused phrase is usually the text (e.g. a lone "(" for some
            // voices); two in a row means the engine itself is stuck, so start
            // it again rather than stay silent.
            for (int i = 0; i < MAX_ENGINES; i++) {
                EngineSlot *e = &s->engines[i];
                if (e->vx != vx) continue;
                if (!rc || atomic_load(&s->cancel)) { e->failures = 0; break; }
                if (++e->failures < 2) break;
                os_log_error(OS_LOG_DEFAULT, "CLASSICVOICES %{public}s failed twice (%{public}s); restarting it", lang, vx_last_error(vx));
                vx_close(vx);
                e->vx = NULL;
                e->key[0] = 0;
                break;
            }
        }
        if (!atomic_load(&s->cancel)) finish(&k, pause);
        else { free(k.quiet); free(k.rin); free(k.cmark); }
        lat_log(s, lang, (unsigned long long)(k.out_pos * 1000 / OUT_RATE), now_ms() - k.t0);
        os_log(OS_LOG_DEFAULT, "CLASSICVOICES output %{public}s: %llums, gaps:%{public}s, tail %llums, first audio %.0fms, done %.0fms",
               lang, (unsigned long long)(k.out_pos * 1000 / OUT_RATE), k.gaplog[0] ? k.gaplog : " none",
               (unsigned long long)(k.quiet_out * 1000 / OUT_RATE), s->first_ms, now_ms() - k.t0);
        s->synth_ms = now_ms() - k.t0;
        s->audio_ms = k.frames * 1000.0 / OUT_RATE;
        free(text);

        pthread_mutex_lock(&s->mu);
        atomic_store(&s->producing, 0);
        wake_readers(s);
        pthread_cond_broadcast(&s->cv);
        if (fallback[0] && !s->has_job) {
            // Have the compact voice ready for the next pitch change, without
            // delaying what was just said (the utterance is finished) and
            // without pushing the voice itself out on devices short of memory.
            pthread_mutex_unlock(&s->mu);
            engine_for_opt(s, fallback, s->cur_pack, 0, lang);
            pthread_mutex_lock(&s->mu);
        }
    }
    pthread_mutex_unlock(&s->mu);
    return NULL;
}

VxStream *vxs_create(const char *root) {
    VxStream *s = calloc(1, sizeof *s);
    snprintf(s->root, sizeof s->root, "%s", root);
    s->ring = calloc(RING_FRAMES, sizeof(float));
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    pthread_mutex_init(&s->rmu, NULL);
    pthread_cond_init(&s->rcv, NULL);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 16 << 20);  // recompiled code recurses on the C stack
    pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE, 0);
    pthread_create(&s->thread, &attr, worker, s);
    pthread_attr_destroy(&attr);
    return s;
}

void vxs_destroy(VxStream *s) {
    if (!s) return;
    vxs_cancel(s);
    pthread_mutex_lock(&s->mu);
    s->quit = 1;
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
    pthread_join(s->thread, NULL);
    for (int i = 0; i < MAX_ENGINES; i++) {
        if (s->engines[i].vx) vx_close(s->engines[i].vx);
        slot_forget(&s->engines[i]);
    }
    if (s->mt) mte_close(s->mt);
    free(s->job_text);
    free(s->ring);
    free(s);
}

void vxs_set_mt_reset(VxStream *s, int on) { atomic_store(&s->mt_keep_commands, !on); }
void vxs_set_mt_24_hour(VxStream *s, int on) { atomic_store(&s->mt_12_hour, !on); }
void vxs_set_mt_modern_rate(VxStream *s, int on) { atomic_store(&s->mt_modern_rate, on); }
void vxs_set_apple_tone(VxStream *s, int on) { atomic_store(&s->apple_tone, on ? 1 : 0); }
void vxs_set_steady_pauses(VxStream *s, int on) { atomic_store(&s->pauses_shorten, !on); }
void vxs_set_spelling_pauses(VxStream *s, int on) { atomic_store(&s->spelling_pauses, on ? 1 : 0); }

void vxs_set_spell_lowercase(VxStream *s, int on) { atomic_store(&s->spell_lowercase, on ? 1 : 0); }
void vxs_set_paren_pauses(VxStream *s, int on) { atomic_store(&s->no_paren_pauses, !on); }
void vxs_set_sentence_pause(VxStream *s, int level) {
    atomic_store(&s->sentence_pause, level < 0 ? 0 : (level > 9 ? 9 : level) + 1);
}
void vxs_set_period_ends_sentence(VxStream *s, int on) { atomic_store(&s->period_ends, on ? 1 : 0); }

// Community dictionaries are for every voice of a language, so Convert to Phonemes writes what a dialect merges
// as the dialect that keeps it apart says it (Nico's conventions): where a US voice says A or a flap and a British
// voice says Q, t or d, the British sound is written. Each voice here turns the written sound back into its own
// (Samantha flaps a written t, Monica says T as s, Amelie says t before y as ts, Xander says G as x), checked
// 2026-11-23. Brazilian Portuguese doesn't (a written t before i stays t, l stays l), so it isn't here.
static const struct { const char *lang, *ref, *from, *to; } kDialect[] = {
    {"en-US", "en-GB", "A", "Q"}, {"en-US", "en-GB", "4", "t d"},
    {"es", "es-ES", "s", "T"},  // every Spanish but Spain's
    {"fr-CA", "fr-FR", "ts", "t"}, {"fr-CA", "fr-FR", "dz", "d"},
    {"fr-CA", "fr-FR", "I", "i"}, {"fr-CA", "fr-FR", "Y", "y"}, {"fr-CA", "fr-FR", "U", "u"},
    {"fr-FR", "fr-CA", "a", "A"},  // patte, pâte
    {"nl-NL", "nl-BE", "x", "G"},
    // r-coloured vowels from a US voice (english_r below)
    {"en-GB", "en-US", "", ""}, {"en-AU", "en-US", "", ""}, {"en-ZA", "en-US", "", ""}, {"en-NZ", "en-US", "", ""},
};

// Whether a language tag is lang ("en-US", "en_us"); a bare "es" stands for every es-* but the reference's.
static int dialect_is(const char *language, const char *lang, const char *ref) {
    size_t n = strlen(lang);
    for (size_t i = 0; i < n; i++) {
        char a = language[i] == '_' ? '-' : (char)tolower((unsigned char)language[i]), b = (char)tolower((unsigned char)lang[i]);
        if (a != b) return 0;
    }
    if (language[n] && language[n] != '-' && language[n] != '_') return 0;
    return n > 2 || !language[n] || !dialect_is(language, ref, "");  // "es": not es-ES itself
}

// One voice's phonemes for a text as X-SAMPA, a sound per token (`max` at most); -1 if it can't say them.
static int xsampa_tokens(VxStream *s, const char *key, const char *language, const char *text, int evict,
                         const char *keep, char tok[][16], int max, int *sym_of) {
    Vx *vx = engine_for_opt(s, key, "", evict, keep);
    EngineSlot *e = NULL;
    for (int i = 0; vx && i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) e = &s->engines[i];
    char sym[512];
    int n = 0, k = 0;
    if (!e) return -1;
    if (!e->sym_read) { load_symbols(e); e->sym_read = 1; }
    if (!plain_phonemes(e, vx, text, sym, sizeof sym, &n)) return -1;
    const char *p = sym;
    for (int i = 0; *p && k < max; i++) {
        size_t l = strcspn(p, " ");
        char one[16];
        snprintf(one, sizeof one, "%.*s", (int)(l < sizeof one ? l : sizeof one - 1), p);
        p += l + (p[l] == ' ');
        char *x = vx_lhp_to_xsampa(one, language);
        if (!x) return -1;
        if (*x && strlen(x) < 16) {
            if (sym_of) sym_of[k] = i;
            strcpy(tok[k++], x);
        }
        free(x);
    }
    return k;
}

static int is_vowel_token(const char *x) {
    char *ipa = vx_xsampa_to_ipa(x, strlen(x), NULL);
    int v = ipa && vx_ipa_has_vowel(ipa);
    free(ipa);
    return v;
}

// The rule taking a's sound to b's for this language, or -1.
static int dialect_rule(const char *language, const char *ref, const char *a, const char *b) {
    for (size_t i = 0; i < sizeof kDialect / sizeof *kDialect; i++) {
        if (strcmp(kDialect[i].ref, ref) || strcmp(kDialect[i].from, a) || !dialect_is(language, kDialect[i].lang, ref)) continue;
        for (const char *t = kDialect[i].to; *t;) {
            size_t l = strcspn(t, " ");
            if (l == strlen(b) && !strncmp(t, b, l)) return (int)i;
            t += l + (t[l] == ' ');
        }
    }
    return -1;
}

// The reference dialect's voice: the same release's first, then iOS 6, 5, 4 and 3's (every platform has those).
static int reference_tokens(VxStream *s, const char *voice_key, const char *ref, const char *text, char tok[][16], int max) {
    const char *slash = strchr(voice_key, '/');
    size_t bl = slash ? (size_t)(slash - voice_key) : 0;
    if (bl && voice_key[bl - 1] == 'e') bl--;  // an enhanced voice: its release's compact
    char key[64];
    const char *builds[] = {"", "ios6", "ios5", "ios4", "ios3"};
    for (size_t i = 0; i < sizeof builds / sizeof *builds; i++) {
        if (i == 0 && (!bl || !strncmp(voice_key, "mac", 3) || !strncmp(voice_key, "siri", 4))) continue;
        if (i == 0) snprintf(key, sizeof key, "%.*s/%s", (int)bl, voice_key, ref);
        else snprintf(key, sizeof key, "%s/%s", builds[i], ref);
        if (i > 0 && bl == strlen(builds[i]) && !strncmp(voice_key, builds[i], bl)) continue;  // tried first
        int n = xsampa_tokens(s, key, ref, text, 0, voice_key, tok, max, NULL);
        if (n >= 0) return n;
    }
    return -1;
}

char *vxs_text_xsampa(VxStream *s, const char *voice_key, const char *language, const char *text) {
    if (!s || !voice_key || !text || !*text || is_mt_key(voice_key) || strlen(text) > 100) return NULL;
    const char *ref = NULL;
    for (size_t i = 0; language && i < sizeof kDialect / sizeof *kDialect && !ref; i++)
        if (dialect_is(language, kDialect[i].lang, kDialect[i].ref)) ref = kDialect[i].ref;
    pthread_mutex_lock(&s->mu);
    Vx *vx = engine_for(s, voice_key, "");
    EngineSlot *e = NULL;
    for (int i = 0; vx && i < MAX_ENGINES; i++) if (s->engines[i].vx == vx) e = &s->engines[i];
    char sym[512];
    int n = 0, ok = 0;
    if (e) {
        if (!e->sym_read) { load_symbols(e); e->sym_read = 1; }
        ok = plain_phonemes(e, vx, text, sym, sizeof sym, &n);
    }
    // the stress, syllables and tones the voice gives it (voice_marks)
    Marks mk;
    char span[640];
    int marked = -1;
    if (ok && n) {
        char t[160];
        snprintf(t, sizeof t, "\x1b\\tn=normal\\%s", text);
        marked = voice_marks(s, e, vx, t, sym, 240, &mk, span, sizeof span) == 1 ? 1 : -1;
    }
    char a[64][16], b[64][16];
    int na = -1, nb = -1, amap[64];
    if (ok && n && ref) {
        na = xsampa_tokens(s, voice_key, language, text, 1, NULL, a, 64, amap);
        if (na > 0) nb = reference_tokens(s, voice_key, ref, text, b, 64);
    }
    pthread_mutex_unlock(&s->mu);
    if (!ok || !n) return NULL;
    if (na <= 0 || nb <= 0) {
        char *x = marked >= 0 ? vx_lhp_span_to_xsampa(span, language) : NULL;
        return x ? x : vx_lhp_to_xsampa(sym, language);
    }
    // Line the two up sound by sound (fewest changes: a vowel for a vowel and a consonant for a consonant are
    // cheaper than across, and a rule's pair cheapest), then take the reference's sound where a rule says so.
    static const int kGap = 4;
    int d[65][65];
    unsigned char va[64], vb[64];
    for (int i = 0; i < na; i++) va[i] = (unsigned char)is_vowel_token(a[i]);
    for (int j = 0; j < nb; j++) vb[j] = (unsigned char)is_vowel_token(b[j]);
    for (int i = 0; i <= na; i++) d[i][0] = i * kGap;
    for (int j = 0; j <= nb; j++) d[0][j] = j * kGap;
    for (int i = 1; i <= na; i++)
        for (int j = 1; j <= nb; j++) {
            int c = !strcmp(a[i - 1], b[j - 1]) ? 0 : dialect_rule(language, ref, a[i - 1], b[j - 1]) >= 0 ? 1
                    : va[i - 1] == vb[j - 1] ? 3 : 6;
            int m = d[i - 1][j - 1] + c;
            if (d[i - 1][j] + kGap < m) m = d[i - 1][j] + kGap;
            if (d[i][j - 1] + kGap < m) m = d[i][j - 1] + kGap;
            d[i][j] = m;
        }
    // the alignment, start to end: a's token and b's (-1 for none), and the rule taking one to the other
    int pa[128], pb[128], pr[128], np = 0;
    for (int i = na, j = nb; i > 0 || j > 0;) {
        if (i > 0 && j > 0) {
            int same = !strcmp(a[i - 1], b[j - 1]), rule = same ? -1 : dialect_rule(language, ref, a[i - 1], b[j - 1]);
            int c = same ? 0 : rule >= 0 ? 1 : va[i - 1] == vb[j - 1] ? 3 : 6;
            if (d[i][j] == d[i - 1][j - 1] + c) { pa[np] = i - 1, pb[np] = j - 1, pr[np++] = rule; i--, j--; continue; }
        }
        if (i > 0 && (j == 0 || d[i][j] == d[i - 1][j] + kGap)) { pa[np] = i - 1, pb[np] = -1, pr[np++] = -1; i--; }
        else { pa[np] = -1, pb[np] = j - 1, pr[np++] = -1; j--; }
    }
    for (int k = 0; k < np / 2; k++) {
        int t = pa[k]; pa[k] = pa[np - 1 - k]; pa[np - 1 - k] = t;
        t = pb[k]; pb[k] = pb[np - 1 - k]; pb[np - 1 - k] = t;
        t = pr[k]; pr[k] = pr[np - 1 - k]; pr[np - 1 - k] = t;
    }
    // English r-coloured vowels (Nico, 2026-12-04): the US voice says where an r follows a vowel (not before
    // another vowel), the British one which vowel it is, and both are written: the British vowel and an r (pI@r,
    // pE@r, pU@r, Vp@r, pAr). Each voice says it back as its own (vxphonemes.c english_r).
    int en_us = dialect_is(language, "en-US", ""), rhotic = en_us || !strcmp(ref, "en-US");
    char (*us)[16] = en_us ? a : b, (*gb)[16] = en_us ? b : a;
    int nus = en_us ? na : nb;
    unsigned char vus[64], rcol[64] = {0}, rafter[64] = {0};
    for (int u = 0; rhotic && u < nus; u++) vus[u] = en_us ? va[u] : vb[u];
    for (int u = 0; rhotic && u + 1 < nus; u++)
        if (vus[u] && !strcmp(us[u + 1], "r") && !(u + 2 < nus && vus[u + 2])) rcol[u] = rafter[u + 1] = 1;
    static const char *const kRVowel[][2] = {{"E", "E@"}, {"i", "I@"}, {"I", "I@"}, {"U", "U@"}, {"u", "U@"}};
    size_t len = 1 + (size_t)na * 2;  // (marks)
    for (int i = 0; i < na; i++) len += strlen(a[i]) + 1;
    for (int j = 0; j < nb; j++) len += strlen(b[j]) + 1;
    char *o = malloc(len);
    if (!o) return NULL;
    o[0] = 0;
    for (int k = 0; k < np; k++) {
        if (marked >= 0 && pa[k] >= 0) strcat(o, marks_before(&mk, amap[pa[k]]));
        int ui = en_us ? pa[k] : pb[k], gi = en_us ? pb[k] : pa[k];
        const char *own = pa[k] >= 0 ? (pr[k] >= 0 ? b[pb[k]] : a[pa[k]]) : NULL;
        if (rhotic && ui >= 0 && rcol[ui]) {
            const char *w = en_us ? us[ui] : own;
            for (size_t r = 0; r < sizeof kRVowel / sizeof *kRVowel; r++)
                if (!strcmp(us[ui], kRVowel[r][0])) w = kRVowel[r][1];
            if (w) strcat(o, w);
        } else if (rhotic && ui >= 0 && rafter[ui]) {  // the r, after the British voice's @ if it has one (fire)
            int own_vowel = pa[k] >= 0 && va[pa[k]];
            if (own_vowel) strcat(o, own);
            else if (gi >= 0 && !strcmp(gb[gi], "@")) strcat(o, "@");
            strcat(o, "r");
            if (own && !own_vowel && strcmp(own, "r")) strcat(o, own);
        } else if (rhotic && ui >= 0 && gi >= 0 && !strcmp(us[ui], "3`") && !strcmp(gb[gi], "@")) {
            int next = pa[k] + 1;  // the voice's next sound already an r: not twice
            strcat(o, "@");
            if (!(next < na && !strcmp(a[next], "r"))) strcat(o, "r");
        } else if (own) strcat(o, own);
    }
    return o;
}

void vxs_cancel(VxStream *s) {
    pthread_mutex_lock(&s->mu);
    atomic_store(&s->cancel, 1);
    // Enhanced voices can search for their units for a few hundred ms without
    // producing audio, where a stop would otherwise wait: the engine's own
    // ttsStop ends it at the next stage
    if (s->speaking) vx_request_stop(s->speaking);
    free(s->job_text);
    s->job_text = NULL;
    if (s->has_job) {  // never picked up by the worker
        s->has_job = 0;
        atomic_store(&s->producing, 0);
        wake_readers(s);
    }
    while (atomic_load(&s->producing)) pthread_cond_wait(&s->cv, &s->mu);
    atomic_store(&s->read_pos, atomic_load(&s->write_pos));  // drop unplayed audio
    atomic_store(&s->cancel, 0);
    pthread_mutex_unlock(&s->mu);
}

// Vocalizer commands typed as plain text, "\toi=lhp\" (as people write them,
// and as Apple's voices took them): the engine only knows them after an ESC,
// so "\name=value\" becomes ESC\name=value\, exactly as written (the engine
// ignores "LHP", as Apple's did). Commands already after an ESC are left as
// they are.
static char *typed_commands(const char *t) {
    size_t n = strlen(t);
    char *o = malloc(n + n / 3 + 2), *w = o;  // each command (at least 5 bytes) grows by 1
    if (!o) return NULL;
    for (size_t i = 0; i < n;) {
        size_t a = i + 1, k = a;
        if (t[i] == '\\' && (i == 0 || t[i - 1] != 0x1b)) {
            while (k < n && k - a < 12 && isalpha((unsigned char)t[k])) k++;
            size_t v = k + 1, e = v;
            if (k - a >= 2 && k < n && t[k] == '=') {
                while (e < n && e - v < 24 && (isalnum((unsigned char)t[e]) || strchr("_.+-", t[e]))) e++;
                if (e > v && e < n && t[e] == '\\') {
                    *w++ = 0x1b;
                    memcpy(w, t + i, e + 1 - i);
                    w += e + 1 - i;
                    i = e + 1;
                    continue;
                }
            }
        }
        *w++ = t[i++];
    }
    *w = 0;
    return o;
}

// The pause a request starts with (ESC\pause=N\ before any text; bookmarks and voice settings may come
// first), in ms; 0 if it starts with something said.
static int leading_pause_ms(const char *t) {
    int ms = 0;
    while (t && *t) {
        if (*t == ' ' || *t == '\t' || *t == '\n' || *t == '\r') { t++; continue; }
        if (t[0] != 0x1b || t[1] != '\\') break;
        const char *end = strchr(t + 2, '\\');
        if (!end) break;
        if (!strncmp(t + 2, "pause=", 6)) ms += atoi(t + 8);
        else if (strncmp(t + 2, "mrk=", 4) && strncmp(t + 2, "rate=", 5) && strncmp(t + 2, "pitch=", 6) &&
                 strncmp(t + 2, "vol=", 4) && strncmp(t + 2, "pitchpct=", 9))
            break;   // (spelling, phoneme input ...: what follows is said)
        t = end + 1;
    }
    return ms;
}

// The voices shorten ESC\pause=N\ by the speaking rate: 1000 ms is 305 ms at
// 325%, measured on the iOS 3-7 compacts, the Mac compacts, iOS 7 enhanced,
// the Siri voices and Mavericks premium (the iOS 10 engine). The iOS 5 and 6
// engines' large voices (iOS 5 and 6 enhanced, Lion and Mountain Lion premium)
// keep the time asked for.
static int pause_follows_rate(const char *key) {
    const char *slash = strchr(key, '/');
    size_t bl = slash ? (size_t)(slash - key) : strlen(key), n = strlen(key);
    if (bl == 5 && (!strncmp(key, "ios5e", 5) || !strncmp(key, "ios6e", 5))) return 0;
    if (bl == 6 && (!strncmp(key, "mac107", 6) || !strncmp(key, "mac108", 6)))
        return n >= 7 && !strcmp(key + n - 7, "Compact");
    return 1;
}

#define PAUSE_MAX 6550  // the longest ESC\pause\ the engines keep (their own ms); pauses in a row don't add

// The timing the request's commands ask for (the screen reader's or app's,
// written with ESC; typed ones are left as typed, see typed_commands):
// - A pause is a length of time (NVDA's character description waits a
//   second, MathCAT and SSML <break> time theirs): where the voice shortens
//   it by the rate, ask for that much more, at the rate in effect there.
// - Spelling has no pause before, between or after the letters. ESC\spell=N\
//   is the pause before each spelled letter, and going into ESC\tn=spell\
//   and out again pauses twice that (310 ms at 100%); the value the engine
//   uses is the last one in the call, and it doesn't carry to the next.
//   iOS 3 and 4 don't know ESC\spell\ and read it out.
// Each can be turned off (vxs_set_steady_pauses, vxs_set_spelling_pauses).
static char *timing_commands(const char *t, const char *key, int rate, int steady_pauses, int spelling_pauses) {
    static const char kPause[] = "\x1b\\pause=", kRate[] = "\x1b\\rate=", kSpell[] = "\x1b\\tn=spell\\",
                      kNoSpellPause[] = "\x1b\\spell=0\\";
    int follows = steady_pauses && pause_follows_rate(key);
    int spell = !spelling_pauses && strstr(t, kSpell) && strncmp(key, "ios3/", 5) && strncmp(key, "ios4/", 5);
    if (!spell && !(follows && strstr(t, kPause))) return strdup(t);
    size_t n = strlen(t);
    char *o = malloc(sizeof kNoSpellPause + n * 2 + 1), *w = o;  // a pause's digits grow from 1 to at most 4
    if (!o) return NULL;
    if (spell) w += sprintf(w, "%s", kNoSpellPause);
    for (const char *p = t; *p;) {
        if (!strncmp(p, kRate, sizeof kRate - 1)) {
            int r = atoi(p + sizeof kRate - 1);
            if (r > 0) rate = r;
        } else if (follows && !strncmp(p, kPause, sizeof kPause - 1)) {
            char *end;
            long ms = strtol(p + sizeof kPause - 1, &end, 10);
            if (*end == '\\' && ms > 0) {
                long r = rate < 50 ? 50 : rate > 400 ? 400 : rate;
                if (ms > PAUSE_MAX) ms = PAUSE_MAX;
                ms = (ms * r + 50) / 100;
                w += sprintf(w, "%s%ld\\", kPause, ms > PAUSE_MAX ? PAUSE_MAX : ms);
                p = end + 1;
                continue;
            }
        }
        *w++ = *p++;
    }
    *w = 0;
    return o;
}

// A capital letter's lowercase, where it keeps the same length in UTF-8 (ASCII, Latin-1, Latin Extended-A, Greek,
// Cyrillic); the code point itself otherwise.
static uint32_t lower_same_length(uint32_t c) {
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x100 && c <= 0x17F && c != 0x130 && c != 0x131 && c != 0x138 && c != 0x149 && c != 0x17F) {
        if (c == 0x178) return 0xFF;  // (two bytes either way)
        int odd_upper = (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E);
        return odd_upper ? ((c & 1) ? c + 1 : c) : ((c & 1) ? c : c + 1);
    }
    if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    return c;
}

// The text with the letters it spells (ESC\tn=spell\ ... ESC\tn=normal\) in lowercase, so the voice doesn't say
// "capital" before them (vxs_set_spell_lowercase); the same length, so every position stays. malloc'd.
static char *lowercase_spelled(const char *t) {
    char *o = strdup(t);
    int spelling = 0;
    for (char *p = o; *p;) {
        if (*p == 0x1b && p[1] == '\\') {
            if (!strncmp(p, "\x1b\\tn=spell\\", 11)) spelling = 1;
            else if (!strncmp(p, "\x1b\\tn=", 5)) spelling = 0;
            char *e = strchr(p + 2, '\\');
            p = e ? e + 1 : p + strlen(p);
            continue;
        }
        unsigned char c = (unsigned char)*p;
        if (!spelling) { p++; continue; }
        if (c < 0x80) { *p = (char)lower_same_length(c); p++; continue; }
        if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            uint32_t cp = (uint32_t)(c & 0x1F) << 6 | (uint32_t)(p[1] & 0x3F), lc = lower_same_length(cp);
            if (lc != cp && lc >= 0x80 && lc < 0x800) { p[0] = (char)(0xC0 | lc >> 6); p[1] = (char)(0x80 | (lc & 0x3F)); }
            p += 2;
            continue;
        }
        p++;
    }
    return o;
}

void vxs_start(VxStream *s, const char *lang, const char *utf8_text, int rate, int pitch, int volume,
               int trailing_pause_ms) {
    vxs_start_with_fallback(s, lang, NULL, utf8_text, rate, pitch, volume, trailing_pause_ms);
}

void vxs_start_with_fallback(VxStream *s, const char *lang, const char *fallback_key, const char *utf8_text,
                             int rate, int pitch, int volume, int trailing_pause_ms) {
    vxs_cancel(s);
    pthread_mutex_lock(&s->mu);
    snprintf(s->job_lang, sizeof s->job_lang, "%s", lang);
    snprintf(s->job_fallback, sizeof s->job_fallback, "%s", fallback_key && !is_mt_key(lang) ? fallback_key : "");
    snprintf(s->job_pack, sizeof s->job_pack, "%s", is_mt_key(lang) ? "" : s->next_pack);
    if (is_mt_key(lang)) {
        s->job_text = strdup(utf8_text);
    } else {
        char *timed = timing_commands(utf8_text, lang, rate, !atomic_load(&s->pauses_shorten),
                                      atomic_load(&s->spelling_pauses));
        s->job_text = typed_commands(timed ? timed : utf8_text);
        free(timed);
        // spelled letters lowercased, so "capital" isn't said (vxs_set_spell_lowercase); after typed_commands, so
        // a typed \tn=spell\ counts too
        if (s->job_text && atomic_load(&s->spell_lowercase) && strstr(s->job_text, "\x1b\\tn=spell\\")) {
            char *l = lowercase_spelled(s->job_text);
            free(s->job_text);
            s->job_text = l;
        }
    }
    // A pause before anything is said survives the leading-silence trim: as asked, or (pauses shortening with
    // the rate) as long as the voice makes it
    int lead = 0;
    if (!is_mt_key(lang)) {   // (as asked: typed \pause=N\ too, before the rate adjusts it)
        char *typed = typed_commands(utf8_text);
        lead = leading_pause_ms(typed ? typed : utf8_text);
        free(typed);
    }
    s->job_lead = lead <= 0 ? 0 : atomic_load(&s->pauses_shorten) ? LEAD_WHOLE : lead > 5000 ? 5000 : lead;
    s->job_rate = rate < 10 ? 10 : rate > 400 ? 400 : rate;  // Vocalizer's floor is 50; MacinTalk's modern curve goes lower
    s->job_pitch = pitch < 50 ? 50 : pitch > 200 ? 200 : pitch;
    s->job_volume = volume < 0 ? 80 : volume > 100 ? 100 : volume;  // 80 = engine default
    s->job_pause = trailing_pause_ms < 0 ? -1 : trailing_pause_ms > 5000 ? 5000 : trailing_pause_ms;
    s->has_job = 1;
    s->first_ms = -1;
    atomic_store(&s->word_w, 0);
    atomic_store(&s->word_r, 0);
    atomic_store(&s->mark_w, 0);
    atomic_store(&s->mark_r, 0);
    atomic_store(&s->producing, 1);
    atomic_fetch_add(&s->generation, 1);
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

void vxs_set_rules_pack(VxStream *s, const char *dir) {
    pthread_mutex_lock(&s->mu);
    snprintf(s->next_pack, sizeof s->next_pack, "%s", dir ? dir : "");
    pthread_mutex_unlock(&s->mu);
}

void vxs_preload(VxStream *s, const char *lang) {
    pthread_mutex_lock(&s->mu);
    snprintf(s->preload_lang, sizeof s->preload_lang, "%s", lang);
    snprintf(s->preload_pack, sizeof s->preload_pack, "%s", s->next_pack);
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

void vxs_wait(VxStream *s, int timeout_us) {
    if (timeout_us <= 0) return;
    pthread_mutex_lock(&s->rmu);
    atomic_fetch_add(&s->waiters, 1);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += (long)(timeout_us % 1000000) * 1000;
    until.tv_sec += timeout_us / 1000000 + until.tv_nsec / 1000000000;
    until.tv_nsec %= 1000000000;
    // waiters is counted before this look, so a writer after it wakes us
    while (atomic_load(&s->write_pos) == atomic_load(&s->read_pos) && atomic_load(&s->producing))
        if (pthread_cond_timedwait(&s->rcv, &s->rmu, &until)) break;
    atomic_fetch_sub(&s->waiters, 1);
    pthread_mutex_unlock(&s->rmu);
}

size_t vxs_read(VxStream *s, float *out, size_t frames, int *done) {
    uint64_t r = atomic_load_explicit(&s->read_pos, memory_order_relaxed);
    int producing = atomic_load_explicit(&s->producing, memory_order_acquire);
    uint64_t w = atomic_load_explicit(&s->write_pos, memory_order_acquire);
    size_t avail = (size_t)(w - r);
    size_t n = avail < frames ? avail : frames;
    for (size_t i = 0; i < n; i++) out[i] = s->ring[(r + i) & (RING_FRAMES - 1)];
    atomic_store_explicit(&s->read_pos, r + n, memory_order_release);
    if (done) *done = !producing && n == avail;
    return n;
}

size_t vxs_read_words(VxStream *s, VxsWord *out, size_t max) {
    uint32_t r = atomic_load_explicit(&s->word_r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&s->word_w, memory_order_acquire);
    size_t n = 0;
    while (r != w && n < max) out[n++] = s->words[r++ % WORD_RING];
    atomic_store_explicit(&s->word_r, r, memory_order_release);
    return n;
}

size_t vxs_read_marks(VxStream *s, VxsMark *out, size_t max) {
    uint32_t r = atomic_load_explicit(&s->mark_r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&s->mark_w, memory_order_acquire);
    size_t n = 0;
    while (r != w && n < max) out[n++] = s->marks[r++ % MARK_RING];
    atomic_store_explicit(&s->mark_r, r, memory_order_release);
    return n;
}

double vxs_last_first_audio_ms(VxStream *s) { return s->first_ms; }
double vxs_last_synth_ms(VxStream *s) { return s->synth_ms; }
double vxs_last_audio_ms(VxStream *s) { return s->audio_ms; }
const char *vxs_last_error(VxStream *s) { return s->err; }

typedef struct { double t0, first; uint64_t frames; } BenchSink;
static int bench_pcm(void *ctx, const int16_t *pcm, size_t n) {
    BenchSink *b = ctx;
    if (b->first < 0) b->first = now_ms() - b->t0;
    b->frames += n;
    (void)pcm;
    return 0;
}

void vxs_set_asset_root(VxStream *s, const char *path) {
    pthread_mutex_lock(&s->mu);
    snprintf(s->asset_root, sizeof s->asset_root, "%s", path);
    pthread_mutex_unlock(&s->mu);
}

void vxs_set_cache_dir(VxStream *s, const char *path) {
    pthread_mutex_lock(&s->mu);
    snprintf(s->cache_dir, sizeof s->cache_dir, "%s", path ? path : "");
    pthread_mutex_unlock(&s->mu);
}

static int bench_float(void *ctx, const float *pcm, size_t n) {
    BenchSink *b = ctx;
    if (b->first < 0) for (size_t i = 0; i < n; i++) if (pcm[i] > 0.003f || pcm[i] < -0.003f) { b->first = now_ms() - b->t0; break; }
    b->frames += n;
    return 0;
}

int vxs_benchmark(const char *root, const char *asset_root, const char *key, const char *text,
                  int rate, double *open_ms, double *first_ms, double *total_ms, double *audio_ms) {
    char err[256];
    double t = now_ms();
    if (is_mt_key(key)) {
        char dir[1100], gen[16];
        snprintf(gen, sizeof gen, "%.*s", (int)(strchr(key, '/') - key), key);
        mt_engine_dir(root, asset_root, gen, dir, sizeof dir);
        MtEngine *mt = mte_open(dir, err, sizeof err);
        if (!mt) { fprintf(stderr, "%s\n", err); return -1; }
        char extra[1100];
        snprintf(extra, sizeof extra, "%s/%.*s/Voices", asset_root ? asset_root : "", (int)(strchr(key, '/') - key), key);
        mte_set_extra_voices(mt, extra);
        *open_ms = now_ms() - t;
        BenchSink b = {now_ms(), -1, 0};
        int rc = mte_speak(mt, strchr(key, '/') + 1, text, rate, 100, -1, bench_float, &b);
        *total_ms = now_ms() - b.t0;
        *first_ms = b.first;
        *audio_ms = b.frames * 1000.0 / 22050;
        mte_close(mt);
        return rc;
    }
    Vx *vx = open_engine(root, asset_root ? asset_root : "", key, err, sizeof err);
    if (!vx) return -1;
    *open_ms = now_ms() - t;
    vx_set_param(vx, 3, (uint32_t)rate);
    BenchSink b = {now_ms(), -1, 0};
    int rc = vx_speak_utf8(vx, text, bench_pcm, &b);
    *total_ms = now_ms() - b.t0;
    *first_ms = b.first;
    *audio_ms = b.frames * 1000.0 / vx_sample_rate(vx);
    vx_close(vx);
    return rc;
}

// ---------------------------------------------------------------- latency benchmark

static double first_sound_ms(VxStream *s, double t0, double limit_ms) {
    float buf[512];
    for (;;) {
        int done = 0;
        size_t n = vxs_read(s, buf, 512, &done);
        for (size_t i = 0; i < n; i++)
            if (buf[i] > 0.005f || buf[i] < -0.005f) return now_ms() - t0;
        if ((done && !n) || now_ms() - t0 > limit_ms) return -1;
        if (!n) usleep(100);
    }
}

static void drain(VxStream *s) {
    float buf[4096];
    double t0 = now_ms();
    for (;;) {
        int done = 0;
        size_t n = vxs_read(s, buf, 4096, &done);
        if ((done && !n) || now_ms() - t0 > 30000) return;
        if (!n) usleep(500);
    }
}

static int cmp_double(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

void vxs_latency_bench(const char *root, const char *asset_root, const char *const *keys, int nkeys) {
    int detail = getenv("LATBENCH_DETAIL") != NULL;  // each interruption, not just the median
    static const char *phrases[] = {"Back.", "Settings. Button.", "Messages, 3 new items.", "Wi-Fi, three of three bars.",
                                    "Email from john.appleseed@icloud.com: Re: Lunch on Tuesday?"};
    static const char *long_text = "It is 4:15 PM on Saturday, October 10th, 2026. Battery 85 percent. Wi-Fi, three of three bars. "
                                   "Messages, 3 new items. Double tap to open. Email from john.appleseed@icloud.com about lunch on Tuesday.";
    for (int k = 0; k < nkeys; k++) {
        VxStream *s = vxs_create(root);
        if (asset_root) vxs_set_asset_root(s, asset_root);
        vxs_start(s, keys[k], "Hello.", 100, 100, 80, 0);  // load the engine and voice
        first_sound_ms(s, now_ms(), 10000);
        drain(s);
        for (size_t p = 0; p < sizeof phrases / sizeof *phrases; p++) {
            double v[5];
            for (int r = 0; r < 5; r++) {
                double t0 = now_ms();
                vxs_start(s, keys[k], phrases[p], 100, 100, 80, 0);
                v[r] = first_sound_ms(s, t0, 5000);
                drain(s);
            }
            if (detail) printf("LAT   %s: %.1f %.1f %.1f %.1f %.1f ms\n", phrases[p], v[0], v[1], v[2], v[3], v[4]);
            qsort(v, 5, sizeof *v, cmp_double);
            printf("LAT %s first sound %6.1f ms (min %5.1f)  %s\n", keys[k], v[2], v[0], phrases[p]);
            fflush(stdout);
        }
        // VoiceOver moving on: interrupt a long utterance 0.3 s into its audio
        double v[5];
        for (int r = 0; r < 5; r++) {
            vxs_start(s, keys[k], long_text, 100, 100, 80, 0);
            double ts = now_ms();
            first_sound_ms(s, ts, 10000);
            float buf[512];
            size_t got = 0;
            while (got < 6615 && now_ms() - ts < 5000) { int d = 0; size_t n = vxs_read(s, buf, 512, &d); got += n; if (!n) usleep(200); }
            double t0 = now_ms();
            vxs_start(s, keys[k], "Settings. Button.", 100, 100, 80, 0);  // cancels the long one
            v[r] = first_sound_ms(s, t0, 5000);
            if (detail) printf("LAT   interrupt %d: next first sound %.1f ms\n", r, v[r]);
            drain(s);
        }
        qsort(v, 5, sizeof *v, cmp_double);
        printf("LAT %s after interrupting a long utterance: next first sound %6.1f ms (min %5.1f, max %5.1f)\n", keys[k], v[2], v[0], v[4]);
        fflush(stdout);
        vxs_destroy(s);
    }
}
