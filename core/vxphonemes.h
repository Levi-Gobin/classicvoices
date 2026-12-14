// IPA (SSML <phoneme>, NVDA's PhonemeCommand, AVSpeechSynthesizer's IPA
// notation) -> what a voice reads as phonemes: L&H+ between ESC\toi=lhp\ and
// ESC\toi=orth\ for the Vocalizer engines, MacinTalk's own phonemes between
// [[inpt PHON]] and [[inpt TEXT]] for MacinTalk.
//
// L&H+ is a SAMPA-like alphabet whose symbols differ from language to
// language, so the conversion is checked against the voice itself: every
// voice's data holds the table of L&H+ symbols its engine accepts, and only
// those are ever sent. An IPA sound the voice's language doesn't have becomes
// the nearest one it does (an English voice says the French nasal vowel of
// "vin" as "E"); one with nothing near fails the conversion, and the caller
// says the text instead. Where the user imported iOS 10, Apple's own IPA maps
// for its languages (<voices root>/ios10/phonemeMaps/phonemeMap-<locale>.json)
// are tried first for tones and as a fallback.
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Engine text that says `ipa` (UTF-8) in the voice `voice_key` ("ios6/en-US",
// "ios5e/en-GB", "mac108/Samantha", "mt105/Alex"), malloc'd; NULL when the
// voice can't say it, and the caller should say the text instead: iOS 3 and 4
// say nothing for a consonant on its own (joined to a word before it, with
// nothing between, it is fine; `joined` says so). iOS 4 gets the older
// ESC/+ ... ESC/+ switch, since it reads ESC\toi=lhp\ input out as text. voices_root and asset_root are vxs_create's and
// vxs_set_asset_root's; language ("en-US", may be NULL) picks Apple's map. A tone alone (˥˥, Insert Phoneme's
// list) is said on ma, and only by a voice that has a tone of just that pitch.
//
// Tone letters after a syllable (ma˨˩˦, X-SAMPA ma_214) give its vowel the voice's tone of that pitch, or its
// nearest; voices without tones leave them out.
char *vx_phoneme_text(const char *voices_root, const char *asset_root, const char *voice_key, const char *language,
                      const char *ipa, int joined);

// Whether the IPA has a vowel or a syllabic consonant, or is a tone alone (said on ma).
int vx_ipa_has_vowel(const char *ipa);

// The voice's own sounds (its symbols, space-separated, as vxs_text_xsampa gets them) as X-SAMPA, malloc'd; NULL
// when one can't be told. Stress isn't known (the engine doesn't report it); English aspiration isn't written.
char *vx_lhp_to_xsampa(const char *symbols, const char *language);
// A phoneme spell as Apple's rules write it (L&H+ symbols run together, ' and , for stress, . between syllables,
// _ or # between words: "'fa&I.nl%)_'k^t") as X-SAMPA with its stress, syllables and word gaps
// ("'fa&I.nl%)_'k^t" -> "\"faI.nl= \"kVt"); the longest known symbol is taken at each point. malloc'd; NULL if something
// in it isn't a symbol the voices know.
char *vx_lhp_span_to_xsampa(const char *span, const char *language);

// The voice's tones' names as its data gives them ("55", "214"; Thai's "1" to "5"), into names (max of them);
// their number, 0 for a voice without tones.
int vx_voice_tones(const char *voices_root, const char *asset_root, const char *voice_key, char names[][4], int max);
// The voice's symbol `sym` with the tone `name` written in as the voice writes it (a55&I, Thai's i:&a1), into out;
// 0 if the voice doesn't take it.
int vx_tone_symbol(const char *voices_root, const char *asset_root, const char *voice_key, const char *sym,
                   const char *name, char out[16]);

// X-SAMPA -> IPA (UTF-8, malloc'd); NULL, with the offending byte's offset in
// *bad (may be NULL), when something in it isn't X-SAMPA. A tone is X-SAMPA's
// tone letters (_T _H _M _L _B, _R, _F) or Chao's numbers after _ (_214).
char *vx_xsampa_to_ipa(const char *xsampa, size_t len, size_t *bad);

#ifdef __cplusplus
}
#endif
