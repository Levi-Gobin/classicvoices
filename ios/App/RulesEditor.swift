import SwiftUI

/// Apple's pronunciation rules, one switch per rule (Dictionaries tab): a voice's own rules and, when "Newer
/// pronunciation rules" is on for it, the pack's. A rule turned off is listed in Dictionaries/Mine/<file>.disabled
/// (every voice with that file) or Mine/<voice>/<file>.disabled (this voice only), which every platform reads
/// (ports/host/cv_rules.h); the voice skips it from its next utterance.
struct RulesEditor: View {
    @Environment(VoiceLibrary.self) private var library
    // The scope: four choices, each narrowed by the ones above it ("" is any)
    @AppStorage("rules.scope.language") private var language = ""
    @AppStorage("rules.scope.dialect") private var dialect = ""
    @AppStorage("rules.scope.version") private var version = ""
    @AppStorage("rules.voice") private var chosen = ""
    @AppStorage("rules.thisVoiceOnly") private var thisVoiceOnly = false
    @State private var query = ""
    @State private var rules: [Row] = []
    @State private var loading = false
    @State private var loadID = 0
    @State private var tryText = ""
    /// Worked out once (on appearing), not at every redraw: the voices, and each rule's text as shown.
    @State private var voices: [VoiceItem] = []
    @State private var voiceNames: [String: String] = [:]

    struct Row: Identifiable {
        var info: PronunciationRules.Info
        let replacement: String  // as shown (phonemes without their escapes)
        let search: String       // lowercased pattern and replacement
        let versions: String     // the versions in the scope that have it, when the scope has several
        var id: String { info.id }
    }

    private static func primary(_ code: String) -> String { String(code.split(separator: "-").first ?? Substring(code)) }

    // Each choice's options: what the voices left by the choices above it have
    private var byLanguage: [VoiceItem] { language.isEmpty ? voices : voices.filter { Self.primary($0.language) == language } }
    private var byDialect: [VoiceItem] { dialect.isEmpty ? byLanguage : byLanguage.filter { $0.language == dialect } }
    private var byVersion: [VoiceItem] { version.isEmpty ? byDialect : byDialect.filter { $0.version.id == version } }
    private var languages: [String] { Array(Set(voices.map { Self.primary($0.language) })).sorted { VoiceItem.languageName($0) < VoiceItem.languageName($1) } }
    private var dialects: [String] { Array(Set(byLanguage.map(\.language))).sorted { VoiceItem.languageName($0) < VoiceItem.languageName($1) } }
    private var versions: [VoiceVersion] {
        let have = Set(byDialect.map(\.version.id))
        return VoiceVersion.all.filter { have.contains($0.id) }
    }
    /// The one voice chosen, when one is
    private var voice: VoiceItem? { chosen.isEmpty ? nil : byVersion.first { $0.id == chosen } }
    /// The voices the scope covers
    private var scoped: [VoiceItem] { voice.map { [$0] } ?? byVersion }

    private var shown: [Row] {
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()
        guard !q.isEmpty else { return rules }
        return rules.filter { $0.search.contains(q) }
    }

    private var summary: String {
        let n = scoped.count
        if let v = voice { return "Showing rules for \(voiceNames[v.id] ?? v.name)." }
        return "Showing rules for \(n) voice\(n == 1 ? "" : "s")" + (language.isEmpty ? " in all languages." : ".")
    }

    var body: some View {
        List {
            Section {
                Picker("Language", selection: Binding(get: { language }, set: { language = $0; dialect = ""; chosen = ""; normalize(); reload() })) {
                    Text("Any language").tag("")
                    ForEach(languages, id: \.self) { Text(VoiceItem.languageName($0)).tag($0) }
                }
                Picker("Dialect", selection: Binding(get: { dialect }, set: { dialect = $0; chosen = ""; normalize(); reload() })) {
                    Text("Any dialect").tag("")
                    ForEach(dialects, id: \.self) { Text(VoiceItem.languageName($0)).tag($0) }
                }
                Picker("Version", selection: Binding(get: { version }, set: { version = $0; chosen = ""; normalize(); reload() })) {
                    Text("Any version").tag("")
                    ForEach(versions) { Text($0.platform == .iOS ? $0.name : "Mac OS X \($0.name)").tag($0.id) }
                }
                Picker("Voice", selection: Binding(get: { voice?.id ?? "" }, set: { chosen = $0; reload() })) {
                    Text("Any voice").tag("")
                    ForEach(byVersion) { v in Text(voiceNames[v.id] ?? v.name).tag(v.id) }
                }
                if voice != nil {
                    Toggle("This voice only", isOn: Binding(get: { thisVoiceOnly }, set: { thisVoiceOnly = $0; reload() }))
                }
            } header: {
                Text("Scope")
            } footer: {
                Text(summary + " " + (voice != nil && thisVoiceOnly
                     ? "Rules turned off here stay on for other voices."
                     : "Rules turned off here are turned off for every voice that has them."))
            }
            Section {
                TextField("Search", text: $query)
                    #if os(iOS)
                    .textInputAutocapitalization(.never)
                    #endif
                    .autocorrectionDisabled()
            }
            Section {
                if loading && rules.isEmpty {
                    Text("Loading rules…")
                } else if shown.isEmpty {
                    Text(rules.isEmpty ? "No pronunciation rules." : "No matches")
                }
                ForEach(shown) { row in
                    let r = row.info
                    let detail = "replaced with \u{201c}\(row.replacement)\u{201d}" + (r.caseless ? ", case insensitive" : "")
                        + (r.file.hasPrefix("pack-") ? ", newer rules" : "") + (row.versions.isEmpty ? "" : ", in \(row.versions)")
                    Toggle(isOn: Binding(get: { !r.off }, set: { on in set(row, off: !on) })) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(r.pattern).font(.body.monospaced())
                            Text(detail).font(.footnote).foregroundStyle(.secondary)
                        }
                    }
                    .accessibilityLabel("\(r.pattern), \(detail)")
                }
            } header: {
                Text(rules.isEmpty ? "Rules" : "\(rules.count) \(rules.count == 1 ? "rule" : "rules"), \(rules.filter(\.info.off).count) off")
            }
            Section {
                TextField("Test text", text: $tryText)
                Button("Speak") { speak() }.disabled(tryText.isEmpty || tryVoice == nil)
                if rules.contains(where: \.info.off) {
                    Button("Turn On All Rules") { setAll(false) }
                }
            } header: { Text("Test") } footer: {
                if voice == nil, let v = tryVoice { Text("Spoken by \(voiceNames[v.id] ?? v.name). To use another voice, choose one under Scope.") }
            }
        }
        .navigationTitle("Pronunciation Rules")
        .onAppear {
            voices = library.items.filter { $0.entry != nil && $0.kind != .macinTalk }
                .sorted { ($0.language, $0.name, $0.version.number) < ($1.language, $1.name, $1.version.number) }
            voiceNames = Dictionary(uniqueKeysWithValues: voices.map {
                ($0.id, "\($0.name) (\($0.version.name), \($0.kindName)), \(VoiceItem.languageName($0.language))")
            })
            if language.isEmpty && dialect.isEmpty && version.isEmpty && chosen.isEmpty && voices.contains(where: { $0.language == "en-US" }) {
                language = "en"; dialect = "en-US"  // a first visit: the US English rules rather than all 4,000
            }
            normalize()
            reload()
        }
    }

    /// Drops a choice its list no longer offers (a voice deleted, say), so a stale one doesn't narrow the list.
    private func normalize() {
        if !language.isEmpty && !languages.contains(language) { language = "" }
        if !dialect.isEmpty && !dialects.contains(dialect) { dialect = "" }
        if !version.isEmpty && !versions.contains(where: { $0.id == version }) { version = "" }
        if !chosen.isEmpty && !byVersion.contains(where: { $0.id == chosen }) { chosen = "" }
    }

    /// The voice Speak It uses: the one chosen, else the scope's first (US English first)
    private var tryVoice: VoiceItem? { voice ?? scoped.first { $0.language == "en-US" } ?? scoped.first }

    /// The replacement as the dictionaries write it: Apple's phonemes (L&H+ between ESC/+ marks, or after
    /// ESC\toi=lhp\) as ~~X-SAMPA~~ in the voice's language, with their stress, syllables and word gaps
    /// (vx_lhp_span_to_xsampa), the escape left out.
    nonisolated private static func shownReplacement(_ r: PronunciationRules.Info, language lang: String) -> String {
        let esc = "\u{1b}"
        var t = r.replacement.replacingOccurrences(of: esc + "\\toi=lhp\\", with: esc + "/+")
            .replacingOccurrences(of: esc + "\\toi=orth\\", with: esc + "/+")
        var out = ""
        while let open = t.range(of: esc + "/+") {
            out += t[..<open.lowerBound]
            let rest = t[open.upperBound...]
            let close = rest.range(of: esc + "/+")
            let symbols = String(close.map { rest[..<$0.lowerBound] } ?? rest)
            if let c = vx_lhp_span_to_xsampa(symbols, lang) {
                out += "~~" + String(cString: c) + "~~"
                free(c)
            } else {
                out += symbols
            }
            t = close.map { String(rest[$0.upperBound...]) } ?? ""
        }
        return (out + t).replacingOccurrences(of: esc, with: "")
    }

    private func reload() {
        let targets = scoped.compactMap { v in v.entry.map { (key: $0.key, id: v.id, language: v.language, version: v.version) } }
        let one = voice != nil
        var s = library.settings
        s.rules = true  // every rule the voices have, whatever their "Apple's pronunciation rules" switch says
        s.rulesOverride = [:]
        let settings = s
        loadID += 1
        let ticket = loadID
        loading = true
        Task.detached(priority: .userInitiated) {
            // each rule once, with the versions that have it, in the order first met
            var order: [String] = []
            var found: [String: (info: PronunciationRules.Info, language: String, versions: [VoiceVersion])] = [:]
            for t in targets {
                let infos = PronunciationRules.rules(forVoiceKey: t.key, identifier: t.id, language: t.language, settings: settings)?.infos ?? []
                for i in infos {
                    if var f = found[i.id] {
                        if !f.versions.contains(t.version) { f.versions.append(t.version); found[i.id] = f }
                    } else {
                        var info = i
                        // with several voices, a rule is off when it's off everywhere (the voices' own lists aside)
                        if !one { info.off = PronunciationRules.disabledIDs(file: i.file, voiceKey: nil)[i.ruleID] != nil }
                        found[i.id] = (info, t.language, [t.version])
                        order.append(i.id)
                    }
                }
            }
            let several = Set(targets.map(\.version)).count > 1
            let rows = order.compactMap { id -> Row? in
                guard let f = found[id] else { return nil }
                let shown = Self.shownReplacement(f.info, language: f.language)
                let names = several ? VoiceVersion.all.filter { f.versions.contains($0) }
                    .map { $0.platform == .iOS ? $0.name : "Mac OS X \($0.name)" }.joined(separator: ", ") : ""
                return Row(info: f.info, replacement: shown, search: (f.info.pattern + "\n" + shown).lowercased(), versions: names)
            }
            await MainActor.run {
                guard ticket == loadID else { return }  // a newer scope was chosen meanwhile
                rules = rows
                loading = false
            }
        }
    }

    private func set(_ row: Row, off: Bool) {
        PronunciationRules.setOff(row.info, off, voiceKey: voice != nil && thisVoiceOnly ? voice?.entry?.key : nil)
        // just this row: reading every rule again would redraw the whole list
        if let i = rules.firstIndex(where: { $0.id == row.id }) { rules[i].info.off = off }
    }

    private func setAll(_ off: Bool) {
        for r in rules.map(\.info) where r.off != off {
            PronunciationRules.setOff(r, off, voiceKey: nil)
            if let k = voice?.entry?.key { PronunciationRules.setOff(r, off, voiceKey: k) }
        }
        reload()
    }

    private func speak() {
        guard let v = tryVoice, let e = v.entry else { return }
        SamplePlayer.shared.stop()
        DirectPlayer.shared.speak(tryText, voiceKey: e.key, rate: 100, rules: library.rules(for: v),
                                  rulesPack: library.rulesPack(for: v), settings: library.settings)
    }
}
