// Streaming front end for audio-unit use: a worker thread runs the engine and
// pushes float samples into a lock-free ring buffer that a real-time render
// callback drains with vxs_read().
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct VxStream VxStream;

// root holds one directory per firmware build, e.g. ios6/ and ios3/, each with
// `voiced` and TTSResources/<lang>/... Voices are addressed as "<build>/<lang>".
VxStream *vxs_create(const char *root);

// The Siri voices of iOS 8, 9 and 10 ("siri8/Nicky", "siri10/GordonCompact") run on their own release's engine;
// a voice whose recordings that release didn't change is the earlier release's download. The Downloads folder
// release ("siri7", "siri8" or "siri10") holding `folder` for `release`.
const char *vxs_siri_folder(const char *release, const char *folder);

// Mac OS X 10.10-10.12 ("mac1010", "mac1011", "mac1012") and iOS 10's Mac-style voices ("ios10m"): a voice
// whose recording an earlier release brought is that release's download. The release ("mac109", ...) whose
// download holds key's recording, or NULL when it's the key's own (core/mac_sources.h, tools/mac_eras.py).
const char *vxs_mac_source(const char *key);
void vxs_destroy(VxStream *s);

// Where downloaded enhanced voices live: <path>/<build>/<lang>/broker.hdr.asset,
// addressed with keys like "ios6e/en-US".
void vxs_set_asset_root(VxStream *s, const char *path);

// A folder of the process's own where what's learnt about each voice is kept between sessions (how it spells
// characters among words), or NULL for none. The folder must exist; it may be shared by several processes.
void vxs_set_cache_dir(VxStream *s, const char *path);

// Begin speaking (cancels anything in progress). rate/pitch are percentages
// of normal (100); volume is 0-100, or -1 for the voice default (80).
// trailing_pause_ms of silence is appended after the speech (SSML <break> at
// the end of a request). Leading/trailing engine silence is trimmed; a
// negative trailing_pause_ms says another voice's part follows at once (text in
// another language), so all but ~5 ms of it.
void vxs_start(VxStream *s, const char *voice_key, const char *utf8_text, int rate, int pitch, int volume,
               int trailing_pause_ms);
// As vxs_start, with a second voice (normally the compact version of an
// enhanced or premium voice) that speaks every part of the text whose pitch
// isn't normal, the way VoiceOver on iOS 5 and 6 did. It is loaded on first
// use and kept warm afterwards. NULL or a MacinTalk voice_key: no fallback.
void vxs_start_with_fallback(VxStream *s, const char *voice_key, const char *fallback_key, const char *utf8_text,
                             int rate, int pitch, int volume, int trailing_pause_ms);
void vxs_cancel(VxStream *s);

// A voice that won't open (too big for a 32-bit program's memory, files
// missing or damaged) doesn't leave the program silent: its compact version
// speaks for it, else the last voice that opened (in any stream), else this
// safe voice (a built-in compact the program knows it has; NULL: none). The
// failed voice is tried again after 5 minutes.
void vxs_set_safe_voice(VxStream *s, const char *voice_key);
// What went wrong with a voice and what spoke instead, for the program's log:
// one message per call into out (NUL-terminated, cut to cap), oldest first;
// returns its length, 0 when there's none. Each failed voice is reported
// once. Any thread.
size_t vxs_take_notice(VxStream *s, char *out, size_t cap);

// Real-time safe. Copies up to `frames` samples into `out`. *done is set to 1
// once the current utterance has been fully produced and drained.
size_t vxs_read(VxStream *s, float *out, size_t frames, int *done);

// For a reader that found nothing to read: returns as soon as there are
// samples, the utterance has ended (or was cancelled), or after timeout_us;
// waking right away instead of after a sleep. Not for a real-time thread.
void vxs_wait(VxStream *s, int timeout_us);

// Where each word of the current utterance starts, in the order spoken:
// frame counts output frames from the utterance's first one (what vxs_read
// returns), text_pos/text_len are bytes of the UTF-8 text given to vxs_start.
// Vocalizer voices only; read them as the audio arrives (a word's position is
// known before its audio is). Each vxs_start begins a new list.
typedef struct {
    uint32_t frame;
    int32_t text_pos, text_len;
} VxsWord;
size_t vxs_read_words(VxStream *s, VxsWord *out, size_t max);

// Bookmarks: ESC\mrk=N\ in the text (N 0-4294967295) is reached at `frame`,
// counted as for words, without breaking the sentence it is in. Every one is
// reported, in the order written, once the audio before it is known: where
// the engine itself loses one, it is placed with the next word. They come
// before the audio they belong to, as words do; read them as the audio
// arrives. MacinTalk voices: the text is split at each one (MacinTalk can't
// report a place inside an utterance). Each vxs_start begins a new list.
typedef struct {
    uint32_t frame;
    uint32_t id;
} VxsMark;
size_t vxs_read_marks(VxStream *s, VxsMark *out, size_t max);

// Engine pitch value (1-100, 50 = normal) for a pitch in percent of normal;
// also the value for an inline ESC\\pitch=N\\ command.
int vxs_engine_pitch(int percent);

// Apple's later pronunciation pack for the next utterances' voice (and its
// compact fallback): the folder holding vocalizer-user-dict.dat for the
// voice's language, which goes into the engine as iOS 12 loaded it. (The
// pack's rule files are the caller's to apply to the text, with the voice's
// own rules.) NULL or "": none. Takes
// effect from the next vxs_start or vxs_preload; an engine opened with a
// different pack starts again. Vocalizer voices only.
void vxs_set_rules_pack(VxStream *s, const char *dir);

// Warm up a language's engine on the worker thread so the first utterance is fast.
void vxs_preload(VxStream *s, const char *voice_key);
// MacinTalk: reset the speech channel after an utterance with embedded
// commands ([[inpt PHON]] ...), so they don't carry into the next. On by default;
// applies from the next utterance.
void vxs_set_mt_reset(VxStream *s, int on);
// MacinTalk: Leopard reads 24-hour times as 12-hour ones (13:45 is "one
// forty-five PM"); respell them the way Snow Leopard reads them. On by default.
void vxs_set_mt_24_hour(VxStream *s, int on);
// MacinTalk: map the rate (percent of normal, 10-400) to the words per minute
// today's Alex speaks at that rate, instead of a percent of each voice's own
// default rate (50-400%). Off by default.
void vxs_set_mt_modern_rate(VxStream *s, int on);

// Roll off the top of the band (above about 8.5 kHz) as iOS and macOS playback
// does, from the next utterance on. Off by default: the Apple apps leave it to
// the system. Windows, Linux and Android turn it on (the "Tone as on iPhone
// and Mac" setting), where the system keeps that band and the voices sound
// brighter.
void vxs_set_apple_tone(VxStream *s, int on);

// Pauses the screen reader or app asks for (ESC\pause=N\, SSML <break>) last
// that long at any rate; off, they shorten as the speaking rate goes up, as
// the voices themselves do. On by default. From the next utterance on.
void vxs_set_steady_pauses(VxStream *s, int on);

// Spelling (ESC\tn=spell\) pauses before, between and after the letters, as
// the voices themselves do; off by default, it doesn't (except iOS 3 and 4,
// which always do). From the next utterance on.
void vxs_set_spelling_pauses(VxStream *s, int on);
// Spelled letters said without "capital" before them: they're lowercased first (off by default).
void vxs_set_spell_lowercase(VxStream *s, int on);

// An opening parenthesis or bracket after a word pauses as a comma does: the voices themselves pause there after
// most words but not after some ("for (uint i)"). On by default. Vocalizer voices; from the next utterance on.
void vxs_set_paren_pauses(VxStream *s, int on);
// The pause after each sentence: 0 (about 60 ms) to 9 (about 1.8 s), about 200 ms a step; 1 is the voices' own
// (the engine's wait factor). Vocalizer voices, every iOS and Mac release; MacinTalk has none. From the next
// utterance on.
void vxs_set_sentence_pause(VxStream *s, int level);
// A period followed by a lowercase word ends the sentence, as before a capital, unless the voice takes the word
// before it for an abbreviation ("e.g.", "Dr."; each voice knows its own language's). Off by default: the voices
// go on after the period then. Vocalizer voices; from the next utterance on.
void vxs_set_period_ends_sentence(VxStream *s, int on);

// How the voice says a word, as X-SAMPA (malloc'd), or NULL (MacinTalk, or a sound it can't tell): the dictionary
// editors' Convert to Phonemes. No stress marks (the engine doesn't report stress). Uses the stream's engine: call
// it on a stream that isn't speaking.
char *vxs_text_xsampa(VxStream *s, const char *voice_key, const char *language, const char *text);

// Timing of the most recent utterance (milliseconds), for diagnostics.
double vxs_last_first_audio_ms(VxStream *s);
double vxs_last_synth_ms(VxStream *s);
double vxs_last_audio_ms(VxStream *s);
const char *vxs_last_error(VxStream *s);

// Synchronous one-shot timing run on the calling thread (fresh engine).
// Latency through the stream as the audio unit uses it, for each voice key:
// time from vxs_start to the first audible sample for VoiceOver-like phrases
// (median of several), and from interrupting a long utterance to the next
// one's first sound. Prints LAT lines to stdout.
void vxs_latency_bench(const char *root, const char *asset_root, const char *const *voice_keys, int nkeys);
int vxs_benchmark(const char *root, const char *asset_root, const char *voice_key, const char *text,
                  int rate, double *open_ms, double *first_ms, double *total_ms, double *audio_ms);

#ifdef __cplusplus
}
#endif
