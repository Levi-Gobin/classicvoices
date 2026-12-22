// JNI bridge between the Android app (com.levigobin.classicvoices.Native)
// and the Classic Voices engine: one engine stream for the process, the
// shared voice catalogue, and an utterance cursor the synthesis thread reads
// PCM from segment by segment.
#include <jni.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cv_catalog.h"
#include "cv_dict.h"
#include "cv_rules.h"
#include "vxlang.h"
#include "vxphonemes.h"
#include "cv_ssml.h"
#include "vxstream.h"

void cv_set_native_dir(const char *dir);
long long cv_native_status(const char *build);

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
// g_stream is replaced (init, reload) only with g_life held for writing;
// calls that don't take g_mu (cancel can't wait for it) hold it for reading.
static pthread_rwlock_t g_life = PTHREAD_RWLOCK_INITIALIZER;
static VxStream *g_stream;
static char g_voices_root[1024], g_downloads_root[1024], g_native_dir[1024];

// the utterance being read (one at a time: Android synthesizes serially)
static CvUtterance g_utt;
static size_t g_seg;          // next segment to start
static int g_seg_running;     // a segment is being drained
static char g_key[96], g_fallback[96];
static char g_pack[1024];     // Apple's later pronunciation pack for the next utterance, or ""
static int g_tone = 1;        // the top of the band rolled off as iPhone and Mac playback does
static int g_steady = 1;      // pauses as long as asked at any rate
static int g_spell_pauses;    // spelling pauses around the letters, as the voices do
static int g_spell_lower;     // spelled capitals without "capital" before them
static int g_paren = 1;       // a parenthesis after a word pauses as a comma does
static int g_sentence_pause = 1;  // the pause after a sentence, 0-9
static int g_period_ends;     // a period before a lowercase word ends the sentence
static atomic_int g_cancel;

static char *dup_utf(JNIEnv *env, jstring s) {
    if (!s) return NULL;
    const char *c = (*env)->GetStringUTFChars(env, s, NULL);
    char *d = strdup(c ? c : "");
    if (c) (*env)->ReleaseStringUTFChars(env, s, c);
    return d;
}

// Java's modified UTF-8 can't carry 4-byte characters; build strings from
// real UTF-8 bytes through String(byte[], "UTF-8") instead.
static jstring utf8_string(JNIEnv *env, const char *s) {
    size_t n = strlen(s);
    jbyteArray b = (*env)->NewByteArray(env, (jsize)n);
    (*env)->SetByteArrayRegion(env, b, 0, (jsize)n, (const jbyte *)s);
    jclass str = (*env)->FindClass(env, "java/lang/String");
    jmethodID ctor = (*env)->GetMethodID(env, str, "<init>", "([BLjava/lang/String;)V");
    jstring cs = (*env)->NewStringUTF(env, "UTF-8");
    jstring r = (jstring)(*env)->NewObject(env, str, ctor, b, cs);
    (*env)->DeleteLocalRef(env, b);
    (*env)->DeleteLocalRef(env, cs);
    return r;
}

// Text from Java as real UTF-8 (String.getBytes("UTF-8") on the Java side).
static char *bytes_utf(JNIEnv *env, jbyteArray a) {
    jsize n = (*env)->GetArrayLength(env, a);
    char *s = malloc((size_t)n + 1);
    (*env)->GetByteArrayRegion(env, a, 0, n, (jbyte *)s);
    s[n] = 0;
    return s;
}

// What's learnt about each voice, kept between sessions: <data>/Cache, beside Downloads (Data.java's root).
static void set_cache_dir(VxStream *s) {
    char dir[sizeof g_downloads_root + 8];
    snprintf(dir, sizeof dir, "%s", g_downloads_root);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    snprintf(slash, sizeof dir - (size_t)(slash - dir), "/Cache");
    struct stat st;
    if (stat(dir, &st) && mkdir(dir, 0700) && stat(dir, &st)) return;
    vxs_set_cache_dir(s, dir);
}

JNIEXPORT jboolean JNICALL Java_com_levigobin_classicvoices_Native_init(JNIEnv *env, jclass cls, jstring voices,
                                                                        jstring downloads, jstring native_dir) {
    (void)cls;
    char *v = dup_utf(env, voices), *d = dup_utf(env, downloads), *n = dup_utf(env, native_dir);
    pthread_mutex_lock(&g_mu);
    int same = g_stream && !strcmp(v, g_voices_root) && !strcmp(d, g_downloads_root);
    if (!same) {
        pthread_rwlock_wrlock(&g_life);
        if (g_stream) vxs_destroy(g_stream);
        snprintf(g_voices_root, sizeof g_voices_root, "%s", v);
        snprintf(g_downloads_root, sizeof g_downloads_root, "%s", d);
        snprintf(g_native_dir, sizeof g_native_dir, "%s", n);
        cv_set_native_dir(n);
        g_stream = vxs_create(g_voices_root);
        if (g_stream) { vxs_set_asset_root(g_stream, g_downloads_root); set_cache_dir(g_stream); }
        pthread_rwlock_unlock(&g_life);
    }
    jboolean ok = g_stream != NULL;
    pthread_mutex_unlock(&g_mu);
    free(v); free(d); free(n);
    return ok;
}

// Fast engine code was built: start the engine afresh at the next utterance,
// so it's used from then on (never cutting off speech under way).
static atomic_int g_reload;

JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_reload(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    atomic_store(&g_reload, 1);
}

static void reload_if_asked(void) {  // with g_mu held
    if (!atomic_exchange(&g_reload, 0) || !g_stream) return;
    pthread_rwlock_wrlock(&g_life);
    vxs_destroy(g_stream);
    cv_set_native_dir(g_native_dir);
    g_stream = vxs_create(g_voices_root);
    if (g_stream) { vxs_set_asset_root(g_stream, g_downloads_root); set_cache_dir(g_stream); }
    pthread_rwlock_unlock(&g_life);
}

// One string per voice: key \t name \t voice \t language \t fallback \t quality \t female
JNIEXPORT jobjectArray JNICALL Java_com_levigobin_classicvoices_Native_voices(JNIEnv *env, jclass cls) {
    (void)cls;
    CvVoice *v;
    size_t n = cv_scan_voices(g_voices_root, g_downloads_root, &v);
    jclass str = (*env)->FindClass(env, "java/lang/String");
    jobjectArray out = (*env)->NewObjectArray(env, (jsize)n, str, NULL);
    for (size_t i = 0; i < n; i++) {
        char line[512];
        snprintf(line, sizeof line, "%s\t%s\t%s\t%s\t%s\t%d\t%d", v[i].key, v[i].name, v[i].voice, v[i].language,
                 v[i].fallback, v[i].quality, v[i].female);
        jstring s = utf8_string(env, line);
        (*env)->SetObjectArrayElement(env, out, (jsize)i, s);
        (*env)->DeleteLocalRef(env, s);
    }
    cv_free_voices(v);
    return out;
}

// The pronunciation pack folder (Pronunciation/<language>) for the utterances
// begun from now on, or null for none.
JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_setRulesPack(JNIEnv *env, jclass cls, jstring dir) {
    (void)cls;
    char *d = dup_utf(env, dir);
    pthread_mutex_lock(&g_mu);
    snprintf(g_pack, sizeof g_pack, "%s", d ? d : "");
    pthread_mutex_unlock(&g_mu);
    free(d);
}

// Roll off the top of the band as iPhone and Mac playback does (Android keeps
// it, which sounds brighter), for the utterances begun from now on.
JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_setAppleTone(JNIEnv *env, jclass cls, jboolean on) {
    (void)env; (void)cls;
    pthread_mutex_lock(&g_mu);
    g_tone = on ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
}

// Pauses as long as asked at any rate (vxs_set_steady_pauses), and pauses
// around spelled letters (vxs_set_spelling_pauses), from the next utterance.
JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_setPauses(JNIEnv *env, jclass cls, jboolean steady,
                                                                         jboolean spelling, jboolean lower) {
    (void)env; (void)cls;
    pthread_mutex_lock(&g_mu);
    g_steady = steady ? 1 : 0;
    g_spell_pauses = spelling ? 1 : 0;
    g_spell_lower = lower ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
}

// Pauses before a parenthesis after a word (vxs_set_paren_pauses), after each sentence (vxs_set_sentence_pause,
// 0-9), and a period before a lowercase word ending the sentence (vxs_set_period_ends_sentence), from the next
// utterance.
JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_setSentences(JNIEnv *env, jclass cls, jboolean paren,
                                                                            jint pause, jboolean periods) {
    (void)env; (void)cls;
    pthread_mutex_lock(&g_mu);
    g_paren = paren ? 1 : 0;
    g_sentence_pause = pause;
    g_period_ends = periods ? 1 : 0;
    pthread_mutex_unlock(&g_mu);
}

// Start an utterance. text is UTF-8; ssml != 0 parses markup. As on Linux and Windows: the dictionaries in dict_dir
// (cv_dict.h: the person's own entries, and the fetched ones when community is set; null: none) and Apple's rules (the voice's own release's when own_rules, then the
// pronunciation pack's, setRulesPack) run here, on the text and never on markup or spelled text.
// entries (may be NULL): dictionary text (cv_dict_from_text) used instead of dict_dir's files: the dictionary
// editor's previews.
static jint begin(JNIEnv *env, jstring key, jstring fallback, jstring language, jbyteArray text, jboolean ssml, jint rate,
                  jint pitch, jint volume, jboolean own_rules, jstring dict_dir, jboolean community, jbyteArray entries) {
    if (!g_stream) return -1;
    char *k = dup_utf(env, key), *f = dup_utf(env, fallback), *t = bytes_utf(env, text);
    char *lang = dup_utf(env, language), *dd = dup_utf(env, dict_dir);
    char *ent = entries ? bytes_utf(env, entries) : NULL;
    pthread_mutex_lock(&g_mu);
    reload_if_asked();
    if (!g_stream) {
        pthread_mutex_unlock(&g_mu);
        free(k); free(f); free(t); free(lang); free(dd); free(ent);
        return -1;
    }
    vxs_set_rules_pack(g_stream, g_pack);  // for each segment's vxs_start
    vxs_set_apple_tone(g_stream, g_tone);
    vxs_set_steady_pauses(g_stream, g_steady);
    vxs_set_spelling_pauses(g_stream, g_spell_pauses);
    vxs_set_spell_lowercase(g_stream, g_spell_lower);
    vxs_set_paren_pauses(g_stream, g_paren);
    vxs_set_sentence_pause(g_stream, g_sentence_pause);
    vxs_set_period_ends_sentence(g_stream, g_period_ends);
    cv_free_utterance(&g_utt);
    const char *language_tag = lang ? lang : "";
    const CvRules *rules = cv_rules_for_voice_pack(g_voices_root, g_downloads_root, k, language_tag, own_rules ? 1 : 0,
                                                   g_pack[0] ? g_pack : NULL);
    const CvDict *dict = ent ? (ent[0] ? cv_dict_from_text(ent) : NULL)
                       : dd && dd[0] ? cv_dict_for_voice_ex(dd, k, language_tag, community ? 1 : 0) : NULL;
    CvPhonemeVoice pv = {g_voices_root, g_downloads_root, k, language_tag};
    if (ssml) cv_parse_ssml_dict(t, rate, pitch, volume, rules, dict, cv_voice_phonemes, &pv, &g_utt);
    else cv_parse_plain_dict(t, rate, pitch, volume, rules, dict, cv_voice_phonemes, &pv, &g_utt);
    snprintf(g_key, sizeof g_key, "%s", k);
    snprintf(g_fallback, sizeof g_fallback, "%s", f ? f : "");
    g_seg = 0;
    g_seg_running = 0;
    atomic_store(&g_cancel, 0);
    jint n = (jint)g_utt.n;
    pthread_mutex_unlock(&g_mu);
    free(k); free(f); free(t); free(lang); free(dd); free(ent);
    return n;
}

JNIEXPORT jint JNICALL Java_com_levigobin_classicvoices_Native_begin(JNIEnv *env, jclass cls, jstring key, jstring fallback,
                                                                     jstring language, jbyteArray text, jboolean ssml,
                                                                     jint rate, jint pitch, jint volume,
                                                                     jboolean own_rules, jstring dict_dir,
                                                                     jboolean community) {
    (void)cls;
    return begin(env, key, fallback, language, text, ssml, rate, pitch, volume, own_rules, dict_dir, community, NULL);
}

// The same with the dictionary given as text (UTF-8, .dic lines): a preview in the dictionary editor.
JNIEXPORT jint JNICALL Java_com_levigobin_classicvoices_Native_beginWithEntries(JNIEnv *env, jclass cls, jstring key,
                                                                                jstring fallback, jstring language,
                                                                                jbyteArray text, jboolean ssml, jint rate,
                                                                                jint pitch, jint volume,
                                                                                jboolean own_rules, jbyteArray entries) {
    (void)cls;
    return begin(env, key, fallback, language, text, ssml, rate, pitch, volume, own_rules, NULL, 0, entries);
}

// ---------------------------------------------------------------- the dictionary editor

// Engine text that says ipa in the voice, or null (vx_phoneme_text): the editor's list of the voice's sounds keeps
// one of each that the voice says differently.
JNIEXPORT jstring JNICALL Java_com_levigobin_classicvoices_Native_phonemeText(JNIEnv *env, jclass cls, jstring key,
                                                                               jstring language, jbyteArray ipa) {
    (void)cls;
    char *k = dup_utf(env, key), *l = dup_utf(env, language), *i = bytes_utf(env, ipa);
    char *p = k && i ? vx_phoneme_text(g_voices_root, g_downloads_root, k, l, i, 0) : NULL;
    jstring r = p ? utf8_string(env, p) : NULL;
    free(p); free(k); free(l); free(i);
    return r;
}

// X-SAMPA -> IPA (UTF-8), or null when it isn't X-SAMPA.
JNIEXPORT jstring JNICALL Java_com_levigobin_classicvoices_Native_xsampaToIpa(JNIEnv *env, jclass cls, jbyteArray xsampa) {
    (void)cls;
    char *x = bytes_utf(env, xsampa);
    char *p = vx_xsampa_to_ipa(x, strlen(x), NULL);
    jstring r = p ? utf8_string(env, p) : NULL;
    free(p); free(x);
    return r;
}

JNIEXPORT jboolean JNICALL Java_com_levigobin_classicvoices_Native_ipaHasVowel(JNIEnv *env, jclass cls, jbyteArray ipa) {
    (void)cls;
    char *i = bytes_utf(env, ipa);
    jboolean r = vx_ipa_has_vowel(i) ? JNI_TRUE : JNI_FALSE;
    free(i);
    return r;
}

// Convert to Phonemes: a stream of its own (the shared one may be speaking), made the first time.
static pthread_mutex_t g_conv_mu = PTHREAD_MUTEX_INITIALIZER;
static VxStream *g_conv;

JNIEXPORT jstring JNICALL Java_com_levigobin_classicvoices_Native_textXsampa(JNIEnv *env, jclass cls, jstring key,
                                                                              jstring language, jbyteArray word) {
    (void)cls;
    char *k = dup_utf(env, key), *l = dup_utf(env, language), *w = bytes_utf(env, word);
    char *p = NULL;
    pthread_mutex_lock(&g_conv_mu);
    if (!g_conv && g_voices_root[0]) {
        g_conv = vxs_create(g_voices_root);
        if (g_conv) vxs_set_asset_root(g_conv, g_downloads_root);
    }
    if (g_conv && k) p = vxs_text_xsampa(g_conv, k, l, w);
    pthread_mutex_unlock(&g_conv_mu);
    jstring r = p ? utf8_string(env, p) : NULL;
    free(p); free(k); free(l); free(w);
    return r;
}

// Whether a dictionary entry's regular expression compiles (PCRE2, as the voices run it): "(?:pattern)|" matches
// the empty text exactly when the pattern compiles.
JNIEXPORT jboolean JNICALL Java_com_levigobin_classicvoices_Native_regexCompiles(JNIEnv *env, jclass cls,
                                                                                  jbyteArray pattern) {
    (void)cls;
    if (!cv_rules_available()) return JNI_TRUE;  // can't tell: the voices skip it if it's bad
    char *p = bytes_utf(env, pattern);
    size_t n = strlen(p);
    char *w = malloc(n + 8);
    snprintf(w, n + 8, "(?:%s)|", p);
    jboolean r = cv_regex_full_match(w, 0, "") ? JNI_TRUE : JNI_FALSE;
    free(w); free(p);
    return r;
}

// Up to buf.length bytes of 16-bit little-endian PCM at 22050 Hz. Waits up to
// ~50 ms for audio; returns 0 if none came yet, -1 once the utterance is over.
JNIEXPORT jint JNICALL Java_com_levigobin_classicvoices_Native_read(JNIEnv *env, jclass cls, jbyteArray buf) {
    (void)cls;
    jsize cap = (*env)->GetArrayLength(env, buf) / 2;
    if (cap > 4096) cap = 4096;
    float f[4096];
    int16_t pcm[4096];
    for (int waited = 0; waited < 50; waited++) {
        if (atomic_load(&g_cancel)) return -1;
        pthread_mutex_lock(&g_mu);
        if (!g_seg_running) {
            while (g_seg < g_utt.n && !g_utt.seg[g_seg].text[0] && !g_utt.seg[g_seg].trailing_pause_ms) g_seg++;
            if (g_seg >= g_utt.n) { pthread_mutex_unlock(&g_mu); return -1; }
            CvSegment *s = &g_utt.seg[g_seg++];
            vxs_start_with_fallback(g_stream, g_key, g_fallback[0] ? g_fallback : NULL, s->text, s->rate, s->pitch,
                                    s->volume, s->trailing_pause_ms);
            g_seg_running = 1;
        }
        int done = 0;
        size_t n = vxs_read(g_stream, f, (size_t)cap, &done);
        if (done && !n) g_seg_running = 0;
        pthread_mutex_unlock(&g_mu);
        if (n) {
            for (size_t i = 0; i < n; i++) {
                float x = f[i] * 32767.0f;
                pcm[i] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            }
            (*env)->SetByteArrayRegion(env, buf, 0, (jsize)(n * 2), (const jbyte *)pcm);
            return (jint)(n * 2);
        }
        if (!done) vxs_wait(g_stream, 2000);  // back as soon as audio comes
    }
    return 0;
}

JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_cancel(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    atomic_store(&g_cancel, 1);
    pthread_rwlock_rdlock(&g_life);
    if (g_stream) vxs_cancel(g_stream);
    pthread_rwlock_unlock(&g_life);
}

JNIEXPORT void JNICALL Java_com_levigobin_classicvoices_Native_preload(JNIEnv *env, jclass cls, jstring key) {
    (void)cls;
    char *k = dup_utf(env, key);
    pthread_mutex_lock(&g_mu);
    if (g_stream && k) {
        vxs_set_rules_pack(g_stream, g_pack);
        vxs_preload(g_stream, k);
    }
    pthread_mutex_unlock(&g_mu);
    free(k);
}

// The Downloads folder holding a Siri voice of a release (vxs_siri_folder).
JNIEXPORT jstring JNICALL Java_com_levigobin_classicvoices_Native_siriFolder(JNIEnv *env, jclass cls, jstring release,
                                                                            jstring folder) {
    (void)cls;
    const char *r = (*env)->GetStringUTFChars(env, release, NULL), *f = (*env)->GetStringUTFChars(env, folder, NULL);
    const char *out = vxs_siri_folder(r, f);
    (*env)->ReleaseStringUTFChars(env, release, r);
    (*env)->ReleaseStringUTFChars(env, folder, f);
    return (*env)->NewStringUTF(env, out);
}

JNIEXPORT jstring JNICALL Java_com_levigobin_classicvoices_Native_lastError(JNIEnv *env, jclass cls) {
    (void)cls;
    pthread_rwlock_rdlock(&g_life);
    jstring r = utf8_string(env, g_stream ? vxs_last_error(g_stream) : "engine not started");
    pthread_rwlock_unlock(&g_life);
    return r;
}

// -1 not tried yet, 0 tried and absent, else the number of native functions.
JNIEXPORT jlong JNICALL Java_com_levigobin_classicvoices_Native_nativeStatus(JNIEnv *env, jclass cls, jstring build) {
    (void)cls;
    char *b = dup_utf(env, build);
    long long r = cv_native_status(b);
    free(b);
    return (jlong)r;
}

// Timing of the last utterance: {first audio ms, synthesis ms, audio ms}.
JNIEXPORT jdoubleArray JNICALL Java_com_levigobin_classicvoices_Native_lastTiming(JNIEnv *env, jclass cls) {
    (void)cls;
    jdoubleArray a = (*env)->NewDoubleArray(env, 3);
    pthread_rwlock_rdlock(&g_life);
    double t[3] = {0, 0, 0};
    if (g_stream) t[0] = vxs_last_first_audio_ms(g_stream), t[1] = vxs_last_synth_ms(g_stream), t[2] = vxs_last_audio_ms(g_stream);
    pthread_rwlock_unlock(&g_life);
    (*env)->SetDoubleArrayRegion(env, a, 0, 3, t);
    return a;
}

// Automatic language switching (vxlang.h): index into keys of the voice for
// `language` while `current` speaks, with the choices from languages.txt; -1
// when none speaks it.
JNIEXPORT jint JNICALL Java_com_levigobin_classicvoices_Native_langPick(JNIEnv *env, jclass cls, jstring choices,
                                                                         jstring current, jstring language,
                                                                         jobjectArray keys, jobjectArray langs) {
    (void)cls;
    jsize n = (*env)->GetArrayLength(env, keys);
    if ((*env)->GetArrayLength(env, langs) != n) return -1;
    char *ch = dup_utf(env, choices), *cur = dup_utf(env, current), *lang = dup_utf(env, language);
    char **k = calloc(n ? (size_t)n : 1, sizeof *k), **l = calloc(n ? (size_t)n : 1, sizeof *l);
    int out = -1;
    if (k && l && lang) {
        for (jsize i = 0; i < n; i++) {
            jstring a = (*env)->GetObjectArrayElement(env, keys, i), b = (*env)->GetObjectArrayElement(env, langs, i);
            k[i] = dup_utf(env, a);
            l[i] = dup_utf(env, b);
            (*env)->DeleteLocalRef(env, a);
            (*env)->DeleteLocalRef(env, b);
        }
        out = vx_lang_choose(ch, cur, lang, (const char *const *)k, (const char *const *)l, (size_t)n);
    }
    for (jsize i = 0; k && l && i < n; i++) { free(k[i]); free(l[i]); }
    free(k);
    free(l);
    free(ch);
    free(cur);
    free(lang);
    return out;
}
