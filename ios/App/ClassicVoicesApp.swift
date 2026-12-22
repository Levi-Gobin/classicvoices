import AVFoundation
import SwiftUI

@main
struct ClassicVoicesApp: App {
    #if canImport(UIKit)
    @UIApplicationDelegateAdaptor private var appDelegate: AppDelegate
    #elseif os(macOS)
    @NSApplicationDelegateAdaptor private var macDelegate: MacAppDelegate
    #endif

    init() {
        #if os(macOS)
        // Dictionary patterns and replacements are typed as they are: no curly quotes or dashes (a " in X-SAMPA is
        // a stress mark; a regular expression's quotes and -- are literal). The app's own setting, read by every
        // text field's editor; System Settings' choice stays for other apps.
        UserDefaults.standard.set(false, forKey: "NSAutomaticQuoteSubstitutionEnabled")
        UserDefaults.standard.set(false, forKey: "NSAutomaticDashSubstitutionEnabled")
        #endif
        // `-printdicts`: the person's own dictionary entries (Dictionaries/Mine), printed, then quits (the App Group
        // folder is the app's to read, not the shell's).
        if CommandLine.arguments.contains("-printdicts") {
            if let mine = DictionaryStore.mine {
                for f in ((try? FileManager.default.contentsOfDirectory(atPath: mine.path)) ?? []).sorted() {
                    print("== \(f)")
                    print((try? String(contentsOf: mine.appendingPathComponent(f), encoding: .utf8)) ?? "")
                }
            }
            fflush(stdout)
            exit(0)
        }
        // `-fetchdicts`: fetches the community dictionaries now, as the app's button does, and prints how it went.
        if CommandLine.arguments.contains("-fetchdicts") {
            let done = DispatchSemaphore(value: 0)
            Task.detached {
                let ok = await CommunityDictionary.fetchAll(force: true)
                let files = DictionaryStore.fileNames()
                print("fetch \(ok ? "ok" : "FAILED"); files: \(files.joined(separator: " "))")
                fflush(stdout)
                done.signal()
            }
            done.wait()
            exit(0)
        }
        // `-storeinfo`: where the speech settings are read from (the extension's store, or the App Group when the
        // extension can't be reached) and what they say.
        if CommandLine.arguments.contains("-storeinfo") {
            let done = DispatchSemaphore(value: 0)
            Thread.detachNewThread {
                do { try VoiceStore.shared.refresh() } catch { print("store error: \(error.localizedDescription)") }
                let s = VoiceStore.shared.snapshot.settings
                print("mode: \(VoiceStore.shared.mode)")
                print("settings: rules=\(s.rules) newerRules=\(s.newerRules) community=\(s.communityDictionaries) spellingPauses=\(s.spellingPauses) spellLowercase=\(s.spellLowercase)")
                fflush(stdout)
                done.signal()
            }
            done.wait()
            exit(0)
        }
        // `-dictput <file> <pattern> <replacement> <case 0/1> <type> [<old pattern> <old type>]`: adds or changes one
        // of the person's entries as the editor does, then quits.
        if let i = CommandLine.arguments.firstIndex(of: "-dictput"), i + 5 < CommandLine.arguments.count {
            let a = Array(CommandLine.arguments[(i + 1)...])
            let e = DictionaryStore.Entry(pattern: a[1], replacement: a[2], caseSensitive: a[3] == "1", type: Int(a[4]) ?? 0)
            let old = a.count > 6 ? "\(Int(a[6]) ?? 0)\t\(a[5])" : nil
            DictionaryStore.put(a[0], e, oldKey: old)
            print("put \(e.line)")
            fflush(stdout)
            exit(0)
        }
        // `-import <folder>` adds Mac OS X speech files as Add from Files does, then quits.
        if let i = CommandLine.arguments.firstIndex(of: "-import"), i + 1 < CommandLine.arguments.count {
            // An absolute path, or one inside the app's Documents folder.
            let arg = CommandLine.arguments[i + 1]
            let url = arg.hasPrefix("/") ? URL(fileURLWithPath: arg)
                : FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0].appendingPathComponent(arg)
            Task.detached {
                let found = SpeechDataImport.scan([url])
                print("IMPORT found engine=\(found.engine?.path ?? "none") dictionary=\(found.dictionary != nil) libraries=\(found.libraries.map(\.lastPathComponent)) voices=\(found.voices.count) other=\(found.otherVoices)")
                do {
                    let o = try SpeechDataImport.install(found, from: [url])
                    print("IMPORT \(o.gen ?? "?"): added \(o.added); missing \(o.missing); test \(o.test ?? "-"); needsRelease \(o.needsRelease)")
                } catch {
                    print("IMPORT error: \(error.localizedDescription)")
                }
                fflush(stdout)
                exit(0)
            }
        }
        _ = VoiceLibrary.shared
        // `-macvoice <era> <name> [all|premium|compact] [one|big|small|both|keep]`: downloads that Mac OS X voice
        // (that part of it) if it isn't here, deletes as the voice page's Delete choice of that id does (keep: none),
        // and prints what the store holds for it before and after, then quits (a test).
        if let i = CommandLine.arguments.firstIndex(of: "-macvoice"), i + 2 < CommandLine.arguments.count {
            let a = Array(CommandLine.arguments[(i + 1)...])
            let era = a[0], name = a[1]
            let part = a.count > 2 ? MacDownloads.Part(rawValue: a[2]) ?? .all : .all
            let choice = a.count > 3 ? a[3] : "default"
            Task { @MainActor in
                let lib = VoiceLibrary.shared
                @MainActor func show(_ when: String) {
                    try? VoiceStore.shared.refresh()
                    lib.mac.refresh()
                    lib.rebuild()
                    let snap = VoiceStore.shared.snapshot
                    let paths = snap.paths.filter { $0.hasPrefix("\(era)/\(name)") || $0.hasPrefix("\(era)/.installed") }.sorted()
                    let items = lib.items.filter { $0.id.hasPrefix("com.levigobin.ClassicVoices.\(era).\(name)") }
                    print("MACVOICE \(when): paths \(paths.prefix(12)) markers \(snap.markers.filter { $0.key.hasPrefix(era) })")
                    for it in items { print("MACVOICE \(when): item \(it.id) state \(lib.state(it)) package \(it.macPackage?.product ?? "-") error \(lib.error(it) ?? "-")") }
                    fflush(stdout)
                }
                guard let v = MacDownloads.catalog.first(where: { $0.era == era && $0.name == name }) else {
                    print("MACVOICE no \(era) \(name) in the catalog"); exit(1)
                }
                show("before")
                if !lib.mac.installed.contains(v.id) {
                    lib.mac.download(v, part: part)
                    for _ in 0..<1200 where !lib.mac.installed.contains(v.id) && lib.mac.errors[v.id] == nil {
                        try? await Task.sleep(for: .milliseconds(500))
                        try? VoiceStore.shared.refresh()
                        lib.mac.refresh()
                    }
                    show("downloaded")
                }
                lib.rebuild()
                let ids = ["com.levigobin.ClassicVoices.\(era).\(name)", "com.levigobin.ClassicVoices.\(era).\(name)Compact"]
                guard let item = lib.items.first(where: { ids.contains($0.id) && $0.isInstalled })
                        ?? lib.items.first(where: { $0.id == ids[0] }) else {
                    print("MACVOICE no item"); exit(1)
                }
                let choices = lib.deleteChoices(item)
                print("MACVOICE choices \(choices.map(\.label)) download choices \(lib.downloadChoices(item).map(\.label))")
                if choice == "keep" { exit(0) }
                if let c = choices.first(where: { $0.id == choice }) ?? (choice == "default" ? choices.last : nil) { c.run() }
                try? await Task.sleep(for: .seconds(5))
                show("removed")
                exit(0)
            }
        }
        Task.detached {
            let imported = MacinTalkImport.run()
            if !imported.isEmpty { print("IMPORTED \(imported)"); fflush(stdout) }
        }
        if CommandLine.arguments.contains("-benchmark") { Benchmark.run() }
        if let i = CommandLine.arguments.firstIndex(of: "-latbench"), i + 1 < CommandLine.arguments.count {
            // `-latbench mt105/Alex,ios6/en-US`: first-sound times through the stream (vxs_latency_bench)
            let keys = CommandLine.arguments[i + 1].split(separator: ",").map(String.init)
            Thread.detachNewThread {
                guard let root = VoiceCatalog.root else { print("LAT no resources"); exit(1) }
                var cs = keys.map { strdup($0) }
                cs.withUnsafeMutableBufferPointer { b in
                    b.baseAddress!.withMemoryRebound(to: UnsafePointer<CChar>?.self, capacity: b.count) {
                        vxs_latency_bench(root.path, VoiceCatalog.enhancedRoot?.path, $0, Int32(keys.count))
                    }
                }
                cs.forEach { free($0) }
                print("LAT done"); fflush(stdout); exit(0)
            }
        }
        // voices earlier versions stored in the App Group: readable before the first unlock too
        DispatchQueue.global(qos: .utility).async { VoiceCatalog.unprotectVoices() }
        if CommandLine.arguments.contains("-diagnose") { Diagnose.run() }
        if CommandLine.arguments.contains("-latency") { LatencyTest.run() }
        if let i = CommandLine.arguments.firstIndex(of: "-rules"), i + 2 < CommandLine.arguments.count {
            // `-rules ios6/en-US "iOS on OS X"`: the text after Apple's rules.
            let key = CommandLine.arguments[i + 1], text = CommandLine.arguments[i + 2]
            let r = PronunciationRules.rules(forVoiceKey: key)
            print("RULES \(key): \(r?.count ?? 0) rules; [\(text)] -> [\(r?.apply(text) ?? text)]")
            fflush(stdout); exit(0)
        }
        if let i = CommandLine.arguments.firstIndex(of: "-speaktime"), i + 1 < CommandLine.arguments.count {
            SpeakTimeTest.run(CommandLine.arguments[i + 1].split(separator: ",").map(String.init))
        }
        if CommandLine.arguments.contains("-vmprobe") {
            Task.detached {
                for l in VoiceStore.shared.vmProbe() { print("VMPROBE extension: \(l)") }
                // The same in the app, for comparison.
                for l in (StoreOps(root: FileManager.default.temporaryDirectory).perform(["op": "vmprobe"])["lines"] as? [String] ?? []) { print("VMPROBE app: \(l)") }
                fflush(stdout); exit(0)
            }
        }
        if let i = CommandLine.arguments.firstIndex(of: "-storetest"), i + 1 < CommandLine.arguments.count {
            let keys = CommandLine.arguments[i + 1].split(separator: ",").map(String.init)
            Task.detached {
                for k in keys { print("STORETEST \(k): \(VoiceStore.shared.test(k) ?? "speaks")") }
                fflush(stdout); exit(0)
            }
        }
        if let i = CommandLine.arguments.firstIndex(of: "-download"), i + 1 < CommandLine.arguments.count {
            DownloadTest.run(CommandLine.arguments[i + 1].split(separator: ",").map(String.init))
        }
        if CommandLine.arguments.contains("-report") {
            Task.detached {  // after the store has answered, so the report shows it
                try? VoiceStore.shared.refresh()
                print(Diagnostics.report(downloadErrors: [:])); fflush(stdout)
            }
        }
        if let i = CommandLine.arguments.firstIndex(of: "-stress"), i + 1 < CommandLine.arguments.count {
            let a = CommandLine.arguments[i + 1].split(separator: ",").map(String.init)
            StressTest.shared.run(key: a[0], count: a.count > 1 ? Int(a[1]) ?? 300 : 300)
        }
        if let i = CommandLine.arguments.firstIndex(of: "-voicetest"), i + 1 < CommandLine.arguments.count {
            VoiceTest.run(keys: CommandLine.arguments[i + 1].split(separator: ",").map(String.init))
        }
        // Tell the system our voices exist so they show up in Settings.
        AVSpeechSynthesisProviderVoice.updateSpeechVoices()
    }

    @Environment(\.scenePhase) private var scenePhase

    var body: some Scene {
        WindowGroup { RootView() }
        #if os(macOS)
            .defaultSize(width: 760, height: 720)
        #endif
            .onChange(of: scenePhase) { _, phase in
                // downloads run in an ordinary session while the app is in front
                if phase == .active { Downloader.shared.setActive(true) }
                if phase == .background { Downloader.shared.setActive(false) }
                // Downloads that finished in the background are handed to the
                // speech extension once the app is in front again.
                if phase == .active, VoiceStore.shared.hasPending {
                    Task.detached { try? VoiceStore.shared.flush() }
                }
                if phase == .active { VoiceLibrary.shared.disc.resume() }
                // the community pronunciation dictionaries, for the speech extension (at most every 6 hours)
                if phase == .active, VoiceLibrary.shared.settings.communityDictionaries { CommunityDictionary.refreshAll() }
                #if os(iOS)
                if phase == .background { DictionaryRefresh.schedule() }
                #elseif os(macOS)
                if phase == .active { DictionaryRefresh.start() }
                #endif
            }
    }
}

#if canImport(UIKit)
final class AppDelegate: NSObject, UIApplicationDelegate {
    func application(_ application: UIApplication,
                     didFinishLaunchingWithOptions launchOptions: [UIApplication.LaunchOptionsKey: Any]? = nil) -> Bool {
        #if os(iOS)
        DictionaryRefresh.register()  // the community dictionaries' background refresh
        DictionaryNotifications.install()  // and, when asked for, a notification when they change
        #endif
        return true
    }

    /// Downloads finished while the app wasn't running.
    func application(_ application: UIApplication, handleEventsForBackgroundURLSession identifier: String,
                     completionHandler: @escaping () -> Void) {
        guard identifier == Downloader.sessionIdentifier else { return completionHandler() }
        Downloader.shared.backgroundCompletion = completionHandler
        _ = VoiceLibrary.shared
    }
}
#endif

/// What the system sees of our extension; results go to stdout.
enum Diagnose {
    static let synth = AVSpeechSynthesizer()

    /// Speak through the engine stream and list the silent gaps in the output.
    static func gaps(_ key: String, _ text: String, pause: Int32 = 500) -> String {
        guard let stream = VoiceEngine.shared.stream else { return "no stream" }
        var buf = [Float](repeating: 0, count: 22050 * 10)
        vxs_set_rules_pack(stream, nil)
        vxs_start(stream, key, text, 190, 100, -1, pause)
        var n = 0; var done: Int32 = 0
        while done == 0 && n < buf.count - 512 {
            let k = buf.withUnsafeMutableBufferPointer { vxs_read(stream, $0.baseAddress! + n, 512, &done) }
            n += k
            if k == 0 && done == 0 { usleep(300) }
        }
        guard let first = buf[..<n].firstIndex(where: { abs($0) > 0.01 }) else { return "silent" }
        var out: [String] = []; var run = 0; var w = first
        while w + 220 < n {
            let e = buf[w..<w + 220].reduce(0) { $0 + $1 * $1 } / 220
            if e < 1e-5 { run += 1 } else { if run >= 5 { out.append("\(run * 10)ms") }; run = 0 }
            w += 220
        }
        return "\(n * 1000 / 22050)ms total, gaps \(out) tail \(run * 10)ms"
    }

    static func run() {
        let eos = "\u{1b}\\eos=1\\"
        for key in ["ios6/en-US", "ios3/en-US"] {
            print("DIAG gaps \(key): Settings|Active ->", gaps(key, "Settings \(eos) Active"))
            print("DIAG gaps \(key): Classic Voices|Button ->", gaps(key, "Classic Voices \(eos) Button"))
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 2) {
            let ausp = AudioComponentDescription(componentType: kAudioUnitType_SpeechSynthesizer, componentSubType: 0,
                                                 componentManufacturer: 0, componentFlags: 0, componentFlagsMask: 0)
            var probe = ausp
            print("DIAG AudioComponentCount(ausp) = \(AudioComponentCount(&probe))")
            var it: AudioComponent? = nil
            while let next = AudioComponentFindNext(it, &probe) {
                var d = AudioComponentDescription()
                AudioComponentGetDescription(next, &d)
                var name: Unmanaged<CFString>?
                AudioComponentCopyName(next, &name)
                print("DIAG   found \(name?.takeRetainedValue() as String? ?? "?") type=\(String(format: "%08x", d.componentType)) sub=\(String(format: "%08x", d.componentSubType)) flags=\(d.componentFlags)")
                it = next
            }
            let comps = AVAudioUnitComponentManager.shared().components(matching: ausp)
            print("DIAG speech synth components: \(comps.count)")
            for c in comps { print("DIAG   \(c.manufacturerName) / \(c.name) type=\(c.typeName) sandboxSafe=\(c.isSandboxSafe)") }
            let all = AVAudioUnitComponentManager.shared().components(passingTest: { c, _ in c.name.contains("Classic") })
            print("DIAG components named Classic*: \(all.map { "\($0.name) \($0.typeName)" })")
            let ours = AVSpeechSynthesisVoice.speechVoices().filter { $0.identifier.contains("com.levigobin.ClassicVoices.ios") }
            print("DIAG system voices from us: \(ours.count) \(ours.prefix(3).map { $0.name })")
            for v in AVSpeechSynthesisVoice.speechVoices() where v.name.contains("iOS 6") {
                print("DIAG   voice \(v.name) id=\(v.identifier) lang=\(v.language)")
            }
            print("DIAG total system voices: \(AVSpeechSynthesisVoice.speechVoices().count)")
            var desc = ausp
            desc.componentSubType = 0x63766F78  // 'cvox'
            desc.componentManufacturer = 0x436C566F  // 'ClVo'
            AVAudioUnit.instantiate(with: desc, options: .loadOutOfProcess) { unit, error in
                print("DIAG instantiate out-of-process: unit=\(unit != nil) error=\(String(describing: error))")
                if let au = unit?.auAudioUnit as? AVSpeechSynthesisProviderAudioUnit {
                    print("DIAG   provider voices: \(au.speechVoices.count)")
                } else if let au = unit?.auAudioUnit {
                    print("DIAG   auAudioUnit class: \(type(of: au))")
                }
                if let e = VoiceCatalog.entries.first(where: { $0.key == "ios3/en-US" }),
                   let voice = VoiceCatalog.systemVoice(for: e) {
                    let u = AVSpeechUtterance(string: "VoiceOver on. Settings. Button.")
                    u.voice = voice
                    Diagnose.synth.speak(u)
                    print("DIAG speaking through system with \(voice.name)")
                }
                print("DIAG done")
                fflush(stdout)
            }
        }
    }
}

/// Speaks through the system (i.e. the extension, as VoiceOver does) with each
/// voice key in turn; the extension's log says what happened.
enum VoiceTest {
    static let synth = AVSpeechSynthesizer()
    static func run(keys: [String]) {
        DispatchQueue.main.asyncAfter(deadline: .now() + 2) { next(keys, 0) }
    }
    static func next(_ keys: [String], _ i: Int) {
        guard i < keys.count else { print("VOICETEST done"); fflush(stdout); return }
        let key = keys[i]
        guard let e = VoiceCatalog.entries.first(where: { $0.key == key }), let v = VoiceCatalog.systemVoice(for: e) else {
            print("VOICETEST \(key): no system voice"); next(keys, i + 1); return
        }
        let u = AVSpeechUtterance(string: "Testing \(e.name). Settings, button.")
        u.voice = v
        synth.speak(u)
        print("VOICETEST \(key): speaking"); fflush(stdout)
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) { next(keys, i + 1) }
    }
}

/// Speaks short phrases through the system with one voice as VoiceOver does,
/// cutting most of them off, at volume 0, and reports any that never start or
/// finish: `-stress mt106/Alex,500`.
final class StressTest: NSObject, AVSpeechSynthesizerDelegate {
    static let shared = StressTest()
    private let synth = AVSpeechSynthesizer()
    private var voice: AVSpeechSynthesisVoice?
    private var count = 0, started = 0, finished = 0, stalls = 0
    private var current: AVSpeechUtterance?
    private var didStart = false, didEnd = false
    private let phrases = ["Settings", "Button", "Double tap to open.", "Messages, 3 new items", "Wi-Fi, on, button",
                           "Battery 85 percent", "12:42 PM", "Mail. Inbox, 1,204 unread. Heading.", "Back",
                           "Search field. Double tap to edit.", "Selected. Classic Voices, 2 of 14.", "Control Center. 4 items.",
                           "Hello, this is a longer sentence that keeps the voice talking for a little while longer than the rest."]

    func run(key: String, count: Int) {
        self.count = count
        synth.delegate = self
        DispatchQueue.main.asyncAfter(deadline: .now() + 2) { [self] in
            guard let e = VoiceCatalog.entries.first(where: { $0.key == key }), let v = VoiceCatalog.systemVoice(for: e) else {
                print("STRESS \(key): no system voice"); fflush(stdout); return
            }
            voice = v
            step(0)
        }
    }

    private func step(_ i: Int) {
        guard i < count else {
            print("STRESS done: \(count) phrases, \(started) started, \(finished) finished, \(stalls) never started"); fflush(stdout)
            return
        }
        let u = AVSpeechUtterance(string: phrases.randomElement()!)
        u.voice = voice
        u.volume = 0
        u.rate = Float.random(in: 0.4...0.65)
        current = u
        didStart = false
        didEnd = false
        synth.speak(u)
        let cut = Int.random(in: 0..<3) > 0
        let t0 = Date()
        func check() {
            let waited = Date().timeIntervalSince(t0)
            if cut && didStart && waited > Double.random(in: 0.05...0.5) {
                synth.stopSpeaking(at: .immediate)
            } else if !(didEnd || (cut && didStart)) && waited < 10 {
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.02) { check() }
                return
            }
            if !didStart {
                stalls += 1
                print("STRESS \(i): never started after \(Int(waited)) s"); fflush(stdout)
                synth.stopSpeaking(at: .immediate)
            }
            if i % 50 == 0 { print("STRESS \(i): \(started) started, \(finished) finished, \(stalls) never started"); fflush(stdout) }
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.03) { self.step(i + 1) }
        }
        check()
    }

    func speechSynthesizer(_ s: AVSpeechSynthesizer, didStart u: AVSpeechUtterance) {
        if u === current { didStart = true }
        started += 1
    }
    func speechSynthesizer(_ s: AVSpeechSynthesizer, didFinish u: AVSpeechUtterance) {
        if u === current { didEnd = true }
        finished += 1
    }
    func speechSynthesizer(_ s: AVSpeechSynthesizer, didCancel u: AVSpeechUtterance) {
        if u === current { didEnd = true }
    }
}

/// Starts several downloads at once, as tapping Download on each would, and
/// prints their progress: `-download ios6/en-GB,mac107/041-85113,siri7/AaronCompact`.
enum DownloadTest {
    @MainActor static func run(_ ids: [String]) {
        let lib = VoiceLibrary.shared
        let had = lib.enhanced.installed.union(lib.mac.installed).union(lib.siri.installed)
        if let i = CommandLine.arguments.firstIndex(of: "-disc-scratch"), i + 1 < CommandLine.arguments.count {
            let arg = CommandLine.arguments[i + 1]   // absolute, or in the app's temporary folder
            DiscDownloads.scratch = arg.hasPrefix("/") ? URL(fileURLWithPath: arg) : FileManager.default.temporaryDirectory.appendingPathComponent(arg)
        }
        for id in ids {
            if let a = EnhancedDownloads.catalog.first(where: { $0.id == id }) { lib.enhanced.download(a) }
            else if let v = MacDownloads.catalog.first(where: { $0.id == id }) { lib.mac.download(v) }
            else if let v = SiriDownloads.catalog.first(where: { $0.id == id }) { lib.siri.download(v) }
            else if id.hasPrefix("disc:"), let v = DiscDownloads.catalog.first(where: { $0.id == id.dropFirst(5) }) { lib.disc.download(v) }
            else { print("DOWNLOAD \(id): not in the catalogs") }
        }
        Task { @MainActor in
            let start = Date()
            while true {
                try? await Task.sleep(nanoseconds: 5_000_000_000)
                let p = lib.enhanced.progress.merging(lib.mac.progress) { a, _ in a }.merging(lib.disc.progress) { a, _ in a }
                    .merging(lib.siri.progress) { a, _ in a }
                let line = p.sorted { $0.key < $1.key }.map { "\($0.key) \(Int($0.value * 100))%" }.joined(separator: ", ")
                print(String(format: "DOWNLOAD %.0fs: ", Date().timeIntervalSince(start)) + (line.isEmpty ? "all finished" : line))
                fflush(stdout)
                if p.isEmpty { break }
            }
            let errors = lib.enhanced.errors.merging(lib.mac.errors) { a, _ in a }.merging(lib.disc.errors) { a, _ in a }
                .merging(lib.siri.errors) { a, _ in a }
            print("DOWNLOAD errors: \(errors.isEmpty ? "none" : errors.description)")
            print("DOWNLOAD installed: \(ids.filter { lib.enhanced.installed.contains($0) || lib.mac.installed.contains($0) || lib.siri.installed.contains($0) })")
            // `-download-cleanup` deletes what the test added.
            if CommandLine.arguments.contains("-download-cleanup") {
                for id in ids where !had.contains(id) {
                    if let a = EnhancedDownloads.catalog.first(where: { $0.id == id }) { lib.enhanced.remove(a) }
                    if let v = MacDownloads.catalog.first(where: { $0.id == id }) { lib.mac.remove(v) }
                    if let v = SiriDownloads.catalog.first(where: { $0.id == id }) { lib.siri.remove(v) }
                }
                print("DOWNLOAD cleaned up")
            }
            print("DOWNLOAD done"); fflush(stdout)
        }
    }
}

/// Headless timing run, started with `-benchmark`; results go to stdout.
enum Benchmark {
    static func run() {
        Thread.detachNewThread {
            guard let root = VoiceCatalog.root else { print("BENCH no resources"); return }
            let long = "VoiceOver on. Settings. Button. Double tap to open. Messages, 3 new items. It is 4:15 PM on Saturday, October 10th, 2026."
            let cases: [(String, String, Int)] = [
                ("ios6/en-US", "Settings. Button.", 100),
                ("ios6/en-US", long, 100),
                ("ios6/en-US", long, 300),
                ("ios3/en-US", "Settings. Button.", 100),
                ("ios3/en-US", long, 100),
                ("ios3/en-US", long, 300),
                ("ios3/en-GB", "Hello, I'm Serena. Battery 85 percent.", 100),
                ("ios4/en-US", long, 100),
                ("ios5/en-US", long, 100),
                ("ios6e/en-US", "Settings. Button.", 100),
                ("ios6e/en-US", long, 100),
                ("ios6e/en-US", long, 300),
                ("mac107/SamanthaCompact", long, 100),
                ("mac108/SamanthaCompact", long, 100),
                ("mac109/SamanthaCompact", long, 100),
                ("mac109/SamanthaCompact", long, 300),
                ("mt105/Fred", "Settings. Button.", 100),
                ("mt105/Fred", long, 100),
                ("mt105/Vicki", long, 100),
                ("mt105/Alex", long, 100),
                ("mt105/Alex", "Settings. Button.", 100),
                ("mt105/Alex", "Back.", 100),
                ("mt105/Bells", "Hello there.", 100),
                ("mt106/Fred", long, 100),
                ("mt104/Fred", long, 100),
                ("mt104/Vicki", long, 100),
                ("mt106/Alex", long, 100),
                ("mt107/Fred", long, 100),
                ("mt107/Victoria", long, 100),
                ("mt107/Alex", long, 100),
                ("mt107/Alex", "Settings. Button.", 100),
                ("ios6/en-US", "Back.", 100),
            ].filter { c in
                // `-bench-only mt107` limits the run to keys with that prefix
                guard let i = CommandLine.arguments.firstIndex(of: "-bench-only"), i + 1 < CommandLine.arguments.count else { return true }
                return c.0.hasPrefix(CommandLine.arguments[i + 1])
            }
            // Fetch one enhanced voice exactly as the app's Download button does.
            if CommandLine.arguments.contains("-with-enhanced"),
               let a = EnhancedDownloads.catalog.first(where: { $0.build == "ios6" && $0.language == "en-US" }) {
                let sem = DispatchSemaphore(value: 0)
                Task { @MainActor in
                    let d = VoiceLibrary.shared.enhanced
                    if !d.isInstalled(a) {
                        print("BENCH downloading enhanced \(a.id) …"); fflush(stdout)
                        d.download(a)
                        while d.progress[a.id] != nil { try? await Task.sleep(nanoseconds: 200_000_000) }
                        print("BENCH download result: installed=\(d.isInstalled(a)) error=\(d.errors[a.id] ?? "none")")
                    }
                    sem.signal()
                }
                sem.wait()
            }
            let assets = VoiceCatalog.enhancedRoot?.path
            // `-bench-repeat N`: each case N times, the fastest kept (one run is noisy on a device)
            let repeats = CommandLine.arguments.firstIndex(of: "-bench-repeat").flatMap {
                $0 + 1 < CommandLine.arguments.count ? Int(CommandLine.arguments[$0 + 1]) : nil } ?? 1
            for (lang, text, rate) in cases {
                var open = 0.0, first = 0.0, total = 0.0, audio = 0.0
                var rc: Int32 = 0
                for i in 0..<max(1, repeats) {
                    var o = 0.0, f = 0.0, t = 0.0, a = 0.0
                    rc = vxs_benchmark(root.path, assets, lang, text, Int32(rate), &o, &f, &t, &a)
                    if i == 0 || t < total { open = o; first = f; total = t; audio = a }
                }
                print(String(format: "BENCH %@ rate=%d rc=%d open=%.0fms first=%.0fms total=%.0fms audio=%.0fms speed=%.1fx",
                             lang, rate, rc, open, first, total, audio, audio / max(total, 1)))
            }
            print("BENCH done")
            fflush(stdout)
        }
    }
}

/// Plays the engine directly (bypassing the system) to measure on-device speed.
final class DirectPlayer: ObservableObject {
    static let shared = DirectPlayer()
    @Published var stats = ""
    private let engine = AVAudioEngine()
    private var source: AVAudioSourceNode?

    init() {
        let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 22050, channels: 1, interleaved: false)!
        let stream = VoiceEngine.shared.stream
        let node = AVAudioSourceNode(format: format) { _, _, frameCount, data in
            let buffers = UnsafeMutableAudioBufferListPointer(data)
            let out = buffers[0].mData!.assumingMemoryBound(to: Float.self)
            var done: Int32 = 0
            let n = stream.map { vxs_read($0, out, Int(frameCount), &done) } ?? 0
            if n < Int(frameCount) { (out + n).update(repeating: 0, count: Int(frameCount) - n) }
            return noErr
        }
        source = node
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
    }

    func speak(_ text: String, voiceKey: String, rate: Int, rules: PronunciationRules? = nil, rulesPack: String? = nil,
               settings: SpeechSettings = SpeechSettings()) {
        #if !os(macOS)
        try? AVAudioSession.sharedInstance().setCategory(.playback)
        try? AVAudioSession.sharedInstance().setActive(true)
        #endif
        if !readableHere(voiceKey), let entry = VoiceCatalog.entries.first(where: { $0.key == voiceKey }),
           let voice = VoiceCatalog.systemVoice(for: entry) {
            // Downloaded into the speech extension's own store, which the app
            // can't read: the system speaks it through the extension, as
            // VoiceOver does (with the extension's rules and settings).
            let u = AVSpeechUtterance(string: text)
            u.voice = voice
            u.rate = min(AVSpeechUtteranceMaximumSpeechRate, AVSpeechUtteranceDefaultSpeechRate * Float(rate) / 100)
            systemSynth.stopSpeaking(at: .immediate)
            systemSynth.speak(u)
            stats = "Spoken through the system. This voice is stored by the speech extension."
            return
        }
        if !engine.isRunning { try? engine.start() }
        var job = SpeechJob()
        job.text = rules?.apply(text) ?? text
        job.rate = rate
        VoiceEngine.shared.speak(job, voiceKey: voiceKey, rulesPack: rulesPack, resetCommands: settings.resetCommands,
                                 twentyFourHour: settings.twentyFourHour, modernRate: settings.modernRate,
                                 steadyPauses: settings.steadyPauses, spellingPauses: settings.spellingPauses,
                                 spellLowercase: settings.spellLowercase, parenPauses: settings.parenPauses,
                                 sentencePause: settings.sentencePause,
                                 periodEndsSentence: settings.periodEndsSentence)
        stats = "Speaking…"
        DispatchQueue.global().async { [weak self] in
            guard let stream = VoiceEngine.shared.stream else { return }
            // wait for synthesis to finish, then report
            var waited = 0
            while waited < 600 {
                Thread.sleep(forTimeInterval: 0.05)
                waited += 1
                if vxs_last_audio_ms(stream) > 0 && vxs_last_synth_ms(stream) > 0 && vxs_last_first_audio_ms(stream) >= 0 { break }
            }
            let first = vxs_last_first_audio_ms(stream)
            let synth = vxs_last_synth_ms(stream)
            let audio = vxs_last_audio_ms(stream)
            let err = String(cString: vxs_last_error(stream))
            let text = String(format: "First audio %.0f ms · synthesized %.1f s of audio in %.0f ms (%.1f× real time)",
                              first, audio / 1000, synth, audio / max(synth, 1)) + (err.isEmpty ? "" : "\n\(err)")
            DispatchQueue.main.async { self?.stats = text }
        }
    }

    let systemSynth = AVSpeechSynthesizer()

    /// For the dictionary editor: says text in a voice with only `entries` (.dic lines) applied, then Apple's
    /// rules, or `engineText` as it is (a sound on its own). The voice must be readable here (`canTryOut`).
    func tryOut(_ text: String, entries: String = "", engineText: String? = nil, voiceKey: String, language: String,
                rules: PronunciationRules?, rulesPack: String?, settings: SpeechSettings) {
        #if !os(macOS)
        try? AVAudioSession.sharedInstance().setCategory(.playback)
        try? AVAudioSession.sharedInstance().setActive(true)
        #endif
        if !engine.isRunning { try? engine.start() }
        VoiceEngine.shared.cancel()
        var job = SpeechJob()
        if let engineText {
            job.text = engineText
        } else {
            let plain = text.replacingOccurrences(of: "\u{1b}", with: " ")
            let phonemes: (String, Bool) -> String? = { VoiceEngine.phonemeText(key: voiceKey, language: language, ipa: $0, joined: $1) }
            job.text = entries.isEmpty ? (rules?.apply(plain) ?? plain)
                : CommunityDictionary.fromText(entries).speechText(plain, rules: rules, phonemes: phonemes)
        }
        VoiceEngine.shared.speak(job, voiceKey: voiceKey, rulesPack: rulesPack, resetCommands: settings.resetCommands,
                                 twentyFourHour: settings.twentyFourHour, modernRate: settings.modernRate,
                                 steadyPauses: settings.steadyPauses, spellingPauses: settings.spellingPauses,
                                 spellLowercase: settings.spellLowercase, parenPauses: settings.parenPauses,
                                 sentencePause: settings.sentencePause,
                                 periodEndsSentence: settings.periodEndsSentence)
    }

    func canTryOut(_ key: String) -> Bool { readableHere(key) }

    func stop() {
        VoiceEngine.shared.cancel()
        systemSynth.stopSpeaking(at: .immediate)
    }

    /// Whether this process can read the voice's files: downloaded voices
    /// (Siri's too) live in the extension's store, and the app sees only
    /// those the App Group holds (voices downloaded by earlier versions).
    private func readableHere(_ key: String) -> Bool {
        let parts = key.split(separator: "/", maxSplits: 1).map(String.init)
        guard parts.count == 2 else { return true }
        var build = parts[0]
        // Yosemite to Sierra and iOS 10's Mac-style voices ("ios10m"): the download of the release that brought
        // the recording (vxs_mac_source)
        let later = build.hasPrefix("mac101") || build == "ios10m"
        if later { build = vxs_mac_source(key).map { String(cString: $0) } ?? build }
        if build.hasPrefix("ios") && build.hasSuffix("e") {
            build.removeLast()
        } else if !build.hasPrefix("mac") && !build.hasPrefix("siri") && !later {
            return true  // built in (and MacinTalk, which has its own paths)
        }
        let fm = FileManager.default
        if build.hasPrefix("mac"), let root = VoiceCatalog.root,
           fm.fileExists(atPath: root.appendingPathComponent(build).appendingPathComponent(parts[1]).path) { return true }
        guard let base = VoiceCatalog.enhancedRoot else { return false }
        let folder = build.hasPrefix("siri") ? VoiceCatalog.siriFolder(build, parts[1]) : build
        return fm.fileExists(atPath: base.appendingPathComponent(folder).appendingPathComponent(parts[1]).path)
    }
}

#if os(macOS)
/// Quitting from the Dictionaries tab with unpublished changes and no way to publish asks whether to sign in to
/// GitHub (Yes, No, Don't Show Again), as leaving the tab does.
final class MacAppDelegate: NSObject, NSApplicationDelegate {
    @MainActor func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        let p = DictionaryPublisher.shared
        guard DictionariesTab.isOpen, !p.canPublish, GitHub.configured, !DictionaryPublisher.dontAsk,
              !DictionaryChanges.pending().isEmpty else { return .terminateNow }
        let a = NSAlert()
        a.messageText = "Sign in to GitHub to publish your changes?"
        a.informativeText = "Your dictionary changes are stored only on this Mac until they are published."
        a.addButton(withTitle: "Yes")
        a.addButton(withTitle: "No")
        a.addButton(withTitle: "Don’t Show Again")
        switch a.runModal() {
        case .alertFirstButtonReturn:
            p.open(signIn: true)
            return .terminateCancel
        case .alertThirdButtonReturn:
            DictionaryPublisher.dontAsk = true
            return .terminateNow
        default:
            return .terminateNow
        }
    }
}
#endif
