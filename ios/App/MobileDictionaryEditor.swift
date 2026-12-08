#if os(iOS)
import SwiftUI

/// The iPhone and iPad Dictionaries tab (Nico's design, 2026-11-14): the desktop editors' conventions in iOS form.
/// A file picker and a searchable list of entries; double-tap edits an entry, and Preview, Remove and Restore the
/// community's are VoiceOver actions (swipe actions too). The entry sheet has the NVDA dialog's order: pattern,
/// replacement with Insert Phoneme, case, type, then a test text and Preview; Cancel and Save. While the tab is
/// open the voices use no dictionary (CommunityDictionary.editing), so plain reading is the "without" preview.
struct MobileDictionariesTab: View {
    @Environment(VoiceLibrary.self) private var library
    @Environment(\.scenePhase) private var phase
    @AppStorage("dictionaries.file") private var chosenFile = ""
    @State private var query = ""
    @State private var rows: [DictionaryStore.Row] = []
    @State private var editing: EditTarget?
    @State private var showSource = false
    @State private var fetching = false
    @State private var fetched: (String, String)?

    struct EditTarget: Identifiable {
        let id = UUID()
        let row: DictionaryStore.Row?
    }

    private var files: [String] { DictionariesTab.files(library) }
    private var file: String { files.contains(chosenFile) ? chosenFile : (files.first ?? "en.dic") }
    private var voices: [VoiceItem] { DictionariesTab.voices(for: file, in: library) }

    private var shown: [DictionaryStore.Row] {
        let q = query.trimmingCharacters(in: .whitespaces).lowercased()
        guard !q.isEmpty else { return rows }
        return rows.filter { $0.entry.pattern.lowercased().contains(q) || $0.entry.replacement.lowercased().contains(q) }
    }

    var body: some View {
        NavigationStack {
            List {
                Section {
                    NavigationLink("Pronunciation Rules") { RulesEditor() }
                } footer: {
                    Text("Apple's rules each voice applies to the text; turn single rules off.")
                }
                Section {
                    Picker("Dictionary", selection: Binding(get: { file }, set: { chosenFile = $0; reload() })) {
                        ForEach(files, id: \.self) { Text(DictionariesTab.fileTitle($0)).tag($0) }
                    }
                } footer: {
                    Text("While this tab is open the voices use no dictionary, so you hear words as they read them by themselves. Your own entries work even with the community dictionaries off.")
                }
                Section(shown.isEmpty ? (query.isEmpty ? "No entries yet" : "No matches") : "Entries") {
                    ForEach(shown) { row in
                        MobileEntryRow(row: row, canPreview: !voices.isEmpty && row.entry.type != 1,
                                       edit: { editing = EditTarget(row: row) },
                                       preview: { preview(row.entry, $0) },
                                       remove: { change("Removed") { DictionaryStore.remove(file, key: row.entry.key) } },
                                       restore: { change("Restored") { DictionaryStore.restore(file, key: row.entry.key) } })
                    }
                }
            }
            .searchable(text: $query, prompt: "Patterns and replacements")
            .navigationTitle("Dictionaries")
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Menu {
                        Button(fetching ? "Downloading…" : "Download the Latest Dictionaries") { fetch() }.disabled(fetching)
                        Button("Source…") { showSource = true }
                        Button("Publishing…") { DictionaryPublisher.shared.open() }
                    } label: { Label("More", systemImage: "ellipsis.circle") }
                }
                ToolbarItem(placement: .primaryAction) {
                    Button { editing = EditTarget(row: nil) } label: { Label("Add Entry", systemImage: "plus") }
                }
            }
            .sheet(item: $editing) { target in
                MobileEntrySheet(file: file, row: target.row, voices: voices) { reload() }
                    .environment(library)
            }
            .sheet(isPresented: $showSource, onDismiss: reload) {
                NavigationStack {
                    SourcePage(done: { showSource = false })
                        .navigationTitle("Source")
                        .toolbar { ToolbarItem(placement: .cancellationAction) { Button("Cancel") { showSource = false } } }
                }
            }
        }
        .onAppear(perform: reload)
        .onDisappear { DictionaryPublisher.shared.leftEditor() }
        .task(id: phase) { if phase == .active { await DictionariesTab.holdEditingFlag() } }
        .alert(fetched?.0 ?? "", isPresented: Binding(get: { fetched != nil }, set: { if !$0 { fetched = nil } })) {
            Button("OK", role: .cancel) {}
        } message: {
            Text(fetched?.1 ?? "")
        }
    }

    private func reload() { rows = DictionaryStore.rows(file) }

    private func change(_ said: String, _ work: () -> Void) {
        work()
        reload()
        AccessibilityNotification.Announcement(said).post()
    }

    private func preview(_ e: DictionaryStore.Entry, _ scope: DictionaryStore.PreviewScope) {
        guard let v = voices.first, let key = v.entry?.key else { return }
        let entries = DictionaryStore.previewEntries(file, entry: e, replacing: nil,
                                                     community: library.settings.communityDictionaries, scope: scope)
        DirectPlayer.shared.tryOut(e.pattern, entries: entries, voiceKey: key, language: v.language,
                                   rules: library.rules(for: v), rulesPack: library.rulesPack(for: v), settings: library.settings)
    }

    private func fetch() {
        fetching = true
        Task {
            let r = await CommunityDictionary.fetchAllWithChanges(force: true, notify: false)
            fetching = false
            reload()
            fetched = r.changes.alert(ok: r.ok)
        }
    }
}

/// One entry: double-tap edits; Preview (alone, with the entries before it, with all), Remove and Restore the
/// community's as actions.
private struct MobileEntryRow: View {
    let row: DictionaryStore.Row
    let canPreview: Bool
    let edit: () -> Void
    let preview: (DictionaryStore.PreviewScope) -> Void
    let remove: () -> Void
    let restore: () -> Void

    private var replacement: String {
        let r = row.entry.replacement
        if r.isEmpty { return "nothing" }
        return r.contains("~~") ? "phonemes " + r.replacingOccurrences(of: "~~", with: "") : r
    }

    var body: some View {
        Button(action: edit) {
            VStack(alignment: .leading, spacing: 2) {
                Text(row.entry.pattern)
                Text("\(row.entry.replacement) · \(DictionariesTab.whose(row.origin))")
                    .font(.footnote).foregroundStyle(.secondary)
            }
        }
        .foregroundStyle(.primary)
        .swipeActions(edge: .trailing) {
            if row.origin != .removed { Button("Remove", role: .destructive, action: remove) }
            if row.origin == .changed || row.origin == .removed { Button("Restore", action: restore).tint(.green) }
        }
        .swipeActions(edge: .leading) {
            if canPreview { Button("Preview") { preview(.alone) }.tint(.blue) }
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel("\(row.entry.pattern), replaced by \(replacement), \(DictionariesTab.whose(row.origin))")
        .accessibilityAddTraits(.isButton)
        .accessibilityActions {
            if canPreview {
                Button("Preview") { preview(.alone) }
                Button("Preview with Earlier Entries") { preview(.earlier) }
                Button("Preview with All Entries") { preview(.all) }
            }
            if row.origin != .removed { Button("Remove", action: remove) }
            if row.origin == .changed || row.origin == .removed { Button("Restore the Community’s", action: restore) }
        }
    }
}

/// Adding or editing an entry.
private struct MobileEntrySheet: View {
    let file: String
    let row: DictionaryStore.Row?
    let voices: [VoiceItem]
    let saved: () -> Void
    @Environment(\.dismiss) private var dismiss
    @Environment(VoiceLibrary.self) private var library
    @State private var pattern = ""
    @State private var replacement = ""
    @State private var caseSensitive = false
    @State private var type = 2
    @State private var test = ""
    @State private var voiceKey = ""
    @State private var problem: String?
    @State private var confirmEmpty = false
    @State private var showPhonemes = false
    @State private var loaded = false

    init(file: String, row: DictionaryStore.Row?, voices: [VoiceItem], saved: @escaping () -> Void) {
        self.file = file; self.row = row; self.voices = voices; self.saved = saved
    }

    private var entry: DictionaryStore.Entry {
        DictionaryStore.Entry(pattern: pattern, replacement: replacement, caseSensitive: caseSensitive, type: type).written
    }

    private var voice: VoiceItem? { voices.first { $0.entry?.key == voiceKey } ?? voices.first }

    // Patterns and replacements are typed as they are: the keyboard's smart punctuation (curly quotes, -- as a dash)
    // is put back (a " in X-SAMPA is a stress mark; a regular expression's quotes and -- are literal). SwiftUI's
    // TextField can't turn it off.
    private func straight(_ s: String) -> String {
        var o = ""
        for c in s {
            switch c {
            case "\u{201C}", "\u{201D}", "\u{201E}": o.append("\"")
            case "\u{2018}", "\u{2019}", "\u{201A}": o.append("'")
            case "\u{2014}": o.append("--")
            default: o.append(c)
            }
        }
        return o
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    TextField("Pattern", text: $pattern)
                        .textInputAutocapitalization(.never).autocorrectionDisabled()
                        .onChange(of: pattern) { _, p in  // a whole .dic line pasted: into the fields it names
                            if let e = EntryDraft.pastedLine(p) {
                                pattern = e.pattern; replacement = e.replacement; caseSensitive = e.caseSensitive; type = e.type
                            } else if straight(p) != p { pattern = straight(p) }
                        }
                    TextField("Replacement", text: $replacement)
                        .textInputAutocapitalization(.never).autocorrectionDisabled()
                        .onChange(of: replacement) { _, r in if straight(r) != r { replacement = straight(r) } }
                    Button("Insert Phoneme…") { showPhonemes = true }.disabled(voices.isEmpty)
                    Button("Convert to Phonemes", action: convert).disabled(voice == nil)
                } footer: {
                    Text("Phonemes go between ~~ and ~~, in X-SAMPA.")
                }
                Section {
                    Toggle("Case Sensitive", isOn: $caseSensitive)
                    Picker("Type", selection: $type) {
                        Text("Whole Word").tag(2)
                        Text("Anywhere").tag(0)
                        Text("Regular Expression").tag(1)
                    }
                }
                Section {
                    TextField("Test Text", text: $test)
                    if voices.count > 1 {
                        Picker("Voice", selection: $voiceKey) {
                            ForEach(voices) { v in Text("\(v.name), \(v.version.menuName)").tag(v.entry?.key ?? "") }
                        }
                    }
                    // starts a media session: VoiceOver stays silent (no "Preview", no tap sound) so the voice is heard
                    Button("Preview") { preview(.alone) }.disabled(voices.isEmpty)
                        .accessibilityAddTraits(.startsMediaSession)
                        .accessibilityActions {
                            Button("Preview with Earlier Entries") { preview(.earlier) }
                            Button("Preview with All Entries") { preview(.all) }
                        }
                } footer: {
                    Text(voices.isEmpty ? "No voice of this language is built into the app to preview with."
                                        : "Says the test text with this entry. Its actions also preview it with the entries before it, or with the whole dictionary, in the order the voice uses them. Without it, any text is read as the voice says it, since the voices use no dictionary while this tab is open.")
                }
                if let problem {
                    Section { Text(problem).foregroundStyle(.red) }
                }
            }
            .navigationTitle(row == nil ? "Add Entry" : "Edit Entry")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) { Button("Save") { save(emptyOK: false) } }
            }
            .confirmationDialog("The replacement is empty", isPresented: $confirmEmpty, titleVisibility: .visible) {
                Button("Save Anyway") { save(emptyOK: true) }
                Button("Cancel", role: .cancel) {}
            } message: {
                Text("The voices will skip “\(pattern)” entirely. That suits things like rows of box-drawing characters, not words.")
            }
            .sheet(isPresented: $showPhonemes) {
                MobilePhonemeSheet(voiceKey: voice?.entry?.key ?? "", language: voice?.language ?? "") { x in
                    replacement = EntryDraft.inserting(x, into: replacement)
                }
                .environment(library)
            }
        }
        .onAppear {
            guard !loaded else { return }
            loaded = true
            if let e = row?.entry {
                pattern = e.pattern; replacement = e.replacement; caseSensitive = e.caseSensitive; type = e.type
                test = e.type == 1 ? "" : e.pattern
            }
            voiceKey = voices.first?.entry?.key ?? ""
        }
    }

    /// The replacement's words as phonemes, as the voice says them (no stress marks: added by hand where needed).
    private func convert() {
        guard let v = voice, let key = v.entry?.key else { return }
        let r = EntryDraft.toPhonemes(replacement, regex: type == 1) {
            VoiceEngine.xsampa(word: $0, voiceKey: key, language: v.language)
        }
        replacement = r.text
        AccessibilityNotification.Announcement(r.done == 0 ? "Nothing to convert"
            : r.left == 0 ? "Converted to phonemes. Add stress marks where needed."
            : "Converted \(r.done) words; \(r.left) stayed as they were").post()
    }

    private func preview(_ scope: DictionaryStore.PreviewScope) {
        guard let v = voice, let key = v.entry?.key else { return }
        let text = test.isEmpty ? pattern : test
        guard !text.isEmpty else { return }
        let e = entry
        let entries = e.pattern.isEmpty ? "" : DictionaryStore.previewEntries(file, entry: e, replacing: row?.entry.key,
                                                                              community: library.settings.communityDictionaries, scope: scope)
        DirectPlayer.shared.tryOut(text, entries: entries, voiceKey: key, language: v.language,
                                   rules: library.rules(for: v), rulesPack: library.rulesPack(for: v), settings: library.settings)
    }

    private func save(emptyOK: Bool) {
        let e = entry
        if let p = EntryDraft.problem(e, emptyOK: emptyOK) {
            if p == "empty" { confirmEmpty = true } else { problem = p }
            return
        }
        DictionaryStore.put(file, e, oldKey: row?.entry.key)
        saved()
        AccessibilityNotification.Announcement(row == nil ? "Added" : "Saved").post()
        dismiss()
    }
}

/// The voice's sounds with example words: double-tap inserts one; Preview (an action, or a swipe) says it.
private struct MobilePhonemeSheet: View {
    let voiceKey: String
    let language: String
    let insert: (String) -> Void
    @Environment(\.dismiss) private var dismiss
    @Environment(VoiceLibrary.self) private var library
    @State private var items: [(xsampa: String, example: String, heard: String)] = []

    var body: some View {
        NavigationStack {
            List {
                ForEach(items, id: \.xsampa) { item in
                    let label = item.example.isEmpty ? item.xsampa : "\(item.xsampa), as in \(item.example)"
                    Button(label) {
                        insert(item.xsampa)
                        AccessibilityNotification.Announcement("Inserted \(item.xsampa)").post()
                        dismiss()
                    }
                    .foregroundStyle(.primary)
                    .swipeActions(edge: .leading) {
                        Button("Preview") { PhonemePage.hear(item, voiceKey: voiceKey, library: library) }.tint(.blue)
                    }
                    .accessibilityAction(named: "Preview") { PhonemePage.hear(item, voiceKey: voiceKey, library: library) }
                }
            }
            .navigationTitle("Insert Phoneme")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } } }
            .overlay { if items.isEmpty { Text("No phonemes for this voice.").foregroundStyle(.secondary) } }
        }
        .onAppear { items = PhonemePage.sounds(key: voiceKey, language: language) }
    }
}
#endif
