import SwiftUI

/// Apple's pronunciation rules, one switch per rule (Dictionaries tab): a voice's own rules and, when "Newer
/// pronunciation rules" is on for it, the pack's. A rule turned off is listed in Dictionaries/Mine/<file>.disabled
/// (every voice with that file) or Mine/<voice>/<file>.disabled (this voice only), which every platform reads
/// (ports/host/cv_rules.h); the voice skips it from its next utterance.
struct RulesEditor: View {
    @Environment(VoiceLibrary.self) private var library
    @AppStorage("rules.voice") private var chosen = ""
    @AppStorage("rules.thisVoiceOnly") private var thisVoiceOnly = false
    @State private var query = ""
    @State private var rules: [Row] = []
    @State private var tryText = ""
    /// Worked out once (on appearing), not at every redraw: the voices, and each rule's text as shown.
    @State private var voices: [VoiceItem] = []
    @State private var voiceNames: [String: String] = [:]

    struct Row: Identifiable {
        var info: PronunciationRules.Info
        let replacement: String  // as shown (phonemes without their escapes)
        let search: String       // lowercased pattern and replacement
        var id: String { info.id }
    }

    private var voice: VoiceItem? { voices.first { $0.id == chosen } ?? voices.first { $0.language.hasPrefix("en-US") } ?? voices.first }

    private var shown: [Row] {
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()
        guard !q.isEmpty else { return rules }
        return rules.filter { $0.search.contains(q) }
    }

    var body: some View {
        List {
            Section {
                Picker("Voice", selection: Binding(get: { voice?.id ?? "" }, set: { chosen = $0; reload() })) {
                    ForEach(voices) { v in Text(voiceNames[v.id] ?? v.name).tag(v.id) }
                }
                Toggle("Changes apply to this voice only", isOn: Binding(get: { thisVoiceOnly }, set: { thisVoiceOnly = $0; reload() }))
            } footer: {
                Text(thisVoiceOnly
                     ? "A rule you turn off here stays on for other voices."
                     : "A rule you turn off here is off for every voice that has it (the same release's rules for this language, or this Mac OS X voice's own).")
            }
            Section {
                TextField("Search patterns and replacements", text: $query)
                    #if os(iOS)
                    .textInputAutocapitalization(.never)
                    #endif
                    .autocorrectionDisabled()
            }
            Section {
                if shown.isEmpty {
                    Text(rules.isEmpty ? "This voice has no pronunciation rules, or they're turned off in its settings." : "No matches")
                }
                ForEach(shown) { row in
                    let r = row.info
                    Toggle(isOn: Binding(get: { !r.off }, set: { on in set(row, off: !on) })) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(r.pattern).font(.body.monospaced())
                            Text("becomes \u{201c}\(row.replacement)\u{201d}" + (r.caseless ? ", any case" : "")
                                 + (r.file.hasPrefix("pack-") ? ", newer rules" : ""))
                                .font(.footnote).foregroundStyle(.secondary)
                        }
                    }
                    .accessibilityLabel("\(r.pattern), becomes \(row.replacement)")
                }
            } header: {
                Text(rules.isEmpty ? "Rules" : "\(rules.count) rules, \(rules.filter(\.info.off).count) off")
            }
            Section {
                TextField("Text to try", text: $tryText)
                Button("Speak It") { speak() }.disabled(tryText.isEmpty || voice == nil)
                if rules.contains(where: \.info.off) {
                    Button("Turn All Rules Back On") { setAll(false) }
                }
            } header: { Text("Try it") }
        }
                .navigationTitle("Pronunciation Rules")
        .onAppear {
            voices = library.items.filter { $0.entry != nil && $0.kind != .macinTalk }
                .sorted { ($0.language, $0.name, $0.version.number) < ($1.language, $1.name, $1.version.number) }
            voiceNames = Dictionary(uniqueKeysWithValues: voices.map {
                ($0.id, "\($0.name) (\($0.version.name), \($0.kindName)), \(VoiceItem.languageName($0.language))")
            })
            reload()
        }
    }

    /// The replacement as the dictionaries write it: Apple's phonemes (L&H+ between ESC/+ marks, or after
    /// ESC\toi=lhp\) as ~~X-SAMPA~~ in the voice's language, with their stress, syllables and word gaps
    /// (vx_lhp_span_to_xsampa), the escape left out.
    private func shownReplacement(_ r: PronunciationRules.Info) -> String {
        let esc = "\u{1b}"
        var t = r.replacement.replacingOccurrences(of: esc + "\\toi=lhp\\", with: esc + "/+")
            .replacingOccurrences(of: esc + "\\toi=orth\\", with: esc + "/+")
        var out = ""
        let lang = voice?.language ?? "en-US"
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
        guard let v = voice, let e = v.entry else { rules = []; return }
        // every rule the voice has, whatever its "Apple's pronunciation rules" switch says
        var s = library.settings
        s.rules = true
        s.rulesOverride = [:]
        let infos = PronunciationRules.rules(forVoiceKey: e.key, identifier: v.id, language: v.language, settings: s)?.infos ?? []
        rules = infos.map { i in
            let shown = shownReplacement(i)
            return Row(info: i, replacement: shown, search: (i.pattern + "\n" + shown).lowercased())
        }
    }

    private func set(_ row: Row, off: Bool) {
        guard let v = voice?.entry else { return }
        PronunciationRules.setOff(row.info, off, voiceKey: thisVoiceOnly ? v.key : nil)
        // just this row: reading every rule again would redraw the whole list
        if let i = rules.firstIndex(where: { $0.id == row.id }) { rules[i].info.off = off }
    }

    private func setAll(_ off: Bool) {
        guard let v = voice?.entry else { return }
        for r in rules.map(\.info) where r.off != off {
            PronunciationRules.setOff(r, off, voiceKey: nil)
            PronunciationRules.setOff(r, off, voiceKey: v.key)
        }
        reload()
    }

    private func speak() {
        guard let v = voice, let e = v.entry else { return }
        SamplePlayer.shared.stop()
        DirectPlayer.shared.speak(tryText, voiceKey: e.key, rate: 100, rules: library.rules(for: v),
                                  rulesPack: library.rulesPack(for: v), settings: library.settings)
    }
}
