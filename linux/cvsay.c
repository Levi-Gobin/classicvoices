// classicvoices-say: speak text with a Classic Voices voice to a WAV file or
// stdout, list voices, and time the engine. Linux (and macOS, for testing).
//
//   classicvoices-say -l
//   classicvoices-say [-v VOICE] [-L LANG] [-r RATE] [-p PITCH] [-n] [-N] [-D] [-T] [-S SAFE] [-o out.wav] TEXT...
//
// RATE and PITCH are percent of normal (100). VOICE is a name from -l
// ("Samantha (iOS 6)"), a key ("ios6/en-US") or just "Samantha". TEXT may be
// SSML. -n leaves out Apple's pronunciation rules; -N adds the newer ones
// (classicvoices-data pronunciation). -D applies the community pronunciation
// dictionaries in <data>/Dictionaries (cv_dict.h). -T rolls off the top of the band as
// iPhone and Mac playback does (vxs_set_apple_tone). -S names the voice that
// speaks when VOICE and its compact version won't open (vxs_set_safe_voice).
// Without -o the WAV goes to stdout.
//
// For the app's dictionary editor: -E FILE uses only the entries in FILE (the
// .dic format; an empty file: no dictionary) instead of <data>/Dictionaries;
// -e says TEXT as engine text, as it is (a phoneme heard on its own). With -P
// (X-SAMPA symbols) or -W (words) on stdin, one per line, nothing is said: -P
// prints "IPA TAB has a vowel (0/1) TAB engine text alone TAB engine text
// between two a's" for each symbol (fields empty when the voice can't say it),
// -W the voice's X-SAMPA for each word (an empty line when it can't tell).
// Data: $CLASSICVOICES_DATA, else $XDG_DATA_HOME/classicvoices
// (~/.local/share/classicvoices).
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cv_catalog.h"
#include "cv_paths.h"
#include "cv_rules.h"
#include "cv_dict.h"
#include "cv_ssml.h"
#include "vxlang.h"
#include "vxphonemes.h"
#include "vxstream.h"

void cv_set_native_dir(const char *dir);

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void put32(unsigned char *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

int main(int argc, char **argv) {
    const char *voice = NULL, *lang = NULL, *outp = NULL, *autofor = NULL, *safe = NULL, *entries = NULL;
    int rate = 100, pitch = 100, list = 0, quiet = 0, norules = 0, newer = 0, tone = 0, dicts = 0, lower = 0, opt;
    int raw = 0, info = 0, noparen = 0, wait = -1, periods = 0;
    while ((opt = getopt(argc, argv, "lv:L:r:p:o:qnNDTcA:S:E:ePWB:Yw:")) != -1) {
        switch (opt) {
        case 'l': list = 1; break;
        case 'v': voice = optarg; break;
        case 'L': lang = optarg; break;
        case 'r': rate = atoi(optarg); break;
        case 'p': pitch = atoi(optarg); break;
        case 'o': outp = optarg; break;
        case 'q': quiet = 1; break;
        case 'n': norules = 1; break;
        case 'D': dicts = 1; break;
        case 'N': newer = 1; break;
        case 'T': tone = 1; break;
        case 'c': lower = 1; break;
        case 'A': autofor = optarg; break;
        case 'S': safe = optarg; break;
        case 'E': entries = optarg; break;
        case 'e': raw = 1; break;
        case 'P': info = 'P'; break;
        case 'W': info = 'W'; break;
        case 'B': noparen = !atoi(optarg); break;
        case 'w': wait = atoi(optarg); break;
        case 'Y': periods = 1; break;
        default:
            fprintf(stderr, "usage: %s -l | [-v VOICE] [-L LANG] [-r RATE%%] [-p PITCH%%] [-o out.wav] [-n: no rules] [-N: newer rules] [-T: tone as on iPhone and Mac] [-c: no \"capital\" when spelling] [-B 0: no parenthesis pauses] [-w 0-9: sentence pause] [-Y: periods end sentences] [-S SAFE_VOICE_KEY] [-E ENTRIES_FILE] [-e: engine text] TEXT...\n"
                    "       %s -A VOICE_KEY: for each language, the voice automatic language switching picks\n"
                    "       %s -v VOICE -P | -W: X-SAMPA symbols' engine text / words' X-SAMPA, from stdin\n", argv[0], argv[0], argv[0]);
            return 2;
        }
    }
    CvPaths paths;
    cv_default_paths(&paths);
    CvVoice *voices;
    size_t nv = cv_scan_voices(paths.voices, paths.downloads, &voices);
    if (list) {
        size_t *order = malloc((nv ? nv : 1) * sizeof *order);
        cv_list_order(voices, nv, order);  // by language, voice, release, kind
        for (size_t j = 0; j < nv; j++) {
            const CvVoice *v = &voices[order[j]];
            printf("%s\t%s\t%s%s%s\n", v->name, v->language, v->key, v->fallback[0] ? "\tpitch fallback " : "",
                   v->fallback);
        }
        free(order);
        if (!nv) fprintf(stderr, "no voices under %s (import firmware with classicvoices-data first)\n", paths.root);
        return nv ? 0 : 1;
    }
    if (autofor) {  // "<language>\t<voice key>" for each language the voices speak, bare ("de") and as
                    // each voice gives it ("de-DE"): the pick of vxlang.h, no choices applied
        const char **keys = malloc((nv + 1) * sizeof *keys), **langs = malloc((nv + 1) * sizeof *langs);
        for (size_t i = 0; i < nv; i++) { keys[i] = voices[i].key; langs[i] = voices[i].language; }
        for (size_t i = 0; i < nv; i++) {
            char base[16];
            size_t j = 0;
            while (voices[i].language[j] && voices[i].language[j] != '-' && voices[i].language[j] != '_' && j < sizeof base - 1)
                base[j] = (char)tolower((unsigned char)voices[i].language[j]), j++;
            base[j] = 0;
            int seen_base = 0, seen_tag = 0;
            for (size_t k = 0; k < i; k++) {
                seen_base |= vx_lang_same(voices[k].language, base);
                seen_tag |= !strcmp(voices[k].language, voices[i].language);
            }
            for (int t = 0; t < 2; t++) {
                const char *l = t ? voices[i].language : base;
                if ((t ? seen_tag : seen_base) || !l[0] || (t && !strcmp(l, base))) continue;
                int p = vx_lang_pick(autofor, l, keys, langs, nv);
                if (p >= 0) printf("%s\t%s\n", l, keys[p]);
            }
        }
        free(keys);
        free(langs);
        return 0;
    }
    if (optind >= argc && !info) { fprintf(stderr, "no text\n"); return 2; }
    const CvVoice *v = voice ? cv_find_voice(voices, nv, voice) : cv_pick_voice(voices, nv, lang ? lang : "en-US");
    if (!v) { fprintf(stderr, "voice not found: %s (try -l)\n", voice ? voice : lang ? lang : "en-US"); return 1; }
    if (info) {  // the dictionary editor's phoneme picker (-P) and Convert to Phonemes (-W)
        cv_set_native_dir(paths.native);
        VxStream *s = info == 'W' ? vxs_create(paths.voices) : NULL;
        if (s) vxs_set_asset_root(s, paths.downloads);
        char line[4096];
        while (fgets(line, sizeof line, stdin)) {
            line[strcspn(line, "\r\n")] = 0;
            if (info == 'W') {
                char *x = line[0] && s ? vxs_text_xsampa(s, v->key, v->language, line) : NULL;
                printf("%s\n", x ? x : "");
                free(x);
            } else {
                char *ipa = line[0] ? vx_xsampa_to_ipa(line, strlen(line), NULL) : NULL;
                char *alone = ipa ? vx_phoneme_text(paths.voices, paths.downloads, v->key, v->language, ipa, 0) : NULL;
                char *between = NULL;
                if (ipa && alone) {
                    char *aa = malloc(strlen(ipa) + 5);
                    sprintf(aa, "a%s\xcb\x88" "a", ipa);
                    between = vx_phoneme_text(paths.voices, paths.downloads, v->key, v->language, aa, 0);
                    free(aa);
                }
                printf("%s\t%d\t%s\t%s\n", ipa ? ipa : "", ipa ? vx_ipa_has_vowel(ipa) : 0, alone ? alone : "",
                       between ? between : "");
                free(ipa);
                free(alone);
                free(between);
            }
            fflush(stdout);
        }
        if (s) vxs_destroy(s);
        cv_free_voices(voices);
        return 0;
    }
    size_t tl = 0;
    for (int i = optind; i < argc; i++) tl += strlen(argv[i]) + 1;
    char *text = calloc(tl + 1, 1);
    for (int i = optind; i < argc; i++) { strcat(text, argv[i]); if (i + 1 < argc) strcat(text, " "); }

    cv_set_native_dir(paths.native);
    VxStream *s = vxs_create(paths.voices);
    vxs_set_asset_root(s, paths.downloads);
    vxs_set_cache_dir(s, cv_cache_dir(&paths));
    vxs_set_apple_tone(s, tone);
    vxs_set_spell_lowercase(s, lower);
    vxs_set_paren_pauses(s, !noparen);
    if (wait >= 0) vxs_set_sentence_pause(s, wait);
    vxs_set_period_ends_sentence(s, periods);
    if (safe) vxs_set_safe_voice(s, safe);
    CvUtterance u;
    CvPhonemeVoice pv = {paths.voices, paths.downloads, v->key, v->language};
    char pack[1300];
    const char *pk = newer ? cv_rules_pack_dir(paths.root, v->key, v->language, pack, sizeof pack) : NULL;
    char dir[1300];
    snprintf(dir, sizeof dir, "%s/Dictionaries", paths.root);
    // the person's own entries always, the fetched ones with -D
    const CvDict *dict = NULL;
    if (entries) {  // just these (the dictionary editor's previews); an empty file: none
        long n = 0;
        FILE *ef = fopen(entries, "rb");
        char *et = NULL;
        if (ef) {
            fseek(ef, 0, SEEK_END);
            n = ftell(ef);
            fseek(ef, 0, SEEK_SET);
            et = calloc((size_t)(n > 0 ? n : 0) + 1, 1);
            if (n > 0 && fread(et, 1, (size_t)n, ef) != (size_t)n) n = 0;
            fclose(ef);
        }
        if (et && n > 0) dict = cv_dict_from_text(et);
        free(et);
    } else if (!raw) {
        dict = cv_dict_for_voice_ex(dir, v->key, v->language, dicts);
        for (int i = 0; dicts && !dict && i < 300; i++) {  // a big one loads in the background: wait for it here
            usleep(10000);
            dict = cv_dict_for_voice_ex(dir, v->key, v->language, dicts);
        }
    }
    if (raw) {  // engine text, said as it is
        memset(&u, 0, sizeof u);
        u.n = 1;
        u.seg = calloc(1, sizeof *u.seg);
        u.seg[0].text = strdup(text);
        u.seg[0].rate = rate;
        u.seg[0].pitch = pitch;
        u.seg[0].volume = 100;
    } else
        cv_parse_ssml_dict(text, rate, pitch, -1, cv_rules_for_voice_pack(paths.voices, paths.downloads, v->key, v->language, !norules, pk),
                           dict, cv_voice_phonemes, &pv, &u);

    FILE *out = outp ? fopen(outp, "wb") : stdout;
    if (!out) { perror(outp); return 1; }
    unsigned char hdr[44] = "RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\0\0\0\0\0\0\0\0\x02\0\x10\0data\0\0\0\0";
    put32(hdr + 24, 22050);
    put32(hdr + 28, 22050 * 2);
    put32(hdr + 4, 0xFFFFFFFFu);  // streaming: fixed up below when seekable
    put32(hdr + 40, 0xFFFFFFFFu);
    fwrite(hdr, 1, 44, out);
    size_t frames = 0;
    double t0 = now_ms(), first = -1;
    float buf[2048];
    int16_t pcm[2048];
    vxs_set_rules_pack(s, pk);
    for (size_t i = 0; i < u.n; i++) {
        if (!u.seg[i].text[0] && !u.seg[i].trailing_pause_ms) continue;
        vxs_start_with_fallback(s, v->key, v->fallback[0] ? v->fallback : NULL, u.seg[i].text, u.seg[i].rate,
                                u.seg[i].pitch, u.seg[i].volume, u.seg[i].trailing_pause_ms);
        int done = 0, idle = 0;
        size_t start = frames;
        VxsMark mk[64];
        while (!done && idle < 20000) {
            size_t n = vxs_read(s, buf, 2048, &done);
            for (size_t c = vxs_read_marks(s, mk, 64), j = 0; j < c; j++)
                if (!quiet && mk[j].id < u.nmarks)
                    fprintf(stderr, "mark %s at %.0f ms of audio\n", u.marks[mk[j].id], (start + mk[j].frame) / 22.05);
            if (!n) { usleep(1000); idle++; continue; }
            idle = 0;
            if (first < 0) first = now_ms() - t0;
            for (size_t k = 0; k < n; k++) {
                float x = buf[k] * 32767.0f;
                pcm[k] = (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x);
            }
            fwrite(pcm, 2, n, out);
            frames += n;
        }
    }
    char notice[512];  // a voice that wouldn't open (on Linux the engine has said so on stderr already)
    while (vxs_take_notice(s, notice, sizeof notice))
#ifdef __APPLE__
        fprintf(stderr, "%s\n", notice);
#else
        ;
#endif
    double total = now_ms() - t0;
    if (outp && fseek(out, 0, SEEK_SET) == 0) {
        put32(hdr + 4, (uint32_t)(36 + frames * 2));
        put32(hdr + 40, (uint32_t)(frames * 2));
        fwrite(hdr, 1, 44, out);
    }
    if (out != stdout) fclose(out);
    if (!quiet)
        fprintf(stderr, "%s: %.0f ms of audio, first audio after %.0f ms, %.1fx real time%s%s\n", v->name, frames / 22.05,
                first, total > 0 ? frames / 22.05 / total : 0, frames ? "" : ", error: ", frames ? "" : vxs_last_error(s));
    cv_free_utterance(&u);
    vxs_destroy(s);
    cv_free_voices(voices);
    free(text);
    return frames ? 0 : 1;
}
