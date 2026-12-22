"""What differs between Windows and Linux: where the data lives, where
settings go, how a voice is heard, how the system's own speech (SAPI,
Speech Dispatcher) learns about the voices, and how fast code is built."""
import ctypes
import json
import os
import platform
import shutil
import subprocess
import sys
import threading
import time

IS_WIN = sys.platform == "win32"
HERE = os.path.dirname(os.path.abspath(__file__))
FROZEN = getattr(sys, "frozen", False)


def bundle_dir():
    """The app's own files: next to the frozen exe, or the repository."""
    if FROZEN:
        return getattr(sys, "_MEIPASS", os.path.dirname(sys.executable))
    return os.path.dirname(os.path.dirname(HERE))


# ---------------------------------------------------------------- updating itself

def update_asset():
    """The release file that updates this copy, or None when it can't update
    itself (run from the repository): Windows' setup program, or the Linux
    tarball for this processor."""
    if IS_WIN:
        return "ClassicVoicesSetup.exe" if FROZEN else None
    return "classicvoices-linux-%s.tar.gz" % platform.machine() if linux_prefix() else None


def linux_prefix():
    """Where install.sh put this copy (~/.local): HERE is <prefix>/lib/classicvoices/classicvoices."""
    lib = os.path.dirname(os.path.dirname(HERE))
    return os.path.dirname(lib) if os.path.basename(lib) == "lib" else None


def install_update(path):
    """Hand a downloaded update to its installer. Windows: start the setup
    program and return it (a Popen): Windows asks for permission, then the
    setup closes this app and opens the new one; if permission isn't given it
    ends and this app stays. Linux: unpack the tarball and run its install.sh
    into this copy's prefix, then start the new app in place of this one."""
    if IS_WIN:
        # /CVUPDATE=1: the setup opens the app again when it's done
        return subprocess.Popen([path, "/SILENT", "/SUPPRESSMSGBOXES", "/CVUPDATE=1"])
    import tarfile
    import tempfile
    tmp = tempfile.mkdtemp(prefix="classicvoices-update-")
    with tarfile.open(path) as t:
        t.extractall(tmp, filter="data") if hasattr(tarfile, "data_filter") else t.extractall(tmp)
    prefix = linux_prefix()
    subprocess.run(["sh", os.path.join(tmp, "classicvoices", "install.sh")], check=True,
                   env=dict(os.environ, PREFIX=prefix), stdout=subprocess.DEVNULL)
    shutil.rmtree(tmp, ignore_errors=True)
    app = os.path.join(prefix, "bin", "classicvoices")
    os.execv("/bin/sh", ["sh", app])


def install_dir():
    """Where the installer put the app (and, on Windows, the SAPI DLLs)."""
    return os.path.dirname(sys.executable) if FROZEN else os.path.join(bundle_dir(), "build", "sapi")


def _lib_paths():
    root = bundle_dir()
    # frozen app (lib/), repository, Linux install (beside this package in lib/classicvoices)
    for cand in (os.path.join(root, "lib"), os.path.join(root, "nvda", "addon", "synthDrivers"),
                 os.path.dirname(HERE)):
        if os.path.isdir(os.path.join(cand, "_classicvoices")):
            return os.path.realpath(cand)
    raise SystemExit("Classic Voices: the _classicvoices library is missing")


sys.path.insert(0, _lib_paths())
from _classicvoices import fastcode as cv_fastcode  # noqa: E402
from _classicvoices import voices as cv_voices  # noqa: E402

# ---------------------------------------------------------------- data folder

if IS_WIN:
    import winreg

    def data_root():
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Classic Voices", 0,
                                winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as k:
                d = winreg.QueryValueEx(k, "DataDir")[0]
                if d:
                    return d
        except OSError:
            pass
        return os.path.join(os.environ.get("ProgramData", r"C:\ProgramData"), "Classic Voices")
else:
    def data_root():
        d = os.environ.get("CLASSICVOICES_DATA")
        if d:
            return d
        base = os.environ.get("XDG_DATA_HOME") or os.path.join(os.path.expanduser("~"), ".local", "share")
        return os.path.join(base, "classicvoices")


def voices_root():
    return os.path.join(data_root(), "Voices")


def downloads_root():
    return os.path.join(data_root(), "Downloads")


def linux_abi():
    m = platform.machine().lower()
    return {"x86_64": "x86_64", "amd64": "x86_64", "aarch64": "arm64-v8a", "arm64": "arm64-v8a",
            "armv7l": "armeabi-v7a", "i686": "x86", "i386": "x86"}.get(m, m)


def native_dir():
    return os.path.join(data_root(), "Native") if IS_WIN else os.path.join(data_root(), "Native", linux_abi())


def has_fast_code(build):
    """This version's fast code or an older one's (which still runs)."""
    return cv_fastcode.has_fast_code(native_dir(), build)


def fast_code_current(build):
    return cv_fastcode.up_to_date(native_dir(), build, _recompiler_candidates())


def remove_old_fast_code():
    """Fast code a build replaced while a program (a screen reader) had it loaded."""
    cv_fastcode.remove_old(native_dir())


def nvda_data_root():
    """The NVDA add-on's own data folder (installed NVDA), if it has voices."""
    if not IS_WIN:
        return None
    d = os.path.join(os.environ.get("APPDATA", ""), "nvda", "classicvoices")
    return d if os.path.isdir(os.path.join(d, "Voices")) else None


def open_folder(path):
    os.makedirs(path, exist_ok=True)
    if IS_WIN:
        os.startfile(path)
    else:
        subprocess.Popen(["xdg-open", path], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

# ---------------------------------------------------------------- settings

# The settings the engines read, named as they read them, and the app's own:
# FastCodeAuto is turned off when a fast-code build fails or is stopped, so it
# then starts only from the Fast code page. NewerPronunciation adds
# Apple's later pronunciation packs (<data>/Pronunciation/<language>).
# AppleTone rolls off the top of the band as iPhone and Mac playback does
# (vxs_set_apple_tone); Windows and Linux keep it, which sounds brighter.
# SteadyPauses keeps a pause as long as asked at any rate (vxs_set_steady_pauses);
# SpellingPauses lets spelling pause around the letters (vxs_set_spelling_pauses).
# SpellLowercase spells capitals without "capital" before them (vxs_set_spell_lowercase).
# ParenPauses pauses before a parenthesis after a word (vxs_set_paren_pauses); SentencePause is the pause after
# each sentence, 0-9 (vxs_set_sentence_pause, the only number here); PeriodEndsSentence ends a sentence at a period
# before a lowercase word (vxs_set_period_ends_sentence).
# CommunityDictionaries applies the community pronunciation dictionaries in
# <data>/Dictionaries (opt in; the app fetches them, cv_dict.h reads them).
# PublishDictionaries publishes the person's dictionary changes once a day
# while the app runs (opt in, as on the Mac; Publish now always works).
SETTINGS = {"PronunciationRules": True, "PitchFallback": True, "NewerPronunciation": False, "FastCodeAuto": True,
            "AppleTone": True, "SteadyPauses": True, "SpellingPauses": False, "SpellLowercase": False, "CommunityDictionaries": False,
            "PublishDictionaries": False, "ParenPauses": True, "SentencePause": 1, "PeriodEndsSentence": False}


def _typed(name, value):
    """A stored value as the setting's kind: on or off, or a number."""
    if isinstance(SETTINGS[name], bool):
        return bool(int(value))
    try:
        return int(value)
    except ValueError:
        return SETTINGS[name]

if IS_WIN:
    def get_setting(name):
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Classic Voices") as k:
                return _typed(name, winreg.QueryValueEx(k, name)[0])
        except OSError:
            return SETTINGS[name]

    def set_setting(name, value):
        with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Classic Voices") as k:
            winreg.SetValueEx(k, name, 0, winreg.REG_DWORD, int(value))
else:
    def _settings_path():
        return os.path.join(data_root(), "settings.conf")

    def _read_settings():
        out = {}
        try:
            with open(_settings_path(), encoding="utf-8") as f:
                for line in f:
                    parts = line.split()
                    if len(parts) == 2 and not line.startswith("#"):
                        out[parts[0]] = parts[1]
        except OSError:
            pass
        return out

    def get_setting(name):
        v = _read_settings().get(name)
        return SETTINGS[name] if v is None else _typed(name, v)

    def set_setting(name, value):
        s = _read_settings()
        s[name] = str(int(value))
        os.makedirs(data_root(), exist_ok=True)
        with open(_settings_path(), "w", encoding="utf-8") as f:
            f.write("# Classic Voices settings (the app writes this; the speech module reads it)\n")
            for k, v in sorted(s.items()):
                f.write("%s %s\n" % (k, v))


def hidden_keys():
    return cv_voices.hidden_keys(voices_root())


def set_hidden(key, hidden):
    keys = hidden_keys()
    keys.discard(key) if not hidden else keys.add(key)
    path = cv_voices.hidden_path(voices_root())
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write("".join(k + "\n" for k in sorted(keys)))

def auto_voices(current_key):
    """Automatic language switching while current_key speaks: {language
    ("de", and "de-DE" as voices give it): the voice key core/vxlang.c picks
    for it}, before any choice in
    languages.txt; over the system's voices (not the hidden ones), as SAPI,
    NVDA and Speech Dispatcher see them."""
    out = {}
    if IS_WIN:
        from _classicvoices import languages, lib
        voices = [(v.key, v.language) for v in cv_voices.scan(voices_root(), downloads_root())]
        tags = {l for _k, l in voices if l}
        for lang in sorted(tags | {languages.base(l) for l in tags}):
            k = lib.lang_pick(current_key, lang, voices)
            if k:
                out[lang] = k
        return out
    say = CliPlayer._say()
    if not say:
        return out
    try:
        r = subprocess.run([say, "-A", current_key], capture_output=True, text=True, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return out
    for line in r.stdout.splitlines():
        f = line.split("\t")
        if len(f) == 2:
            out[f[0]] = f[1]
    return out

# ---------------------------------------------------------------- hearing a voice


class Player:
    """Speaks a sample with a voice, through the same engine as everything else: the dictionaries applied as for
    the system's voices (the person's own entries always, the community's when that's on; none while the
    dictionary editor is open); with entries (.dic text), just those (the editor's previews; "" for none); with
    engine, text is engine text, said as it is (a phoneme on its own)."""

    def speak(self, key, text, rate=100, language="", entries=None, engine=False):
        raise NotImplementedError

    def stop(self):
        raise NotImplementedError


class WinPlayer(Player):
    """The engine DLL (the NVDA add-on's cvengine) and the wave-out API."""

    def __init__(self):
        from _classicvoices import lib
        self._lib = lib.load()
        self._lib_mod = lib
        self._s = None
        self._gen = 0
        self._lock = threading.Lock()

    def _stream(self):
        if self._s is None:
            self._lib.cv_set_native_dir(native_dir().encode("utf-8"))
            self._s = self._lib.vxs_create(voices_root().encode("utf-8"))
            self._lib.vxs_set_asset_root(self._s, downloads_root().encode("utf-8"))
            from _classicvoices import paths as cv_paths
            cache = cv_paths.cache_root()
            if cache:
                self._lib.vxs_set_cache_dir(self._s, cache.encode("utf-8"))
        return self._s

    def speak(self, key, text, rate=100, language="", entries=None, engine=False):
        self.stop()
        pack = None
        if get_setting("NewerPronunciation") and not key.startswith("mt"):
            from _classicvoices import pronunciation
            pack = pronunciation.pack_dir(data_root(), language)
        if not engine:
            from _classicvoices import dicts as cv_dicts
            text = self._lib_mod.speech_text(voices_root(), downloads_root(), key, language, text,
                                             own=get_setting("PronunciationRules"), pack=pack,
                                             dicts=None if cv_dicts.EDITING else dictionaries_dir(),
                                             community=get_setting("CommunityDictionaries"), entries=entries)
        with self._lock:
            self._gen += 1
            gen = self._gen
        threading.Thread(target=self._run, args=(gen, key, text, rate, pack), daemon=True).start()

    def stop(self):
        with self._lock:
            self._gen += 1
        if self._s is not None:
            self._lib.vxs_cancel(self._s)

    def _run(self, gen, key, text, rate, pack=None):
        winmm = ctypes.windll.winmm

        class WAVEFORMATEX(ctypes.Structure):
            _fields_ = [("wFormatTag", ctypes.c_ushort), ("nChannels", ctypes.c_ushort),
                        ("nSamplesPerSec", ctypes.c_uint), ("nAvgBytesPerSec", ctypes.c_uint),
                        ("nBlockAlign", ctypes.c_ushort), ("wBitsPerSample", ctypes.c_ushort),
                        ("cbSize", ctypes.c_ushort)]

        class WAVEHDR(ctypes.Structure):
            _fields_ = [("lpData", ctypes.c_void_p), ("dwBufferLength", ctypes.c_uint),
                        ("dwBytesRecorded", ctypes.c_uint), ("dwUser", ctypes.c_void_p),
                        ("dwFlags", ctypes.c_uint), ("dwLoops", ctypes.c_uint),
                        ("lpNext", ctypes.c_void_p), ("reserved", ctypes.c_void_p)]

        s = self._stream()
        self._lib.vxs_set_rules_pack(s, pack.encode("utf-8") if pack else None)
        self._lib.vxs_set_apple_tone(s, 1 if get_setting("AppleTone") else 0)
        self._lib.vxs_set_paren_pauses(s, 1 if get_setting("ParenPauses") else 0)
        self._lib.vxs_set_sentence_pause(s, int(get_setting("SentencePause")))
        self._lib.vxs_set_period_ends_sentence(s, 1 if get_setting("PeriodEndsSentence") else 0)
        self._lib.vxs_start(s, key.encode("utf-8"), text.encode("utf-8"), int(rate), 100, -1, 0)
        fmt = WAVEFORMATEX(1, 1, 22050, 44100, 2, 16, 0)
        h = ctypes.c_void_p()
        if winmm.waveOutOpen(ctypes.byref(h), 0xFFFFFFFF, ctypes.byref(fmt), None, None, 0):
            self._lib.vxs_cancel(s)
            return
        queued = []
        buf = (ctypes.c_int16 * 2205)()
        done = ctypes.c_int(0)
        try:
            while gen == self._gen:
                n = self._lib.cv_read_s16(s, buf, 2205, ctypes.byref(done))
                if n:
                    data = ctypes.create_string_buffer(ctypes.string_at(buf, n * 2), n * 2)
                    hdr = WAVEHDR(ctypes.cast(data, ctypes.c_void_p), n * 2, 0, None, 0, 0, None, None)
                    winmm.waveOutPrepareHeader(h, ctypes.byref(hdr), ctypes.sizeof(hdr))
                    winmm.waveOutWrite(h, ctypes.byref(hdr), ctypes.sizeof(hdr))
                    queued.append((hdr, data))
                elif done.value:
                    break
                else:
                    time.sleep(0.002)
                while queued and queued[0][0].dwFlags & 1:  # WHDR_DONE
                    hdr, _ = queued.pop(0)
                    winmm.waveOutUnprepareHeader(h, ctypes.byref(hdr), ctypes.sizeof(hdr))
            while queued and gen == self._gen and not all(q[0].dwFlags & 1 for q in queued):
                time.sleep(0.01)
        finally:
            winmm.waveOutReset(h)
            for hdr, _ in queued:
                winmm.waveOutUnprepareHeader(h, ctypes.byref(hdr), ctypes.sizeof(hdr))
            winmm.waveOutClose(h)
            log_notices(self._lib, s)


def log_notices(lib, stream):
    """A voice that wouldn't open and what spoke instead (vxs_take_notice), into the app's log."""
    from . import crashlog
    buf = ctypes.create_string_buffer(512)
    while lib.vxs_take_notice(stream, buf, len(buf)):
        crashlog.write("Voice: " + buf.value.decode("utf-8", "replace"))


def _log_errors(pipe, tmp=None):
    """classicvoices-say's errors (the engine's, such as a voice that wouldn't open), into the app's log; then the
    preview's entries file, if any, goes."""
    from . import crashlog
    for line in iter(pipe.readline, b""):
        line = line.decode("utf-8", "replace").rstrip()
        if line:
            crashlog.write("Voice: " + line)
    pipe.close()
    if tmp:
        try:
            os.remove(tmp)
        except OSError:
            pass


class CliPlayer(Player):
    """Linux: classicvoices-say (the same engine) into the sound server."""

    def __init__(self):
        self._procs = []

    @staticmethod
    def _say():
        for c in (os.path.join(os.path.dirname(sys.argv[0]), "classicvoices-say"),
                  os.path.join(HERE, "..", "..", "..", "bin", "classicvoices-say"),  # ~/.local/lib/classicvoices/...
                  os.path.join(bundle_dir(), "build", "linux", "stage", "bin", "classicvoices-say"),
                  shutil.which("classicvoices-say") or ""):
            if c and os.path.isfile(c) and os.access(c, os.X_OK):
                return c
        return None

    @staticmethod
    def _sink():
        for c in (["pw-play", "-"], ["paplay"], ["aplay", "-q"]):
            if shutil.which(c[0]):
                return c
        return None

    def available(self):
        return bool(self._say() and self._sink())

    def speak(self, key, text, rate=100, language="", entries=None, engine=False):
        self.stop()
        say, sink = self._say(), self._sink()
        if not say or not sink:
            raise OSError("requires classicvoices-say and pw-play, paplay or aplay")
        args = [say, "-v", key, "-r", str(int(rate)), "-o", "-"]
        if not get_setting("PronunciationRules"):
            args.append("-n")
        if get_setting("NewerPronunciation"):
            args.append("-N")
        if get_setting("AppleTone"):
            args.append("-T")
        if not get_setting("ParenPauses"):
            args += ["-B", "0"]
        args += ["-w", str(int(get_setting("SentencePause")))]
        if get_setting("PeriodEndsSentence"):
            args.append("-Y")
        tmp = None
        if engine:
            args.append("-e")
        elif entries is not None:  # just these (a file: a whole dictionary is too long for a command line)
            import tempfile
            fd, tmp = tempfile.mkstemp(prefix="classicvoices-preview-", suffix=".dic")
            with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as f:
                f.write(entries + "\n" if entries else "")
            args += ["-E", tmp]
        elif get_setting("CommunityDictionaries"):
            args.append("-D")
        p1 = subprocess.Popen(args + ["-q", "--", text], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        threading.Thread(target=_log_errors, args=(p1.stderr, tmp), daemon=True).start()
        p2 = subprocess.Popen(sink, stdin=p1.stdout, stderr=subprocess.DEVNULL)
        p1.stdout.close()
        self._procs = [p1, p2]

    def stop(self):
        for p in self._procs:
            if p.poll() is None:
                p.kill()
        self._procs = []


def make_player():
    return WinPlayer() if IS_WIN else CliPlayer()

# ---------------------------------------------------------------- pronunciation dictionaries (the editor)


def dictionaries_dir():
    return os.path.join(data_root(), "Dictionaries")


def token_dir():
    """Where the GitHub sign-in is kept (ghpublish.TOKEN_DIR; None: the data folder). Windows: the data folder,
    encrypted for the Windows user (DPAPI), the file the NVDA add-on uses too when it uses the app's voices.
    Linux: the config folder ($XDG_CONFIG_HOME/classicvoices), in a file only you can read."""
    if IS_WIN:
        return None
    base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(os.path.expanduser("~"), ".config")
    return os.path.join(base, "classicvoices")


def hold_editing():
    """The dictionary editor is open: <data>/Dictionaries/editing, touched now (and every 15 seconds by the
    editor), makes the voices use no dictionary (cv_dict.c: the system's voices too; stale after 45 seconds)."""
    p = os.path.join(dictionaries_dir(), "editing")
    try:
        os.makedirs(dictionaries_dir(), exist_ok=True)
        with open(p, "a"):
            pass
        os.utime(p, None)
    except OSError:
        pass


def release_editing():
    try:
        os.remove(os.path.join(dictionaries_dir(), "editing"))
    except OSError:
        pass


class Phonetics:
    """What the dictionary editor asks a voice (the same engine code as the NVDA add-on's: core/vxphonemes.c):
    sounds(symbols) gives, for each X-SAMPA symbol, (IPA, has a vowel, engine text of the sound alone, engine text
    of it between two a's), None for what isn't X-SAMPA and None texts for a sound the voice can't say;
    words(words) gives how the voice says each word, as X-SAMPA (None when it can't tell)."""

    def __init__(self, key, language):
        self.key, self.language = key, language or ""

    def sounds(self, symbols):
        out = []
        if IS_WIN:
            from _classicvoices import lib
            vr, dr = voices_root(), downloads_root()
            for x in symbols:
                ipa = lib.xsampa_to_ipa(x) if x else None
                alone = lib.phoneme_text(vr, dr, self.key, self.language, ipa, False) if ipa else None
                between = lib.phoneme_text(vr, dr, self.key, self.language, "a" + ipa + "\u02c8a", False) if alone else None
                out.append((ipa, bool(ipa) and lib.ipa_has_vowel(ipa), alone, between))
            return out
        lines = self._run("-P", symbols)
        for i, x in enumerate(symbols):
            f = (lines[i] if i < len(lines) else "").split("\t")
            f += [""] * (4 - len(f))
            out.append((f[0] or None, f[1] == "1", f[2] or None, f[3] or None))
        return out

    def words(self, words):
        if IS_WIN:
            from _classicvoices import lib
            return [lib.text_xsampa(voices_root(), downloads_root(), self.key, self.language, w) if w else None
                    for w in words]
        lines = self._run("-W", words)
        return [(lines[i] if i < len(lines) else "") or None for i in range(len(words))]

    def _run(self, flag, items):
        """classicvoices-say -P / -W over the items, one per line: its output lines."""
        say = CliPlayer._say()
        if not say or not items:
            return []
        clean = [i.replace("\n", " ").replace("\r", " ") for i in items]
        try:
            r = subprocess.run([say, "-v", self.key, flag], input="\n".join(clean) + "\n", capture_output=True,
                               text=True, encoding="utf-8", errors="replace", timeout=60)
        except (OSError, subprocess.SubprocessError):
            return []
        return r.stdout.split("\n")

# ---------------------------------------------------------------- the system's own speech


def system_voice_count():
    """How many voices Windows programs (SAPI) or Speech Dispatcher can see."""
    if IS_WIN:
        n = 0
        for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
            try:
                with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Microsoft\Speech\Voices\Tokens", 0,
                                    winreg.KEY_READ | view) as k:
                    i = 0
                    found = 0
                    while True:
                        try:
                            name = winreg.EnumKey(k, i)
                        except OSError:
                            break
                        found += name.startswith("ClassicVoices_")
                        i += 1
                    n = max(n, found)
            except OSError:
                pass
        return n
    return len(cv_voices.scan(voices_root(), downloads_root())) if speechd_module_installed() else 0


def system_voices_current():
    """Whether the system lists as many voices as there are (hidden ones left out), as registering them would."""
    return system_voice_count() == len(cv_voices.scan(voices_root(), downloads_root()))


def sapi_dlls():
    """The SAPI engine DLLs the installer put next to the app: (dll, regsvr32)."""
    windir = os.environ.get("SystemRoot", r"C:\Windows")
    out = []
    d = install_dir()
    if os.path.isfile(os.path.join(d, "cvsapi64.dll")):
        out.append((os.path.join(d, "cvsapi64.dll"), os.path.join(windir, "System32", "regsvr32.exe")))
    if os.path.isfile(os.path.join(d, "cvsapi32.dll")):
        wow = os.path.join(windir, "SysWOW64", "regsvr32.exe")
        out.append((os.path.join(d, "cvsapi32.dll"),
                    wow if os.path.isfile(wow) else os.path.join(windir, "System32", "regsvr32.exe")))
    return out


def register_system_voices_elevated():
    """In the elevated helper (--register-sapi): register the SAPI DLLs, which
    rescans the voices. Returns a process exit code."""
    rc = 0
    for dll, regsvr in sapi_dlls():
        p = subprocess.run([regsvr, "/s", "/n", "/i:%s" % data_root(), dll])
        rc = rc or p.returncode
    return rc


def update_system_voices(wait=True):
    """Tell the system about the voices as they are now. Windows: register
    the SAPI engine again, as administrator (one UAC prompt). Linux: Speech
    Dispatcher's module rescans by itself. Returns (ok, message)."""
    if not IS_WIN:
        if not speechd_module_installed():
            return False, "The Speech Dispatcher module is not installed."
        return True, "Speech Dispatcher detects the change automatically."
    if not sapi_dlls():
        return False, "Voices for Windows programs are not included in this copy of Classic Voices."

    class SHELLEXECUTEINFO(ctypes.Structure):
        _fields_ = [("cbSize", ctypes.c_uint), ("fMask", ctypes.c_ulong), ("hwnd", ctypes.c_void_p),
                    ("lpVerb", ctypes.c_wchar_p), ("lpFile", ctypes.c_wchar_p),
                    ("lpParameters", ctypes.c_wchar_p), ("lpDirectory", ctypes.c_wchar_p),
                    ("nShow", ctypes.c_int), ("hInstApp", ctypes.c_void_p), ("lpIDList", ctypes.c_void_p),
                    ("lpClass", ctypes.c_wchar_p), ("hkeyClass", ctypes.c_void_p),
                    ("dwHotKey", ctypes.c_ulong), ("hIcon", ctypes.c_void_p), ("hProcess", ctypes.c_void_p)]

    if FROZEN:
        exe, params = sys.executable, "--register-sapi"
    else:
        exe, params = sys.executable, '-m classicvoices --register-sapi'
    sei = SHELLEXECUTEINFO()
    sei.cbSize = ctypes.sizeof(sei)
    sei.fMask = 0x40  # SEE_MASK_NOCLOSEPROCESS
    sei.lpVerb, sei.lpFile, sei.lpParameters = "runas", exe, params
    sei.lpDirectory = os.path.dirname(HERE)
    sei.nShow = 0
    if not ctypes.windll.shell32.ShellExecuteExW(ctypes.byref(sei)):
        return False, "Administrator permission is required to register the voices."
    if wait and sei.hProcess:
        ctypes.windll.kernel32.WaitForSingleObject(ctypes.c_void_p(sei.hProcess), 0xFFFFFFFF)
        code = ctypes.c_ulong()
        ctypes.windll.kernel32.GetExitCodeProcess(ctypes.c_void_p(sei.hProcess), ctypes.byref(code))
        ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(sei.hProcess))
        if code.value:
            return False, "Registering the voices failed (code %d)." % code.value
    return True, "%d voices are available to Windows programs." % system_voice_count()


def speechd_module_path():
    return os.path.join(os.path.expanduser("~"), ".local", "libexec", "speech-dispatcher-modules",
                        "sd_classicvoices")


def speechd_module_installed():
    return not IS_WIN and os.path.exists(speechd_module_path())

# ---------------------------------------------------------------- fast code
# (built by the add-on package's fastcode module, which NVDA's add-on uses too)


def _recompiler_candidates():
    root, lib = bundle_dir(), os.path.dirname(HERE)  # repo or frozen app; Linux install (lib/classicvoices)
    return ((os.path.join(root, "tools"), os.path.join(root, "core"), os.path.join(root, "nvda", "src", "native_glue.c")),
            (os.path.join(lib, "tools"), os.path.join(lib, "core"), os.path.join(lib, "native_glue.c")))


def find_compiler():
    return cv_fastcode.find_compiler()


def arm_windows():
    return cv_fastcode.arm_windows()


def download_compiler(progress):
    return cv_fastcode.download_compiler(progress)


def recompiler():
    """(tools dir, core dir, native_glue.c) of the recompiler bundled with the app."""
    return cv_fastcode.recompiler(_recompiler_candidates())


def build_fast_code(build, cc, progress):
    """Recompile one imported engine and compile it into this system's
    fast-code files. progress(message, fraction) may raise to cancel."""
    cv_fastcode.build(build, voices_root(), native_dir(), cc, progress, _recompiler_candidates(),
                      python=None if FROZEN else sys.executable)
