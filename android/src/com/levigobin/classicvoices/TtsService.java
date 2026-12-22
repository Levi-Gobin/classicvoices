package com.levigobin.classicvoices;

import android.media.AudioFormat;
import android.os.Build;
import android.text.Spanned;
import android.text.style.TtsSpan;
import android.speech.tts.SynthesisCallback;
import android.speech.tts.SynthesisRequest;
import android.speech.tts.TextToSpeech;
import android.speech.tts.TextToSpeechService;
import android.speech.tts.Voice;
import android.util.Log;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Classic Voices as an Android text-to-speech engine: TalkBack and every app
 * that speaks can use the iOS 3-6 and Mac OS X Vocalizer voices.
 */
public class TtsService extends TextToSpeechService {
    private static final String TAG = "ClassicVoices";

    private volatile boolean stopped;
    private volatile VoiceInfo current;

    @Override
    public void onCreate() {
        super.onCreate();
        Data.refresh(this);
    }

    // ---------------------------------------------------------------- languages

    @Override
    protected int onIsLanguageAvailable(String lang, String country, String variant) {
        int best = TextToSpeech.LANG_NOT_SUPPORTED;
        for (VoiceInfo v : Data.voices(this)) {
            int m = Data.match(v, lang, country);
            if (m == 3) return TextToSpeech.LANG_COUNTRY_AVAILABLE;
            if (m == 2) best = TextToSpeech.LANG_AVAILABLE;
        }
        return best;
    }

    @Override
    protected String[] onGetLanguage() {
        VoiceInfo v = current;
        if (v == null) v = Data.defaultFor(this, "eng", "USA");
        if (v == null) return new String[] {"", "", ""};
        return new String[] {Data.iso3(v.locale, true), Data.iso3(v.locale, false), ""};
    }

    @Override
    protected int onLoadLanguage(String lang, String country, String variant) {
        int r = onIsLanguageAvailable(lang, country, variant);
        if (r >= TextToSpeech.LANG_AVAILABLE) {
            VoiceInfo v = Data.defaultFor(this, lang, country);
            if (v != null) {
                current = v;
                Native.setRulesPack(Pronunciation.packFor(this, v));
                Native.preload(v.key);
            }
        }
        return r;
    }

    // ---------------------------------------------------------------- voices (Android 5+)

    @Override
    public List<Voice> onGetVoices() {
        List<VoiceInfo> voices = new ArrayList<>(Data.voices(this));
        java.util.Collections.sort(voices, LIST_ORDER);
        List<Voice> out = new ArrayList<>();
        for (VoiceInfo v : voices) out.add(toVoice(v));
        return out;
    }

    // By language, voice, release (iOS 3-7, Siri, Lion, Mountain Lion,
    // Mavericks), then compact, enhanced, premium: as cv_list_order lists them.
    private static final String[] RELEASES = {"ios3", "ios4", "ios5", "ios6", "ios70", "ios7", "ios8", "ios9", "ios10", "siri7", "siri8", "siri9", "siri10", "ios10m", "mac107", "mac108", "mac109", "mac1010", "mac1011", "mac1012"};

    private static int releaseRank(String key) {
        int slash = key.indexOf('/');
        String build = slash < 0 ? key : key.substring(0, slash);
        if (build.startsWith("ios") && build.endsWith("e")) build = build.substring(0, build.length() - 1);
        for (int i = 0; i < RELEASES.length; i++) if (RELEASES[i].equals(build)) return i;
        return 99;
    }

    private static int kindRank(VoiceInfo v) {
        return v.quality < 2 ? 0 : v.key.startsWith("mac") ? 2 : 1;
    }

    private static final java.util.Comparator<VoiceInfo> LIST_ORDER = new java.util.Comparator<VoiceInfo>() {
        @Override
        public int compare(VoiceInfo x, VoiceInfo y) {
            int c = Boolean.compare(x.language.isEmpty(), y.language.isEmpty());
            if (c == 0) c = x.language.replace('_', '-').compareToIgnoreCase(y.language.replace('_', '-'));
            if (c == 0) c = x.voice.compareToIgnoreCase(y.voice);
            if (c == 0) c = Integer.compare(releaseRank(x.key), releaseRank(y.key));
            if (c == 0) c = Integer.compare(kindRank(x), kindRank(y));
            return c != 0 ? c : x.key.compareTo(y.key);
        }
    };

    private static Voice toVoice(VoiceInfo v) {
        Set<String> features = new HashSet<>();
        features.add(TextToSpeech.Engine.KEY_FEATURE_EMBEDDED_SYNTHESIS);
        return new Voice(v.androidName(), v.locale,
                v.quality >= 2 ? Voice.QUALITY_HIGH : Voice.QUALITY_NORMAL,
                Voice.LATENCY_LOW, false, features);
    }

    @Override
    public int onIsValidVoiceName(String name) {
        return Data.byAndroidName(this, name) != null ? TextToSpeech.SUCCESS : TextToSpeech.ERROR;
    }

    @Override
    public int onLoadVoice(String name) {
        VoiceInfo v = Data.byAndroidName(this, name);
        if (v == null) return TextToSpeech.ERROR;
        current = v;
        Native.setRulesPack(Pronunciation.packFor(this, v));
        Native.preload(v.key);
        return TextToSpeech.SUCCESS;
    }

    @Override
    public String onGetDefaultVoiceNameFor(String lang, String country, String variant) {
        VoiceInfo v = Data.defaultFor(this, lang, country);
        return v != null ? v.androidName() : null;
    }

    // ---------------------------------------------------------------- speaking

    @Override
    protected void onStop() {
        stopped = true;
        Native.cancel();
    }

    @Override
    protected void onSynthesizeText(SynthesisRequest request, SynthesisCallback cb) {
        stopped = false;
        VoiceInfo v = null;
        if (Build.VERSION.SDK_INT >= 21) v = Data.byAndroidName(this, request.getVoiceName());
        if (v == null) v = Data.defaultFor(this, request.getLanguage(), request.getCountry());
        if (v == null) {
            Log.w(TAG, "no voice for " + request.getLanguage() + "-" + request.getCountry());
            cb.error();
            return;
        }
        current = v;
        CharSequence cs = Build.VERSION.SDK_INT >= 21 ? request.getCharSequenceText() : null;
        String text = cs != null ? cs.toString() : request.getText();
        if (text == null) text = "";
        // test builds log what they're asked to say (adb logcat -s CVSPEAK), to check TalkBack's wording
        // the dictionary editor's previews (MainActivity.speakPreview): the entries to try, as .dic text
        android.os.Bundle params = request.getParams();
        String entries = params != null ? params.getString(PREVIEW_ENTRIES) : null;
        if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            Log.d("CVSPEAK", (entries != null ? "[preview: " + entries.replace("\n", " | ") + "] "
                    : Dictionaries.editing() ? "[no dictionaries] " : "") + text);
        }
        speak(this, v, text, cs instanceof Spanned ? (Spanned) cs : null, request.getSpeechRate(), request.getPitch(),
                entries, cb);
    }

    /** A request parameter (engine-specific keys start with the engine's package name): .dic text to preview with. */
    static final String PREVIEW_ENTRIES = "com.levigobin.classicvoices.previewEntries";

    // The text as SSML when it has verbatim spans (said letter by letter); null when it has none. Apple's rules
    // and the community dictionary apply to the rest in the engine (Native.begin).
    private static String spelledSsml(Spanned sp) {
        if (Build.VERSION.SDK_INT < 21) return null;
        TtsSpan[] spans = sp.getSpans(0, sp.length(), TtsSpan.class);
        List<int[]> spell = new ArrayList<>();
        for (TtsSpan t : spans)
            if (TtsSpan.TYPE_VERBATIM.equals(t.getType())) spell.add(new int[] {sp.getSpanStart(t), sp.getSpanEnd(t)});
        if (spell.isEmpty()) return null;
        java.util.Collections.sort(spell, new java.util.Comparator<int[]>() {
            @Override
            public int compare(int[] a, int[] b) { return a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0; }
        });
        String text = sp.toString();
        StringBuilder out = new StringBuilder("<speak>");
        int at = 0;
        for (int[] r : spell) {
            if (r[0] < at) continue;  // overlapping
            String plain = text.substring(at, r[0]);
            out.append(xml(plain));
            out.append("<say-as interpret-as=\"characters\">").append(xml(text.substring(r[0], r[1]))).append("</say-as>");
            at = r[1];
        }
        String plain = text.substring(at);
        out.append(xml(plain)).append("</speak>");
        return out.toString();
    }

    private static String xml(String s) {
        return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;");
    }

    private void speak(TtsService s, VoiceInfo v, String text, Spanned spans, int rate, int pitch, String entries,
                       SynthesisCallback cb) {
        // Independent switches: the voice's own release's rules, Apple's later pack (its dictionary and rules)
        // and the community dictionaries; all run in the engine.
        String pack = Pronunciation.packFor(s, v);
        String ssml = spans != null ? spelledSsml(spans) : null;
        if (ssml != null) text = ssml;
        String fallback = Data.fallbackEnabled(s) ? v.fallback : "";
        byte[] utf8;
        try {
            utf8 = text.getBytes("UTF-8");
        } catch (java.io.UnsupportedEncodingException e) {
            cb.error();
            return;
        }
        // Android: 100 = normal for both; TalkBack goes well past 400% rate.
        int r = Math.max(50, Math.min(400, rate));
        int p = Math.max(50, Math.min(200, pitch));
        if (cb.start(Native.SAMPLE_RATE, AudioFormat.ENCODING_PCM_16BIT, 1) != TextToSpeech.SUCCESS) return;
        Native.setRulesPack(pack);
        Native.setAppleTone(Data.appleTone(this));
        Native.setPauses(Data.steadyPauses(this), Data.spellingPauses(this), Data.spellLowercase(this));
        Native.setSentences(Data.parenPauses(this), Data.sentencePause(this), Data.periodEndsSentence(this));
        boolean community = Dictionaries.enabled(this);
        if (community) Dictionaries.refreshIfDue(this);
        int began;
        if (entries != null) {
            began = Native.beginWithEntries(v.key, fallback, v.language, utf8, ssml != null, r, p, -1, Data.rulesEnabled(s),
                    entries.getBytes(java.nio.charset.Charset.forName("UTF-8")));
        } else {
            // while the dictionary editor is open the voices use no dictionary, so words are heard as they're read
            String dicts = Dictionaries.editing() ? null : Dictionaries.dir(this).getAbsolutePath();
            began = Native.begin(v.key, fallback, v.language, utf8, ssml != null, r, p, -1, Data.rulesEnabled(s), dicts,
                    community);
        }
        if (began < 0) {
            Log.w(TAG, "engine not ready: " + Native.lastError());
            cb.error();
            return;
        }
        int max = cb.getMaxBufferSize();
        byte[] buf = new byte[Math.max(2, Math.min(max, 4410) & ~1)];
        while (!stopped) {
            int n = Native.read(buf);
            if (n < 0) break;
            if (n == 0) continue;
            if (cb.audioAvailable(buf, 0, n) != TextToSpeech.SUCCESS) {
                Native.cancel();
                break;
            }
        }
        if (stopped) return;  // the framework reports the stop itself
        cb.done();
    }
}
