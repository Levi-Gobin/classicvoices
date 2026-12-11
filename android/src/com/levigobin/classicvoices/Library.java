package com.levigobin.classicvoices;

import android.content.Context;

import java.io.File;
import java.io.IOException;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * What the app shows, as in the iOS, Mac, Windows and Linux apps: each
 * version's voices, the ones that are here and the ones Apple still serves,
 * and the firmware each version needs.
 */
final class Library {
    private Library() {}

    static final class Version {
        final String id, name, number;
        final boolean mac;
        final String[] firmware;  // its own voices' (iOS), or the engine and common files (Mac)

        Version(String id, String name, String number, boolean mac, String... firmware) {
            this.id = id;
            this.name = name;
            this.number = number;
            this.mac = mac;
            this.firmware = firmware;
        }

        String menuName() { return name + " (" + number + ")"; }
    }

    /** Either iOS 7 firmware: the Mavericks compacts run on 7.1.2's engine when it
     *  was imported (the only one before 0.5.0), else on 7.0.6's (vxstream.c). */
    static final String IOS7 = "ios7|ios70";

    static final Version[] VERSIONS = {
        new Version("ios3", "iOS 3", "3.1.3", false, "ios3"),
        new Version("ios4", "iOS 4", "4.3.5", false, "ios4"),
        new Version("ios5", "iOS 5", "5.1.1", false, "ios5"),
        new Version("ios6", "iOS 6", "6.1.6", false, "ios6"),
        new Version("ios70", "iOS 7", "7.0.6", false, "ios70"),
        new Version("ios7", "iOS 7.1", "7.1.2", false, "ios7"),
        new Version("ios8", "iOS 8", "8.4.1", false, "ios8"),
        new Version("ios9", "iOS 9", "9.3.5", false, "ios9"),
        new Version("ios10", "iOS 10", "10.3.4", false, "ios10"),
        new Version("siri7", "iOS 7 Siri", "7.1.2", false, "ios7"),
        new Version("siri8", "iOS 8 Siri", "8.4.1", false, "ios8"),
        new Version("siri9", "iOS 9 Siri", "9.3.5", false, "ios9"),
        new Version("siri10", "iOS 10 Siri", "10.3.4", false, "ios10"),
        new Version("mac107", "Lion", "10.7", true, "ios5", "ios6"),
        new Version("mac108", "Mountain Lion", "10.8", true, "ios6", IOS7),
        new Version("mac109", "Mavericks", "10.9", true, IOS7, "ios10"),
        new Version("mac1010", "Yosemite", "10.10", true, IOS7, "ios10"),
        new Version("mac1011", "El Capitan", "10.11", true, IOS7, "ios10"),
        new Version("mac1012", "Sierra", "10.12", true, IOS7, "ios10"),
    };

    static Version version(String id) {
        for (Version v : VERSIONS) if (v.id.equals(id)) return v;
        return null;
    }

    static List<Version> versions(boolean mac) {
        List<Version> out = new ArrayList<>();
        for (Version v : VERSIONS) if (v.mac == mac) out.add(v);
        return out;
    }

    /** One voice as the pages show it. */
    static final class Item {
        final String id;          // the voice key: "ios6/en-US", "ios6e/en-US", "mac107/Karen"
        final Version version;
        final String name, kind;  // "Samantha", "compact" / "enhanced" / "premium" / "premium and compact"
        final String language;    // "en-US"
        final boolean builtIn;    // from firmware: can't be removed
        final boolean installed;
        final long size;
        final Downloads.Item download;  // what to download, when it isn't here

        /** Firmware keys to get before it can be downloaded. */
        List<String> needs() { return download != null ? download.needs : new ArrayList<String>(); }

        Item(String id, Version version, String name, String kind, String language, boolean builtIn,
             boolean installed, long size, Downloads.Item download) {
            this.id = id;
            this.version = version;
            this.name = name;
            this.kind = kind;
            this.language = language;
            this.builtIn = builtIn;
            this.installed = installed;
            this.size = size;
            this.download = download;
        }

        String title() { return name + " (" + kind + ")"; }

        boolean here() { return builtIn || installed; }

        /** The ImportService job that downloads it. */
        String jobArg() { return download != null ? download.id() : null; }
    }

    /** Everything, here or downloadable. */
    static List<Item> items(Context c) {
        List<Item> out = new ArrayList<>();
        Map<String, String> compactNames = new HashMap<>();
        File dl = Data.downloadsDir(c);
        for (VoiceInfo v : Data.allVoices(c)) {
            String build = v.key.substring(0, v.key.indexOf('/')), rest = v.key.substring(build.length() + 1);
            if (build.matches("ios([3-9]|70|10)")) {  // built-in voices of every iOS release
                compactNames.put(build + "/" + rest, v.voice);
                out.add(new Item(v.key, version(build), v.voice, "compact", v.language, true, true, 0, null));
            } else if (build.endsWith("e")) {
                String b = build.substring(0, build.length() - 1);
                out.add(new Item(v.key, version(b), v.voice, "enhanced", v.language, false, true,
                        folderSize(new File(dl, b + "/" + rest)), null));
            } else if (build.startsWith("siri")) {  // a later release's unchanged voices are the earlier download
                out.add(new Item(v.key, version(build), v.voice, rest.endsWith("Compact") ? "compact" : "enhanced",
                        v.language, false, true, folderSize(new File(dl, Native.siriFolder(build, rest) + "/" + rest)), null));
            } else if (build.equals("ios10m")) {  // iOS 10's Mac-style voices, listed with iOS 10
                out.add(new Item(v.key, version("ios10"), v.voice, rest.endsWith("Compact") ? "compact" : "premium", v.language,
                        false, true, folderSize(new File(dl, build + "/" + rest)), null));
            } else if (version(build) != null) {
                boolean compact = rest.endsWith("Compact");
                out.add(new Item(v.key, version(build), v.voice, compact ? "compact" : "premium", v.language, false, true,
                        folderSize(new File(dl, build + "/" + rest)), null));
            }
        }
        List<Downloads.Item> more;
        try {
            more = Downloads.available(c);
            more.addAll(Downloads.needing(c));  // listed too, saying what they need
        } catch (IOException e) {
            more = new ArrayList<>();
        }
        for (Downloads.Item d : more) {
            if (d.kind.equals("enhanced")) {
                String name = compactNames.get(d.build + "/" + d.name);
                out.add(new Item(d.build + "e/" + d.name, version(d.build), name != null ? name : languageName(d.name),
                        "enhanced", d.name, false, false, d.size, d));
            } else if (d.kind.equals("siri")) {
                boolean compact = d.name.endsWith("Compact");
                boolean own10 = d.build.equals("ios10m");  // iOS 10's own Mac-style voices, listed with iOS 10
                String shown = compact ? d.name.substring(0, d.name.length() - 7) : d.name;
                if (own10) {
                    out.add(new Item(d.build + "/" + d.name, version("ios10"), shown, compact ? "compact" : "premium",
                            d.locale, false, false, d.size, d));
                    continue;
                }
                // under its release and each other one that has the recording (one download; iOS 9's are iOS 10's)
                for (String release : new String[] {"siri7", "siri8", "siri9", "siri10"}) {
                    if (!Native.siriFolder(release, d.name).equals(d.build)) continue;
                    out.add(new Item(release + "/" + d.name, version(release), shown, compact ? "compact" : "enhanced",
                            d.locale, false, false, d.size, d));
                }
            } else if (d.kind.equals("compacts")) {  // one download brings all of them
                Map<String, String> locales;
                try {
                    locales = MacCompacts.voices(c, d.build);
                } catch (IOException e) {
                    continue;
                }
                for (String folder : d.folders) {
                    out.add(new Item(d.build + "/" + folder, version(d.build), folder.substring(0, folder.length() - 7),
                            "compact", locales.get(folder), false, false, d.size, d));
                }
            } else {
                out.add(new Item(d.build + "/" + d.name, version(d.build), d.name, "premium and compact", d.locale,
                        false, false, d.size, d));
            }
        }
        return out;
    }

    /** key: a firmware, or IOS7. */
    static boolean firmwareImported(Context c, String key) {
        for (String k : key.split("\\|")) if (Data.hasEngine(c, k)) return true;
        return false;
    }

    /** The firmware to get for a requirement: of the two iOS 7 ones 7.0.6, which also has the iOS 7 voices. */
    static String suggested(String key) { return key.equals(IOS7) ? "ios70" : key; }

    /** The firmware to get (suggested keys) before a version's voices speak. */
    static List<String> missing(Context c, Version v) {
        List<String> out = new ArrayList<>();
        if (needsVoices(c, v)) { out.add(v.id); return out; }
        for (String f : v.firmware) if (!firmwareImported(c, f)) out.add(suggested(f));
        return out;
    }

    /** iOS 7.1 and 10: 7.1.2 and 10.3.4 were imported as engines only before; again, for their voices. */
    static boolean needsVoices(Context c, Version v) {
        if (!v.id.equals("ios7") && !v.id.equals("ios10")) return false;
        String[] langs = new File(Data.voicesDir(c), v.id + "/TTSResources").list();
        if (langs != null) for (String l : langs) if (new File(Data.voicesDir(c), v.id + "/TTSResources/" + l + "/broker.hdr").isFile()) return false;
        return true;
    }

    static boolean ready(Context c, Version v) {
        if (needsVoices(c, v)) return false;
        for (String f : v.firmware) if (!firmwareImported(c, f)) return false;
        return !v.mac || new File(Data.voicesDir(c), (v.id.startsWith("mac101") ? "mac109" : v.id) + "/common").isDirectory();
    }

    static boolean fastCode(Context c, String build) {
        return new File(Data.nativeDir(c), "cvnative_" + build + ".so").isFile();
    }

    /** "English (United States)", in the phone's language; Fiona's "en-scotland" is Scottish English. */
    static String languageName(String tag) {
        Locale l = VoiceInfo.toLocale(tag);
        if (!l.getVariant().isEmpty()) return l.getDisplayLanguage() + " (Scotland)";
        return l.getDisplayName();
    }

    /** Grouping key: "en-US" and "en_US" are the same language. */
    static String languageKey(String tag) {
        return VoiceInfo.toLocale(tag).toString();
    }

    static List<Item> filter(List<Item> all, boolean mac, String versionId, String languageKey) {
        List<Item> out = new ArrayList<>();
        for (Item i : all) {
            if (i.version == null || i.version.mac != mac) continue;
            if (versionId != null && !versionId.equals("all") && !i.version.id.equals(versionId)) continue;
            if (languageKey != null && !languageKey(i.language).equals(languageKey)) continue;
            out.add(i);
        }
        return out;
    }

    /** Across both tabs and every version: by name, language or version. */
    static List<Item> search(List<Item> all, String query) {
        List<Item> out = new ArrayList<>();
        String q = query.trim().toLowerCase(Locale.getDefault());
        if (q.isEmpty()) return out;
        for (Item i : all) {
            if (i.name.toLowerCase(Locale.getDefault()).contains(q)
                    || languageName(i.language).toLowerCase(Locale.getDefault()).contains(q)
                    || i.version.name.toLowerCase(Locale.getDefault()).contains(q)) out.add(i);
        }
        return out;
    }

    /** Deletes a downloaded voice (a Mac voice's premium and compact go together). */
    static void remove(Context c, Item it) {
        File dl = Data.downloadsDir(c);
        String rest = it.id.substring(it.id.indexOf('/') + 1);
        if (!it.version.mac) {
            Firmware.deleteTree(new File(dl, it.version.id + "/" + rest));
        } else {
            String base = rest.endsWith("Compact") ? rest.substring(0, rest.length() - 7) : rest;
            Firmware.deleteTree(new File(dl, it.version.id + "/" + base));
            Firmware.deleteTree(new File(dl, it.version.id + "/" + base + "Compact"));
        }
        Data.refresh(c);
    }

    /** Every voice of a language ("de", "zh-TW"), built-in or downloaded; imports leave it out from now on. */
    static void removeLanguage(Context c, String language) {
        File voices = Data.voicesDir(c), dl = Data.downloadsDir(c);
        for (Item it : items(c)) {
            if (!it.here() || !Languages.sameLanguage(it.language, language)) continue;
            String rest = it.id.substring(it.id.indexOf('/') + 1);
            if (it.builtIn) Firmware.deleteTree(new File(voices, it.version.id + "/TTSResources/" + rest));
            else if (!it.version.mac) Firmware.deleteTree(new File(dl, it.version.id + "/" + rest));
            else {
                String base = rest.endsWith("Compact") ? rest.substring(0, rest.length() - 7) : rest;
                Firmware.deleteTree(new File(dl, it.version.id + "/" + base));
                Firmware.deleteTree(new File(dl, it.version.id + "/" + base + "Compact"));
            }
        }
        java.util.Set<String> wanted = Languages.wanted(c);
        java.util.Set<String> keep = new java.util.TreeSet<>(wanted != null ? wanted : java.util.Arrays.asList(Languages.ALL));
        java.util.Iterator<String> i = keep.iterator();
        while (i.hasNext()) {
            String l = i.next();
            if (l.equals(language) || Languages.base(l).equals(language)) i.remove();
        }
        Languages.setWanted(c, keep);
        Data.refresh(c);
    }

    static long folderSize(File f) {
        if (f.isFile()) return f.length();
        long n = 0;
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) n += folderSize(k);
        return n;
    }

    /** "12.3 MB": one decimal place, decimal units, as in the other apps. */
    static String size(long bytes) {
        double v = Math.max(bytes, 0);
        if (v >= 1e9) return String.format(Locale.getDefault(), "%.1f GB", v / 1e9);
        if (v >= 1e6) return String.format(Locale.getDefault(), "%.1f MB", v / 1e6);
        if (v >= 1e3) return String.format(Locale.getDefault(), "%.1f KB", v / 1e3);
        return (long) v + " bytes";
    }
}
