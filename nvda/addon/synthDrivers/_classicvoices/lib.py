# ctypes binding for cvengine32/64.dll and cvengine_arm64ec.dll (the Vocalizer engine emulator).
import ctypes
import os
import platform
import struct

_lib = None


class Mark(ctypes.Structure):
    # VxsMark: a bookmark (ESC\mrk=N\) and the output frame it is reached at
    _fields_ = [("frame", ctypes.c_uint32), ("id", ctypes.c_uint32)]


def load():
    global _lib
    if _lib is not None:
        return _lib
    bits = 64 if struct.calcsize("P") == 8 else 32
    here = os.path.dirname(__file__)
    lib = None
    if bits == 64 and platform.machine().lower() in ("arm64", "aarch64"):
        # Windows on Arm: x64 NVDA runs ARM64EC code natively (2.4 times the
        # emulated x64 engine's speed), and its fast code is ARM64EC too
        try:
            lib = ctypes.CDLL(os.path.join(here, "cvengine_arm64ec.dll"))
        except OSError:
            pass
    if lib is None:
        lib = ctypes.CDLL(os.path.join(here, "cvengine%d.dll" % bits))
    c = ctypes
    lib.cv_abi_version.restype = c.c_int
    lib.vxs_create.restype = c.c_void_p
    lib.vxs_create.argtypes = [c.c_char_p]
    lib.vxs_destroy.restype = None
    lib.vxs_destroy.argtypes = [c.c_void_p]
    lib.vxs_set_asset_root.restype = None
    lib.vxs_set_asset_root.argtypes = [c.c_void_p, c.c_char_p]
    lib.vxs_set_cache_dir.restype = None
    lib.vxs_set_cache_dir.argtypes = [c.c_void_p, c.c_char_p]
    lib.vxs_start.restype = None
    lib.vxs_start.argtypes = [c.c_void_p, c.c_char_p, c.c_char_p,
                              c.c_int, c.c_int, c.c_int, c.c_int]
    lib.vxs_cancel.restype = None
    lib.vxs_cancel.argtypes = [c.c_void_p]
    lib.vxs_preload.restype = None
    lib.vxs_preload.argtypes = [c.c_void_p, c.c_char_p]
    lib.vxs_set_rules_pack.restype = None
    lib.vxs_set_rules_pack.argtypes = [c.c_void_p, c.c_char_p]
    lib.vxs_set_apple_tone.restype = None
    lib.vxs_set_apple_tone.argtypes = [c.c_void_p, c.c_int]
    lib.vxs_set_steady_pauses.restype = None
    lib.vxs_set_steady_pauses.argtypes = [c.c_void_p, c.c_int]
    lib.vxs_set_spelling_pauses.restype = None
    lib.vxs_set_spelling_pauses.argtypes = [c.c_void_p, c.c_int]
    lib.vxs_set_spell_lowercase.restype = None
    lib.vxs_set_spell_lowercase.argtypes = [c.c_void_p, c.c_int]
    for name in ("vxs_set_paren_pauses", "vxs_set_sentence_pause", "vxs_set_period_ends_sentence"):
        getattr(lib, name).restype = None
        getattr(lib, name).argtypes = [c.c_void_p, c.c_int]
    lib.vxs_text_xsampa.restype = c.c_void_p
    lib.vxs_text_xsampa.argtypes = [c.c_void_p, c.c_char_p, c.c_char_p, c.c_char_p]
    lib.vxs_engine_pitch.restype = c.c_int
    lib.vxs_engine_pitch.argtypes = [c.c_int]
    lib.vxs_last_error.restype = c.c_char_p
    lib.vxs_last_error.argtypes = [c.c_void_p]
    lib.vxs_take_notice.restype = c.c_size_t
    lib.vxs_take_notice.argtypes = [c.c_void_p, c.c_char_p, c.c_size_t]
    lib.vxs_set_safe_voice.restype = None
    lib.vxs_set_safe_voice.argtypes = [c.c_void_p, c.c_char_p]
    lib.vxs_last_first_audio_ms.restype = c.c_double
    lib.vxs_last_first_audio_ms.argtypes = [c.c_void_p]
    lib.vx_phoneme_text.restype = c.c_void_p
    lib.vx_phoneme_text.argtypes = [c.c_char_p, c.c_char_p, c.c_char_p, c.c_char_p, c.c_char_p, c.c_int]
    lib.vxs_read_marks.restype = c.c_size_t
    lib.vxs_read_marks.argtypes = [c.c_void_p, c.POINTER(Mark), c.c_size_t]
    lib.vxs_wait.restype = None
    lib.vxs_wait.argtypes = [c.c_void_p, c.c_int]
    lib.cv_read_s16.restype = c.c_size_t
    lib.cv_read_s16.argtypes = [c.c_void_p, c.POINTER(c.c_int16), c.c_size_t,
                                c.POINTER(c.c_int)]
    # Recompiled (fast) engine DLLs, built from the user's firmware by
    # nvda/build_native.py; without them the interpreter is used.
    lib.cv_set_native_dir.restype = None
    lib.cv_set_native_dir.argtypes = [c.c_char_p]
    lib.cv_native_status.restype = c.c_longlong
    lib.cv_native_status.argtypes = [c.c_char_p]
    lib.cv_rules_text.restype = c.c_void_p
    lib.cv_rules_text.argtypes = [c.c_char_p, c.c_char_p, c.c_char_p, c.c_char_p, c.c_int, c.c_char_p, c.c_char_p]
    lib.cv_speech_text.restype = c.c_void_p
    lib.cv_speech_text.argtypes = [c.c_char_p, c.c_char_p, c.c_char_p, c.c_char_p, c.c_int, c.c_char_p, c.c_char_p,
                                   c.c_int, c.c_char_p, c.c_char_p]
    lib.vx_xsampa_to_ipa.restype = c.c_void_p
    lib.vx_xsampa_to_ipa.argtypes = [c.c_char_p, c.c_size_t, c.POINTER(c.c_size_t)]
    lib.vx_ipa_has_vowel.restype = c.c_int
    lib.vx_ipa_has_vowel.argtypes = [c.c_char_p]
    lib.cv_free.restype = None
    lib.cv_free.argtypes = [c.c_void_p]
    lib.vx_lang_pick.restype = c.c_int
    lib.vx_lang_pick.argtypes = [c.c_char_p, c.c_char_p, c.POINTER(c.c_char_p), c.POINTER(c.c_char_p), c.c_size_t]
    lib.vx_lang_choose.restype = c.c_int
    lib.vx_lang_choose.argtypes = [c.c_char_p, c.c_char_p, c.c_char_p, c.POINTER(c.c_char_p),
                                   c.POINTER(c.c_char_p), c.c_size_t]
    lib.vx_lhp_span_to_xsampa.restype = c.c_void_p
    lib.vx_lhp_span_to_xsampa.argtypes = [c.c_char_p, c.c_char_p]
    lib.cv_rules_listing.restype = c.c_void_p
    lib.cv_rules_listing.argtypes = [c.c_char_p, c.c_char_p, c.c_char_p, c.c_char_p, c.c_int, c.c_char_p]
    if lib.cv_abi_version() != 12:
        raise OSError("cvengine ABI mismatch")
    _lib = lib
    return lib


def phoneme_text(voices_root, downloads_root, voice_key, language, ipa, joined):
    """Engine text that says the IPA in this voice (core/vxphonemes.c), or
    None when it can't."""
    lib = load()
    p = lib.vx_phoneme_text(voices_root.encode("utf-8"), downloads_root.encode("utf-8"), voice_key.encode("utf-8"),
                            (language or "").encode("utf-8"), ipa.encode("utf-8"), 1 if joined else 0)
    if not p:
        return None
    try:
        return ctypes.string_at(p).decode("utf-8", "replace")
    finally:
        lib.cv_free(p)


_converter = None  # a stream of its own for Convert to Phonemes (the speaking one is busy)


def text_xsampa(voices_root, downloads_root, voice_key, language, word):
    """How the voice says a word, as X-SAMPA (no stress marks), or None."""
    global _converter
    lib = load()
    if _converter is None:
        _converter = lib.vxs_create(voices_root.encode("utf-8"))
        if _converter:
            lib.vxs_set_asset_root(_converter, downloads_root.encode("utf-8"))
    if not _converter:
        return None
    p = lib.vxs_text_xsampa(_converter, voice_key.encode("utf-8"), (language or "").encode("utf-8"), word.encode("utf-8"))
    if not p:
        return None
    try:
        return ctypes.string_at(p).decode("utf-8", "replace")
    finally:
        lib.cv_free(p)


def xsampa_to_ipa(xsampa):
    """IPA for X-SAMPA (core/vxphonemes.c), or None when it isn't X-SAMPA."""
    lib = load()
    b = xsampa.encode("utf-8")
    bad = ctypes.c_size_t(0)
    p = lib.vx_xsampa_to_ipa(b, len(b), ctypes.byref(bad))
    if not p:
        return None
    try:
        return ctypes.string_at(p).decode("utf-8", "replace")
    finally:
        lib.cv_free(p)


def ipa_has_vowel(ipa):
    return bool(load().vx_ipa_has_vowel(ipa.encode("utf-8")))


def lang_pick(current_key, language, voices, choices=None):
    """The key of the voice for text in `language` (core/vxlang.c): the
    nearest release to the voice in use, unless choices (languages.txt's
    text) name another. voices: [(key, language)]. None when no voice
    speaks it."""
    lib = load()
    n = len(voices)
    keys = (ctypes.c_char_p * n)(*[k.encode("utf-8") for k, _ in voices])
    langs = (ctypes.c_char_p * n)(*[(l or "").encode("utf-8") for _, l in voices])
    i = lib.vx_lang_choose((choices or "").encode("utf-8"), current_key.encode("utf-8") if current_key else None,
                           language.encode("utf-8"), keys, langs, n)
    return voices[i][0] if i >= 0 else None


def rules_text(voices_root, downloads_root, voice_key, language, text, own=True, pack=None):
    """text with Apple's pronunciation rules for the voice applied: the ones
    its own release had (own), then a newer pronunciation pack's (pack: its
    folder, or None)."""
    lib = load()
    if not text or (not own and not pack):
        return text
    p = lib.cv_rules_text(voices_root.encode("utf-8"), downloads_root.encode("utf-8"), voice_key.encode("utf-8"),
                          (language or "").encode("utf-8"), 1 if own else 0,
                          pack.encode("utf-8") if pack else None, text.encode("utf-8"))
    if not p:
        return text
    try:
        return ctypes.string_at(p).decode("utf-8", "replace")
    finally:
        lib.cv_free(p)


class Rule:
    """One pronunciation rule, for the rules editor: file is its file's name in the off lists
    (rules_set_off), id its id there, replacement the text as meant (phonemes between ESC marks as Apple wrote
    them), off whether the person turned it off (everywhere or for this voice)."""
    __slots__ = ("file", "id", "caseless", "off", "pattern", "replacement")

    def __init__(self, file, rule_id, caseless, off, pattern, replacement):
        self.file, self.id, self.caseless, self.off = file, rule_id, caseless, off
        self.pattern, self.replacement = pattern, replacement

    def __repr__(self):
        return "Rule(%r, %r, %r%s)" % (self.file, self.pattern, self.replacement, ", off" if self.off else "")


def _unescape(s):
    out, i = [], 0
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s):
            out.append({"t": "\t", "n": "\n", "r": "\r"}.get(s[i + 1], s[i + 1]))
            i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def rules(voices_root, downloads_root, voice_key, language, own=True, pack=None):
    """Every pronunciation rule the voice uses, in order: its own release's (own) and a newer pack's (pack: its
    folder, or None), as Rule objects. [] when it has none."""
    lib = load()
    p = lib.cv_rules_listing(voices_root.encode("utf-8"), downloads_root.encode("utf-8"), voice_key.encode("utf-8"),
                             (language or "").encode("utf-8"), 1 if own else 0, pack.encode("utf-8") if pack else None)
    if not p:
        return []
    try:
        text = ctypes.string_at(p).decode("utf-8", "replace")
    finally:
        lib.cv_free(p)
    out = []
    for line in text.split("\n"):
        f = line.split("\t")
        if len(f) == 6:
            out.append(Rule(_unescape(f[0]), f[1], f[2] == "1", f[3] == "1", _unescape(f[4]), _unescape(f[5])))
    return out


_ESC = "\x1b"


def rule_shown(replacement, language):
    """A rule's replacement as the dictionaries write it, for showing: Apple's phoneme spells (between ESC/+
    marks, or after ESC\\toi=lhp\\) as ~~X-SAMPA~~ in the voice's language, with stress, syllables and word
    gaps, the escapes left out. A spell that can't be read stays as Apple wrote it."""
    lib = load()
    t = replacement.replace(_ESC + "\\toi=lhp\\", _ESC + "/+").replace(_ESC + "\\toi=orth\\", _ESC + "/+")
    out = []
    while True:
        i = t.find(_ESC + "/+")
        if i < 0:
            break
        out.append(t[:i])
        rest = t[i + 3:]
        j = rest.find(_ESC + "/+")
        span = rest if j < 0 else rest[:j]
        p = lib.vx_lhp_span_to_xsampa(span.encode("utf-8"), (language or "en-US").encode("utf-8"))
        if p:
            try:
                out.append("~~%s~~" % ctypes.string_at(p).decode("utf-8", "replace"))
            finally:
                lib.cv_free(p)
        else:
            out.append(span)
        t = "" if j < 0 else rest[j + 3:]
    return ("".join(out) + t).replace(_ESC, "")


def _disabled_path(voices_root, file, voice_key=None):
    # <data>/Dictionaries/Mine/<file>.disabled, or Mine/<voice key, / as _>/<file>.disabled for one voice
    mine = os.path.join(os.path.dirname(os.path.normpath(voices_root)), "Dictionaries", "Mine")
    if voice_key:
        mine = os.path.join(mine, voice_key.replace("/", "_"))
    return os.path.join(mine, *(file + ".disabled").split("/"))


def rules_disabled(voices_root, file, voice_key=None):
    """{id: pattern} of the rules of a file turned off everywhere (voice_key None) or for one voice."""
    out = {}
    try:
        with open(_disabled_path(voices_root, file, voice_key), encoding="utf-8") as f:
            for line in f:
                line = line.rstrip("\r\n")
                if not line.strip() or line.lstrip().startswith("#"):
                    continue
                rule_id, _, pattern = line.partition("\t")
                out[rule_id.strip()] = pattern
    except OSError:
        pass
    return out


def rules_set_off(voices_root, rule, off, voice_key=None):
    """Turns a Rule off (or on again), everywhere (voice_key None) or for one voice: its line in the list every
    platform reads. Speech picks the change up on the next utterance."""
    path = _disabled_path(voices_root, rule.file, voice_key)
    ids = rules_disabled(voices_root, rule.file, voice_key)
    if off:
        ids[rule.id] = rule.pattern.replace("\n", " ").replace("\r", " ")
    else:
        ids.pop(rule.id, None)
    if not ids:
        try:
            os.remove(path)
        except OSError:
            pass
        return
    os.makedirs(os.path.dirname(path), exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write("# Pronunciation rules turned off: id TAB pattern\n")
        for k in sorted(ids):
            f.write("%s\t%s\n" % (k, ids[k]))
    os.replace(tmp, path)


def speech_text(voices_root, downloads_root, voice_key, language, text, own=True, pack=None, dicts=None,
                community=False, entries=None):
    """rules_text with the dictionaries in the folder dicts (or None) applied
    first: the person's own entries, and the fetched ones when community is
    set; or, with entries (text in the .dic format), just those (trying one
    out). Their phonetic spans in this voice's phonemes."""
    lib = load()
    if not text:
        return text
    p = lib.cv_speech_text(voices_root.encode("utf-8"), downloads_root.encode("utf-8"), voice_key.encode("utf-8"),
                           (language or "").encode("utf-8"), 1 if own else 0,
                           pack.encode("utf-8") if pack else None, dicts.encode("utf-8") if dicts else None,
                           1 if community else 0, entries.encode("utf-8") if entries is not None else None,
                           text.encode("utf-8"))
    if not p:
        return text
    try:
        return ctypes.string_at(p).decode("utf-8", "replace")
    finally:
        lib.cv_free(p)
