import AVFoundation
import os

let log = Logger(subsystem: "com.levigobin.ClassicVoices", category: "synth")

private final class BundleMarker {}

#if os(macOS)
let appGroup = "7WV49AN2BX.com.levigobin.ClassicVoices"  // team-prefixed groups need no portal setup on macOS
#else
/// Sideloading tools rename App Groups when they re-sign the app with
/// someone's own Apple ID. AltStore and SideStore list the new names under
/// ALTAppGroups in Info.plist; others (Sideloadly) only put them in the
/// provisioning profile they embed, so read that too. The extension looks at
/// the containing app as well.
let appGroup: String = {
    let fallback = "group.com.levigobin.ClassicVoices"
    var bundles = [Bundle.main.bundleURL]
    if Bundle.main.bundleURL.pathExtension == "appex" {  // X.app/PlugIns/Synth.appex
        bundles.append(Bundle.main.bundleURL.deletingLastPathComponent().deletingLastPathComponent())
    }
    let pick = { (groups: [String]) in groups.first { $0.contains("ClassicVoices") } ?? groups[0] }
    for url in bundles {
        if let groups = Bundle(url: url)?.infoDictionary?["ALTAppGroups"] as? [String], !groups.isEmpty {
            return pick(groups)
        }
    }
    for url in bundles {
        if let groups = profileAppGroups(url.appendingPathComponent("embedded.mobileprovision")), !groups.isEmpty {
            return pick(groups)
        }
    }
    return fallback
}()

/// App Groups granted by a provisioning profile (a signed plist).
func profileAppGroups(_ url: URL) -> [String]? {
    guard let data = try? Data(contentsOf: url),
          let start = data.range(of: Data("<?xml".utf8)),
          let end = data.range(of: Data("</plist>".utf8), in: start.lowerBound..<data.endIndex),
          let plist = try? PropertyListSerialization.propertyList(from: data[start.lowerBound..<end.upperBound], format: nil) as? [String: Any],
          let ents = plist["Entitlements"] as? [String: Any] else { return nil }
    return (ents["com.apple.security.application-groups"] as? [String])?.filter { !$0.contains("*") }
}
#endif

/// Voices from each bundled firmware (Voices/<build>/ inside the Synth
/// extension) plus enhanced voices downloaded into the App Group.
enum VoiceCatalog {
    static let builds = [("ios6", "iOS 6", "6.1.6"), ("ios5", "iOS 5", "5.1.1"),
                         ("ios4", "iOS 4", "4.3.5"), ("ios3", "iOS 3", "3.1.3"),
                         ("ios70", "iOS 7", "7.0.6"),  // iOS 7.0.6's own engine ("ios7" is 7.1.2's)
                         ("ios7", "iOS 7.1", "7.1.2"), ("ios8", "iOS 8", "8.4.1"), ("ios9", "iOS 9", "9.3.5"), ("ios10", "iOS 10", "10.3.4")]  // their voices, when imported

    /// The Downloads folder a release's enhanced voices are in: iOS 10's are iOS 9's files (one download).
    static func enhancedFolder(_ build: String) -> String { build == "ios10" ? "ios9" : build }

    /// Mac OS X releases whose Nuance voices we carry: compacts are bundled,
    /// premium voices (and the extra compacts) are downloaded.
    static let macEras = [("mac107", "Lion", "10.7"), ("mac108", "Mountain Lion", "10.8"),
                          ("mac109", "Mavericks", "10.9")]

    /// Yosemite, El Capitan, Sierra and iOS 10's Mac-style voices ("ios10m"): on iOS 10's engine with Mavericks'
    /// common data. A release's own downloads, and its voices whose recordings an earlier release brought, from
    /// that release's download (MacVoiceSources.json, tools/mac_eras.py; vxs_mac_source in core/vxstream.c).
    static let laterMacEras = [("mac1010", "Yosemite", "10.10"), ("mac1011", "El Capitan", "10.11"),
                               ("mac1012", "Sierra", "10.12"), ("ios10m", "iOS 10", "10.3.4")]

    static let macSources: [String: String] = {
        guard let url = Bundle.main.url(forResource: "MacVoiceSources", withExtension: "json"),
              let data = try? Data(contentsOf: url),
              let map = try? JSONDecoder().decode([String: String].self, from: data) else { return [:] }
        return map
    }()

    /// The later releases' Mac-style voices under base (downloads), with the bundled ones under root.
    static func laterMacVoices(in base: URL) -> [Entry] {
        guard let root, FileManager.default.fileExists(atPath: root.appendingPathComponent("ios10/voiced").path) else { return [] }
        var out: [Entry] = []
        for (era, eraName, version) in laterMacEras {
            var folders: [(String, String)] = ((try? FileManager.default.contentsOfDirectory(atPath: base.appendingPathComponent(era).path)) ?? [])
                .sorted().map { ($0, era) }
            folders += macSources.filter { $0.key.hasPrefix(era + "/") }.sorted { $0.key < $1.key }
                .map { (String($0.key.dropFirst(era.count + 1)), $0.value) }
            var listed = Set<String>()
            for (name, src) in folders where !name.hasPrefix(".") && !listed.contains(name) {
                guard let vdir = [root, base].map({ $0.appendingPathComponent(src).appendingPathComponent(name) })
                        .first(where: { FileManager.default.fileExists(atPath: $0.appendingPathComponent("broker.hdr").path) }),
                      let xml = try? String(contentsOf: vdir.appendingPathComponent("broker.hdr"), encoding: .isoLatin1),
                      let voice = tag("voice", in: xml) else { continue }
                let locale = (try? String(contentsOf: vdir.appendingPathComponent("locale"), encoding: .utf8))?
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                guard let language = nuanceLanguages[tag("langcode", in: xml) ?? ""] ?? locale else { continue }
                listed.insert(name)
                out.append(Entry(build: era, buildName: era == "ios10m" ? eraName : "Mac OS X \(eraName)", version: version,
                                 language: language, name: voice, macDir: name, premium: !name.hasSuffix("Compact")))
            }
        }
        return out
    }

    /// iOS 7's Siri voices, downloaded into <store>/siri7/<Name>[Compact]/ and
    /// spoken by 7.1.2's engine (vxstream.c open_engine).
    static let siri = (build: "siri7", name: "iOS 7 Siri", version: "7.1.2")

    /// iOS 8's, 9's and 10's Siri voices, on their own engines; the ones whose recordings that release didn't change
    /// are another release's download (vxs_siri_folder in core/vxstream.c: the voices it lists are new; iOS 9's are
    /// iOS 10's recordings).
    static let siriReleases = [(build: "siri8", name: "iOS 8 Siri", version: "8.4.1", engine: "ios8"),
                               (build: "siri9", name: "iOS 9 Siri", version: "9.3.5", engine: "ios9"),
                               (build: "siri10", name: "iOS 10 Siri", version: "10.3.4", engine: "ios10")]

    /// The Downloads folder holding a Siri voice of a release ("siri7", "siri8" or "siri10").
    static func siriFolder(_ release: String, _ folder: String) -> String { String(cString: vxs_siri_folder(release, folder)) }

    struct Entry: Hashable, Codable {
        let build: String      // "ios6" / "ios5" / "ios4" / "ios3" / "ios70", or a Mac era "mac107"
        let buildName: String  // "iOS 6" / "Lion"
        let version: String
        let language: String   // e.g. "en-US"
        let name: String       // e.g. "Samantha"
        var enhanced = false
        var macDir: String? = nil  // Mac and Siri voices: folder name, e.g. "KarenCompact" / "Karen"
        var premium = false        // Mac premium (full unit-selection) voice
        var macinTalk = false      // Apple MacinTalk voice (Tiger/Leopard/Snow Leopard)
        private var tag: String { enhanced ? build + "e" : build }
        var identifier: String {
            if let macDir { return "com.levigobin.ClassicVoices.\(build).\(macDir)" }
            return "com.levigobin.ClassicVoices.\(tag).\(language)"
        }
        var displayName: String {
            if macinTalk { return "\(name) (\(buildName))" }
            if build.hasPrefix("siri") { return "\(name) (\(buildName)\(enhanced ? " Enhanced" : ""))" }
            if macDir != nil { return "\(name) (\(buildName) \(premium ? "Premium" : "Compact"))" }
            return "\(name) (\(buildName)\(enhanced ? " Enhanced" : ""))"
        }
        var key: String { macDir.map { "\(build)/\($0)" } ?? "\(tag)/\(language)" }  // engine voice key
        /// Voices whose pitch the engine can't change: the iOS 5 and 6
        /// enhanced voices and the Lion and Mountain Lion premium voices
        /// (Vocalizer 5.2.3 unit selection). The iOS 7 enhanced voices and
        /// Mavericks premium voices (iOS 7 and 10 engines) change their pitch
        /// themselves, as every compact voice does.
        var fixedPitch: Bool {
            if macinTalk { return false }
            if macDir != nil { return premium && (build == "mac107" || build == "mac108") }
            return enhanced && (build == "ios5" || build == "ios6")
        }
    }

    /// Mac OS X MacinTalk generations (Apple's own engine, run on the x86
    /// interpreter): <root>/<gen>/{MacinTalk, SpeechDictionary, lib, Voices}.
    static let macinTalkEras = [("mt104", "Tiger", "10.4"), ("mt105", "Leopard", "10.5"),
                                ("mt106", "Snow Leopard", "10.6"), ("mt107", "Lion", "10.7")]

    /// Voices in <base>/<gen>/Voices/<Name>.SpeechVoice; the display name is
    /// the Pascal string at offset 16 of the VoiceDescription.
    static func macinTalkVoices(in base: URL) -> [Entry] {
        var out: [Entry] = []
        for (gen, genName, version) in macinTalkEras where hasMacinTalkEngine(gen) {
            let dir = base.appendingPathComponent(gen).appendingPathComponent("Voices")
            guard let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { continue }
            for folder in names.sorted() where folder.hasSuffix(".SpeechVoice") {
                let vd = dir.appendingPathComponent(folder).appendingPathComponent("Contents/Resources/VoiceDescription")
                guard let d = try? Data(contentsOf: vd), d.count > 80 else { continue }
                let len = Int(d[d.startIndex + 16])
                let name = String(decoding: d[(d.startIndex + 17)..<(d.startIndex + 17 + min(len, 63))], as: UTF8.self)
                out.append(Entry(build: gen, buildName: genName, version: version, language: "en-US",
                                 name: name.isEmpty ? String(folder.dropLast(12)) : name,
                                 macDir: String(folder.dropLast(".SpeechVoice".count)), macinTalk: true))
            }
        }
        return out
    }

    /// MacinTalk engines come with the app when it was built with them, or
    /// were added from someone's own Mac OS X files.
    static func hasBundledMacinTalk(_ gen: String) -> Bool {
        root.map { FileManager.default.fileExists(atPath: $0.appendingPathComponent("\(gen)/MacinTalk").path) } ?? false
    }

    static func hasMacinTalkEngine(_ gen: String) -> Bool {
        if hasBundledMacinTalk(gen) { return true }
        if let remote = remoteMacinTalkEngines { return remote.contains(gen) }
        return enhancedRoot.map { FileManager.default.fileExists(atPath: $0.appendingPathComponent("\(gen)/MacinTalk").path) } ?? false
    }

    /// MacinTalk engines the extension has (added files), as it reported them
    /// to the app over its message channel. nil in the extension itself.
    nonisolated(unsafe) static var remoteMacinTalkEngines: Set<String>?

    /// Nuance language codes (broker.hdr <langcode>) used by the Mac voices.
    static let nuanceLanguages = [
        "ARW": "ar-SA", "CAH": "zh-HK", "CZC": "cs-CZ", "DAD": "da-DK", "DUB": "nl-BE", "DUN": "nl-NL",
        "ENA": "en-AU", "ENE": "en-IE", "ENG": "en-GB", "ENS": "en-GB", "ENU": "en-US", "ENZ": "en-ZA",
        "ENI": "en-IN", "FIF": "fi-FI", "FRC": "fr-CA", "FRF": "fr-FR", "GED": "de-DE", "GRG": "el-GR",
        "HII": "hi-IN", "HUH": "hu-HU", "IDI": "id-ID", "ITI": "it-IT", "JPJ": "ja-JP", "KOK": "ko-KR",
        "MNC": "zh-CN", "MNT": "zh-TW", "NON": "no-NO", "PLP": "pl-PL", "PTB": "pt-BR", "PTP": "pt-PT",
        "ROR": "ro-RO", "RUR": "ru-RU", "SKS": "sk-SK", "SPE": "es-ES", "SPM": "es-MX", "SWS": "sv-SE",
        "THT": "th-TH", "TRT": "tr-TR",
    ]

    private static func tag(_ tag: String, in xml: String) -> String? {
        guard let a = xml.range(of: "<\(tag)>"), let b = xml.range(of: "</\(tag)>", range: a.upperBound..<xml.endIndex)
        else { return nil }
        return String(xml[a.upperBound..<b.lowerBound])
    }

    /// Mac voices under <base>/<era>/<VoiceDir>/broker.hdr. The downloader
    /// writes a `locale` file when the language code isn't in our table.
    static func macVoices(in base: URL) -> [Entry] {
        var out: [Entry] = []
        for (era, eraName, version) in macEras {
            let dir = base.appendingPathComponent(era)
            guard let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { continue }
            for name in names.sorted() where name != "common" && !name.hasPrefix(".") {
                let vdir = dir.appendingPathComponent(name)
                guard let xml = try? String(contentsOf: vdir.appendingPathComponent("broker.hdr"), encoding: .isoLatin1),
                      let voice = tag("voice", in: xml) else { continue }
                let code = tag("langcode", in: xml) ?? ""
                let locale = (try? String(contentsOf: vdir.appendingPathComponent("locale"), encoding: .utf8))?
                    .trimmingCharacters(in: .whitespacesAndNewlines)
                guard let language = nuanceLanguages[code] ?? locale else { continue }
                out.append(Entry(build: era, buildName: eraName, version: version, language: language, name: voice,
                                 macDir: name, premium: tag("voicemodel", in: xml)?.hasPrefix("full") ?? false))
            }
        }
        return out
    }

    /// Downloaded Siri voices under <base>/siri7/<Folder>/broker.hdr, where
    /// 7.0.6's engine is here; the downloader writes each one's `locale`.
    static func siriVoices(in base: URL) -> [Entry] {
        guard let root, FileManager.default.fileExists(atPath: root.appendingPathComponent("ios70/voiced").path) else { return [] }
        let dir = base.appendingPathComponent(siri.build)
        guard let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { return [] }
        var out: [Entry] = []
        for name in names.sorted() where !name.hasPrefix(".") {
            let vdir = dir.appendingPathComponent(name)
            guard let xml = try? String(contentsOf: vdir.appendingPathComponent("broker.hdr"), encoding: .isoLatin1),
                  let voice = tag("voice", in: xml) else { continue }
            let locale = (try? String(contentsOf: vdir.appendingPathComponent("locale"), encoding: .utf8))?
                .trimmingCharacters(in: .whitespacesAndNewlines)
            guard let language = locale ?? nuanceLanguages[tag("langcode", in: xml) ?? ""] else { continue }
            out.append(Entry(build: siri.build, buildName: siri.name, version: siri.version, language: language,
                             name: voice, enhanced: !name.hasSuffix("Compact"), macDir: name))
        }
        return out + laterSiriVoices(in: base)
    }

    /// iOS 8's, 9's and 10's Siri voices: every downloaded Siri voice whose recordings that release had.
    private static func laterSiriVoices(in base: URL) -> [Entry] {
        guard let root else { return [] }
        var out: [Entry] = []
        for r in siriReleases where FileManager.default.fileExists(atPath: root.appendingPathComponent("\(r.engine)/voiced").path) {
            for dirName in ["siri7", "siri8", "siri10"] {
                let dir = base.appendingPathComponent(dirName)
                guard let names = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { continue }
                for name in names.sorted() where !name.hasPrefix(".") && siriFolder(r.build, name) == dirName {
                    let vdir = dir.appendingPathComponent(name)
                    guard let xml = try? String(contentsOf: vdir.appendingPathComponent("broker.hdr"), encoding: .isoLatin1),
                          let voice = tag("voice", in: xml) else { continue }
                    let locale = (try? String(contentsOf: vdir.appendingPathComponent("locale"), encoding: .utf8))?
                        .trimmingCharacters(in: .whitespacesAndNewlines)
                    guard let language = locale ?? nuanceLanguages[tag("langcode", in: xml) ?? ""] else { continue }
                    out.append(Entry(build: r.build, buildName: r.name, version: r.version, language: language,
                                     name: voice, enhanced: !name.hasSuffix("Compact"), macDir: name))
                }
            }
        }
        return out
    }

    /// Directory containing one folder per build. Works from both the
    /// extension and the containing app.
    static let root: URL? = {
        let appex = Bundle.main.builtInPlugInsURL?.appendingPathComponent("Synth.appex")
        let candidates = [
            Bundle(for: BundleMarker.self).resourceURL,
            appex.flatMap { Bundle(url: $0)?.resourceURL },  // macOS: Synth.appex/Contents/Resources
            appex,
        ]
        for base in candidates.compactMap({ $0 }) {
            let dir = base.appendingPathComponent("Voices")
            if FileManager.default.fileExists(atPath: dir.appendingPathComponent("ios6/voiced").path) {
                return dir
            }
        }
        #if CV_PUBLIC
        // The released Mac app carries nothing of Apple's: the app imports the
        // engines into the App Group (MacApp/EngineImport.swift).
        if let dir = importedRoot {
            try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
            return dir
        }
        #endif
        return nil
    }()

    #if os(macOS)
    /// The released Mac app's engines and voices, as the app imported them:
    /// <group>/Voices/<build>/..., laid out as the bundled ones are.
    static var importedRoot: URL? {
        FileManager.default.containerURL(forSecurityApplicationGroupIdentifier: appGroup)?.appendingPathComponent("Voices")
    }
    /// The fast code the released Mac app builds on this Mac (cvnative_<build>.so).
    static var nativeDir: URL? {
        FileManager.default.containerURL(forSecurityApplicationGroupIdentifier: appGroup)?.appendingPathComponent("Native")
    }
    #endif

    /// The speech extension's own voice store, in its container: the app fills
    /// it over the audio unit's message channel (FileChannel), so no App Group
    /// is needed. Sideloading tools often drop that entitlement. Layout as the
    /// App Group had: <store>/<build>/<lang>/, <store>/<era>/<Voice>/,
    /// <store>/<gen>/MacinTalk ... Only the extension process has one.
    static let extensionStore: URL? = {
        guard Bundle.main.bundleURL.pathExtension == "appex",
              let base = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first
        else { return nil }
        let store = base.appendingPathComponent("EnhancedVoices")
        // No data protection: after a restart VoiceOver speaks before the first
        // unlock, when protected files can't be read (voices aren't private).
        // New files take their folder's class.
        #if os(macOS)
        try? FileManager.default.createDirectory(at: store, withIntermediateDirectories: true)
        #else
        try? FileManager.default.createDirectory(at: store, withIntermediateDirectories: true,
                                                 attributes: [.protectionKey: FileProtectionType.none])
        try? FileManager.default.setAttributes([.protectionKey: FileProtectionType.none], ofItemAtPath: store.path)
        #endif
        return store
    }()

    /// Once per folder: takes data protection off voices stored before their
    /// folder had none. Each process does the files it owns: the extension its
    /// store, the app the App Group voices of earlier versions (the store only
    /// links to those). Possible only after the first unlock; tried again
    /// until it has worked.
    static func unprotectVoices() {
        #if !os(macOS)  // a Mac has no first-unlock protection
        guard let root = extensionStore ?? legacyGroupRoot, protectedDataReadable else { return }
        let fm = FileManager.default
        let done = root.appendingPathComponent(".unprotected")
        guard fm.fileExists(atPath: root.path), !fm.fileExists(atPath: done.path) else { return }
        var failed = 0, firstFailure = "", changed = 0
        func walk(_ path: String, depth: Int) {
            if (try? fm.destinationOfSymbolicLink(atPath: path)) != nil { return }  // the other process's
            if (try? fm.attributesOfItem(atPath: path)[.protectionKey] as? FileProtectionType) != FileProtectionType.none {
                do {
                    try fm.setAttributes([.protectionKey: FileProtectionType.none], ofItemAtPath: path)
                    changed += 1
                } catch {
                    if failed == 0 { firstFailure = "\(path): \(error.localizedDescription)" }
                    failed += 1
                }
            }
            guard depth < 12, let names = try? fm.contentsOfDirectory(atPath: path) else { return }
            for n in names where n != ".unlock-probe" {  // that one must stay protected
                walk(path + "/" + n, depth: depth + 1)
            }
        }
        walk(root.path, depth: 0)
        if failed == 0 { fm.createFile(atPath: done.path, contents: nil, attributes: [.protectionKey: FileProtectionType.none]) }
        log.notice("CLASSICVOICES voices unprotected in \(root.lastPathComponent, privacy: .public): \(changed) changed, \(failed) failed \(firstFailure, privacy: .public)")
        #endif
    }

    /// Whether files protected until the first unlock can be read yet: not
    /// right after a restart. A voice scan made before then is incomplete.
    static var protectedDataReadable: Bool {
        #if os(macOS)
        return true
        #else
        guard let dir = extensionStore ?? legacyGroupRoot else { return true }
        let probe = dir.appendingPathComponent(".unlock-probe")
        if FileManager.default.fileExists(atPath: probe.path) { return (try? Data(contentsOf: probe)) != nil }
        try? Data("1".utf8).write(to: probe, options: .completeFileProtectionUntilFirstUserAuthentication)
        return true
        #endif
    }

    /// Voices downloaded by earlier versions into the App Group, when there is one.
    static var legacyGroupRoot: URL? {
        FileManager.default.containerURL(forSecurityApplicationGroupIdentifier: appGroup)?
            .appendingPathComponent("EnhancedVoices")
    }

    /// Where downloaded voices live for this process: the extension's store
    /// (which also links to the App Group's voices, see adoptLegacy), or, in
    /// the app, the App Group for the few developer tools that read files
    /// directly. App features go through VoiceStore instead.
    static var enhancedRoot: URL? { extensionStore ?? legacyGroupRoot }

    /// Extension only: make voices the App Group holds appear in the store as
    /// symbolic links, so one root serves both. Links are refreshed each time
    /// because the group container's path can change between installs.
    static func adoptLegacy() {
        guard let store = extensionStore, let group = legacyGroupRoot else { return }
        let fm = FileManager.default
        func prune(_ dir: URL, depth: Int) {
            guard let names = try? fm.contentsOfDirectory(atPath: dir.path) else { return }
            for n in names {
                let u = dir.appendingPathComponent(n)
                if let dest = try? fm.destinationOfSymbolicLink(atPath: u.path) {
                    if !fm.fileExists(atPath: dest) { try? fm.removeItem(at: u) }
                } else if depth < 3, (try? u.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true {
                    prune(u, depth: depth + 1)
                }
            }
        }
        prune(store, depth: 0)
        guard fm.fileExists(atPath: group.path) else { return }
        func link(_ from: URL, _ to: URL, depth: Int) {
            guard let names = try? fm.contentsOfDirectory(atPath: from.path) else { return }
            for n in names where !n.hasPrefix(".staging") {
                let src = from.appendingPathComponent(n), dst = to.appendingPathComponent(n)
                let srcIsDir = (try? src.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true
                if (try? dst.checkResourceIsReachable()) == true || (try? fm.destinationOfSymbolicLink(atPath: dst.path)) != nil {
                    // Both have it: look inside folders (not voices themselves).
                    if srcIsDir, depth < 3, (try? fm.destinationOfSymbolicLink(atPath: dst.path)) == nil,
                       n == "Voices" || depth < 1 || n == ".installed" {
                        link(src, dst, depth: depth + 1)
                    }
                } else {
                    try? fm.createDirectory(at: to, withIntermediateDirectories: true)
                    try? fm.createSymbolicLink(at: dst, withDestinationURL: src)
                }
            }
        }
        link(group, store, depth: 0)
    }

    static func enhancedDirectory(build: String, language: String) -> URL? {
        enhancedRoot?.appendingPathComponent(build).appendingPathComponent(language)
    }

    /// The voices of the engines in `root` (the app's own, or those the
    /// released Mac app imported: reloadBuiltIn after an import).
    static var builtIn: [Entry] {
        // Imported engines arrive while the extension runs, and every process
        // of it (the system's, the app's) has to notice: an engine is moved
        // into the root when it's complete, which changes the root's date.
        let stamp = root.flatMap { (try? FileManager.default.attributesOfItem(atPath: $0.path))?[.modificationDate] as? Date }
        scanLock.lock()
        if let builtInScan, builtInScan.stamp == stamp { scanLock.unlock(); return builtInScan.entries }
        scanLock.unlock()
        let found = scanBuiltIn()
        scanLock.lock(); builtInScan = (stamp, found); lookups = [:]; scanLock.unlock()
        return found
    }
    nonisolated(unsafe) private static var builtInScan: (stamp: Date?, entries: [Entry])?

    static func reloadBuiltIn() {
        scanLock.lock(); builtInScan = nil; lookups = [:]; scanLock.unlock()
    }

    private static func scanBuiltIn() -> [Entry] {
        guard let root else { return [] }
        var out: [Entry] = []
        for (build, buildName, version) in builds {
            let res = root.appendingPathComponent(build).appendingPathComponent("TTSResources")
            guard let langs = try? FileManager.default.contentsOfDirectory(atPath: res.path) else { continue }
            for lang in langs.sorted() {
                let broker = res.appendingPathComponent(lang).appendingPathComponent("broker.hdr")
                guard let handle = try? FileHandle(forReadingFrom: broker),
                      let head = try? handle.read(upToCount: 64),
                      let line = String(data: head, encoding: .utf8)?.split(separator: "\n").first,
                      line.hasPrefix("defaultvoice:") else { continue }
                out.append(Entry(build: build, buildName: buildName, version: version, language: lang,
                                 name: String(line.dropFirst("defaultvoice:".count))))
            }
        }
        return out + macVoices(in: root) + macinTalkVoices(in: root)
    }

    /// The extension's downloaded voices as it last reported them to the app
    /// (VoiceStore.refresh). nil in the extension itself.
    nonisolated(unsafe) static var remoteEnhanced: [Entry]? { didSet { invalidateEnhanced() } }

    /// Voices can be downloaded while we run, but scanning them reads a file
    /// per voice (tens of milliseconds, and every speech request looks voices
    /// up), so the scan is kept until a folder that holds voices changes or
    /// the store says so (invalidateEnhanced).
    static var enhanced: [Entry] {
        if let remoteEnhanced { return remoteEnhanced }
        guard let base = enhancedRoot else { return [] }
        let sig = folderStamps(base)
        scanLock.lock()
        if let c = scanned, c.stamps == sig { scanLock.unlock(); return c.entries }
        scanLock.unlock()
        let found = scanEnhanced(base)
        guard protectedDataReadable else {
            // Before the first unlock after a restart: the voices' files can't be read, so
            // this list is short. Don't keep it; once they can be, the system hears the list changed.
            scanLock.lock(); scannedLocked = true; scanLock.unlock()
            return found
        }
        scanLock.lock()
        scanned = (sig, found); lookups = [:]
        let wasLocked = scannedLocked
        scannedLocked = false
        scanLock.unlock()
        if wasLocked, Bundle.main.bundleURL.pathExtension == "appex" {
            log.notice("CLASSICVOICES voices readable after the first unlock: \(found.count) downloaded")
            AVSpeechSynthesisProviderVoice.updateSpeechVoices()
            DispatchQueue.global(qos: .utility).async { unprotectVoices() }
        }
        return found
    }

    nonisolated(unsafe) private static var scannedLocked = false

    nonisolated(unsafe) private static var scanned: (stamps: [Int], entries: [Entry])?
    /// entry(forIdentifier:) / entry(forKey:) answers for the current scan
    nonisolated(unsafe) private static var lookups: [String: Entry?] = [:]
    private static let scanLock = NSLock()

    static func invalidateEnhanced() {
        scanLock.lock(); scanned = nil; lookups = [:]; scanLock.unlock()
    }

    /// Looked up on every speech request, so remembered until the voices change.
    private static func memo(_ key: String, _ find: ([Entry]) -> Entry?) -> Entry? {
        let all = entries  // also notices changed voices, which clears `lookups`
        scanLock.lock()
        if let hit = lookups[key] { scanLock.unlock(); return hit }
        scanLock.unlock()
        let found = find(all)
        scanLock.lock(); lookups[key] = found; scanLock.unlock()
        return found
    }

    /// Modification times of the folders scanEnhanced lists (their entries
    /// appear and disappear there), with plain stat: microseconds.
    private static func folderStamps(_ base: URL) -> [Int] {
        var out: [Int] = []
        func add(_ path: String) {
            var st = stat()
            out.append(stat(path, &st) == 0 ? st.st_mtimespec.tv_sec * 1_000_000_000 + st.st_mtimespec.tv_nsec : -1)
        }
        let b = base.path
        add(b)
        for (build, _, _) in builds { add(b + "/" + build) }
        for (era, _, _) in macEras { add(b + "/" + era) }
        for (era, _, _) in laterMacEras { add(b + "/" + era) }
        add(b + "/" + siri.build)
        for r in siriReleases { add(b + "/" + r.build) }
        for (gen, _, _) in macinTalkEras { add(b + "/" + gen); add(b + "/" + gen + "/Voices") }
        return out
    }

    /// Downloaded voices under one root: <build>/<lang>/, Mac eras, MacinTalk.
    static func scanEnhanced(_ base: URL) -> [Entry] {
        var out: [Entry] = []
        for (build, buildName, version) in builds {
            let dir = base.appendingPathComponent(enhancedFolder(build))
            guard let langs = try? FileManager.default.contentsOfDirectory(atPath: dir.path) else { continue }
            for lang in langs.sorted() where !lang.hasPrefix(".") {
                let broker = dir.appendingPathComponent(lang).appendingPathComponent("broker.hdr.asset")
                guard let xml = try? String(contentsOf: broker, encoding: .isoLatin1),
                      let a = xml.range(of: "<voice>"), let b = xml.range(of: "</voice>", range: a.upperBound..<xml.endIndex)
                else { continue }
                out.append(Entry(build: build, buildName: buildName, version: version, language: lang,
                                 name: String(xml[a.upperBound..<b.lowerBound]), enhanced: true))
            }
        }
        // Downloaded Mac voices that aren't also bundled.
        let bundled = Set(builtIn.map(\.key))
        return out + (macVoices(in: base) + macinTalkVoices(in: base)).filter { !bundled.contains($0.key) }
            + siriVoices(in: base) + laterMacVoices(in: base)
    }

    static var entries: [Entry] { builtIn + enhanced }

    /// The system prefixes our identifiers with the extension's bundle ID,
    /// so match on the suffix.
    static func entry(forIdentifier id: String) -> Entry? {
        memo("id:" + id) { $0.first { id == $0.identifier || id.hasSuffix("." + $0.identifier) } }
    }

    static func entry(forKey key: String) -> Entry? { memo("key:" + key) { $0.first { $0.key == key } } }

    /// The compact version of an enhanced or premium voice, when it's here:
    /// the same firmware and language for an iOS voice, the "<Name>Compact"
    /// folder of the same release for a Mac voice. Pitch changes speak with
    /// it (see SpeechSettings.pitchFallback).
    static func compactCounterpart(of e: Entry) -> Entry? {
        guard e.fixedPitch else { return nil }
        let all = entries
        if let dir = e.macDir {
            return all.first { $0.build == e.build && $0.macDir == dir + "Compact" }
        }
        return all.first { $0.build == e.build && $0.language == e.language && !$0.enhanced && $0.macDir == nil }
    }

    static func systemVoice(for entry: Entry) -> AVSpeechSynthesisVoice? {
        AVSpeechSynthesisVoice.speechVoices().first { $0.identifier.hasSuffix(entry.identifier) }
    }

    /// Voices switched off in the app (by identifier): the system doesn't see
    /// them. The app sends the list to the extension's store (hidden.json);
    /// older versions kept it in the App Group's defaults, still read when
    /// the store has none.
    static var hiddenVoices: Set<String> {
        get {
            if let file = extensionStore?.appendingPathComponent("hidden.json"),
               let data = try? Data(contentsOf: file), let list = try? JSONDecoder().decode([String].self, from: data) {
                return Set(list)
            }
            if let cached = remoteHidden { return cached }
            return Set(UserDefaults(suiteName: appGroup)?.stringArray(forKey: "hiddenVoices") ?? [])
        }
        set {
            remoteHidden = newValue
            UserDefaults(suiteName: appGroup)?.set(newValue.sorted(), forKey: "hiddenVoices")
            if let file = extensionStore?.appendingPathComponent("hidden.json"),
               let data = try? JSONEncoder().encode(newValue.sorted()) { try? data.write(to: file) }
        }
    }
    nonisolated(unsafe) static var remoteHidden: Set<String>?

    static var providerVoices: [AVSpeechSynthesisProviderVoice] {
        let hidden = hiddenVoices
        return entries.filter { !hidden.contains($0.identifier) }.map {
            let v = AVSpeechSynthesisProviderVoice(name: $0.displayName, identifier: $0.identifier,
                                                   primaryLanguages: [$0.language],
                                                   supportedLanguages: [$0.language])
            v.version = $0.version
            if $0.enhanced { v.voiceSize = 150_000_000 }
            if $0.premium { v.voiceSize = 400_000_000 }
            return v
        }
    }
}

/// Plain text plus prosody pulled out of the SSML the system hands us.
struct SpeechJob {
    var text = ""
    var rate = 100     // percent of normal: 10...400 (MacinTalk's modern curve), Vocalizer 50...400
    var pitch = 100    // percent of normal, engine accepts 50...200
    var volume = -1    // 0...100, or -1 to leave the voice's default
    var trailingPauseMs = 0  // silence after the speech (an SSML <break> at the end)
    var markNames: [String] = []  // each <mark>'s name: ESC\mrk=N\ in the text is markNames[N]

    /// `rules` (Apple's text rules for the voice's language) are applied to
    /// the text itself, never to the prosody markup around it.
    /// `exactPitch`: pitch changes go to the engine as percents (ESC\pitchpct=N\),
    /// for MacinTalk, which goes far beyond Vocalizer's 0.56-1.58 range.
    /// `phonemes`: engine text for a <phoneme>'s IPA (and whether it comes
    /// right after a word), or nil to say the element's own text.
    static func from(ssml: String, rules: PronunciationRules? = nil, dictionary: CommunityDictionary? = nil,
                     exactPitch: Bool = false, phonemes: ((String, Bool) -> String?)? = nil) -> SpeechJob {
        let parser = SSMLParser()
        parser.rules = rules
        parser.dictionary = phonemes == nil ? nil : dictionary
        parser.exactPitch = exactPitch
        parser.phonemes = phonemes
        let xml = XMLParser(data: Data(xmlSafe(ssml).utf8))
        xml.delegate = parser
        if xml.parse() {
            var job = parser.job
            parser.assemble(into: &job)
            return job
        }
        // Not well-formed: strip anything tag-like.
        var job = SpeechJob()
        let plain = ssml.replacingOccurrences(of: "<[^>]+>", with: " ", options: .regularExpression)
        job.text = (phonemes == nil ? nil : dictionary).map { $0.speechText(plain, rules: rules, phonemes: phonemes) }
            ?? rules?.apply(plain) ?? plain
        return job
    }
}

extension SpeechJob {
    /// The request with each character XML 1.0 doesn't allow (controls other than tab, line feed and return, and
    /// U+FFFE/U+FFFF) as a space, one for one. The system puts the text into the SSML as typed, so one ESC or form
    /// feed made the whole request unreadable, and it was then said at the default rate and pitch, without its
    /// pauses and marks. The text path turns ESC into a space anyway; a typed command (\rate=200\) still
    /// works, since the engine gives it its ESC back (core/vxstream.c typed_commands).
    static func xmlSafe(_ s: String) -> String {
        func bad(_ u: Unicode.Scalar) -> Bool {
            (u.value < 0x20 && u.value != 0x09 && u.value != 0x0A && u.value != 0x0D) || u.value == 0xFFFE || u.value == 0xFFFF
        }
        guard s.unicodeScalars.contains(where: bad) else { return s }
        var out = String.UnicodeScalarView()
        for u in s.unicodeScalars { out.append(bad(u) ? " " : u) }
        return String(out)
    }
}

private final class SSMLParser: NSObject, XMLParserDelegate {
    var job = SpeechJob()
    var rules: PronunciationRules?
    var dictionary: CommunityDictionary?  // the community dictionary, applied before the rules
    var exactPitch = false
    var phonemes: ((String, Bool) -> String?)?
    // prosody currently in effect while walking the tree
    private var current = (rate: 100, pitch: 100, volume: -1)
    private var stack: [(rate: Int, pitch: Int, volume: Int)] = []
    private var captured = false
    private var spelling: [Bool] = []  // each open <say-as>: whether it spells
    private var phoneme: (ipa: String, text: String)?  // inside <phoneme>

    enum Token {
        case text(String), pause(Int), sentenceEnd, pitch(Int), rate(Int), volume(Int), spell(Bool), mark(Int)
        case phoneme(ipa: String, text: String)
        case gap  // a word break, unless there already is one
    }
    private var emittedPitch: Int?
    private var emitted = (rate: 100, volume: -1, spell: false)
    private var tokens: [Token] = []

    private func heard(_ tok: Token) -> Bool {
        switch tok {
        case .text(let t): return !t.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty
        case .phoneme: return true
        default: return false
        }
    }

    /// Build engine text with Vocalizer escapes: ESC\pause=N\, ESC\eos=1\,
    /// ESC\pitch=N\, ESC\rate=N\, ESC\vol=N\, ESC\tn=spell\, ESC\mrk=N\.
    func assemble(into job: inout SpeechJob) {
        let lastText = tokens.lastIndex(where: heard)
        let firstText = tokens.firstIndex(where: heard)
        var out = ""
        var spell = false
        for (i, tok) in tokens.enumerated() {
            if case .mark(let n) = tok { out += "\u{1b}\\mrk=\(n)\\"; continue }  // reached where it is written
            guard let first = firstText, let last = lastText, i <= last else { continue }
            if i < first {  // leading pauses add latency
                switch tok {
                case .pitch, .spell: break
                default: continue
                }
            }
            switch tok {
            case .text(let t):
                let clean = t.replacingOccurrences(of: "\u{1b}", with: " ")
                // spelled text is read as it is
                out += spell ? clean : dictionary?.speechText(clean, rules: rules, phonemes: phonemes) ?? rules?.apply(clean) ?? clean
            case .phoneme(let ipa, let text):
                let joined = out.last.map { !$0.isWhitespace && $0 != "\\" } ?? false
                if let ph = phonemes?(ipa, joined) { out += ph } else { out += spell ? text : rules?.apply(text) ?? text }
            case .pause(let ms): out += " \u{1b}\\pause=\(ms)\\ "
            case .sentenceEnd: out += " \u{1b}\\eos=1\\ "
            case .gap: if let c = out.last, !c.isWhitespace { out += " " }
            case .pitch(let p):
                out += exactPitch ? "\u{1b}\\pitchpct=\(p)\\" : "\u{1b}\\pitch=\(vxs_engine_pitch(Int32(min(p, 1000))))\\"
            case .rate(let r): out += "\u{1b}\\rate=\(min(max(r, exactPitch ? 10 : 50), 400))\\"  // MacinTalk goes slower
            case .volume(let v): out += "\u{1b}\\vol=\(min(max(v < 0 ? 80 : v, 0), 100))\\"
            case .spell(let on):
                if on != spell { out += on ? "\u{1b}\\tn=spell\\" : "\u{1b}\\tn=normal\\" }
                spell = on
            case .mark: break
            }
        }
        job.text = out.trimmingCharacters(in: .whitespacesAndNewlines)
        job.trailingPauseMs = lastText.map { tokens[($0 + 1)...].reduce(0) {
            if case .pause(let ms) = $1 { return $0 + ms }
            return $0
        } } ?? 0
    }

    static func breakMs(_ attrs: [String: String]) -> Int {
        if let t = attrs["time"]?.trimmingCharacters(in: .whitespaces).lowercased() {
            if t.hasSuffix("ms"), let v = Double(t.dropLast(2)) { return Int(v) }
            if t.hasSuffix("s"), let v = Double(t.dropLast()) { return Int(v * 1000) }
        }
        switch attrs["strength"] ?? "medium" {
        case "none": return 0
        case "x-weak": return 100
        case "weak": return 200
        case "strong": return 700
        case "x-strong": return 1000
        default: return 400
        }
    }

    func parser(_ parser: XMLParser, didStartElement name: String, namespaceURI: String?,
                qualifiedName: String?, attributes: [String: String] = [:]) {
        switch name {
        case "prosody":
            stack.append(current)
            if let r = attributes["rate"] { current.rate = Self.scale(r, base: current.rate, keywords: [
                "x-slow": 50, "slow": 75, "medium": 100, "default": 100, "fast": 150, "x-fast": 200]) }
            if let p = attributes["pitch"] { current.pitch = Self.pitchScale(p, base: current.pitch, linear: exactPitch) }
            if let v = attributes["volume"], !v.hasSuffix("dB") {
                current.volume = Self.scale(v, base: current.volume < 0 ? 80 : current.volume, keywords: [
                    "silent": 0, "x-soft": 20, "soft": 40, "medium": 60, "default": 80, "loud": 90, "x-loud": 100])
            }
        case "break":
            let ms = Self.breakMs(attributes)
            if ms > 0 { tokens.append(.pause(ms)) }
        case "mark":
            job.markNames.append(attributes["name"] ?? "")
            tokens.append(.mark(job.markNames.count - 1))
        case "say-as":
            let kind = (attributes["interpret-as"] ?? "").lowercased()
            spelling.append(["characters", "spell-out", "verbatim", "letters"].contains(kind))
        case "phoneme":
            let alphabet = (attributes["alphabet"] ?? "ipa").lowercased()
            if let ph = attributes["ph"], alphabet == "ipa" { phoneme = (ph, "") }
        default:
            break
        }
    }

    func parser(_ parser: XMLParser, didEndElement name: String, namespaceURI: String?, qualifiedName: String?) {
        if name == "prosody", let saved = stack.popLast() { current = saved }
        if name == "say-as" { _ = spelling.popLast() }
        if name == "phoneme", let ph = phoneme {
            phoneme = nil
            changes()
            tokens.append(.phoneme(ipa: ph.ipa, text: ph.text))
        }
        if name == "s" || name == "p" { tokens.append(.sentenceEnd) }
        // VoiceOver sends each item (a label, its role, a spelled letter) as
        // its own <voice>, with no space between: "In" + "list view" was read
        // as "Inlist view", "Prompt" + a spelled "i" as "Prompti".
        if name == "voice" { tokens.append(.gap) }
    }

    /// Before something heard: the prosody that changed since the last thing heard.
    private func changes() {
        if !captured {
            // The utterance's baseline is the prosody around its first text;
            // later changes go inline (VoiceOver lowers pitch for just a word or two).
            (job.rate, job.volume) = (current.rate, current.volume)
            emitted.rate = current.rate
            emitted.volume = current.volume
            captured = true
        }
        if emittedPitch != current.pitch {
            if emittedPitch != nil || current.pitch != 100 { tokens.append(.pitch(current.pitch)) }
            emittedPitch = current.pitch
        }
        if emitted.rate != current.rate { tokens.append(.rate(current.rate)); emitted.rate = current.rate }
        if emitted.volume != current.volume { tokens.append(.volume(current.volume)); emitted.volume = current.volume }
        let spell = spelling.last ?? false
        if emitted.spell != spell { tokens.append(.spell(spell)); emitted.spell = spell }
    }

    func parser(_ parser: XMLParser, foundCharacters string: String) {
        if phoneme != nil { phoneme!.text += string; return }  // said only if the IPA can't be
        if !string.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { changes() }
        if case .text(let prev)? = tokens.last {
            tokens[tokens.count - 1] = .text(prev + string)
        } else {
            tokens.append(.text(string))
        }
    }

    /// Pitch changes are taken as fractions of an octave, which is how they
    /// sound with Apple's own voices: VoiceOver on macOS sends -40% / -100% /
    /// +50% (iOS sends -15%), and a linear factor made -40% sound far too low.
    /// "+12%" / "-40%" -> base * 2^(n/100), clamped to the engine's range.
    /// `linear`: "+N%" as a plain multiple (MacinTalk); otherwise as a power
    /// of two, as Vocalizer voices have always taken VoiceOver's changes.
    static func pitchScale(_ raw: String, base: Int, linear: Bool = false) -> Int {
        let s = raw.trimmingCharacters(in: .whitespaces).lowercased()
        let keywords = ["x-low": 60, "low": 80, "medium": 100, "default": 100, "high": 120, "x-high": 140]
        if let k = keywords[s] { return k }
        var factor = 1.0
        // macOS sends [[pbas P]] (say) as a plain multiple,
        // +(2^((P - 51.18) / 12) - 1) * 100%, so pbas 127 is +7883%. Read as a
        // power of two it overflowed past +102400% (pbas 171) and fell back to
        // the normal pitch; the power of two is capped now.
        if s.hasSuffix("%"), let n = Double(s.dropLast()) {
            if s.hasPrefix("+") || s.hasPrefix("-") { factor = linear ? 1 + n / 100 : pow(2, min(n, 1000) / 100) }
            else { factor = n / 100 }
        } else if s.hasSuffix("st"), let n = Double(s.dropLast(2)) {
            factor = pow(2, min(max(n, -48), 96) / 12)  // semitones
        } else if let n = Double(s) {
            factor = n
        }
        guard factor.isFinite else { return base }
        // Vocalizer's own range (0.56-1.58) is applied where its escape is
        // written; MacinTalk takes far more (clamped at pbas 127 in the engine).
        return Int((Double(base) * min(max(factor, 0.25), 10000)).rounded())
    }

    /// "150%", "+20%", "-10%", "1.5", or a keyword -> percent.
    static func scale(_ raw: String, base: Int, keywords: [String: Int]) -> Int {
        let s = raw.trimmingCharacters(in: .whitespaces).lowercased()
        if let k = keywords[s] { return k }
        if s.hasSuffix("%"), let n = Double(s.dropLast()) {
            return Int(((s.hasPrefix("+") || s.hasPrefix("-")) ? Double(base) * (1 + n / 100) : n).rounded())
        }
        if let n = Double(s) { return Int((Double(base) * n).rounded()) }
        return base
    }
}

/// One engine stream shared by everything in the process.
final class VoiceEngine {
    static let shared = VoiceEngine()
    let stream: OpaquePointer?

    private init() {
        if let root = VoiceCatalog.root {
            #if CV_PUBLIC
            if let native = VoiceCatalog.nativeDir {
                cv_set_native_dir(native.path)
                cv_mt_load_native(native.path)
            }
            #endif
            stream = vxs_create(root.path)
            if let enhanced = VoiceCatalog.enhancedRoot { vxs_set_asset_root(stream, enhanced.path) }
            if let cache = Self.cacheDir { vxs_set_cache_dir(stream, cache.path) }
        } else {
            log.error("voice resources not found in bundle")
            stream = nil
        }
    }

    /// Where the engine keeps what it learns about each voice between sessions (how it spells characters among
    /// words): this process's own Caches folder (the speech extension's container), made if it isn't there.
    private static var cacheDir: URL? {
        guard let base = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first else { return nil }
        let dir = base.appendingPathComponent("Classic Voices", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        return FileManager.default.fileExists(atPath: dir.path) ? dir : nil
    }

    /// `fallbackKey`: the compact voice that speaks the parts whose pitch
    /// isn't normal (VoiceCatalog.compactCounterpart), or nil. `rulesPack`:
    /// Apple's later pronunciation pack for the voice's language
    /// (PronunciationRules.newerPack), whose dictionary the engine loads, or
    /// nil for the voice as it shipped. Its rules come with `job`'s text.
    func speak(_ job: SpeechJob, voiceKey: String, fallbackKey: String? = nil, rulesPack: String? = nil,
               resetCommands: Bool = true, twentyFourHour: Bool = true, modernRate: Bool = true,
               steadyPauses: Bool = true, spellingPauses: Bool = false, spellLowercase: Bool = false,
               parenPauses: Bool = true, sentencePause: Int = 1, periodEndsSentence: Bool = false) {
        guard let stream else { return }
        vxs_set_rules_pack(stream, rulesPack)
        vxs_set_steady_pauses(stream, steadyPauses ? 1 : 0)
        vxs_set_spelling_pauses(stream, spellingPauses ? 1 : 0)
        vxs_set_spell_lowercase(stream, spellLowercase ? 1 : 0)
        vxs_set_paren_pauses(stream, parenPauses ? 1 : 0)
        vxs_set_sentence_pause(stream, Int32(sentencePause))
        vxs_set_period_ends_sentence(stream, periodEndsSentence ? 1 : 0)
        vxs_set_mt_reset(stream, resetCommands ? 1 : 0)
        vxs_set_mt_24_hour(stream, twentyFourHour ? 1 : 0)
        vxs_set_mt_modern_rate(stream, modernRate ? 1 : 0)
        vxs_start_with_fallback(stream, voiceKey, fallbackKey, job.text, Int32(job.rate), Int32(job.pitch),
                                Int32(job.volume), Int32(job.trailingPauseMs))
    }

    func cancel() {
        if let stream { vxs_cancel(stream) }
    }

    /// Engine text that says the IPA in a voice (core/vxphonemes.c), or nil when it can't.
    static func phonemeText(key: String, language: String, ipa: String, joined: Bool = false) -> String? {
        guard let root = VoiceCatalog.root?.path,
              let p = vx_phoneme_text(root, VoiceCatalog.enhancedRoot?.path, key, language, ipa, joined ? 1 : 0) else { return nil }
        defer { free(p) }
        return String(cString: p)
    }

    /// IPA for X-SAMPA, or nil when it isn't X-SAMPA.
    static func ipa(xsampa: String) -> String? {
        guard let p = vx_xsampa_to_ipa(xsampa, strlen(xsampa), nil) else { return nil }
        defer { free(p) }
        return String(cString: p)
    }

    static func hasVowel(ipa: String) -> Bool { vx_ipa_has_vowel(ipa) != 0 }

    /// A stream of its own for Convert to Phonemes (the shared one may be speaking).
    nonisolated(unsafe) private static var converter: OpaquePointer? = {
        guard let root = VoiceCatalog.root else { return nil }
        let s = vxs_create(root.path)
        if let enhanced = VoiceCatalog.enhancedRoot { vxs_set_asset_root(s, enhanced.path) }
        return s
    }()

    /// How the voice says a word, as X-SAMPA (no stress marks), or nil.
    static func xsampa(word: String, voiceKey: String, language: String) -> String? {
        guard let s = converter, let p = vxs_text_xsampa(s, voiceKey, language, word) else { return nil }
        defer { free(p) }
        return String(cString: p)
    }

    func preload(_ voiceKey: String, rulesPack: String? = nil) {
        guard let stream else { return }
        vxs_set_rules_pack(stream, rulesPack)
        vxs_preload(stream, voiceKey)
    }
}
