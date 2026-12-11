#include "cv_rules.h"
#include "vxrules.h"

#include <ctype.h>
#include <sys/stat.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef CV_PCRE2_STATIC
// Windows: PCRE2 is compiled in (tools/pcre2_build.py).
#include "pcre2.h"
#else
// The few PCRE2 entry points used, resolved with dlsym (no build dependency).
#include <dlfcn.h>
typedef struct pcre2_code_8 pcre2_code;
typedef struct pcre2_match_data_8 pcre2_match_data;
#define PCRE2_CASELESS 0x00000008u
#define PCRE2_MULTILINE 0x00000400u
#define PCRE2_UCP 0x00020000u
#define PCRE2_UTF 0x00080000u
#define PCRE2_SUBSTITUTE_GLOBAL 0x00000100u
#define PCRE2_SUBSTITUTE_UNSET_EMPTY 0x00000200u  // a group that took no part ((ed)?) is empty, not an error
#define PCRE2_SUBSTITUTE_OVERFLOW_LENGTH 0x00001000u
#define PCRE2_SUBSTITUTE_MATCHED 0x00010000u
#define PCRE2_SUBSTITUTE_REPLACEMENT_ONLY 0x00020000u
#define PCRE2_ERROR_NOMEMORY (-48)
#define PCRE2_ZERO_TERMINATED (~(size_t)0)
#endif

static pcre2_code *(*p_compile)(const uint8_t *, size_t, uint32_t, int *, size_t *, void *);
static int (*p_substitute)(const pcre2_code *, const uint8_t *, size_t, size_t, uint32_t, pcre2_match_data *, void *,
                           const uint8_t *, size_t, uint8_t *, size_t *);
// for cv_rules_apply_mapped (optional: older libraries lack REPLACEMENT_ONLY)
static int (*p_match)(const pcre2_code *, const uint8_t *, size_t, size_t, uint32_t, pcre2_match_data *, void *);
static pcre2_match_data *(*p_md_create)(const pcre2_code *, void *);
static void (*p_md_free)(pcre2_match_data *);
static size_t *(*p_ovector)(pcre2_match_data *);
static void (*p_code_free)(pcre2_code *);
static int pcre_state;  // 0 untried, 1 loaded, -1 unavailable
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static int load_pcre(void) {
    if (pcre_state) return pcre_state > 0;
#ifdef CV_PCRE2_STATIC
    p_compile = (pcre2_code * (*)(const uint8_t *, size_t, uint32_t, int *, size_t *, void *)) pcre2_compile_8;
    p_substitute = (int (*)(const pcre2_code *, const uint8_t *, size_t, size_t, uint32_t, pcre2_match_data *, void *,
                            const uint8_t *, size_t, uint8_t *, size_t *))pcre2_substitute_8;
    p_match = (int (*)(const pcre2_code *, const uint8_t *, size_t, size_t, uint32_t, pcre2_match_data *, void *))pcre2_match_8;
    p_md_create = (pcre2_match_data * (*)(const pcre2_code *, void *)) pcre2_match_data_create_from_pattern_8;
    p_md_free = pcre2_match_data_free_8;
    p_ovector = (size_t * (*)(pcre2_match_data *)) pcre2_get_ovector_pointer_8;
    p_code_free = pcre2_code_free_8;
#else
    void *h = dlopen("libpcre2-8.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!h) h = dlopen("libpcre2-8.so", RTLD_NOW | RTLD_LOCAL);
    if (h) {
        p_compile = (pcre2_code * (*)(const uint8_t *, size_t, uint32_t, int *, size_t *, void *)) dlsym(h, "pcre2_compile_8");
        p_substitute = (int (*)(const pcre2_code *, const uint8_t *, size_t, size_t, uint32_t, pcre2_match_data *, void *,
                                const uint8_t *, size_t, uint8_t *, size_t *))dlsym(h, "pcre2_substitute_8");
        p_match = (int (*)(const pcre2_code *, const uint8_t *, size_t, size_t, uint32_t, pcre2_match_data *, void *))dlsym(
            h, "pcre2_match_8");
        p_md_create = (pcre2_match_data * (*)(const pcre2_code *, void *)) dlsym(h, "pcre2_match_data_create_from_pattern_8");
        p_md_free = (void (*)(pcre2_match_data *))dlsym(h, "pcre2_match_data_free_8");
        p_ovector = (size_t * (*)(pcre2_match_data *)) dlsym(h, "pcre2_get_ovector_pointer_8");
        p_code_free = (void (*)(pcre2_code *))dlsym(h, "pcre2_code_free_8");
    }
#endif
    pcre_state = p_compile && p_substitute ? 1 : -1;
    if (pcre_state < 0) fprintf(stderr, "classicvoices: libpcre2-8 not found; Apple's pronunciation rules are off\n");
    return pcre_state > 0;
}

typedef struct {
    char *pat;
    uint32_t opts;
    pcre2_code *re;  // compiled the first time the rule is needed
    int bad;         // didn't compile
    char *repl;      // PCRE2 replacement: $1 groups, $$ for a literal $
    char *lit;       // the replacement as the file meant it (unescaped), for listing
    char id[24];     // cv_rule_id (with "#2", "#3" for repeats within its file)
    int file;        // which file of the set it came from
    int off;         // turned off by the person (<file>.disabled)
} Rule;

// Thousands of rules for some languages: each is compiled only when the
// pre-check (vxrules.h) says a text might contain a match, so loading and
// speaking stay quick.
struct CvRules {
    Rule *r;
    size_t n;
    VxRuleIndex *index;
    pthread_mutex_t mu;  // compiling
    char fname[4][200];  // each file's name in the person's lists (cv_rules_file_name)
};

static pcre2_code *rule_code(CvRules *rs, size_t i) {
    Rule *r = &rs->r[i];
    if (r->off) return NULL;  // turned off: never run
    pthread_mutex_lock(&rs->mu);
    if (!r->re && !r->bad) {
        int err;
        size_t erroff;
        r->re = p_compile((const uint8_t *)r->pat, strlen(r->pat), r->opts, &err, &erroff, NULL);
        r->bad = !r->re;
    }
    pthread_mutex_unlock(&rs->mu);
    return r->re;
}

// The rules worth running on text: marks[i] set (calloc'd, n bytes).
static uint8_t *candidates(const CvRules *rs, const char *text) {
    uint8_t *m = calloc(rs->n + 1, 1);
    vx_rule_index_mark(rs->index, text, m, rs->n);
    return m;
}

// C-style escapes in the file's replacement strings (\xHH, \n, \t, \e, \\, \").
static char *unescape(const char *s, size_t n) {
    char *o = malloc(n * 4 + 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c != '\\' || i + 1 >= n) { o[k++] = c; continue; }
        char e = s[++i];
        if (e == 'x') {
            unsigned v = 0, d = 0;
            while (d < 2 && i + 1 < n && isxdigit((unsigned char)s[i + 1])) {
                char h = s[++i];
                v = v * 16 + (unsigned)(isdigit((unsigned char)h) ? h - '0' : (tolower((unsigned char)h) - 'a' + 10));
                d++;
            }
            if (d) {
                if (v < 0x80) o[k++] = (char)v;
                else { o[k++] = (char)(0xC0 | v >> 6); o[k++] = (char)(0x80 | (v & 0x3F)); }
            }
        } else if (e == 'n') o[k++] = '\n';
        else if (e == 't') o[k++] = '\t';
        else if (e == 'e') o[k++] = 0x1b;
        else o[k++] = e;
    }
    o[k] = 0;
    return o;
}

// A literal replacement as a PCRE2 template, keeping $1 .. $9.
static char *template(const char *s) {
    size_t n = strlen(s);
    char *o = malloc(n * 2 + 1);
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '$' && !isdigit((unsigned char)s[i + 1])) { o[k++] = '$'; o[k++] = '$'; }
        else o[k++] = s[i];
    }
    o[k] = 0;
    return o;
}

// A rule's id: 16 hex digits of 64-bit FNV-1a over pattern, 0x1F, the replacement as meant (unescaped), 0x1F,
// "i" for a case-insensitive rule or nothing. Stable across releases and file edits that keep the rule; the
// same rule in another file or release has the same id (shared with Eaglion's rule lists).
void cv_rule_id(const char *pattern, const char *replacement, int caseless, char out[17]) {
    uint64_t h = 0xcbf29ce484222325ull;
    const char *parts[3] = {pattern, replacement, caseless ? "i" : ""};
    for (int k = 0; k < 3; k++) {
        if (k) { h ^= 0x1F; h *= 0x100000001b3ull; }
        for (const unsigned char *c = (const unsigned char *)parts[k]; *c; c++) { h ^= *c; h *= 0x100000001b3ull; }
    }
    snprintf(out, 17, "%016llx", (unsigned long long)h);
}

static CvRules *rules_alloc(void) {
    CvRules *rs = calloc(1, sizeof *rs);
    rs->index = vx_rule_index_new();
    pthread_mutex_init(&rs->mu, NULL);
    return rs;
}

// The rules of one file's text, added to rs as file number `file`.
static void parse_into(CvRules *rs, const char *text, int file) {
    size_t first = rs->n;
    const char *p = text;
    while (*p) {
        const char *eol = strpbrk(p, "\r\n");
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char *line = malloc(len + 1);
        memcpy(line, p, len);
        line[len] = 0;
        p += len;
        while (*p == '\r' || *p == '\n') p++;
        char *s = line;
        while (isspace((unsigned char)*s)) s++;
        char *arrow = strstr(s, "-->");
        if (*s != '/' || !arrow) { free(line); continue; }
        char *left_end = arrow;
        while (left_end > s && isspace((unsigned char)left_end[-1])) left_end--;
        char *right = arrow + 3;
        while (isspace((unsigned char)*right)) right++;
        char *rend = right + strlen(right);
        while (rend > right && isspace((unsigned char)rend[-1])) rend--;
        char *hash = strstr(right, "\" #");  // trailing comment
        if (hash && hash < rend) rend = hash + 1;
        char *close = left_end - 1;
        while (close > s && *close != '/') close--;
        if (close <= s || rend - right < 2 || *right != '"' || rend[-1] != '"') { free(line); continue; }
        uint32_t opts = PCRE2_UTF | PCRE2_UCP;
        for (char *f = close + 1; f < left_end; f++) {
            if (*f == 'i') opts |= PCRE2_CASELESS;
            if (*f == 'm') opts |= PCRE2_MULTILINE;
        }
        {
            char *lit = unescape(right + 1, (size_t)(rend - right - 2));
            if (rs->n % 256 == 0) rs->r = realloc(rs->r, (rs->n + 256) * sizeof *rs->r);
            Rule *r = &rs->r[rs->n];
            memset(r, 0, sizeof *r);
            r->pat = malloc((size_t)(close - s));
            memcpy(r->pat, s + 1, (size_t)(close - s - 1));
            r->pat[close - s - 1] = 0;
            r->opts = opts;
            r->repl = template(lit);
            vx_rule_index_add(rs->index, (uint32_t)rs->n, r->pat, (opts & PCRE2_CASELESS) != 0);
            r->lit = lit;
            r->file = file;
            cv_rule_id(r->pat, lit, (opts & PCRE2_CASELESS) != 0, r->id);
            int seen = 1;  // a repeat within the file: "#2", "#3"
            for (size_t j = first; j < rs->n; j++)
                if (!strncmp(rs->r[j].id, r->id, 16)) seen++;
            if (seen > 1) snprintf(r->id + 16, sizeof r->id - 16, "#%d", seen);
            rs->n++;
        }
        free(line);
    }
}

char *cv_rules_apply(const CvRules *rules, const char *text) {
    char *cur = strdup(text);
    if (!rules) return cur;
    CvRules *rs = (CvRules *)rules;
    uint8_t *want = candidates(rs, cur);
    for (size_t i = 0; i < rules->n; i++) {
        if (!want[i] || !rule_code(rs, i)) continue;
        size_t cap = strlen(cur) * 2 + 64;
        uint8_t *out = malloc(cap);
        size_t outlen = cap;
        int rc = p_substitute(rules->r[i].re, (const uint8_t *)cur, PCRE2_ZERO_TERMINATED, 0,
                              PCRE2_SUBSTITUTE_GLOBAL | PCRE2_SUBSTITUTE_UNSET_EMPTY | PCRE2_SUBSTITUTE_OVERFLOW_LENGTH, NULL, NULL,
                              (const uint8_t *)rules->r[i].repl, PCRE2_ZERO_TERMINATED, out, &outlen);
        if (rc == PCRE2_ERROR_NOMEMORY) {  // outlen now holds the size needed
            free(out);
            cap = outlen + 1;
            out = malloc(cap);
            outlen = cap;
            rc = p_substitute(rules->r[i].re, (const uint8_t *)cur, PCRE2_ZERO_TERMINATED, 0, PCRE2_SUBSTITUTE_GLOBAL | PCRE2_SUBSTITUTE_UNSET_EMPTY,
                              NULL, NULL, (const uint8_t *)rules->r[i].repl, PCRE2_ZERO_TERMINATED, out, &outlen);
        }
        if (rc > 0) {  // rc = number of replacements
            free(cur);
            cur = (char *)out;
            vx_rule_index_mark(rs->index, cur, want, rs->n);  // what the new text brings into play
        } else {
            free(out);
        }
    }
    free(want);
    return cur;
}

// Grows a byte buffer with a parallel map.
typedef struct { char *s; int32_t *m; size_t n, cap; } Mapped;

static void mput(Mapped *o, const char *b, size_t n, const int32_t *src, int32_t one) {
    if (o->n + n + 1 > o->cap) {
        o->cap = (o->n + n + 1) * 2;
        o->s = realloc(o->s, o->cap);
        o->m = realloc(o->m, o->cap * sizeof *o->m);
    }
    memcpy(o->s + o->n, b, n);
    for (size_t i = 0; i < n; i++) o->m[o->n + i] = src ? src[i] : one;
    o->n += n;
    o->s[o->n] = 0;
}

char *cv_rules_apply_mapped(const CvRules *rules, const char *text, const int32_t *map_in, int32_t **map_out) {
    size_t n = strlen(text);
    Mapped cur = {0};
    if (map_in) mput(&cur, text, n, map_in, 0);
    else {
        int32_t *ident = malloc((n + 1) * sizeof *ident);
        for (size_t i = 0; i < n; i++) ident[i] = (int32_t)i;
        mput(&cur, text, n, ident, 0);
        free(ident);
    }
    if (!cur.s) mput(&cur, "", 0, NULL, 0);
    if (rules && p_match && p_md_create && p_md_free && p_ovector) {
        CvRules *rs = (CvRules *)rules;
        uint8_t *want = candidates(rs, cur.s);
        for (size_t i = 0; i < rules->n; i++) {
            if (!want[i] || !rule_code(rs, i)) continue;
            pcre2_match_data *md = p_md_create(rules->r[i].re, NULL);
            Mapped out = {0};
            size_t pos = 0, copied = 0;
            int changed = 0;
            while (pos <= cur.n && p_match(rules->r[i].re, (const uint8_t *)cur.s, cur.n, pos, 0, md, NULL) > 0) {
                size_t *ov = p_ovector(md);
                size_t ms = ov[0], me = ov[1];
                uint8_t rep[1024];
                size_t rl = sizeof rep;
                if (p_substitute(rules->r[i].re, (const uint8_t *)cur.s, cur.n, ms,
                                 PCRE2_SUBSTITUTE_MATCHED | PCRE2_SUBSTITUTE_REPLACEMENT_ONLY | PCRE2_SUBSTITUTE_UNSET_EMPTY, md, NULL,
                                 (const uint8_t *)rules->r[i].repl, PCRE2_ZERO_TERMINATED, rep, &rl) < 0) break;
                mput(&out, cur.s + copied, ms - copied, cur.m + copied, 0);
                // the replacement stands for the text it replaced: map it there, its last byte to the replaced
                // text's last, so a word it rewrote keeps its length (SAPI's word events)
                int32_t first = ms < cur.n ? cur.m[ms] : (cur.n ? cur.m[cur.n - 1] : 0);
                int32_t last = me > ms && me - 1 < cur.n ? cur.m[me - 1] : first;
                if (rl > 1) mput(&out, (const char *)rep, rl - 1, NULL, first);
                if (rl > 0) mput(&out, (const char *)rep + rl - 1, 1, NULL, rl > 1 ? last : first);
                copied = me;
                changed = 1;
                if (me > ms) pos = me;
                else {  // an empty match: step over one character
                    if (me >= cur.n) break;
                    pos = me + 1;
                    while (pos < cur.n && ((unsigned char)cur.s[pos] & 0xC0) == 0x80) pos++;
                }
            }
            p_md_free(md);
            if (changed) {
                mput(&out, cur.s + copied, cur.n - copied, cur.m + copied, 0);
                free(cur.s);
                free(cur.m);
                cur = out;
                vx_rule_index_mark(rs->index, cur.s, want, rs->n);
            } else {
                free(out.s);
                free(out.m);
            }
        }
        free(want);
    }
    if (map_out) *map_out = cur.m;
    else free(cur.m);
    return cur.s;
}

// ------------------------------------------------- rule sets made elsewhere

int cv_rules_available(void) {
    pthread_mutex_lock(&g_mu);
    int ok = load_pcre();
    pthread_mutex_unlock(&g_mu);
    return ok;
}

CvRules *cv_rules_new(void) {
    CvRules *rs = calloc(1, sizeof *rs);
    rs->index = vx_rule_index_new();
    pthread_mutex_init(&rs->mu, NULL);
    return rs;
}

void cv_rules_add(CvRules *rs, const char *pattern, int caseless, const char *pcre2_template) {
    if (rs->n % 256 == 0) rs->r = realloc(rs->r, (rs->n + 256) * sizeof *rs->r);
    Rule *r = &rs->r[rs->n];
    memset(r, 0, sizeof *r);
    r->pat = strdup(pattern);
    r->opts = PCRE2_UTF | PCRE2_UCP | (caseless ? PCRE2_CASELESS : 0);
    r->repl = strdup(pcre2_template);
    vx_rule_index_add(rs->index, (uint32_t)rs->n, r->pat, caseless);
    rs->n++;
}

#ifndef PCRE2_ANCHORED
#define PCRE2_ANCHORED 0x80000000u
#endif
#ifndef PCRE2_ENDANCHORED
#define PCRE2_ENDANCHORED 0x20000000u
#endif

int cv_regex_full_match(const char *pattern, int caseless, const char *text) {
    if (!load_pcre() || !p_match || !p_md_create || !p_md_free || !pattern || !text) return 0;
    int err;
    size_t erroff;
    pcre2_code *re = p_compile((const uint8_t *)pattern, strlen(pattern),
                               PCRE2_UTF | PCRE2_UCP | PCRE2_ANCHORED | PCRE2_ENDANCHORED | (caseless ? PCRE2_CASELESS : 0),
                               &err, &erroff, NULL);
    if (!re) return 0;
    pcre2_match_data *md = p_md_create(re, NULL);
    int ok = md && p_match(re, (const uint8_t *)text, strlen(text), 0, 0, md, NULL) >= 0;
    if (md) p_md_free(md);
    if (p_code_free) p_code_free(re);  // (a library without it: a few bytes per call, choices only)
    return ok;
}

int cv_rules_compiles(CvRules *rs, size_t i) { return i < rs->n && rule_code(rs, i) != NULL; }

size_t cv_rules_count(const CvRules *rs) { return rs ? rs->n : 0; }

// ---------------------------------------------------------------- per voice

typedef struct { char path[1200 * 6]; CvRules *rules; } Cached;  // path: the files, "|"-separated
static Cached *g_cache;
static size_t g_ncache;

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 2);
    size_t got = fread(buf, 1, (size_t)n, f);
    buf[got] = '\n';
    buf[got + 1] = 0;
    fclose(f);
    return buf;
}

// The ids a "<name>.disabled" list turns off ("id TAB pattern" a line, '#' comments), appended to *ids
// (NUL-separated); its date and size go into key, so a changed list makes a new set.
static void read_disabled(const char *path, char **ids, size_t *len, char *key, size_t keycap) {
    struct stat st;
    if (stat(path, &st) != 0) return;
    char *t = slurp(path);
    if (!t) return;
    // its date, size and contents (two changes within a second can leave the size alone)
    uint64_t h = 0xcbf29ce484222325ULL;
    for (const char *c = t; *c; c++) h = (h ^ (unsigned char)*c) * 0x100000001b3ULL;
    char stamp[80];
    snprintf(stamp, sizeof stamp, "%lld:%lld:%016llx|", (long long)st.st_mtime, (long long)st.st_size, (unsigned long long)h);
    strncat(key, stamp, keycap - strlen(key) - 1);
    char *save = NULL;
    for (char *line = strtok_r(t, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        while (isspace((unsigned char)*line)) line++;
        if (!*line || *line == '#') continue;
        size_t k = strcspn(line, "\t ");
        *ids = realloc(*ids, *len + k + 1);
        memcpy(*ids + *len, line, k);
        (*ids)[*len + k] = 0;
        *len += k + 1;
    }
    free(t);
}

// The rules of several files, in order, as one set (cached by their paths and the person's lists). names[i]:
// file i's name in those lists ("en-US/user_rules.txt"); rules a list names are kept but turned off: Mine/<name>.disabled
// (everywhere) and Mine/<voice_dir>/<name>.disabled (that voice only), mine = <data>/Dictionaries/Mine (NULL: none).
// NULL when none of the files exists.
static CvRules *load_files(const char *const *paths, const char *const *names, int n, const char *mine,
                           const char *voice_dir) {
    char key[1200 * 6] = "";
    char *ids[4] = {0};
    size_t idlen[4] = {0};
    for (int i = 0; i < n; i++) {
        strncat(key, paths[i], sizeof key - strlen(key) - 2);
        strncat(key, "|", sizeof key - strlen(key) - 1);
        if (mine && names[i] && i < 4) {
            char dp[1500];
            snprintf(dp, sizeof dp, "%s/%s.disabled", mine, names[i]);
            read_disabled(dp, &ids[i], &idlen[i], key, sizeof key);
            if (voice_dir && *voice_dir) {
                snprintf(dp, sizeof dp, "%s/%s/%s.disabled", mine, voice_dir, names[i]);
                read_disabled(dp, &ids[i], &idlen[i], key, sizeof key);
            }
        }
    }
    for (size_t i = 0; i < g_ncache; i++)
        if (!strcmp(g_cache[i].path, key)) {
            for (int k = 0; k < 4; k++) free(ids[k]);
            return g_cache[i].rules;
        }
    CvRules *r = NULL;
    for (int i = 0; i < n; i++) {
        char *t = slurp(paths[i]);
        if (!t) continue;
        if (!r) r = rules_alloc();
        size_t first = r->n;
        if (i < 4 && names[i]) snprintf(r->fname[i], sizeof r->fname[i], "%s", names[i]);
        parse_into(r, t, i);
        free(t);
        for (size_t j = first; i < 4 && j < r->n; j++)
            for (size_t o = 0; o < idlen[i]; o += strlen(ids[i] + o) + 1)
                if (!strcmp(ids[i] + o, r->r[j].id)) { r->r[j].off = 1; break; }
    }
    for (int k = 0; k < 4; k++) free(ids[k]);
    g_cache = realloc(g_cache, (g_ncache + 1) * sizeof *g_cache);
    snprintf(g_cache[g_ncache].path, sizeof g_cache[g_ncache].path, "%s", key);
    g_cache[g_ncache++].rules = r;
    return r;
}

static int exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

// The user_rules file a voice's own release had, written into out; 0 if none.
static int era_file(const char *voices_root, const char *downloads_root, const char *voice_key, const char *language,
                    char *out, size_t cap) {
    if (!voice_key || !*voice_key || !strncmp(voice_key, "mt", 2)) return 0;
    const char *slash = strchr(voice_key, '/');
    if (!slash) return 0;
    int bl = (int)(slash - voice_key);
    if (!strncmp(voice_key, "mac", 3)) {
        // a Mac OS X voice's own rules, in its folder (downloaded, or bundled)
        if (downloads_root) {
            snprintf(out, cap, "%s/%s/user_rules.dat", downloads_root, voice_key);
            if (exists(out)) return 1;
        }
        snprintf(out, cap, "%s/%s/user_rules.dat", voices_root, voice_key);
        return exists(out);
    }
    if (!language || !*language) return 0;
    if (!strncmp(voice_key, "siri8/", 6) || !strncmp(voice_key, "siri9/", 6) || !strncmp(voice_key, "siri10/", 7)) {  // their release's rules
        snprintf(out, cap, "%s/%s/TTSResources/%s/user_rules.txt", voices_root,
                 voice_key[4] == '8' ? "ios8" : voice_key[4] == '9' ? "ios9" : "ios10", language);
        return exists(out);
    }
    if (!strncmp(voice_key, "siri7/", 6)) {  // iOS 7's Siri voices: iOS 7.0's rules for the language
        snprintf(out, cap, "%s/ios70/TTSResources/%s/user_rules.txt", voices_root, language);
        return exists(out);
    }
    if (voice_key[bl - 1] == 'e') bl--;  // an enhanced voice: its firmware's rules
    snprintf(out, cap, "%s/%.*s/TTSResources/%s/user_rules.txt", voices_root, bl, voice_key, language);
    return exists(out);
}

// The name a rule file goes by in the person's lists (Mine/<name>.disabled): "<language>/user_rules.txt" for an
// iOS release's (the same list for every release), "<era>_<voice>/user_rules.dat" for a Mac OS X voice's.
void cv_rules_file_name(const char *voice_key, const char *language, char *out, size_t cap) {
    if (voice_key && !strncmp(voice_key, "mac", 3)) {
        snprintf(out, cap, "%s/user_rules.dat", voice_key);
        char *slash = strchr(out, '/');
        if (slash && strchr(slash + 1, '/')) *slash = '_';
    } else {
        snprintf(out, cap, "%s/user_rules.txt", language ? language : "");
    }
}

const CvRules *cv_rules_for_voice_pack(const char *voices_root, const char *downloads_root, const char *voice_key,
                                       const char *language, int own, const char *pack_dir) {
    char era[1200], user[1300], over[1300], n_era[200], n_user[200], n_over[200];
    const char *paths[3], *names[3];
    int n = 0;
    if (own && era_file(voices_root, downloads_root, voice_key, language, era, sizeof era)) {
        cv_rules_file_name(voice_key, language, n_era, sizeof n_era);
        names[n] = n_era;
        paths[n++] = era;
    }
    if (pack_dir && *pack_dir && strncmp(voice_key ? voice_key : "", "mt", 2)) {
        // The engine runs the rule set loaded last first: iOS 12 loaded the
        // overrides last, so they come before the user rules (checked: the
        // same audio as with both loaded into the engine).
        const char *base = strrchr(pack_dir, '/');
        base = base ? base + 1 : pack_dir;
        snprintf(user, sizeof user, "%s/vocalizer-user-rules.txt", pack_dir);
        snprintf(over, sizeof over, "%s/vocalizer-override-rules.txt", pack_dir);
        snprintf(n_over, sizeof n_over, "pack-%s/vocalizer-override-rules.txt", base);
        snprintf(n_user, sizeof n_user, "pack-%s/vocalizer-user-rules.txt", base);
        names[n] = n_over;
        paths[n++] = over;
        names[n] = n_user;
        paths[n++] = user;
    }
    if (!n) return NULL;
    // the person's lists: <data>/Dictionaries/Mine, the data folder being the one that holds Voices
    char mine[1200], vdir[200];
    snprintf(mine, sizeof mine, "%s", voices_root ? voices_root : "");
    char *last = strrchr(mine, '/');
    if (last) snprintf(last, sizeof mine - (size_t)(last - mine), "/Dictionaries/Mine");
    snprintf(vdir, sizeof vdir, "%s", voice_key ? voice_key : "");
    for (char *c = vdir; *c; c++) if (*c == '/') *c = '_';
    pthread_mutex_lock(&g_mu);
    const CvRules *out = load_pcre() ? load_files(paths, names, n, last ? mine : NULL, vdir) : NULL;
    pthread_mutex_unlock(&g_mu);
    return out;
}

// The rules a voice's set holds, in order, for an editor: each with its file's list name, id, pattern, the
// replacement as meant, whether it's case-insensitive, and whether it's turned off. Returns the count.
size_t cv_rules_list(const CvRules *rs, void (*each)(void *ctx, const char *file, const char *id, const char *pattern,
                                                     const char *replacement, int caseless, int off),
                     void *ctx) {
    if (!rs) return 0;
    for (size_t i = 0; i < rs->n; i++) {
        const Rule *r = &rs->r[i];
        if (each) each(ctx, r->file >= 0 && r->file < 4 ? rs->fname[r->file] : "", r->id, r->pat, r->lit ? r->lit : "",
                       (r->opts & PCRE2_CASELESS) != 0, r->off);
    }
    return rs->n;
}

const CvRules *cv_rules_for_voice(const char *voices_root, const char *downloads_root, const char *voice_key,
                                  const char *language) {
    return cv_rules_for_voice_pack(voices_root, downloads_root, voice_key, language, 1, NULL);
}

const char *cv_rules_pack_dir(const char *data_root, const char *voice_key, const char *language, char *out,
                              size_t cap) {
    if (!data_root || !voice_key || !strncmp(voice_key, "mt", 2) || !language || !*language) return NULL;
    snprintf(out, cap, "%s/Pronunciation/%s", data_root, language);
    char probe[1300];
    snprintf(probe, sizeof probe, "%s/vocalizer-user-rules.txt", out);
    return exists(probe) ? out : NULL;
}
