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
    @State private var rules: [PronunciationRules.Info] = []
    @State private var tryText = ""

    /// Voices that can have rules: on the device, not MacinTalk (which never had any).
    private var voices: [VoiceItem] {
        library.items.filter { $0.entry != nil && $0.kind != .macinTalk }
            .sorted { ($0.language, $0.name, $0.version.number) < ($1.language, $1.name, $1.version.number) }
    }
    private var voice: VoiceItem? { voices.first { $0.id == chosen } ?? voices.first { $0.language.hasPrefix("en-US") } ?? voices.first }

    private var shown: [PronunciationRules.Info] {
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()
        guard !q.isEmpty else { return rules }
        return rules.filter { $0.pattern.lowercased().contains(q) || $0.replacement.lowercased().contains(q) }
    }

    var body: some View {
        Form {
            Section {
                Picker("Voice", selection: Binding(get: { voice?.id ?? "" }, set: { chosen = $0; reload() })) {
                    ForEach(voices) { v in
                        Text("\(v.name) (\(v.version.name), \(v.kindName)), \(VoiceItem.languageName(v.language))").tag(v.id)
                    }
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
                TextField("Text to try", text: $tryText)
                Button("Speak It") { speak() }.disabled(tryText.isEmpty || voice == nil)
                if !rules.isEmpty, rules.contains(where: \.off) {
                    Button("Turn All Rules Back On") { setAll(false) }
                }
            } header: { Text("Try it") }
            Section {
                if shown.isEmpty {
                    Text(rules.isEmpty ? "This voice has no pronunciation rules, or they're turned off in its settings." : "No matches")
                }
                ForEach(shown) { r in
                    Toggle(isOn: Binding(get: { !r.off }, set: { on in set(r, off: !on) })) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(r.pattern).font(.body.monospaced())
                            Text("becomes \u{201c}\(r.replacement)\u{201d}" + (r.caseless ? ", any case" : "")
                                 + (r.file.hasPrefix("pack-") ? ", newer rules" : ""))
                                .font(.footnote).foregroundStyle(.secondary)
                        }
                    }
                    .accessibilityLabel("\(r.pattern), becomes \(r.replacement)")
                }
            } header: {
                Text(rules.isEmpty ? "Rules" : "\(rules.count) rules, \(rules.filter(\.off).count) off")
            }
        }
        .formStyle(.grouped)
        .navigationTitle("Pronunciation Rules")
        .onAppear(perform: reload)
    }

    private func reload() {
        guard let v = voice, let e = v.entry else { rules = []; return }
        // every rule the voice has, whatever its "Apple's pronunciation rules" switch says
        var s = library.settings
        s.rules = true
        s.rulesOverride = [:]
        rules = PronunciationRules.rules(forVoiceKey: e.key, identifier: v.id, language: v.language, settings: s)?.infos ?? []
    }

    private func set(_ r: PronunciationRules.Info, off: Bool) {
        guard let v = voice?.entry else { return }
        PronunciationRules.setOff(r, off, voiceKey: thisVoiceOnly ? v.key : nil)
        reload()
    }

    private func setAll(_ off: Bool) {
        guard let v = voice?.entry else { return }
        for r in rules where r.off != off {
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
