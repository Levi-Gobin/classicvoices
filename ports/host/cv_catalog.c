// Voice discovery for the Linux and Android hosts; follows the NVDA add-on's
// voices.py and the iOS app's VoiceCatalog (compact fallbacks, fixed pitch).
#include "cv_catalog.h"
#include "vxlang.h"
#include "vxstream.h"
#include "mac_sources.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const struct { const char *build, *label; } kIos[] = {
    {"ios3", "iOS 3"}, {"ios4", "iOS 4"}, {"ios5", "iOS 5"}, {"ios6", "iOS 6"}, {"ios70", "iOS 7"},
    // iOS 7.1 (7.1.2: its engine also runs the Siri and Mavericks compact voices) and iOS 10 (10.3.4: also the
    // Mavericks premium voices); each has its own voices only when they were imported with it
    {"ios7", "iOS 7.1"}, {"ios8", "iOS 8"}, {"ios9", "iOS 9"}, {"ios10", "iOS 10"}};
static const struct { const char *era, *label, *compact_engine, *premium_engine; } kMac[] = {
    {"mac107", "Lion", "ios6", "ios6"},
    {"mac108", "Mountain Lion", "ios6", "ios6"},
    {"mac109", "Mavericks", "ios7", "ios10"}};

// Female voices among Apple's Vocalizer and Mac voices (for Android's gender
// hint and speech-dispatcher's voice types); everything else counts as male.
static const char *kFemale[] = {
    "agata", "alice", "alva", "amelie", "angelica", "anna", "audrey", "aurelie", "carmit", "catarina",
    "chantal", "claire", "damayanti", "ellen", "empar", "ewa", "federica", "ioana", "iveta", "joana",
    "kanya", "karen", "kate", "katya", "kyoko", "laila", "lekha", "luciana", "mariska", "mei-jia",
    "melina", "milena", "moira", "monica", "nora", "paola", "paulina", "petra", "samantha", "sara",
    "satu", "serena", "sin-ji", "tessa", "ting-ting", "veena", "victoria", "yelda", "yuna", "zosia",
    "zuzana", "silvia", "susan", "allison", "ava", "fiona", "kathy", "princess", "vicki", "agnes",
    "sinji", "tingting", "meijia", "yuri", "narisa", "lana", "soledad", "isabela", "sora",
    "nicky", "martha", "catherine", "marie", "helena", "o-ren", "yu-shu", NULL};

static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

static int has_engine(const char *voices_root, const char *build) {
    char p[1100];
    snprintf(p, sizeof p, "%s/%s/voiced", voices_root, build);
    if (is_file(p)) return 1;
    // either iOS 7 engine runs the Mavericks compacts (vxstream.c open_engine)
    return !strcmp(build, "ios7") && has_engine(voices_root, "ios70");
}

// iOS 7.1's premium Siri voices and the Mandarin pair only run on 7.1.2's
// engine (tools/siri_catalog.py "needs").
static int siri_needs_712(const char *folder, const char *locale) {
    static const char *const k71[] = {"Arthur", "Martha", "Catherine", "Gordon", "Hattori", "O-ren"};
    if (!strncmp(locale, "zh", 2)) return 1;
    for (size_t i = 0; i < sizeof k71 / sizeof k71[0]; i++)
        if (!strcmp(folder, k71[i])) return 1;  // the premium folder; compacts end in "Compact"
    return 0;
}

// The voice name from a broker.hdr / broker.hdr.asset: "defaultvoice:Name"
// (iOS 3/4) or <voice>Name</voice>. Also the Nuance langcode when present.
static int broker_info(const char *path, char *name, size_t ncap, char *langcode, size_t lcap) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    name[0] = 0;
    if (langcode) langcode[0] = 0;
    if (strncmp(buf, "defaultvoice:", 13) == 0) {
        const char *s = buf + 13, *e = strchr(s, '\n');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        while (len && isspace((unsigned char)s[len - 1])) len--;
        while (len && isspace((unsigned char)*s)) { s++; len--; }
        snprintf(name, ncap, "%.*s", (int)len, s);
    } else {
        const char *s = strstr(buf, "<voice>");
        if (s) {
            s += 7;
            const char *e = strchr(s, '<');
            if (e) snprintf(name, ncap, "%.*s", (int)(e - s), s);
        }
    }
    if (langcode) {
        const char *s = strstr(buf, "<langcode>");
        if (s) {
            s += 10;
            const char *e = strchr(s, '<');
            if (e) snprintf(langcode, lcap, "%.*s", (int)(e - s), s);
        }
    }
    if (name[0]) name[0] = (char)toupper((unsigned char)name[0]);
    return name[0] != 0;
}

// Nuance language codes as Apple's Mac voices use them, for folders that have
// no `locale` file (data shared with the NVDA add-on).
static const char *langcode_locale(const char *lc) {
    static const char *map[][2] = {
        {"ENU", "en-US"}, {"ENG", "en-GB"}, {"ENA", "en-AU"}, {"ENI", "en-IN"}, {"ENZ", "en-ZA"}, {"ENE", "en-IE"},
        {"ENS", "en-GB"}, {"FRF", "fr-FR"}, {"FRC", "fr-CA"}, {"GED", "de-DE"}, {"ITI", "it-IT"}, {"SPE", "es-ES"},
        {"SPM", "es-MX"}, {"PTP", "pt-PT"}, {"PTB", "pt-BR"}, {"DUN", "nl-NL"}, {"DUB", "nl-BE"}, {"SWS", "sv-SE"},
        {"NON", "nb-NO"}, {"DAD", "da-DK"}, {"FIF", "fi-FI"}, {"PLP", "pl-PL"}, {"CZC", "cs-CZ"}, {"SKS", "sk-SK"},
        {"HUH", "hu-HU"}, {"RUR", "ru-RU"}, {"TRT", "tr-TR"}, {"GRG", "el-GR"}, {"ARW", "ar-SA"}, {"HEI", "he-IL"},
        {"JPJ", "ja-JP"}, {"KOK", "ko-KR"}, {"MNC", "zh-CN"}, {"MNT", "zh-TW"}, {"CAH", "zh-HK"}, {"THT", "th-TH"},
        {"IDI", "id-ID"}, {"ROR", "ro-RO"}, {"HII", "hi-IN"}, {"CAE", "ca-ES"}, {"SPC", "es-AR"}, {NULL, NULL}};
    for (int i = 0; map[i][0]; i++)
        if (strcmp(map[i][0], lc) == 0) return map[i][1];
    return "";
}

static int female_name(const char *voice) {
    char lower[64];
    size_t i = 0;
    for (; voice[i] && i < sizeof lower - 1; i++) lower[i] = (char)tolower((unsigned char)voice[i]);
    lower[i] = 0;
    for (int k = 0; kFemale[k]; k++)
        if (strcmp(lower, kFemale[k]) == 0) return 1;
    return 0;
}

typedef struct { CvVoice *v; size_t n, cap; } List;

static CvVoice *push(List *l) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->v = realloc(l->v, l->cap * sizeof *l->v);
    }
    CvVoice *v = &l->v[l->n++];
    memset(v, 0, sizeof *v);
    v->female = -1;
    return v;
}

static int cmp_name(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

// Sorted subdirectory names of dir (malloc'd array of malloc'd strings).
static size_t list_dirs(const char *dir, char ***out) {
    *out = NULL;
    DIR *d = opendir(dir);
    if (!d) return 0;
    size_t n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[1100];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (!is_dir(p)) continue;
        if (n == cap) { cap = cap ? cap * 2 : 32; *out = realloc(*out, cap * sizeof **out); }
        (*out)[n++] = strdup(e->d_name);
    }
    closedir(d);
    if (n) qsort(*out, n, sizeof **out, cmp_name);
    return n;
}

static void free_dirs(char **d, size_t n) {
    for (size_t i = 0; i < n; i++) free(d[i]);
    free(d);
}

static void read_small(const char *path, char *out, size_t cap) {
    out[0] = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = 0;
    while (n && isspace((unsigned char)out[n - 1])) out[--n] = 0;
}

// Voices the user took out of the system's list in the app ("Use as a system
// voice" off): <data>/hidden.txt, a voice key per line, beside Voices/.
static void drop_hidden(const char *voices_root, List *l) {
    char path[1200];
    snprintf(path, sizeof path, "%s", voices_root);
    size_t n = strlen(path);
    while (n && (path[n - 1] == '/' || path[n - 1] == '\\')) path[--n] = 0;
    while (n && path[n - 1] != '/' && path[n - 1] != '\\') n--;
    snprintf(path + n, sizeof path - n, "hidden.txt");
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        size_t j = 0;
        for (size_t i = 0; i < l->n; i++)
            if (strcmp(l->v[i].key, line) != 0) l->v[j++] = l->v[i];
        l->n = j;
    }
    fclose(f);
}

size_t cv_scan_voices(const char *voices_root, const char *downloads_root, CvVoice **out) {
    List l = {0};
    char p[1200];
    // firmware voices
    for (size_t b = 0; b < sizeof kIos / sizeof kIos[0]; b++) {
        if (!has_engine(voices_root, kIos[b].build)) continue;
        snprintf(p, sizeof p, "%s/%s/TTSResources", voices_root, kIos[b].build);
        char **langs;
        size_t nl = list_dirs(p, &langs);
        for (size_t i = 0; i < nl; i++) {
            if (strcmp(langs[i], "common") == 0) continue;
            char name[64], hdr[1300];
            snprintf(hdr, sizeof hdr, "%s/%s/broker.hdr", p, langs[i]);
            if (!broker_info(hdr, name, sizeof name, NULL, 0)) continue;
            CvVoice *v = push(&l);
            snprintf(v->key, sizeof v->key, "%s/%s", kIos[b].build, langs[i]);
            snprintf(v->name, sizeof v->name, "%s (%s)", name, kIos[b].label);
            snprintf(v->voice, sizeof v->voice, "%s", name);
            snprintf(v->language, sizeof v->language, "%s", langs[i]);
            v->quality = 1;
            v->female = female_name(name);
        }
        free_dirs(langs, nl);
    }
    // enhanced iOS 5 / 6 / 7 / 9 / 10 voices (iOS 10's are iOS 9's downloads: vxstream.c open_engine)
    for (size_t b = 2; b < sizeof kIos / sizeof kIos[0]; b++) {
        if (!has_engine(voices_root, kIos[b].build) || !downloads_root) continue;
        snprintf(p, sizeof p, "%s/%s", downloads_root, !strcmp(kIos[b].build, "ios10") ? "ios9" : kIos[b].build);
        char **langs;
        size_t nl = list_dirs(p, &langs);
        for (size_t i = 0; i < nl; i++) {
            char name[64], hdr[1300];
            snprintf(hdr, sizeof hdr, "%s/%s/broker.hdr.asset", p, langs[i]);
            if (!broker_info(hdr, name, sizeof name, NULL, 0)) continue;
            CvVoice *v = push(&l);
            snprintf(v->key, sizeof v->key, "%se/%s", kIos[b].build, langs[i]);
            snprintf(v->name, sizeof v->name, "%s (%s, enhanced)", name, kIos[b].label);
            snprintf(v->voice, sizeof v->voice, "%s", name);
            snprintf(v->language, sizeof v->language, "%s", langs[i]);
            v->quality = 2;
            v->female = female_name(name);
            // iOS 5 and 6 enhanced voices can't change pitch: their compact
            // voice speaks pitched text (iOS 7's and 10's engines change it themselves)
            if (strcmp(kIos[b].build, "ios5") && strcmp(kIos[b].build, "ios6")) continue;
            char compact[1300];
            snprintf(compact, sizeof compact, "%s/%s/TTSResources/%s/broker.hdr", voices_root, kIos[b].build, langs[i]);
            if (is_file(compact)) snprintf(v->fallback, sizeof v->fallback, "%s/%s", kIos[b].build, langs[i]);
        }
        free_dirs(langs, nl);
    }
    // Mac OS X voices
    for (size_t m = 0; m < sizeof kMac / sizeof kMac[0] && downloads_root; m++) {
        snprintf(p, sizeof p, "%s/%s/common", voices_root, kMac[m].era);
        if (!is_dir(p)) continue;
        snprintf(p, sizeof p, "%s/%s", downloads_root, kMac[m].era);
        char **dirs;
        size_t nd = list_dirs(p, &dirs);
        for (size_t i = 0; i < nd; i++) {
            size_t len = strlen(dirs[i]);
            int compact = len > 7 && strcmp(dirs[i] + len - 7, "Compact") == 0;
            const char *engine = compact ? kMac[m].compact_engine : kMac[m].premium_engine;
            if (!has_engine(voices_root, engine)) continue;
            char name[64], lc[16], hdr[1300], loc[32];
            snprintf(hdr, sizeof hdr, "%s/%s/broker.hdr", p, dirs[i]);
            if (!is_file(hdr)) continue;
            if (!broker_info(hdr, name, sizeof name, lc, sizeof lc))
                snprintf(name, sizeof name, "%.*s", (int)(compact ? len - 7 : len), dirs[i]);
            snprintf(hdr, sizeof hdr, "%s/%s/locale", p, dirs[i]);
            read_small(hdr, loc, sizeof loc);
            if (!loc[0]) snprintf(loc, sizeof loc, "%s", langcode_locale(lc));
            CvVoice *v = push(&l);
            snprintf(v->key, sizeof v->key, "%s/%s", kMac[m].era, dirs[i]);
            snprintf(v->name, sizeof v->name, "%s (Mac OS X %s, %s)", name, kMac[m].label, compact ? "compact" : "premium");
            snprintf(v->voice, sizeof v->voice, "%s", name);
            snprintf(v->language, sizeof v->language, "%s", loc);
            v->quality = compact ? 1 : 2;
            v->female = female_name(name);
            // Lion and Mountain Lion premium voices ignore pitch; Mavericks
            // premium voices (the iOS 10 engine) change it themselves.
            if (!compact && strcmp(kMac[m].era, "mac109") != 0) {
                char c[1300];
                snprintf(c, sizeof c, "%s/%sCompact/broker.hdr", p, dirs[i]);
                if (is_file(c)) snprintf(v->fallback, sizeof v->fallback, "%s/%sCompact", kMac[m].era, dirs[i]);
            }
        }
        free_dirs(dirs, nd);
    }
    // iOS 7's Siri voices (7.1.2's engine; they change pitch themselves). On
    // 7.0.6's, where only that one was imported, all but the voices 7.1 added
    // in their premium form and the Mandarin pair (siri_needs_712).
    char e712[1100];
    snprintf(e712, sizeof e712, "%s/ios7/voiced", voices_root);
    int ios712 = is_file(e712);
    if (downloads_root && (ios712 || has_engine(voices_root, "ios70"))) {
        snprintf(p, sizeof p, "%s/siri7", downloads_root);
        char **dirs;
        size_t nd = list_dirs(p, &dirs);
        for (size_t i = 0; i < nd; i++) {
            size_t len = strlen(dirs[i]);
            int compact = len > 7 && strcmp(dirs[i] + len - 7, "Compact") == 0;
            char name[64], lc[16], hdr[1300], loc[32];
            snprintf(hdr, sizeof hdr, "%s/%s/broker.hdr", p, dirs[i]);
            if (!is_file(hdr)) continue;
            if (!broker_info(hdr, name, sizeof name, lc, sizeof lc))
                snprintf(name, sizeof name, "%.*s", (int)(compact ? len - 7 : len), dirs[i]);
            snprintf(hdr, sizeof hdr, "%s/%s/locale", p, dirs[i]);
            read_small(hdr, loc, sizeof loc);
            if (!loc[0]) snprintf(loc, sizeof loc, "%s", langcode_locale(lc));
            if (!ios712 && siri_needs_712(dirs[i], loc)) continue;
            CvVoice *v = push(&l);
            snprintf(v->key, sizeof v->key, "siri7/%s", dirs[i]);
            snprintf(v->name, sizeof v->name, "%s (iOS 7 Siri, %s)", name, compact ? "compact" : "enhanced");
            snprintf(v->voice, sizeof v->voice, "%s", name);
            snprintf(v->language, sizeof v->language, "%s", loc);
            v->quality = compact ? 1 : 2;
            v->female = female_name(name);
        }
        free_dirs(dirs, nd);
    }
    // Mac OS X Yosemite, El Capitan and Sierra, and iOS 10's Mac-style voices: iOS 10's engine. A release's own
    // downloads, and its voices whose recordings an earlier release brought (that release's download)
    static const struct { const char *era, *label; } kLater[] = {
        {"mac1010", "Mac OS X Yosemite"}, {"mac1011", "Mac OS X El Capitan"}, {"mac1012", "Mac OS X Sierra"}, {"ios10m", "iOS 10"}};
    for (size_t m = 0; m < sizeof kLater / sizeof kLater[0] && downloads_root && has_engine(voices_root, "ios10"); m++) {
        char *seen = NULL;
        size_t seen_len = 0;
        for (int pass = 0; pass < 2; pass++) {
            char **dirs = NULL;
            size_t nd = 0;
            if (pass == 0) {  // its own downloads
                snprintf(p, sizeof p, "%s/%s", downloads_root, kLater[m].era);
                nd = list_dirs(p, &dirs);
            }
            size_t total = pass == 0 ? nd : sizeof kMacSources / sizeof kMacSources[0];
            for (size_t i = 0; i < total; i++) {
                char folder[96], src[16], dir[1200];
                if (pass == 0) {
                    snprintf(folder, sizeof folder, "%s", dirs[i]);
                    snprintf(src, sizeof src, "%s", kLater[m].era);
                } else {
                    size_t el = strlen(kLater[m].era);
                    if (strncmp(kMacSources[i].key, kLater[m].era, el) || kMacSources[i].key[el] != '/') continue;
                    snprintf(folder, sizeof folder, "%s", kMacSources[i].key + el + 1);
                    snprintf(src, sizeof src, "%s", kMacSources[i].source);
                }
                // where the recording is: bundled, or downloaded
                snprintf(dir, sizeof dir, "%s/%s/%s", voices_root, src, folder);
                char hdr[1300];
                snprintf(hdr, sizeof hdr, "%s/broker.hdr", dir);
                if (!is_file(hdr)) {
                    snprintf(dir, sizeof dir, "%s/%s/%s", downloads_root, src, folder);
                    snprintf(hdr, sizeof hdr, "%s/broker.hdr", dir);
                    if (!is_file(hdr)) continue;
                }
                if (seen && strstr(seen, folder)) {  // (listed already: its own download)
                    char probe[100];
                    snprintf(probe, sizeof probe, "|%s|", folder);
                    if (strstr(seen, probe)) continue;
                }
                seen = realloc(seen, seen_len + strlen(folder) + 3);
                seen_len += (size_t)sprintf(seen + seen_len, "|%s|", folder);
                size_t len = strlen(folder);
                int compact = len > 7 && strcmp(folder + len - 7, "Compact") == 0;
                char name[64], lc[16], loc[32];
                if (!broker_info(hdr, name, sizeof name, lc, sizeof lc))
                    snprintf(name, sizeof name, "%.*s", (int)(compact ? len - 7 : len), folder);
                snprintf(hdr, sizeof hdr, "%s/locale", dir);
                read_small(hdr, loc, sizeof loc);
                if (!loc[0]) snprintf(loc, sizeof loc, "%s", langcode_locale(lc));
                CvVoice *v = push(&l);
                snprintf(v->key, sizeof v->key, "%s/%s", kLater[m].era, folder);
                snprintf(v->name, sizeof v->name, "%s (%s, %s)", name, kLater[m].label, compact ? "compact" : "premium");
                snprintf(v->voice, sizeof v->voice, "%s", name);
                snprintf(v->language, sizeof v->language, "%s", loc);
                v->quality = compact ? 1 : 2;
                v->female = female_name(name);
            }
            if (dirs) free_dirs(dirs, nd);
        }
        free(seen);
    }
    // iOS 8's, 9's and 10's Siri voices, on their own engines: every Siri download whose recordings that release
    // had (vxs_siri_folder: the unchanged ones are earlier releases' downloads; iOS 9 has none of its own)
    for (int rel = 0; rel < 3 && downloads_root; rel++) {
        static const char *const rels[] = {"siri8", "siri9", "siri10"}, *const engs[] = {"ios8", "ios9", "ios10"},
                          *const labels[] = {"iOS 8 Siri", "iOS 9 Siri", "iOS 10 Siri"};
        const char *release = rels[rel], *engine = engs[rel], *label = labels[rel];
        if (!has_engine(voices_root, engine)) continue;
        const char *folders[] = {"siri7", "siri8", "siri10"};
        for (int fi = 0; fi < 3; fi++) {
            snprintf(p, sizeof p, "%s/%s", downloads_root, folders[fi]);
            char **dirs;
            size_t nd = list_dirs(p, &dirs);
            for (size_t i = 0; i < nd; i++) {
                if (strcmp(vxs_siri_folder(release, dirs[i]), folders[fi])) continue;  // not this release's recording
                size_t len = strlen(dirs[i]);
                int compact = len > 7 && strcmp(dirs[i] + len - 7, "Compact") == 0;
                char name[64], lc[16], hdr[1300], loc[32];
                snprintf(hdr, sizeof hdr, "%s/%s/broker.hdr", p, dirs[i]);
                if (!is_file(hdr)) continue;
                if (!broker_info(hdr, name, sizeof name, lc, sizeof lc))
                    snprintf(name, sizeof name, "%.*s", (int)(compact ? len - 7 : len), dirs[i]);
                snprintf(hdr, sizeof hdr, "%s/%s/locale", p, dirs[i]);
                read_small(hdr, loc, sizeof loc);
                if (!loc[0]) snprintf(loc, sizeof loc, "%s", langcode_locale(lc));
                CvVoice *v = push(&l);
                snprintf(v->key, sizeof v->key, "%s/%s", release, dirs[i]);
                snprintf(v->name, sizeof v->name, "%s (%s, %s)", name, label, compact ? "compact" : "enhanced");
                snprintf(v->voice, sizeof v->voice, "%s", name);
                snprintf(v->language, sizeof v->language, "%s", loc);
                v->quality = compact ? 1 : 2;
                v->female = female_name(name);
            }
            free_dirs(dirs, nd);
        }
    }
    drop_hidden(voices_root, &l);
    *out = l.v;
    return l.n;
}

void cv_free_voices(CvVoice *v) { free(v); }

// "pt_BR" / "PT-br" -> "pt-BR"
static void norm_lang(const char *in, char *out, size_t cap) {
    size_t i = 0;
    int region = 0;
    for (; in[i] && i < cap - 1; i++) {
        char c = in[i];
        if (c == '_' || c == '-') { out[i] = '-'; region = 1; continue; }
        out[i] = region ? (char)toupper((unsigned char)c) : (char)tolower((unsigned char)c);
    }
    out[i] = 0;
}

static int rank(const CvVoice *v) {
    // iOS 6 compact first (VoiceOver's own), then enhanced, then the rest
    if (strncmp(v->key, "ios6/", 5) == 0) return 0;
    if (strncmp(v->key, "ios6e/", 6) == 0) return 1;
    if (strncmp(v->key, "ios5", 4) == 0) return 2;
    return 3;
}

const CvVoice *cv_pick_voice(const CvVoice *v, size_t n, const char *language) {
    if (!language || !*language || !n) return n ? &v[0] : NULL;
    char want[24];
    norm_lang(language, want, sizeof want);
    size_t wl = strcspn(want, "-");
    const CvVoice *best = NULL;
    int best_score = 1 << 30;
    for (size_t i = 0; i < n; i++) {
        char have[24];
        norm_lang(v[i].language, have, sizeof have);
        int score;
        if (strcmp(have, want) == 0) score = 0;
        else if (strncmp(have, want, wl) == 0 && (have[wl] == '-' || have[wl] == 0)) score = 10;
        else continue;
        // "en" alone: prefer en-US
        if (!want[wl] && strcmp(have, "en-US") == 0) score -= 5;
        score += rank(&v[i]);
        if (score < best_score) { best_score = score; best = &v[i]; }
    }
    return best;
}

const CvVoice *cv_find_voice(const CvVoice *v, size_t n, const char *name_or_key) {
    if (!name_or_key) return NULL;
    for (size_t i = 0; i < n; i++)
        if (strcmp(v[i].name, name_or_key) == 0 || strcmp(v[i].key, name_or_key) == 0) return &v[i];
    for (size_t i = 0; i < n; i++)
        if (strcasecmp(v[i].voice, name_or_key) == 0) return &v[i];
    return NULL;
}

// The order voices are listed in: by language, voice, release (iOS 3-7, 7.1,
// 10, Siri, Lion, Mountain Lion, Mavericks), then compact, enhanced, premium.
static const CvVoice *g_order_v;

static int release_rank(const char *key) {
    static const char *order[] = {"ios3", "ios4", "ios5", "ios6", "ios70", "ios7", "ios8", "ios9", "ios10", "siri7", "siri8", "siri9", "siri10", "ios10m", "mac107", "mac108", "mac109", "mac1010", "mac1011", "mac1012"};
    size_t bl = strcspn(key, "/");
    if (bl && key[bl - 1] == 'e' && !strncmp(key, "ios", 3)) bl--;  // "ios6e": the iOS 6 release
    for (size_t i = 0; i < sizeof order / sizeof order[0]; i++)
        if (strlen(order[i]) == bl && !strncmp(key, order[i], bl)) return (int)i;
    return 99;
}

static int kind_rank(const CvVoice *v) {
    if (v->quality < 2) return 0;               // compact
    return strncmp(v->key, "mac", 3) && strncmp(v->key, "ios10m/", 7) ? 1 : 2;   // enhanced, premium
}

static int list_cmp(const void *a, const void *b) {
    const CvVoice *x = &g_order_v[*(const size_t *)a], *y = &g_order_v[*(const size_t *)b];
    char lx[24], ly[24];
    norm_lang(x->language, lx, sizeof lx);
    norm_lang(y->language, ly, sizeof ly);
    int c = (!*lx) - (!*ly);  // no language: last
    if (!c) c = strcasecmp(lx, ly);
    if (!c) c = strcasecmp(x->voice, y->voice);
    if (!c) c = release_rank(x->key) - release_rank(y->key);
    if (!c) c = kind_rank(x) - kind_rank(y);
    return c ? c : strcmp(x->key, y->key);
}

void cv_list_order(const CvVoice *v, size_t n, size_t *order) {
    for (size_t i = 0; i < n; i++) order[i] = i;
    g_order_v = v;
    qsort(order, n, sizeof *order, list_cmp);
}

const char *cv_voice_build(const CvVoice *v) {
    static const char *builds[] = {"ios3", "ios4", "ios5", "ios6", "ios7", "ios70", "ios8", "ios9", "ios10"};
    const char *k = v->key;
    if (!strncmp(k, "mac109/", 7)) {
        size_t n = strlen(k);
        return n > 7 && !strcmp(k + n - 7, "Compact") ? "ios7" : "ios10";  // "ios7": 7.1.2's or 7.0.6's engine
    }
    if (!strncmp(k, "mac10", 5)) return "ios6";
    if (!strncmp(k, "siri7/", 6)) return "ios7";  // 7.1.2's engine (7.0.6's runs the iOS 7.0 voices)
    if (!strncmp(k, "siri8/", 6)) return "ios8";
    if (!strncmp(k, "siri9/", 6)) return "ios9";
    if (!strncmp(k, "mac101", 6) || !strncmp(k, "ios10m/", 7)) return "ios10";
    if (!strncmp(k, "siri10/", 7)) return "ios10";
    for (size_t i = 0; i < sizeof builds / sizeof builds[0]; i++) {
        size_t n = strlen(builds[i]);
        if (!strncmp(k, builds[i], n) && (k[n] == '/' || (k[n] == 'e' && k[n + 1] == '/'))) return builds[i];
    }
    return "ios6";
}

const CvVoice *cv_lang_voice(const CvVoice *v, size_t n, const char *data_root, const char *current_key,
                             const char *language) {
    if (!n || !language || !*language) return NULL;
    char path[1100], choices[16384];
    choices[0] = 0;
    if (data_root) {
        snprintf(path, sizeof path, "%s/languages.txt", data_root);
        FILE *f = fopen(path, "rb");
        if (f) {
            size_t got = fread(choices, 1, sizeof choices - 1, f);
            choices[got] = 0;
            fclose(f);
        }
    }
    const char **keys = malloc(n * sizeof *keys), **langs = malloc(n * sizeof *langs);
    if (!keys || !langs) { free(keys); free(langs); return NULL; }
    for (size_t i = 0; i < n; i++) { keys[i] = v[i].key; langs[i] = v[i].language; }
    int i = vx_lang_choose(choices, current_key, language, keys, langs, n);
    free(keys);
    free(langs);
    return i >= 0 ? &v[i] : NULL;
}
