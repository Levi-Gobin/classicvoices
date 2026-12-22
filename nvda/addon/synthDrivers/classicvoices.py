# Classic Voices synth driver for NVDA: the iOS 3-6 Vocalizer voices and the
# Mac OS X Lion / Mountain Lion / Mavericks voices, on Apple's original
# engines run in the cvengine emulator DLL.
import math
import re
import threading

import addonHandler
import config
import nvwave
from logHandler import log
from speech.commands import (BreakCommand, CharacterModeCommand, IndexCommand, LangChangeCommand,
                             PhonemeCommand, PitchCommand, RateCommand, VolumeCommand)
from autoSettingsUtils.driverSetting import BooleanDriverSetting, NumericDriverSetting
from synthDriverHandler import SynthDriver, VoiceInfo, synthDoneSpeaking, synthIndexReached

from ._classicvoices import dicts as cv_dicts
from ._classicvoices import engine as cv_engine
from ._classicvoices import languages as cv_languages
from ._classicvoices import lib as cv_lib
from ._classicvoices import paths as cv_paths
from ._classicvoices import pronunciation as cv_pron
from ._classicvoices import voices as cv_voices

try:
    addonHandler.initTranslation()
except Exception:
    pass

OUT_RATE = 22050

# NVDA's 0-100 sliders mapped exponentially onto the engine's percent ranges,
# with the slider midpoint on a sensible default.
RATE_MIN, RATE_MAX = 50, 400      # percent of normal speaking rate
PITCH_MIN, PITCH_MAX = 50, 200    # percent of normal F0


ESC_SPELL, ESC_NORMAL = "\x1b\\tn=spell\\", "\x1b\\tn=normal\\"
# How long pauses and spelling take is the engine stream's (core/vxstream.c
# timing_commands): the same on every platform.

# Order in the voice list: the release, then the kind of voice.
_RELEASE_ORDER = ("ios3", "ios4", "ios5", "ios6", "ios70", "ios7", "ios8", "ios9", "ios10", "siri7", "siri8", "siri9", "siri10", "ios10m", "mac107", "mac108", "mac109", "mac1010", "mac1011", "mac1012")
_KIND_ORDER = ("compact", "enhanced", "premium")


def _join(pieces):
    """The sequence's pieces as one text: a space between them, but none while
    spelling (CharacterModeCommand), where a space is a character too: Arabic
    voices said "مسافة" (space) after each letter (issue 6)."""
    out, spelling = "", False
    for piece in pieces:
        if piece == ESC_NORMAL:
            spelling = False
        elif out and not spelling:
            out += " "
        out += piece
        if piece == ESC_SPELL:
            spelling = True
    return out.strip()


def _only_commands(text):
    return not re.sub(r"\x1b\\[^\\]*\\", "", text).strip()


def _exp_map(setting, lo, hi):
    return int(round(lo * (hi / lo) ** (setting / 100.0)))


def _exp_unmap(value, lo, hi):
    value = max(lo, min(hi, value))
    return int(round(100.0 * math.log(value / lo) / math.log(hi / lo)))


def _release_and_kind(key):
    """("ios6", "enhanced") for "ios6e/en-US"; the kind is compact, enhanced or premium."""
    build, _, folder = key.partition("/")
    if build.startswith("ios") and build.endswith("e"):
        return build[:-1], "enhanced"
    if build.startswith(("mac", "siri")) and not folder.endswith("Compact"):
        return build, "premium" if build.startswith("mac") else "enhanced"
    return build, "compact"


class SynthDriver(SynthDriver):
    name = "classicvoices"
    # Translators: description of the Classic Voices synthesizer.
    description = _("Classic Voices (iOS and Mac OS X Vocalizer)")

    supportedSettings = (
        SynthDriver.VoiceSetting(),
        SynthDriver.RateSetting(),
        SynthDriver.PitchSetting(),
        SynthDriver.VolumeSetting(),
        # Access keys: NVDA's Speech panel uses a, b, c, d, h, i, l, n, o, p, r, s, t, v and z; these use the rest
        # (Parenthesis pauses and Sentence pause have no free letter, so they have none).
        # Translators: a setting: the regular expressions iOS ran over text before the engine saw it.
        BooleanDriverSetting("pronunciationRules", _("Apple's pronunciation r&ules"), defaultVal=True),
        # Translators: a setting: Apple's later pronunciation dictionary and rules, added to each voice's own.
        BooleanDriverSetting("newerPronunciation", _("N&ewer pronunciation rules"), defaultVal=False),
        # Translators: a setting: roll off the highest frequencies as iPhone and Mac playback does.
        BooleanDriverSetting("appleTone", _("iPhone and &Mac tone"), defaultVal=True),
        # Translators: a setting: pauses (such as before a character's description) don't get shorter at higher rates.
        BooleanDriverSetting("steadyPauses", _("&Fixed pause length"), defaultVal=True),
        # Translators: a setting: the voice pauses before, between and after spelled letters, as it originally did.
        BooleanDriverSetting("spellingPauses", _("Spellin&g pauses"), defaultVal=False),
        # Translators: a setting: capital letters are spelled like small ones, without "capital" before them.
        BooleanDriverSetting("spellLowercase", _("Lo&wercase spelling"), defaultVal=False),
        # Translators: a setting: the voice pauses before an opening parenthesis or bracket after a word, as after a comma.
        BooleanDriverSetting("parenPauses", _("Parenthesis pauses"), defaultVal=True),
        # Translators: a setting: the length of the pause after each sentence, 0 to 9 (1 is the voices' own).
        NumericDriverSetting("sentencePause", _("Sentence pause"), defaultVal=1, minVal=0, maxVal=9, minStep=1,
                             normalStep=1, largeStep=1),
        # Translators: a setting: a period ends the sentence even when the next word starts with a lowercase letter.
        BooleanDriverSetting("periodEndsSentence", _("Sentence brea&ks at periods"), defaultVal=False),
        # Translators: a setting: pronunciation fixes written by Classic Voices users, fetched from the internet.
        BooleanDriverSetting("communityDictionaries", _("Communit&y dictionaries"), defaultVal=False),
    )
    # LangChangeCommand: NVDA sends it when "Automatic language switching" is on
    supportedCommands = {IndexCommand, BreakCommand, PitchCommand, RateCommand, VolumeCommand,
                         CharacterModeCommand, PhonemeCommand, LangChangeCommand}
    supportedNotifications = {synthIndexReached, synthDoneSpeaking}

    @classmethod
    def check(cls):
        try:
            cv_lib.load()
        except OSError:
            return False
        return bool(cv_voices.scan(cv_paths.voices_root(), cv_paths.downloads_root()))

    def __init__(self):
        super().__init__()
        cv_paths.ensure_dirs()
        self._player = self._make_player()
        self._voices = {}
        for v in cv_voices.scan(cv_paths.voices_root(), cv_paths.downloads_root()):
            self._voices[v.key] = v
        if not self._voices:
            raise RuntimeError("no Classic Voices data installed")
        self._rate = 50
        self._pitch = 50
        self._volume = 80
        self._rules = True
        self._newer = False
        self._tone = True
        self._steady = True
        self._spellPauses = False
        self._spellLower = False
        self._parenPauses = True
        self._sentencePause = 1
        self._periodEnds = False
        self._dicts = False  # community dictionaries: opt in
        self._voice = next(iter(self._voices))
        self._lang_cache = {}
        # looked up once: each lookup reads the registry and lists folders,
        # too slow for every utterance
        self._data_root = cv_paths.data_root()
        self._voices_root, self._downloads_root = cv_paths.voices_root(), cv_paths.downloads_root()
        self._speaker = cv_engine.Speaker(
            self._voices_root, self._downloads_root,
            on_index=self._on_index, on_done=self._on_done,
            feed=self._feed, idle=self._idle,
            native_root=cv_paths.native_root(), on_notice=self._on_notice,
            cache_root=cv_paths.cache_root())
        self._speaker.set_apple_tone(self._tone)
        self._speaker.set_steady_pauses(self._steady)
        self._speaker.set_spelling_pauses(self._spellPauses)
        self._speaker.set_spell_lowercase(self._spellLower)
        self._speaker.set_paren_pauses(self._parenPauses)
        self._speaker.set_sentence_pause(self._sentencePause)
        self._speaker.set_period_ends_sentence(self._periodEnds)
        self._speaker.set_safe_voice(self._safe_voice(self._voice))
        self._speaker.preload(self._voice, self._pack(self._voice))

    _SAFE_ORDER = ("ios6", "ios7", "ios5", "ios70", "ios4", "ios3", "ios10")

    def _safe_voice(self, key):
        """A built-in compact voice (part of the firmware, nothing downloaded)
        to speak when `key` won't open, nor its compact version, nor the last
        voice that worked: one of its language, else English, else any."""
        v = self._voices.get(key)
        builtin = [k for k in self._voices if k.split("/")[0] in self._SAFE_ORDER]
        builtin.sort(key=lambda k: self._SAFE_ORDER.index(k.split("/")[0]))
        def norm(lang, base=False):
            lang = (lang or "").replace("_", "-").lower()
            return lang.split("-")[0] if base else lang
        for want in ((v.language if v else None), "en-US"):
            for base in (False, True):  # the same language and region first
                for k in builtin:
                    if want and norm(self._voices[k].language, base) == norm(want, base):
                        return k
        return builtin[0] if builtin else None

    def _pack(self, key):
        """The newer pronunciation pack for a voice, when that setting is on."""
        v = self._voices.get(key)
        if not self._newer or not v or key.startswith("mt"):
            return None
        return cv_pron.pack_dir(self._data_root, v.language)

    _downloading = False

    def _get_packs(self):
        """Fetch the packs from Apple in the background, the first time."""
        cls = type(self)
        if cls._downloading or cv_pron.have_packs(cv_paths.data_root()):
            return
        cls._downloading = True

        def run():
            import ui
            try:
                cv_pron.download_all(cv_paths.data_root(), lambda message, fraction: None)
                # Translators: announced when the newer pronunciation rules have been downloaded.
                ui.message(_("Classic Voices: newer pronunciation rules downloaded."))
            except Exception as e:
                log.error("Classic Voices: downloading pronunciation rules failed", exc_info=True)
                # Translators: announced when downloading the newer pronunciation rules failed; %s is why.
                ui.message(_("Classic Voices could not download the newer pronunciation rules: %s") % e)
            finally:
                cls._downloading = False
        threading.Thread(target=run, name="ClassicVoicesRules", daemon=True).start()

    def _make_player(self):
        device = None
        for section, key in (("audio", "outputDevice"), ("speech", "outputDevice")):
            try:
                device = config.conf[section][key]
                break
            except KeyError:
                continue
        try:
            return nvwave.WavePlayer(channels=1, samplesPerSec=OUT_RATE,
                                     bitsPerSample=16, outputDevice=device)
        except TypeError:
            return nvwave.WavePlayer(channels=1, samplesPerSec=OUT_RATE, bitsPerSample=16)

    def terminate(self):
        try:
            self.cancel()
            self._speaker.close()
        finally:
            self._player.close()
            super().terminate()

    # ---- worker callbacks (worker thread)
    def _feed(self, data, onDone=None):
        self._player.feed(data, onDone=onDone)

    def _idle(self):
        self._player.idle()

    def _on_index(self, index):
        synthIndexReached.notify(synth=self, index=index)

    def _on_done(self):
        synthDoneSpeaking.notify(synth=self)

    def _on_notice(self, message):
        # A voice that won't open is an error (NVDA plays its error sound
        # when "Play a sound for logged errors" is on), once per voice; what
        # spoke for it is in the message.
        if "could not be loaded" in message:
            log.error("Classic Voices: %s" % message)
        else:
            log.info("Classic Voices: %s" % message)

    # ---- speaking
    @staticmethod
    def _changed(item, slider, value, lo, hi):
        """A prosody command's new engine value: an offset moves the slider,
        a multiplier scales what is heard (half the rate, twice the pitch);
        neither is back to the setting. value(slider) -> engine value."""
        offset = getattr(item, "offset", 0) or 0
        multiplier = getattr(item, "multiplier", 1)
        if multiplier is None:
            multiplier = 1
        v = value(max(0, min(100, slider + offset)))
        if multiplier != 1:
            v = v * multiplier
        return int(round(max(lo, min(hi, v))))

    def _phoneme(self, voice, ipa, joined):
        """ESC\\toi=lhp\\ ... for a PhonemeCommand's IPA, or None when this
        voice can't say it (the iOS 4 engine reads L&H+ out as text, and iOS 3
        says nothing for a consonant on its own; joined to a word it's fine)."""
        if not voice or not ipa:
            return None
        return cv_lib.phoneme_text(self._voices_root, self._downloads_root, voice.key, voice.language,
                                   ipa, joined)

    @staticmethod
    def _carry(state, kind, item, command, text):
        text.append(command)
        if getattr(item, "isDefault", False):  # back to the setting: nothing to carry on
            state.pop(kind, None)
        else:
            state[kind] = command

    def _lang_voice(self, language):
        """The voice key for text in `language` (None: the voice in use)."""
        if not language:
            return self._voice
        cache = self._lang_cache
        # picks stay until the voice, or the choices (saved here or by the app), change
        stamp = (self._voice, cv_languages.generation, cv_languages.stamp(self._data_root))
        if cache.get("for") != stamp:
            cache.clear()
            cache["for"] = stamp
            cache["choices"] = cv_languages.text(self._data_root)
            cache["voices"] = [(k, v.language) for k, v in self._voices.items()]
        if language not in cache:
            cache[language] = cv_languages.pick(cache["choices"], self._voice, language, cache["voices"]) or self._voice
        return cache[language]

    def speak(self, speechSequence):
        text = []
        indexes = []
        key = self._voice
        voice = self._voices.get(key)
        lib = cv_lib.load()
        # What the commands set lasts to the end of the sequence. An index is
        # a bookmark in the text: the sequence is one utterance, phrased whole,
        # unless the language changes to another voice's: then each voice
        # speaks its part, in turn.
        state = {}  # "pitch" / "rate" / "vol" / "tn" -> its ESC command
        prev = None
        pack = self._pack(key)
        parts = []  # (voice key, text, indexes, pack) of the voices before this one
        for item in speechSequence:
            if isinstance(item, LangChangeCommand):
                want = self._lang_voice(item.lang)
                if want != key and want in self._voices:
                    parts.append((key, _join(text), indexes, pack))
                    key, voice, pack = want, self._voices[want], self._pack(want)
                    text, indexes = list(state.values()), []  # what the commands set goes on
                prev = item
                continue
            if isinstance(item, str):
                if voice and "tn" not in state:
                    # the dictionaries (the person's own entries always, the community's when turned on; none while
                    # the dictionary dialog is open), then Apple's rules (spelled text is read as it is)
                    if self._dicts:
                        cv_dicts.refresh(self._data_root, voice.key, voice.language)
                    item = cv_lib.speech_text(self._voices_root, self._downloads_root, voice.key, voice.language,
                                              item, own=self._rules, pack=pack,
                                              dicts=None if cv_dicts.EDITING else cv_dicts.folder(self._data_root),
                                              community=self._dicts)
                text.append(item)
            elif isinstance(item, IndexCommand):
                text.append("\x1b\\mrk=%d\\" % item.index)
                indexes.append(item.index)
            elif isinstance(item, BreakCommand):
                ms = max(1, min(5000, item.time))
                text.append("\x1b\\pause=%d\\" % ms)
            elif isinstance(item, PitchCommand):
                pct = self._changed(item, self._pitch, lambda v: _exp_map(v, PITCH_MIN, PITCH_MAX),
                                    PITCH_MIN, PITCH_MAX)
                self._carry(state, "pitch", item, "\x1b\\pitch=%d\\" % lib.vxs_engine_pitch(pct), text)
            elif isinstance(item, RateCommand):
                pct = self._changed(item, self._rate, lambda v: _exp_map(v, RATE_MIN, RATE_MAX),
                                    RATE_MIN, RATE_MAX)
                self._carry(state, "rate", item, "\x1b\\rate=%d\\" % pct, text)
            elif isinstance(item, VolumeCommand):
                vol = self._changed(item, self._volume, lambda v: v, 0, 100)
                self._carry(state, "vol", item, "\x1b\\vol=%d\\" % vol, text)
            elif isinstance(item, CharacterModeCommand):
                if item.state:
                    state["tn"] = ESC_SPELL
                    text.append(ESC_SPELL)
                elif state.pop("tn", None):
                    text.append(ESC_NORMAL)
            elif isinstance(item, PhonemeCommand):
                # Sounds right after a word (nothing between them) are part of
                # it. MathCAT spells a letter and then gives a suffix ("x",
                # "-th"): a letter alone is said as its name anyway, so it's
                # said plainly and the suffix joins it ("exth", not "ex th").
                joined = isinstance(prev, str) and prev[-1:].strip() != ""
                letter = None
                if (not joined and isinstance(prev, CharacterModeCommand) and not prev.state
                        and len(text) >= 3 and text[-1] == ESC_NORMAL and text[-3] == ESC_SPELL
                        and len(text[-2].strip()) == 1 and text[-2].strip().lower() not in "ai"):
                    letter = text[-2].strip()
                lhp = self._phoneme(voice, item.ipa, joined or letter is not None)
                if lhp and letter is not None:
                    del text[-3:]
                    text.append(letter + lhp)
                elif lhp and joined and text:
                    text[-1] += lhp
                else:
                    text.append(lhp or item.text or "")
            prev = item
        parts.append((key, _join(text), indexes, pack))
        for i, (k, t, idx, pk) in enumerate(parts):
            if i < len(parts) - 1 and not idx and _only_commands(t):
                continue  # nothing to say before the language changed
            self._speaker.speak(cv_engine.Utterance(
                k, None if _only_commands(t) else t, idx,
                rate=_exp_map(self._rate, RATE_MIN, RATE_MAX),
                pitch=_exp_map(self._pitch, PITCH_MIN, PITCH_MAX),
                volume=self._volume, pack=pk, last=i == len(parts) - 1))

    def try_out(self, text, entries="", engine_text=None):
        """For the dictionary dialog: says text in the current voice with only entries (.dic lines) applied, or
        engine_text as it is (a phoneme on its own)."""
        voice = self._voices.get(self._voice)
        if not voice:
            return
        self.cancel()
        pack = self._pack(self._voice)
        t = engine_text if engine_text is not None else cv_lib.speech_text(
            self._voices_root, self._downloads_root, voice.key, voice.language, text, own=self._rules, pack=pack,
            entries=entries or "")
        self._speaker.speak(cv_engine.Utterance(
            self._voice, t, [], rate=_exp_map(self._rate, RATE_MIN, RATE_MAX),
            pitch=_exp_map(self._pitch, PITCH_MIN, PITCH_MAX), volume=self._volume, pack=pack, last=True))

    def voice_info(self):
        """(voice key, language, voices root, downloads root, data root) of the voice in use, for the dialog."""
        voice = self._voices.get(self._voice)
        return (voice.key if voice else None, voice.language if voice else None, self._voices_root,
                self._downloads_root, self._data_root)

    def cancel(self):
        self._speaker.cancel()
        self._player.stop()

    def pause(self, switch):
        self._player.pause(switch)

    # ---- settings
    def _get_rate(self):
        return self._rate

    def _set_rate(self, value):
        self._rate = max(0, min(100, value))

    def _get_pitch(self):
        return self._pitch

    def _set_pitch(self, value):
        self._pitch = max(0, min(100, value))

    def _get_volume(self):
        return self._volume

    def _set_volume(self, value):
        self._volume = max(0, min(100, value))

    def _get_pronunciationRules(self):
        return self._rules

    def _set_pronunciationRules(self, value):
        self._rules = bool(value)

    def _get_appleTone(self):
        return self._tone

    def _set_appleTone(self, value):
        # Windows keeps the top of the band that iOS and macOS playback rolls
        # off (core/vxstream.c, vxs_set_apple_tone): on, it sounds as there.
        self._tone = bool(value)
        self._speaker.set_apple_tone(self._tone)

    def _get_steadyPauses(self):
        return self._steady

    def _set_steadyPauses(self, value):
        # the voices shorten a pause the faster they speak (core/vxstream.c,
        # timing_commands): on, a pause lasts as long as NVDA or MathCAT asks
        self._steady = bool(value)
        self._speaker.set_steady_pauses(self._steady)

    def _get_communityDictionaries(self):
        return self._dicts

    def _set_communityDictionaries(self, value):
        self._dicts = bool(value)

    def _get_parenPauses(self):
        return self._parenPauses

    def _set_parenPauses(self, value):
        self._parenPauses = bool(value)
        self._speaker.set_paren_pauses(self._parenPauses)

    def _get_sentencePause(self):
        return self._sentencePause

    def _set_sentencePause(self, value):
        self._sentencePause = max(0, min(9, int(value)))
        self._speaker.set_sentence_pause(self._sentencePause)

    def _get_periodEndsSentence(self):
        return self._periodEnds

    def _set_periodEndsSentence(self, value):
        self._periodEnds = bool(value)
        self._speaker.set_period_ends_sentence(self._periodEnds)

    def _get_spellingPauses(self):
        return self._spellPauses

    def _set_spellingPauses(self, value):
        self._spellPauses = bool(value)
        self._speaker.set_spelling_pauses(self._spellPauses)

    def _get_spellLowercase(self):
        return self._spellLower

    def _set_spellLowercase(self, value):
        # capitals spelled without "capital" (NVDA's own capital pitch or beep still marks them, as set)
        self._spellLower = bool(value)
        self._speaker.set_spell_lowercase(self._spellLower)

    def _get_newerPronunciation(self):
        return self._newer

    def _set_newerPronunciation(self, value):
        self._newer = bool(value)
        if self._newer:
            self._get_packs()

    def _get_voice(self):
        return self._voice

    def _set_voice(self, value):
        if value not in self._voices:
            # Some add-ons (voice slots, profiles) hand back a voice's name, or the key in another case. A value
            # NVDA can't set makes it fall back to the first voice and save that over the person's choice.
            wanted = str(value or "").strip().casefold()
            match = next((k for k, v in self._voices.items()
                          if k.casefold() == wanted or v.name.casefold() == wanted), None)
            if match is None:
                log.warning("Classic Voices: no voice %r among %d (the voice falls back to the default)"
                            % (value, len(self._voices)))
                raise ValueError("no such voice: %s" % value)
            value = match
        self._voice = value
        self._speaker.set_safe_voice(self._safe_voice(value))
        self._speaker.preload(value, self._pack(value))

    def _getAvailableVoices(self):
        """By language code (ar_SA, cs_CZ ... zh_TW), then voice, then release, then compact, enhanced, premium."""
        def order(item):
            key, v = item
            lang = (v.language or "").replace("-", "_")
            release, kind = _release_and_kind(key)
            return (lang.casefold() if lang else "\uffff", v.name.split(" (")[0].casefold(),  # no language: last
                    _RELEASE_ORDER.index(release) if release in _RELEASE_ORDER else len(_RELEASE_ORDER),
                    _KIND_ORDER.index(kind), key)

        out = {}
        for key, v in sorted(self._voices.items(), key=order):
            lang = v.language.replace("-", "_") if v.language else None
            out[key] = VoiceInfo(key, v.name, lang)
        return out
