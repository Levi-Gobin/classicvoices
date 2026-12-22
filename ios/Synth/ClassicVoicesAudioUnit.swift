import AVFoundation
import os

/// System speech-synthesis provider backed by the original iOS 6 Vocalizer engine.
public final class ClassicVoicesAudioUnit: AVSpeechSynthesisProviderAudioUnit {
    private let format = AVAudioFormat(commonFormat: .pcmFormatFloat32, sampleRate: 22050,
                                       channels: 1, interleaved: false)!
    private var outputBus: AUAudioUnitBus!
    private var busses: AUAudioUnitBusArray!

    public override init(componentDescription: AudioComponentDescription,
                         options: AudioComponentInstantiationOptions = []) throws {
        try super.init(componentDescription: componentDescription, options: options)
        outputBus = try AUAudioUnitBus(format: format)
        busses = AUAudioUnitBusArray(audioUnit: self, busType: .output, busses: [outputBus])
        VoiceCatalog.adoptLegacy()
        DispatchQueue.global(qos: .utility).async { VoiceCatalog.unprotectVoices() }
        // Warm up the most recently used voice so the first utterance is fast,
        // with the pronunciation pack it will speak with.
        let last = UserDefaults.standard.string(forKey: "lastVoiceKey") ?? "ios6/en-US"
        let lastEntry = VoiceCatalog.entry(forKey: last)
        let settings = SpeechSettings.current
        VoiceEngine.shared.preload(last, rulesPack: PronunciationRules.newerPack(
            forVoiceKey: last, identifier: lastEntry?.identifier ?? "", language: lastEntry?.language ?? "",
            settings: settings))
        // and its rules: reading a newer pack's thousands of them takes tens of milliseconds
        DispatchQueue.global(qos: .userInitiated).async {
            _ = PronunciationRules.rules(forVoiceKey: last, identifier: lastEntry?.identifier ?? "",
                                         language: lastEntry?.language ?? "", settings: settings)
        }
        log.notice("CLASSICVOICES audio unit created; root=\(VoiceCatalog.root?.path ?? "nil", privacy: .public) voices=\(VoiceCatalog.entries.count)")
    }

    public override var outputBusses: AUAudioUnitBusArray { busses }

    /// The audio unit whose request the extension's one engine is speaking. VoiceOver and an app (Classic Voices
    /// playing a sample) each have their own audio unit in this process, but share VoiceEngine.shared: another's
    /// cancel mustn't stop this one's speech, nor its render take this one's audio.
    private static let speaker = OSAllocatedUnfairLock<ObjectIdentifier?>(initialState: nil)

    /// The request being spoken and its SSML marks' names, for reporting
    /// each bookmark (ESC\mrk=N\) as the audio reaches it.
    private let marks = OSAllocatedUnfairLock<(request: AVSpeechSynthesisProviderRequest?, names: [String])>(
        initialState: (nil, []))

    private let fileChannel = FileChannel()
    public override func messageChannel(for channelName: String) -> any AUMessageChannel {
        fileChannel
    }

    public override var speechVoices: [AVSpeechSynthesisProviderVoice] {
        get {
            VoiceCatalog.invalidateEnhanced()  // the app asked the system to update the list
            let v = VoiceCatalog.providerVoices
            log.notice("CLASSICVOICES speechVoices requested -> \(v.count) voices")
            return v
        }
        set {}
    }

    /// Diagnostics: time of the current request and what the first renders looked like.
    private let requestStart = UnsafeMutablePointer<UInt64>.allocate(capacity: 1)
    private let renderLog = UnsafeMutablePointer<(UInt64, Int32, Int32)>.allocate(capacity: 8)  // (time, frames asked, frames given)
    private let renderCount = UnsafeMutablePointer<Int32>.allocate(capacity: 1)

    /// How a request's speech went (SpeechRenderStats): kept by the render block, written out when the next
    /// request comes (SpeechLog).
    private let stats = UnsafeMutablePointer<SpeechRenderStats>.allocate(capacity: 1)
    private var statsKey = ""

    /// Logs how the previous request's first renders went (given its start
    /// time and render count, taken before the new request reset them).
    private func dumpRenderLog(start: UInt64, count n: Int, renders: [(UInt64, Int32, Int32)]) {
        guard n > 0, start > 0 else { return }
        var tb = mach_timebase_info_data_t(); mach_timebase_info(&tb)
        // A render can be logged between the count reset and the new start time, so never subtract past zero.
        let ms = { (t: UInt64) in Double(t > start ? t - start : 0) * Double(tb.numer) / Double(tb.denom) / 1e6 }
        let parts = renders.map { t, asked, given in String(format: "+%.0fms ask=%d got=%d", ms(t), asked, given) }
        log.notice("CLASSICVOICES renders: \(parts.joined(separator: " | "), privacy: .public)")
    }

    public override func synthesizeSpeechRequest(_ request: AVSpeechSynthesisProviderRequest) {
        // Speech starts first; logging the previous request's renders can wait.
        let previous = (requestStart.pointee, Int(renderCount.pointee),
                        (0..<min(Int(renderCount.pointee), 8)).map { renderLog[$0] })
        let previousStats = stats.pointee, previousKey = statsKey
        renderCount.pointee = 0
        stats.pointee = SpeechRenderStats()
        SpeechLog.begin(&stats.pointee)
        requestStart.pointee = mach_absolute_time()
        let entry = VoiceCatalog.entry(forIdentifier: request.voice.identifier)
        let key = entry?.key ?? "ios6/" + (request.voice.primaryLanguages.first ?? "en-US")
        let settings = SpeechSettings.current
        let language = entry?.language ?? request.voice.primaryLanguages.first ?? ""
        let rules = PronunciationRules.rules(forVoiceKey: key, identifier: entry?.identifier ?? "", language: language,
                                             settings: settings)
        // the person's own dictionary entries always, the community's when turned on (none while the editor is open)
        let dictionary = CommunityDictionary.forVoice(key: key, language: language, community: settings.communityDictionaries)
        let job = SpeechJob.from(ssml: request.ssmlRepresentation, rules: rules, dictionary: dictionary,
                                 exactPitch: key.hasPrefix("mt")) { ipa, joined in
            VoiceEngine.phonemeText(key: key, language: language, ipa: ipa, joined: joined)
        }
        marks.withLock { $0 = (job.markNames.isEmpty ? nil : request, job.markNames) }
        let fallback = entry.flatMap { settings.pitchFallbackEnabled($0.identifier) ? VoiceCatalog.compactCounterpart(of: $0)?.key : nil }
        let pack = PronunciationRules.newerPack(forVoiceKey: key, identifier: entry?.identifier ?? "", language: language,
                                                settings: settings)
        Self.speaker.withLock { $0 = ObjectIdentifier(self) }
        VoiceEngine.shared.speak(job, voiceKey: key, fallbackKey: fallback, rulesPack: pack,
                                 resetCommands: settings.resetCommandsEnabled(entry?.identifier ?? ""),
                                 twentyFourHour: settings.twentyFourHour, modernRate: settings.modernRate,
                                 steadyPauses: settings.steadyPauses, spellingPauses: settings.spellingPauses,
                                 spellLowercase: settings.spellLowercase, parenPauses: settings.parenPauses,
                                 sentencePause: settings.sentencePause,
                                 periodEndsSentence: settings.periodEndsSentence)
        dumpRenderLog(start: previous.0, count: previous.1, renders: previous.2)
        if !previousKey.isEmpty { SpeechLog.add(key: previousKey, start: previous.0, stats: previousStats) }
        statsKey = key
        log.notice("CLASSICVOICES request \(key, privacy: .public) fallback=\(fallback ?? "-", privacy: .public) newer=\(pack != nil) rate=\(job.rate) pitch=\(job.pitch) pause=\(job.trailingPauseMs) text=[\(job.text.replacingOccurrences(of: "\u{1b}", with: "<ESC>"), privacy: .public)] ssml=\(request.ssmlRepresentation, privacy: .public)")
        if UserDefaults.standard.string(forKey: "lastVoiceKey") != key {
            UserDefaults.standard.set(key, forKey: "lastVoiceKey")
        }
    }

    public override func cancelSpeechRequest() {
        marks.withLock { $0 = (nil, []) }
        // only this audio unit's own speech (VoiceOver stopping its own mustn't silence a sample the app plays)
        let mine = Self.speaker.withLock { owner -> Bool in
            guard owner == ObjectIdentifier(self) else { return false }
            owner = nil
            return true
        }
        if mine { VoiceEngine.shared.cancel() }
    }

    public override var internalRenderBlock: AUInternalRenderBlock {
        let stream = VoiceEngine.shared.stream
        let renderLog = self.renderLog, renderCount = self.renderCount
        let marks = self.marks
        let stats = self.stats
        let me = ObjectIdentifier(self), speaker = Self.speaker
        return { [weak self] actionFlags, _, frameCount, _, outputData, _, _ in
            let buffers = UnsafeMutableAudioBufferListPointer(outputData)
            guard let raw = buffers[0].mData else { return noErr }
            let out = raw.assumingMemoryBound(to: Float.self)
            let frames = Int(frameCount)
            // another audio unit's request has the engine now: this one's speech is over (its audio isn't ours)
            if speaker.withLock({ $0 }) != me {
                out.update(repeating: 0, count: frames)
                buffers[0].mDataByteSize = UInt32(frames * MemoryLayout<Float>.size)
                actionFlags.pointee = .offlineUnitRenderAction_Complete
                return noErr
            }
            var done: Int32 = 1
            var n = 0
            let entered = mach_absolute_time()
            if let stream {
                // The system pulls speech faster than real time, so silence we
                // hand back is queued ahead of the voice. Wait (briefly) for real
                // samples instead of padding: fill the whole request unless the
                // utterance has ended.
                let deadline = mach_absolute_time() + 500_000_000 / 41  // ~500 ms (24 MHz timebase ≈ 41.67 ns/tick)
                while true {
                    var d: Int32 = 0
                    n += vxs_read(stream, out + n, frames - n, &d)
                    done = d
                    if n == frames || d != 0 || mach_absolute_time() > deadline { break }
                    usleep(500)
                }
            }
            if let stream {
                // Bookmarks are known before their audio: hand them over as
                // they come, placed by their sample (32-bit float, mono).
                var got = [VxsMark](repeating: VxsMark(), count: 8)
                let k = got.withUnsafeMutableBufferPointer { vxs_read_marks(stream, $0.baseAddress, 8) }
                if k > 0 {
                    let (request, names) = marks.withLock { $0 }
                    if let request, let report = self?.speechSynthesisOutputMetadataBlock {
                        let markers = got[..<k].compactMap { m in
                            Int(m.id) < names.count ? AVSpeechSynthesisMarker(bookmarkName: names[Int(m.id)],
                                                                                atByteSampleOffset: Int(m.frame) * 4) : nil
                        }
                        if !markers.isEmpty { report(markers, request) }
                    }
                }
            }
            let left = mach_absolute_time()
            if stats.pointee.firstAudio != 0 {  // speech had begun: how long this one waited, what it filled
                let waited = left - entered
                if waited > stats.pointee.longestWait { stats.pointee.longestWait = waited }
                if waited > 480_000 { stats.pointee.waits += 1 }  // 20 ms (24 MHz timebase)
                if n < frames && done == 0 { stats.pointee.padded += frames - n }
            } else if n > 0 {
                stats.pointee.firstAudio = left
            }
            stats.pointee.frames += n
            let i = Int(renderCount.pointee)
            if i < 8 { renderLog[i] = (mach_absolute_time(), Int32(frames), Int32(n)); renderCount.pointee += 1 }
            if n < frames { (out + n).update(repeating: 0, count: frames - n) }
            buffers[0].mDataByteSize = UInt32(frames * MemoryLayout<Float>.size)
            if done != 0 && n == 0 {
                actionFlags.pointee = .offlineUnitRenderAction_Complete
            }
            return noErr
        }
    }
}
