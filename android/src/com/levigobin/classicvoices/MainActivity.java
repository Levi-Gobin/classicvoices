package com.levigobin.classicvoices;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.speech.tts.TextToSpeech;
import android.speech.tts.Voice;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.CompoundButton;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * The app, laid out as on the iPhone, the Mac, Windows and Linux: an iOS tab,
 * a macOS tab and Settings. A tab goes from a version and a language down to
 * each voice, one page at a time under a Back button and the path walked.
 * Every row is a button that says what pressing it does before you press it;
 * moving TalkBack onto one never opens it.
 */
public class MainActivity extends Activity implements ImportService.Listener {
    private static final int PICK_IPSW = 1, PICK_PACK = 2;
    private static final int[] RATES = {50, 75, 100, 125, 150, 175, 200, 250, 300, 400};

    /** Something a page shows that changes while a job runs: a progress bar, a Stop button's step. */
    private interface Live {
        void update();
    }

    private final List<List<String[]>> stacks = new ArrayList<>();   // per browsing tab: routes
    private final List<List<String>> cameFrom = new ArrayList<>();   // the control that opened each page
    private final String[] query = {"", ""};
    private int tab;  // 0 iOS, 1 macOS, 2 Settings, 3 Dictionaries (shown before Settings, as on the iPhone)
    private static final int SETTINGS = 2, DICTIONARIES = 3;
    private Button[] tabButtons;
    private DictionaryEditor dictionaries;
    private boolean resumed;
    private Button back;
    private TextView where;
    private LinearLayout header, body, rootBody;
    private ScrollView scroll;
    private final List<Live> live = new ArrayList<>();
    private List<Library.Item> items = new ArrayList<>();
    private String focusedTag;  // the control TalkBack is on, to come back to after a page is rebuilt
    private int autoTag;
    private String jobState = "";
    private String sampleFor, sampleText;
    private int rate = 100;
    private TextToSpeech tts;
    private boolean ttsReady;

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        setTitle(R.string.app_name);
        Update.check(this);
        dictionaries = new DictionaryEditor(this);
        for (int i = 0; i < 4; i++) {
            stacks.add(new ArrayList<String[]>());
            cameFrom.add(new ArrayList<String>());
        }
        LinearLayout outer = new LinearLayout(this);
        outer.setOrientation(LinearLayout.VERTICAL);

        // the tabs, as on the iPhone (there at the bottom; here at the top, as Android's own apps do)
        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        int pad = Ui.dp(this, 8);
        bar.setPadding(pad, pad, pad, 0);
        String[] names = {getString(R.string.tab_ios), getString(R.string.tab_mac), getString(R.string.tab_settings),
                getString(R.string.tab_dictionaries)};
        int[] order = {0, 1, DICTIONARIES, SETTINGS};
        tabButtons = new Button[names.length];
        for (int pos = 0; pos < order.length; pos++) {
            final int which = order[pos], i = which;
            Button b = new Button(this);
            b.setText(names[i]);
            b.setAllCaps(false);
            b.setTextSize(16);
            b.setOnClickListener(new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    selectTab(which);
                }
            });
            b.setAccessibilityDelegate(new Delegate(getString(R.string.role_tab), pos, names.length));
            bar.addView(b, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            tabButtons[i] = b;
        }
        outer.addView(bar);

        // Back and where you are
        header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setPadding(pad, 0, pad, 0);
        back = new Button(this);
        back.setText(R.string.back);
        back.setAllCaps(false);
        back.setTextSize(16);
        back.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                goBack();
            }
        });
        header.addView(back);
        where = new TextView(this);
        where.setTextSize(16);
        where.setPadding(pad, 0, 0, 0);
        where.setGravity(android.view.Gravity.CENTER_VERTICAL);
        where.setTag("where");
        if (Build.VERSION.SDK_INT >= 28) where.setAccessibilityHeading(true);
        header.addView(where, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1));
        outer.addView(header);

        scroll = new ScrollView(this);
        body = Ui.column(this);
        scroll.addView(body);
        outer.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(outer);

        tts = new TextToSpeech(this, new TextToSpeech.OnInitListener() {
            @Override
            public void onInit(int s) {
                ttsReady = s == TextToSpeech.SUCCESS;
            }
        }, getPackageName());

        // test hooks (adb shell am start ... --es import ios6,ios3 / --es selftest ios6/en-US), in
        // debuggable builds only: the activity is exported, and a pack can bring native code
        if ((getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0) testHooks();
        // fast code for firmware imported before it could be built here, or by an older version of the app
        MacCompacts.startIfNeeded(this);
        if (!FastCode.autoOff(this)) FastCode.startIfNeeded(this);
        Pronunciation.startIfNeeded(this);
        Dictionaries.refreshIfDue(this);

        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, 0);
        }
        tab = Data.prefs(this).getInt("tab", 0);
    }

    private void testHooks() {
        // a mock GitHub for testing publishing (e.g. --es github_api http://10.0.2.2:8765 --es github_web
        // http://10.0.2.2:8765; empty strings: the real one)
        String api = getIntent().getStringExtra("github_api");
        if (api != null) GitHub.setTestAddresses(this, api, getIntent().getStringExtra("github_web"));
        if (getIntent().hasExtra("tab")) Data.prefs(this).edit().putInt("tab", getIntent().getIntExtra("tab", 0)).apply();
        // what TalkBack is given: each control's description and custom actions (adb logcat -s CVA11Y); --es
        // a11yact "<action>|<description part>" also runs that action as TalkBack would
        if (getIntent().getBooleanExtra("a11ylog", false) || getIntent().hasExtra("a11yact")) {
            final String act = getIntent().getStringExtra("a11yact");
            body.postDelayed(new Runnable() {
                @Override
                public void run() {
                    a11yWalk(body, act);
                }
            }, 2500);
        }
        String imports = getIntent().getStringExtra("import");
        if (imports != null) {
            for (String k : imports.split(",")) {
                Firmware.Build b = Firmware.byKey(k.trim());
                if (b != null) enqueueFirmware(b);
            }
        }
        String download = getIntent().getStringExtra("download");
        if (download != null) {
            ImportService.enqueue(this, new ImportService.Job("download", download, download));
        }
        String pack = getIntent().getStringExtra("pack");  // a zip the app can read, e.g. in its cache
        if (pack != null) {
            ImportService.enqueue(this, new ImportService.Job("pack", android.net.Uri.fromFile(new File(pack)).toString(),
                    getString(R.string.the_pack)));
        }
        String langs = getIntent().getStringExtra("langtest");
        if (langs != null) SelfTest.langs(this, langs);
        String self = getIntent().getStringExtra("selftest");
        if (self != null) {
            String text = getIntent().getStringExtra("text");
            SelfTest.run(this, self, text != null ? text : "Hello from Android. This is a test of the Classic Voices engine.",
                    getIntent().getBooleanExtra("play", false), getIntent().getBooleanExtra("a11y", false));
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        Update.resume(this);  // back from letting Classic Voices install apps
        ImportService.addListener(this);
        resumed = true;
        Dictionaries.setEditing(tab == DICTIONARIES);
        reload();
        render(null, false);
        dictionaries.publishAutomatically();
    }

    @Override
    protected void onPause() {
        ImportService.removeListener(this);
        resumed = false;
        Dictionaries.setEditing(false);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        tts.shutdown();
        super.onDestroy();
    }

    @Override
    public void onBackPressed() {
        if (tab != SETTINGS && !stacks.get(tab).isEmpty()) goBack();
        else if (tab == DICTIONARIES && dictionaries.left(new Runnable() {
            @Override
            public void run() {
                finish();
            }
        })) return;
        else super.onBackPressed();
    }

    private void reload() {
        Data.refresh(this);
        items = Library.items(this);
        jobState = jobState();
    }

    // ---------------------------------------------------------------- navigation

    private void selectTab(final int which) {
        // leaving the dictionaries with changes not published and no sign-in: asks whether to sign in (Yes comes back)
        if (tab == DICTIONARIES && which != DICTIONARIES) dictionaries.left(null);
        switchTab(which);
    }

    private void switchTab(int which) {
        tab = which;
        Dictionaries.setEditing(resumed && which == DICTIONARIES);
        Data.prefs(this).edit().putInt("tab", which).apply();
        render(null, false);
    }

    void open(String... route) {
        stacks.get(tab).add(route);
        cameFrom.get(tab).add(focusedTag);
        render("where", true);
    }

    void goBack() {
        List<String[]> s = stacks.get(tab);
        if (s.isEmpty()) return;
        String[] gone = s.remove(s.size() - 1);
        if (tab == DICTIONARIES) dictionaries.leaving(gone);
        List<String> c = cameFrom.get(tab);
        String from = c.isEmpty() ? null : c.remove(c.size() - 1);
        render(from, true);
    }

    private String[] route() {
        if (tab == SETTINGS) return null;
        List<String[]> s = stacks.get(tab);
        return s.isEmpty() ? null : s.get(s.size() - 1);
    }

    private boolean mac() { return tab == 1; }

    private String versionId() { return Data.prefs(this).getString(mac() ? "version.mac" : "version.ios", "all"); }

    private String title(String[] r) {
        switch (r[0]) {
            case "language": return Library.languageName(r[1]);
            case "voice": {
                Library.Item it = item(r[1]);
                return it != null ? it.name : getString(R.string.voice);
            }
            case "firmware": return getString(R.string.page_firmware);
            case "fast": return getString(R.string.page_fast);
            case "languages": return getString(R.string.page_languages);
            case "wanted": return getString(R.string.page_wanted);
            default: return getString(R.string.page_diagnostics);
        }
    }

    // ---------------------------------------------------------------- pages

    /**
     * Rebuilds the page on screen. focusTag: put TalkBack on that control
     * (the page title when opening a page, the row that opened it when going
     * back); announce: say so even if it's the same control.
     */
    void render(String focusTag, boolean announce) {
        for (int i = 0; i < tabButtons.length; i++) tabButtons[i].setSelected(i == tab);
        body.removeAllViews();
        live.clear();
        autoTag = 0;
        rootBody = null;
        String[] r = route();
        if (tab == SETTINGS) {
            header.setVisibility(View.GONE);
            settingsPage();
        } else if (tab == DICTIONARIES) {
            header.setVisibility(View.VISIBLE);
            back.setEnabled(r != null);
            List<String> crumbs = new ArrayList<>();
            crumbs.add(getString(R.string.tab_dictionaries));
            for (String[] x : stacks.get(tab)) crumbs.add(dictionaries.title(x));
            where.setText(join(crumbs, " › "));
            where.setContentDescription(getString(R.string.current_location, join(crumbs, ", ")));
            dictionaries.page(r);
        } else {
            header.setVisibility(View.VISIBLE);
            back.setEnabled(r != null);
            List<String> crumbs = new ArrayList<>();
            crumbs.add(getString(mac() ? R.string.tab_mac : R.string.tab_ios));
            Library.Version v = Library.version(versionId());
            crumbs.add(v != null ? v.menuName() : getString(R.string.all_versions));
            for (String[] x : stacks.get(tab)) crumbs.add(title(x));
            where.setText(join(crumbs, " › "));
            where.setContentDescription(getString(R.string.current_location, join(crumbs, ", ")));
            if (r == null) rootPage();
            else if (r[0].equals("language")) languagePage(r[1]);
            else if (r[0].equals("voice")) voicePage(r[1]);
            else if (r[0].equals("firmware")) firmwarePage();
            else if (r[0].equals("fast")) fastPage();
            else if (r[0].equals("languages")) languagesPage();
            else if (r[0].equals("wanted")) wantedPage();
            else diagnosticsPage();
        }
        if (focusTag == null && !announce) {
            scroll.scrollTo(0, 0);
            return;
        }
        final String target = focusTag;
        body.postDelayed(new Runnable() {
            @Override
            public void run() {
                View v = target == null ? null : findTagged(target);
                if (v == null && "where".equals(target)) v = where;
                if (v == null && announce()) v = where;
                if (v != null) {
                    v.requestRectangleOnScreen(new android.graphics.Rect(0, 0, v.getWidth(), v.getHeight()), true);
                    v.performAccessibilityAction(AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS, null);
                }
            }

            private boolean announce() { return header.getVisibility() == View.VISIBLE; }
        }, 80);
    }

    private View findTagged(String tag) {
        if (tag.equals("where")) return where;
        return body.findViewWithTag(tag);
    }

    /** Rebuild because something changed under the page: stay on the same control. */
    private void refreshPage() {
        reload();
        render(focusedTag, false);
    }

    private void rootPage() {
        final EditText search = edit("search", getString(R.string.search_all), query[tab], false);
        search.setInputType(InputType.TYPE_CLASS_TEXT);
        rootBody = new LinearLayout(this);
        rootBody.setOrientation(LinearLayout.VERTICAL);
        body.addView(rootBody);
        search.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence s, int a, int b, int c) {}

            @Override
            public void onTextChanged(CharSequence s, int a, int b, int c) {}

            @Override
            public void afterTextChanged(Editable s) {
                query[tab] = s.toString();
                LinearLayout keep = body;
                body = rootBody;
                rootBody.removeAllViews();
                live.clear();
                rootContent();
                body = keep;
            }
        });
        LinearLayout keep = body;
        body = rootBody;
        rootContent();
        body = keep;
    }

    private void rootContent() {
        String q = query[tab].trim();
        if (!q.isEmpty()) {
            // across everything, both tabs and all versions
            List<Library.Item> found = Library.search(items, q);
            if (found.isEmpty()) text(getString(R.string.no_match, q));
            else voiceButtons(found, true, getString(R.string.found_n, found.size()));
            return;
        }
        final List<Library.Version> versions = Library.versions(mac());
        List<String> options = new ArrayList<>();
        options.add(getString(R.string.all_versions));
        int selected = 0;
        for (int i = 0; i < versions.size(); i++) {
            options.add(versions.get(i).menuName());
            if (versions.get(i).id.equals(versionId())) selected = i + 1;
        }
        choice("version", getString(R.string.version), options, selected, new Choice() {
            @Override
            public void chose(int i) {
                String id = i == 0 ? "all" : versions.get(i - 1).id;
                if (id.equals(versionId())) return;
                Data.prefs(MainActivity.this).edit().putString(mac() ? "version.mac" : "version.ios", id).apply();
                render("version", false);
            }
        });
        List<Library.Version> missing = new ArrayList<>();
        for (Library.Version v : versions) {
            if ((versionId().equals("all") || v.id.equals(versionId())) && !Library.ready(this, v)) missing.add(v);
        }
        if (!missing.isEmpty()) {
            section(getString(R.string.get_the_voices));
            for (Library.Version v : missing) {
                List<String> need = new ArrayList<>();
                for (String f : Library.missing(this, v)) need.add(Firmware.byKey(f).nice);
                text(need.isEmpty() ? getString(R.string.needs_reimport, v.name)
                        : getString(R.string.needs_firmware, v.name, join(need, getString(R.string.and))));
            }
            button("firmware", getString(R.string.get_firmware), new View.OnClickListener() {
                @Override
                public void onClick(View b) {
                    open("firmware");
                }
            });
        }
        List<String> errors = ImportService.errors();
        if (!errors.isEmpty()) {
            section(getString(R.string.problems));
            for (String e : errors) text(e);
            button("dismiss", getString(R.string.dismiss), new View.OnClickListener() {
                @Override
                public void onClick(View b) {
                    ImportService.dismissErrors();
                    render(null, false);
                }
            });
        }
        List<Library.Item> shown = Library.filter(items, mac(), versionId(), null);
        Set<String> langs = new LinkedHashSet<>();
        for (Library.Item i : shown) langs.add(Library.languageKey(i.language));
        List<String> sorted = new ArrayList<>(langs);
        Collections.sort(sorted, new Comparator<String>() {
            @Override
            public int compare(String a, String b) {
                return Library.languageName(a).compareToIgnoreCase(Library.languageName(b));
            }
        });
        if (sorted.size() == 1) {
            voiceButtons(shown, versionId().equals("all"), null);
        } else if (!sorted.isEmpty()) {
            section(getString(R.string.languages));
            for (final String lang : sorted) {
                int n = Library.filter(shown, mac(), null, lang).size();
                button("lang:" + lang, getString(n == 1 ? R.string.language_one : R.string.language_n,
                        Library.languageName(lang), n), new View.OnClickListener() {
                    @Override
                    public void onClick(View b) {
                        open("language", lang);
                    }
                });
            }
        }
        section(getString(R.string.more));
        if (missing.isEmpty()) {
            button("firmware", getString(R.string.get_firmware), new View.OnClickListener() {
                @Override
                public void onClick(View b) {
                    open("firmware");
                }
            });
        }
        button("languages", getString(R.string.page_languages), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                open("languages");
            }
        });
        button("fast", getString(R.string.page_fast), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                open("fast");
            }
        });
        button("diagnostics", getString(R.string.diagnostics_row), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                open("diagnostics");
            }
        });
    }

    private void languagePage(String lang) {
        voiceButtons(Library.filter(items, mac(), versionId(), lang), versionId().equals("all"), Library.languageName(lang));
        final String language = Languages.choiceLanguage(lang);
        int n = 0;
        for (Library.Item i : items) if (i.here() && Languages.sameLanguage(i.language, language)) n++;
        if (n == 0) return;
        final String name = Library.languageName(language);
        section(getString(R.string.remove_heading));
        button("removelang", getString(R.string.remove_language, name, n), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                new AlertDialog.Builder(MainActivity.this)
                        .setMessage(getString(R.string.remove_language_question, name))
                        .setPositiveButton(R.string.remove, new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int w) {
                                if (ttsReady) tts.stop();
                                new Thread(new Runnable() {
                                    @Override
                                    public void run() {
                                        Library.removeLanguage(MainActivity.this, language);
                                        runOnUiThread(new Runnable() {
                                            @Override
                                            public void run() {
                                                reload();
                                                goBack();
                                            }
                                        });
                                    }
                                }).start();
                            }
                        })
                        .setNegativeButton(android.R.string.cancel, null)
                        .show();
            }
        });
    }

    private void wantedPage() {
        text(getString(R.string.wanted_explained));
        java.util.Set<String> wanted = Languages.wanted(this);
        List<String> langs = new ArrayList<>(java.util.Arrays.asList(Languages.ALL));
        Collections.sort(langs, new Comparator<String>() {
            @Override
            public int compare(String a, String b) { return Library.languageName(a).compareToIgnoreCase(Library.languageName(b)); }
        });
        section(getString(R.string.languages_heading));
        for (final String l : langs) {
            check("want:" + l, Library.languageName(l), wanted == null || wanted.contains(l),
                    new CompoundButton.OnCheckedChangeListener() {
                        @Override
                        public void onCheckedChanged(CompoundButton b, boolean on) {
                            java.util.Set<String> w = Languages.wanted(MainActivity.this);
                            java.util.Set<String> now = new java.util.TreeSet<>(w != null ? w : java.util.Arrays.asList(Languages.ALL));
                            if (on) now.add(l);
                            else now.remove(l);
                            Languages.setWanted(MainActivity.this, now);
                            reload();
                        }
                    });
        }
    }

    /** where: the page's subject, leading each group's name. */
    private void voiceButtons(List<Library.Item> list, boolean byVersion, String where) {
        String lead = where != null ? where + ", " : "";
        if (byVersion) {
            for (Library.Version v : Library.VERSIONS) {
                List<Library.Item> vs = new ArrayList<>();
                for (Library.Item i : list) if (i.version == v) vs.add(i);
                if (vs.isEmpty()) continue;
                section(lead + (v.mac ? "Mac OS X " : "") + v.name);
                rows(vs);
            }
        } else {
            section(where != null ? getString(R.string.voices_of, where) : getString(R.string.voices));
            rows(list);
        }
    }

    private void rows(List<Library.Item> list) {
        List<Library.Item> sorted = new ArrayList<>(list);
        Collections.sort(sorted, new Comparator<Library.Item>() {
            @Override
            public int compare(Library.Item a, Library.Item b) {
                int c = a.name.compareToIgnoreCase(b.name);
                return c != 0 ? c : a.kind.compareTo(b.kind);
            }
        });
        Set<String> hidden = Data.hidden(this);
        for (final Library.Item it : sorted) {
            final String arg = it.jobArg();
            boolean pending = arg != null && ImportService.pending("download", arg);
            String label;
            if (pending) label = getString(R.string.stop_downloading, it.title(), Library.size(it.size));
            else if (!it.needs().isEmpty()) label = getString(R.string.requires_firmware, it.title(), firmwareNames(it.needs()));
            else if (!it.here()) label = getString(R.string.download_voice, it.title(), Library.size(it.size));
            else {
                label = it.title();
                if (it.installed && !it.builtIn) label += ", " + getString(R.string.using, Library.size(it.size));
                if (hidden.contains(it.id)) label += ", " + getString(R.string.not_system_voice);
            }
            button("voice:" + it.id, label, new View.OnClickListener() {
                @Override
                public void onClick(View b) {
                    if (it.here()) open("voice", it.id);
                    else if (ImportService.pending("download", arg)) ImportService.cancel("download", arg);
                    else if (!it.needs().isEmpty()) offerFirmware(it);
                    else ImportService.enqueue(MainActivity.this, new ImportService.Job("download", arg, it.title()));
                    if (!it.here()) refreshPage();
                }
            });
            if (pending) jobBar("download", arg, getString(R.string.downloading, it.title()));
        }
    }

    private String firmwareNames(List<String> keys) {
        List<String> names = new ArrayList<>();
        for (String k : keys) names.add(Firmware.byKey(k).nice);
        return join(names, getString(R.string.and));
    }

    /** A voice whose firmware isn't here: offer to get it from Apple, then the voice. */
    private void offerFirmware(final Library.Item it) {
        long size = 0;
        for (String k : it.needs()) size += Firmware.byKey(k).fetch;
        new AlertDialog.Builder(this)
                .setMessage(getString(R.string.get_firmware_for_voice, it.title(), firmwareNames(it.needs()),
                        Library.size(size), it.name, Library.size(it.size)))
                .setPositiveButton(R.string.get_firmware_for_voice_yes, new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface d, int w) {
                        for (String k : it.needs()) {
                            Firmware.Build b = Firmware.byKey(k);
                            if (!ImportService.pending("firmware", k)) {
                                ImportService.enqueue(MainActivity.this, new ImportService.Job("firmware", k, b.nice));
                            }
                        }
                        // the jobs run in turn: the voice once its firmware is in
                        ImportService.enqueue(MainActivity.this, new ImportService.Job("download", it.jobArg(), it.title()));
                        refreshPage();
                    }
                })
                .setNegativeButton(android.R.string.cancel, null)
                .show();
    }

    private Library.Item item(String id) {
        for (Library.Item i : items) if (i.id.equals(id)) return i;
        return null;
    }

    private void voicePage(String id) {
        final Library.Item it = item(id);
        if (it == null || !it.here()) {
            text(getString(R.string.voice_gone));
            return;
        }
        section(it.title() + ", " + (it.version.mac ? "Mac OS X " : "") + it.version.name);
        text(getString(R.string.voice_version, (it.version.mac ? "Mac OS X " : "") + it.version.menuName()));
        text(getString(R.string.voice_language, Library.languageName(it.language)));
        text(getString(R.string.voice_type, it.kind));
        if (!it.id.equals(sampleFor)) {
            sampleFor = it.id;
            sampleText = Samples.forLanguage(VoiceInfo.toLocale(it.language));
        }
        section(getString(R.string.try_it));
        EditText t = edit("sample", getString(R.string.text_to_speak), sampleText, true);
        t.addTextChangedListener(new TextWatcher() {
            @Override
            public void beforeTextChanged(CharSequence s, int a, int b, int c) {}

            @Override
            public void onTextChanged(CharSequence s, int a, int b, int c) {}

            @Override
            public void afterTextChanged(Editable s) {
                sampleText = s.toString();
            }
        });
        List<String> rates = new ArrayList<>();
        int sel = 2;
        for (int i = 0; i < RATES.length; i++) {
            rates.add(RATES[i] + "%");
            if (RATES[i] == rate) sel = i;
        }
        choice("rate", getString(R.string.speaking_rate), rates, sel, new Choice() {
            @Override
            public void chose(int i) {
                rate = RATES[i];
            }
        });
        button("speak", getString(R.string.speak), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                speak(it);
            }
        });
        button("stop", getString(R.string.stop), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                if (ttsReady) tts.stop();
            }
        });
        text(getString(R.string.try_it_explained));

        section(getString(R.string.system));
        check("system", getString(R.string.use_as_system_voice), !Data.hidden(this).contains(it.id),
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean on) {
                        Data.setHidden(MainActivity.this, it.id, !on);
                        refreshPage();
                    }
                });
        final VoiceInfo def = Data.defaultFor(this, VoiceInfo.toLocale(it.language).getLanguage(),
                VoiceInfo.toLocale(it.language).getCountry());
        final String langPref = "default_" + it.language;
        check("default", getString(R.string.default_for, Library.languageName(it.language)),
                def != null && def.key.equals(it.id), new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean on) {
                        if (on) Data.prefs(MainActivity.this).edit().putString(langPref, it.id).apply();
                        else Data.prefs(MainActivity.this).edit().remove(langPref).apply();
                        refreshPage();
                    }
                });
        text(getString(R.string.system_explained));
        if (!Data.hidden(this).contains(it.id)) languageRows(it);

        if (it.installed && !it.builtIn) {
            section(getString(R.string.remove_heading));
            button("remove", getString(R.string.remove_voice, Library.size(it.size)), new View.OnClickListener() {
                @Override
                public void onClick(View b) {
                    new AlertDialog.Builder(MainActivity.this)
                            .setMessage(getString(R.string.remove_question, it.title()))
                            .setPositiveButton(R.string.remove, new DialogInterface.OnClickListener() {
                                @Override
                                public void onClick(DialogInterface d, int w) {
                                    if (ttsReady) tts.stop();
                                    Library.remove(MainActivity.this, it);
                                    reload();
                                    goBack();
                                }
                            })
                            .setNegativeButton(android.R.string.cancel, null)
                            .show();
                }
            });
            // a Mac OS X package brings the premium voice and its compact: keep just the compact
            final Library.Item compact = it.version.mac && it.kind.equals("premium") ? item(it.id + "Compact") : null;
            if (compact != null && compact.here()) {
                button("removepremium", getString(R.string.remove_premium, compact.title(), Library.size(it.size)),
                        new View.OnClickListener() {
                            @Override
                            public void onClick(View b) {
                                if (ttsReady) tts.stop();
                                String rest = it.id.substring(it.id.indexOf('/') + 1);
                                Firmware.deleteTree(new java.io.File(Data.downloadsDir(MainActivity.this), it.version.id + "/" + rest));
                                Data.refresh(MainActivity.this);
                                reload();
                                goBack();
                            }
                        });
            }
        }
    }

    private void languagesPage() {
        text(getString(R.string.languages_explained));
        languageRows(null);
    }

    /**
     * Automatic language switching: per language, the voice for text in it
     * while `voice` reads (null: whichever voice reads), kept in languages.txt.
     */
    private void languageRows(final Library.Item voice) {
        List<VoiceInfo> all = Data.voices(this);
        Map<String, List<VoiceInfo>> by = new java.util.TreeMap<>();
        for (VoiceInfo v : all) {
            String l = Languages.choiceLanguage(v.language);
            if (!by.containsKey(l)) by.put(l, new ArrayList<VoiceInfo>());
            by.get(l).add(v);
        }
        String ownBase = voice != null ? Languages.base(voice.language) : null;
        List<String> langs = new ArrayList<>();
        for (String l : by.keySet()) if (ownBase == null || !Languages.base(l).equals(ownBase)) langs.add(l);
        java.util.Collections.sort(langs, new java.util.Comparator<String>() {
            @Override
            public int compare(String a, String b) { return Library.languageName(a).compareToIgnoreCase(Library.languageName(b)); }
        });
        if (voice != null) section(getString(R.string.other_languages));
        if (langs.isEmpty()) {
            text(getString(R.string.no_other_languages));
            return;
        }
        if (voice != null) text(getString(R.string.other_languages_explained, voice.name));
        Map<String, String> names = new java.util.HashMap<>();
        String[] keys = new String[all.size()], tags = new String[all.size()];
        for (int i = 0; i < keys.length; i++) {
            VoiceInfo v = all.get(i);
            names.put(v.key, v.name);
            keys[i] = v.key;
            tags[i] = v.language;
        }
        Map<String, Map<String, String>> chosen = Languages.load(this);
        Map<String, String> every = chosen.containsKey(Languages.EVERY) ? chosen.get(Languages.EVERY) : new java.util.HashMap<String, String>();
        Map<String, String> mine = voice == null ? every
                : chosen.containsKey(voice.id) ? chosen.get(voice.id) : new java.util.HashMap<String, String>();
        // Languages.KEEP: the voice reading keeps reading it; Languages.EVERY as the language: every language
        final boolean everyOff = Languages.KEEP.equals(every.get(Languages.EVERY));
        final String keep = getString(R.string.lang_keep);
        if (voice != null && everyOff) text(getString(R.string.lang_switch_off_every));
        else check("lang:switch", voice != null ? getString(R.string.lang_switch_for, voice.name) : getString(R.string.lang_switch),
                !Languages.KEEP.equals(mine.get(Languages.EVERY)), new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean on) {
                        Languages.set(MainActivity.this, Languages.EVERY, on ? null : Languages.KEEP,
                                voice != null ? voice.id : null);
                        refreshPage();
                    }
                });
        for (final String lang : langs) {
            String first;
            String everyLang = every.containsKey(lang) ? every.get(lang) : everyOff ? Languages.KEEP : null;
            if (voice == null) first = getString(everyOff ? R.string.lang_off_every : R.string.lang_auto_every);
            else if (Languages.KEEP.equals(everyLang)) first = getString(R.string.lang_as_every, keep);
            else if (names.containsKey(everyLang)) first = getString(R.string.lang_as_every, names.get(everyLang));
            else {
                int a = Native.langPick("", voice.id, lang, keys, tags);
                first = getString(R.string.lang_auto, a >= 0 ? names.get(keys[a]) : getString(R.string.lang_none));
            }
            final List<String> optKeys = new ArrayList<>();
            List<String> labels = new ArrayList<>();
            optKeys.add(null);
            labels.add(first);
            optKeys.add(Languages.KEEP);
            labels.add(keep);
            for (VoiceInfo v : by.get(lang)) {
                optKeys.add(v.key);
                labels.add(v.name);
            }
            int sel = Math.max(0, optKeys.indexOf(mine.get(lang)));
            choice("lang:" + lang, Library.languageName(lang), labels, sel, new Choice() {
                @Override
                public void chose(int i) {
                    Languages.set(MainActivity.this, lang, optKeys.get(i), voice != null ? voice.id : null);
                }
            });
        }
    }

    private void speak(Library.Item it) {
        if (!ttsReady) {
            Toast.makeText(this, R.string.not_ready, Toast.LENGTH_SHORT).show();
            return;
        }
        VoiceInfo v = Data.byAndroidName(this, it.id);
        if (v == null) return;
        Voice voice = null;
        Set<Voice> all = tts.getVoices();
        if (all != null) for (Voice x : all) if (x.getName().equals(v.androidName())) voice = x;
        // a voice taken out of the system's list still plays here, by name
        if (voice == null) voice = new Voice(v.androidName(), v.locale, Voice.QUALITY_NORMAL, Voice.LATENCY_LOW, false, null);
        tts.setVoice(voice);
        tts.setSpeechRate(rate / 100f);
        tts.speak(sampleText, TextToSpeech.QUEUE_FLUSH, null, "sample");
    }

    private void firmwarePage() {
        text(getString(R.string.firmware_explained));
        section(getString(R.string.from_apple));
        List<String> needed = new ArrayList<>();
        for (Library.Version v : Library.versions(mac())) {
            for (String f : v.firmware) {
                // either iOS 7 firmware: 7.0.6 is offered, and 7.1.2 once imported
                String k = Library.suggested(f);
                if (!needed.contains(k)) needed.add(k);
                if (f.equals(Library.IOS7) && Library.firmwareImported(this, "ios7") && !needed.contains("ios7")) {
                    needed.add("ios7");
                }
            }
        }
        for (String key : needed) {
            final Firmware.Build b = Firmware.byKey(key);
            final ImportService.Job job = currentOrQueued("firmware", key);
            String label;
            if (job != null) label = getString(R.string.stop_getting, b.nice, step(job));
            else if (Library.firmwareImported(this, key)) label = getString(R.string.firmware_imported, b.nice);
            else label = getString(R.string.firmware_get, b.nice, Library.size(b.fetch), b.purpose);
            final Button btn = button("fw:" + key, label, new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    if (ImportService.pending("firmware", b.key)) {
                        ImportService.cancel("firmware", b.key);
                        refreshPage();
                    } else if (!Library.firmwareImported(MainActivity.this, b.key)) {
                        enqueueFirmware(b);
                    } else {
                        new AlertDialog.Builder(MainActivity.this)
                                .setMessage(getString(R.string.reimport_question, b.nice, Library.size(b.fetch)))
                                .setPositiveButton(R.string.reimport_yes, new DialogInterface.OnClickListener() {
                                    @Override
                                    public void onClick(DialogInterface d, int w) {
                                        enqueueFirmware(b);
                                    }
                                })
                                .setNegativeButton(android.R.string.cancel, null)
                                .show();
                    }
                }
            });
            if (job != null) {
                stepLabel(btn, job, R.string.stop_getting, b.nice);
                jobBar("firmware", key, getString(R.string.getting, b.nice));
            }
        }
        java.util.Set<String> wanted = Languages.wanted(this);
        section(getString(R.string.languages_heading));
        button("wanted", wanted == null ? getString(R.string.wanted_all)
                : getString(R.string.wanted_some, wanted.size(), Languages.ALL.length), new View.OnClickListener() {
            @Override
            public void onClick(View b) {
                open("wanted");
            }
        });
        section(getString(R.string.from_a_file));
        button("ipsw", getString(R.string.import_ipsw_file), new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                pick(PICK_IPSW, "*/*");
            }
        });
        button("pack", getString(R.string.import_pack), new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                pick(PICK_PACK, "application/zip");
            }
        });
        fileJobs();
    }

    /** The firmware files and data packs being imported, with their Stop buttons. */
    private void fileJobs() {
        ImportService.Job c = ImportService.current();
        if (c == null || !(c.kind.equals("ipsw") || c.kind.equals("pack"))) return;
        final ImportService.Job job = c;
        Button b = button("job:" + job.arg, getString(R.string.stop_importing, job.label, step(job)),
                new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        ImportService.cancel(job.kind, job.arg);
                        refreshPage();
                    }
                });
        stepLabel(b, job, R.string.stop_importing, job.label);
        jobBar(job.kind, job.arg, getString(R.string.importing, job.label));
    }

    private void fastPage() {
        text(getString(R.string.fast_explained));
        section(getString(R.string.fast_heading, Data.abi()));
        boolean any = false;
        for (Firmware.Build b : Firmware.BUILDS) {
            if (!Library.firmwareImported(this, b.key)) continue;
            any = true;
            text(getString(FastCode.current(this, b.key) ? R.string.fast_ready
                    : Library.fastCode(this, b.key) ? R.string.fast_old : R.string.fast_missing, b.nice));
        }
        if (!any) text(getString(R.string.fast_import_first));
        ImportService.Job j = currentOrQueued(FastCode.JOB, FastCode.JOB);
        final ImportService.Job job = j != null ? j : currentOrQueued(FastCode.JOB, FastCode.AGAIN);
        if (job != null) {
            Button stop = button("fast:stop", getString(R.string.fast_stop, "", step(job)), new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    FastCode.autoOff(MainActivity.this, true);  // stopped on purpose: don't restart it at launch
                    ImportService.cancel(FastCode.JOB, job.arg);
                    refreshPage();
                }
            });
            stepLabel(stop, job, R.string.fast_stop, "");
            jobBar(FastCode.JOB, job.arg, getString(R.string.fast_bar));
        } else if (!FastCode.supported(this)) {
            text(getString(R.string.fast_not_here, Data.abi()));
        } else if (!FastCode.missing(this).isEmpty()) {
            button("fast:build", getString(R.string.fast_build_now), new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    FastCode.autoOff(MainActivity.this, false);
                    FastCode.startIfNeeded(MainActivity.this);
                    refreshPage();
                }
            });
        } else if (any) {
            button("fast:again", getString(R.string.fast_again), new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    FastCode.autoOff(MainActivity.this, false);
                    ImportService.enqueue(MainActivity.this,
                            new ImportService.Job(FastCode.JOB, FastCode.AGAIN, getString(R.string.fast_job)));
                    refreshPage();
                }
            });
        }
        button("pack", getString(R.string.import_pack), new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                pick(PICK_PACK, "application/zip");
            }
        });
        fileJobs();
    }

    private void diagnosticsPage() {
        final String report = diagnostics();
        TextView t = text(report);
        t.setTextIsSelectable(true);
        button("copy", getString(R.string.copy_report), new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                ClipboardManager cm = (ClipboardManager) getSystemService(CLIPBOARD_SERVICE);
                cm.setPrimaryClip(ClipData.newPlainText(getString(R.string.page_diagnostics), report));
                Toast.makeText(MainActivity.this, R.string.copied, Toast.LENGTH_SHORT).show();
            }
        });
    }

    private String diagnostics() {
        String version = "?";
        try {
            version = getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
        } catch (Exception e) {
            // keep "?"
        }
        StringBuilder s = new StringBuilder("Classic Voices " + version + " diagnostics\n");
        s.append("Android ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append("), ")
                .append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(", ").append(Data.abi()).append('\n');
        for (Firmware.Build b : Firmware.BUILDS) {
            boolean have = Library.firmwareImported(this, b.key);
            s.append("  ").append(b.nice).append(" (").append(b.key).append("): ")
                    .append(have ? (FastCode.current(this, b.key) ? "imported, fast code"
                            : Library.fastCode(this, b.key) ? "imported, older fast code" : "imported, no fast code")
                            : "not imported").append('\n');
        }
        int here = 0;
        for (Library.Item i : items) if (i.here()) here++;
        s.append("Voices: ").append(here).append(" (").append(Data.hidden(this).size()).append(" hidden from the system)\n");
        String engine = Settings.Secure.getString(getContentResolver(), "tts_default_synth");
        s.append("Preferred engine: ").append(engine).append('\n');
        s.append("Settings: rules ").append(Data.rulesEnabled(this) ? "on" : "off").append(", newer rules ")
                .append(Pronunciation.enabled(this) ? (Pronunciation.downloaded(this) ? "on" : "on, not downloaded") : "off")
                .append(", community dictionaries ").append(Dictionaries.enabled(this) ? "on" : "off")
                .append(", pitch fallback ")
                .append(Data.fallbackEnabled(this) ? "on" : "off").append(", tone as on iPhone and Mac ")
                .append(Data.appleTone(this) ? "on" : "off").append(", steady pauses ")
                .append(Data.steadyPauses(this) ? "on" : "off").append(", spelling pauses ")
                .append(Data.spellingPauses(this) ? "on" : "off").append(", no \"capital\" when spelling ")
                .append(Data.spellLowercase(this) ? "on" : "off").append(", parenthesis pauses ")
                .append(Data.parenPauses(this) ? "on" : "off").append(", sentence pause ")
                .append(Data.sentencePause(this)).append(", sentence breaks at periods ")
                .append(Data.periodEndsSentence(this) ? "on" : "off").append('\n');
        for (String e : ImportService.errors()) s.append("Error: ").append(e).append('\n');
        return s.toString().trim();
    }

    private void settingsPage() {
        section(getString(R.string.speech));
        check("rules", getString(R.string.setting_rules), Data.rulesEnabled(this), pref("rules"));
        text(getString(R.string.setting_rules_explained));
        check("newer_rules", getString(R.string.setting_newer_rules), Pronunciation.enabled(this),
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean on) {
                        Data.prefs(MainActivity.this).edit().putBoolean("newer_rules", on).commit();
                        Pronunciation.startIfNeeded(MainActivity.this);
                    }
                });
        text(getString(R.string.setting_newer_rules_explained));
        check("community_dictionaries", getString(R.string.setting_dictionaries), Dictionaries.enabled(this),
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean on) {
                        Data.prefs(MainActivity.this).edit().putBoolean("community_dictionaries", on).commit();
                        if (on) Dictionaries.refresh(MainActivity.this, true);
                    }
                });
        text(getString(R.string.setting_dictionaries_explained));
        check("dictionaries_notify", getString(R.string.setting_dictionaries_notify), Dictionaries.notifyChanges(this),
                pref("dictionaries_notify"));
        check("pitch_fallback", getString(R.string.setting_fallback), Data.fallbackEnabled(this), pref("pitch_fallback"));
        text(getString(R.string.setting_fallback_explained));
        check("apple_tone", getString(R.string.setting_apple_tone), Data.appleTone(this), pref("apple_tone"));
        text(getString(R.string.setting_apple_tone_explained));
        check("steady_pauses", getString(R.string.setting_steady_pauses), Data.steadyPauses(this), pref("steady_pauses"));
        text(getString(R.string.setting_steady_pauses_explained));
        check("spelling_pauses", getString(R.string.setting_spelling_pauses), Data.spellingPauses(this),
                pref("spelling_pauses"));
        text(getString(R.string.setting_spelling_pauses_explained));
        check("spell_lowercase", getString(R.string.setting_spell_lowercase), Data.spellLowercase(this),
                pref("spell_lowercase"));
        text(getString(R.string.setting_spell_lowercase_explained));
        check("paren_pauses", getString(R.string.setting_paren_pauses), Data.parenPauses(this), pref("paren_pauses"));
        text(getString(R.string.setting_paren_pauses_explained));
        List<String> levels = new ArrayList<>();
        for (int i = 0; i <= 9; i++) levels.add(String.valueOf(i));
        choice("sentence_pause", getString(R.string.setting_sentence_pause), levels, Data.sentencePause(this),
                new Choice() {
                    @Override
                    public void chose(int i) {
                        Data.prefs(MainActivity.this).edit().putInt("sentence_pause", i).apply();
                    }
                });
        text(getString(R.string.setting_sentence_pause_explained));
        check("period_ends_sentence", getString(R.string.setting_period_ends_sentence), Data.periodEndsSentence(this),
                pref("period_ends_sentence"));
        text(getString(R.string.setting_period_ends_sentence_explained));
        check("dev_builds", getString(R.string.setting_dev_builds), Update.dev(this),
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton b, boolean on) {
                        Update.setDev(MainActivity.this, on);
                    }
                });
        text(getString(R.string.setting_dev_builds_explained));

        section(getString(R.string.tts_heading));
        String engine = Settings.Secure.getString(getContentResolver(), "tts_default_synth");
        int n = Data.voices(this).size();
        text(n == 0 ? getString(R.string.summary_none)
                : getString(getPackageName().equals(engine) ? R.string.summary_default : R.string.summary_not_default, n));
        button("tts", getString(R.string.open_tts_settings), new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                try {
                    startActivity(new Intent("com.android.settings.TTS_SETTINGS"));
                } catch (ActivityNotFoundException e) {
                    startActivity(new Intent(Settings.ACTION_SETTINGS));
                }
            }
        });

        section(getString(R.string.heading_macintalk));
        text(getString(R.string.macintalk_explained));
    }

    private CompoundButton.OnCheckedChangeListener pref(final String key) {
        return new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton b, boolean on) {
                Data.prefs(MainActivity.this).edit().putBoolean(key, on).apply();
            }
        };
    }

    // ---------------------------------------------------------------- jobs

    private void enqueueFirmware(Firmware.Build b) {
        ImportService.enqueue(this, new ImportService.Job("firmware", b.key, b.nice));
        refreshPage();
    }

    private ImportService.Job currentOrQueued(String kind, String arg) {
        ImportService.Job c = ImportService.current();
        if (c != null && c.is(kind, arg)) return c;
        return ImportService.pending(kind, arg) ? new ImportService.Job(kind, arg, arg) : null;
    }

    /** What a job is doing: its step while it runs, "waiting" before. */
    private String step(ImportService.Job job) {
        ImportService.Job c = ImportService.current();
        if (c != null && c.is(job.kind, job.arg)) {
            String s = ImportService.status();
            return s != null && !s.isEmpty() ? s : getString(R.string.import_starting);
        }
        return getString(R.string.waiting);
    }

    /**
     * A job's progress bar, under its Stop button. The labels stay put while
     * it runs; the bar moves by 1% and TalkBack reports it its own way.
     */
    private void jobBar(final String kind, final String arg, String name) {
        final ProgressBar bar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);
        bar.setContentDescription(name);
        bar.setTag("bar:" + kind + ":" + arg);
        body.addView(bar);
        Live l = new Live() {
            @Override
            public void update() {
                ImportService.Job c = ImportService.current();
                boolean running = c != null && c.is(kind, arg);
                double f = running ? ImportService.fraction() : 0;
                bar.setIndeterminate(running && f < 0);
                int p = (int) (Math.max(0, f) * 100);
                if (bar.getProgress() != p) bar.setProgress(p);
            }
        };
        l.update();
        live.add(l);
    }

    /** A Stop button whose label follows the job's step (a few times per job, not every percent). */
    private void stepLabel(final Button b, final ImportService.Job job, final int format, final String name) {
        live.add(new Live() {
            @Override
            public void update() {
                String label = getString(format, name, step(job));
                if (!label.contentEquals(b.getText())) b.setText(label);
            }
        });
    }

    private String jobState() {
        ImportService.Job c = ImportService.current();
        return (c != null ? c.kind + ":" + c.arg : "") + "/" + ImportService.queued() + "/" + ImportService.errors().size();
    }

    @Override
    public void onImportStatus(boolean busy, String message, double fraction, String finished, String error) {
        if (finished != null || error != null || !jobState().equals(jobState)) {
            refreshPage();
            return;
        }
        for (Live l : live) l.update();
    }

    private void pick(int code, String type) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType(type);
        try {
            startActivityForResult(i, code);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, R.string.no_file_picker, Toast.LENGTH_LONG).show();
        }
    }

    @Override
    protected void onActivityResult(int code, int result, Intent data) {
        super.onActivityResult(code, result, data);
        if (result != RESULT_OK || data == null || data.getData() == null) return;
        String uri = data.getData().toString();
        if (code == PICK_IPSW) ImportService.enqueue(this, new ImportService.Job("ipsw", uri, getString(R.string.the_ipsw)));
        else if (code == PICK_PACK) ImportService.enqueue(this, new ImportService.Job("pack", uri, getString(R.string.the_pack)));
    }

    // ---------------------------------------------------------------- controls

    interface Choice {
        void chose(int index);
    }

    /** Remembers which control TalkBack is on; gives tabs their role and position. */
    private final class Delegate extends View.AccessibilityDelegate {
        private final String role;
        private final int index, count;

        Delegate() {
            this(null, 0, 0);
        }

        Delegate(String role, int index, int count) {
            this.role = role;
            this.index = index;
            this.count = count;
        }

        @Override
        public void sendAccessibilityEvent(View host, int type) {
            if (type == AccessibilityEvent.TYPE_VIEW_ACCESSIBILITY_FOCUSED && host.getTag() instanceof String) {
                focusedTag = (String) host.getTag();
            }
            // a choice reports its selection when a page is built ("All versions" read out on opening a tab);
            // only a change made on it is worth saying
            if (type == AccessibilityEvent.TYPE_VIEW_SELECTED && host instanceof Spinner && !host.isAccessibilityFocused()) return;
            super.sendAccessibilityEvent(host, type);
        }

        @Override
        public void onInitializeAccessibilityNodeInfo(View host, AccessibilityNodeInfo info) {
            super.onInitializeAccessibilityNodeInfo(host, info);
            if (role == null) return;
            // the extra TalkBack reads as the role (what AndroidX's setRoleDescription sets)
            info.getExtras().putCharSequence("AccessibilityNodeInfo.roleDescription", role);
            info.setCollectionItemInfo(AccessibilityNodeInfo.CollectionItemInfo.obtain(0, 1, index, 1, false,
                    host.isSelected()));
            info.setSelected(host.isSelected());
        }
    }

    private <T extends View> T add(T v, String tag) {
        v.setTag(tag != null ? tag : "auto:" + autoTag++);
        v.setAccessibilityDelegate(new Delegate());
        body.addView(v);
        return v;
    }

    void section(String title) {
        TextView t = Ui.heading(this, body, title);
        body.removeView(t);
        add(t, "h:" + title);
    }

    TextView text(String s) {
        TextView t = Ui.text(this, body, s);
        body.removeView(t);
        return add(t, null);
    }

    Button button(String tag, String label, View.OnClickListener l) {
        Button b = Ui.button(this, body, label, l);
        body.removeView(b);
        b.setTag(tag);
        b.setAccessibilityDelegate(new Delegate());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Ui.dp(this, 4);
        b.setGravity(android.view.Gravity.START | android.view.Gravity.CENTER_VERTICAL);
        body.addView(b, lp);
        return b;
    }

    CheckBox check(String tag, String label, boolean on, CompoundButton.OnCheckedChangeListener l) {
        CheckBox cb = new CheckBox(this);
        cb.setText(label);
        cb.setTextSize(16);
        cb.setChecked(on);
        cb.setOnCheckedChangeListener(l);
        return add(cb, tag);
    }

    EditText edit(String tag, String label, String value, boolean multiline) {
        TextView l = new TextView(this);
        l.setText(label);
        l.setTextSize(16);
        l.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        body.addView(l);
        EditText e = new EditText(this);
        e.setText(value);
        e.setTextSize(16);
        e.setHint(label);
        if (Build.VERSION.SDK_INT >= 26) e.setTooltipText(label);
        e.setContentDescription(null);
        if (multiline) e.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        e.setId(View.generateViewId());
        l.setLabelFor(e.getId());
        return add(e, tag);
    }

    void choice(String tag, String label, List<String> options, int selected, final Choice c) {
        TextView l = new TextView(this);
        l.setText(label);
        l.setTextSize(16);
        l.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        body.addView(l);
        Spinner s = new Spinner(this);
        ArrayAdapter<String> a = new ArrayAdapter<>(this, android.R.layout.simple_spinner_item, options);
        a.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        s.setAdapter(a);
        s.setSelection(selected, false);
        s.setId(View.generateViewId());
        l.setLabelFor(s.getId());
        s.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override
            public void onItemSelected(AdapterView<?> p, View v, int i, long id) {
                c.chose(i);
            }

            @Override
            public void onNothingSelected(AdapterView<?> p) {}
        });
        add(s, tag);
    }

    private void a11yWalk(View v, String act) {
        if (v instanceof ViewGroup) {
            for (int i = 0; i < ((ViewGroup) v).getChildCount(); i++) a11yWalk(((ViewGroup) v).getChildAt(i), act);
            return;
        }
        AccessibilityNodeInfo n = v.createAccessibilityNodeInfo();
        CharSequence d = n.getContentDescription() != null ? n.getContentDescription() : n.getText();
        if (act != null && act.startsWith("focus|") && d != null && d.toString().contains(act.substring(6))) {
            v.performAccessibilityAction(AccessibilityNodeInfo.ACTION_ACCESSIBILITY_FOCUS, null);
        }
        StringBuilder acts = new StringBuilder();
        for (AccessibilityNodeInfo.AccessibilityAction x : n.getActionList()) {
            if (x.getLabel() == null) continue;
            acts.append(" [").append(x.getLabel()).append(']');
            if (act != null && d != null && act.equals(x.getLabel() + "|" + act.substring(act.indexOf('|') + 1))
                    && d.toString().contains(act.substring(act.indexOf('|') + 1))
                    && act.startsWith(x.getLabel() + "|")) {
                android.util.Log.d("CVA11Y", "performing " + x.getLabel() + " on " + d);
                v.performAccessibilityAction(x.getId(), null);
                act = null;
            }
        }
        android.util.Log.d("CVA11Y", n.getClassName() + ": " + d + (n.isEnabled() ? "" : " (dimmed)") + acts);
    }

    // ---------------------------------------------------------------- for the Dictionaries tab (DictionaryEditor)

    LinearLayout body() { return body; }

    /** Adds controls into container instead of the page (a part rebuilt by itself, like search results). */
    void into(LinearLayout container, Runnable r) {
        LinearLayout keep = body;
        body = container;
        try {
            r.run();
        } finally {
            body = keep;
        }
    }

    String focusedTag() { return focusedTag; }

    void noteFocus(String tag) { focusedTag = tag; }

    private String[] dictRoute() { return tab == DICTIONARIES ? route() : null; }

    boolean onDictionaryRoot() { return tab == DICTIONARIES && route() == null; }

    boolean onPublishingPage() {
        String[] r = dictRoute();
        return r != null && r[0].equals("publishing");
    }

    boolean onSignInPage() {
        String[] r = dictRoute();
        return r != null && r[0].equals("signin");
    }

    void showDictionaries() {
        if (tab != DICTIONARIES) switchTab(DICTIONARIES);
    }

    /** Says text in a voice through the app's own engine, with the dictionary entries given (.dic text). */
    void speakPreview(VoiceInfo v, String text, String entries) {
        speakPreview(v, text, entries, null);
    }

    /** Says text, then (when given) after a sentence's pause, then. */
    void speakPreview(VoiceInfo v, String text, String entries, String then) {
        if (!ttsReady) {
            Toast.makeText(this, R.string.not_ready, Toast.LENGTH_SHORT).show();
            return;
        }
        Voice voice = null;
        Set<Voice> all = tts.getVoices();
        if (all != null) for (Voice x : all) if (x.getName().equals(v.androidName())) voice = x;
        if (voice == null) voice = new Voice(v.androidName(), v.locale, Voice.QUALITY_NORMAL, Voice.LATENCY_LOW, false, null);
        tts.setVoice(voice);
        tts.setSpeechRate(1f);
        Bundle params = new Bundle();
        params.putString(TtsService.PREVIEW_ENTRIES, entries == null ? "" : entries);
        tts.speak(text, TextToSpeech.QUEUE_FLUSH, params, "preview");
        if (then != null) {
            tts.playSilentUtterance(250, TextToSpeech.QUEUE_ADD, "preview-pause");
            Bundle none = new Bundle();
            none.putString(TtsService.PREVIEW_ENTRIES, "");
            tts.speak(then, TextToSpeech.QUEUE_ADD, none, "preview-then");
        }
    }

    private static String join(List<String> parts, String sep) {
        StringBuilder b = new StringBuilder();
        for (String p : parts) {
            if (b.length() > 0) b.append(sep);
            b.append(p);
        }
        return b.toString();
    }
}
