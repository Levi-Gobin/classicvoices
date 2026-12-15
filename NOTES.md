# Classic Voices — engine notes

Goal: run the original Nuance Vocalizer voices from old iPhone firmware
(iOS 3.1.3 and 6.1.6, iPhone2,1) and eventually expose them to VoiceOver on
modern iOS via an `AVSpeechSynthesisProviderAudioUnit` extension.

The app is **Classic Voices** everywhere: ClassicVoices.xcodeproj (targets
ClassicVoices, ClassicVoicesMac, Synth), bundle IDs com.levigobin.ClassicVoices(.Synth,
.mac, .mac.Synth), App Groups group.com.levigobin.ClassicVoices (iOS) and
7WV49AN2BX.com.levigobin.ClassicVoices (macOS), voice identifiers
com.levigobin.ClassicVoices.<build>.<voice>, log lines tagged CLASSICVOICES.

## Status

- **iOS 6 on iPhone: working.** `ios/` is an XcodeGen project: the `ClassicVoices`
  app plus a `Synth` speech-synthesizer audio-unit extension that offers all
  36 iOS 6 voices to the system. On an iPhone 17 Pro Max it reaches first
  audio in 5–13 ms and runs 14–19× faster than real time.
- **iOS 3 on iPhone: working.** All 34 iOS 3.1.3 voices (Samantha, Serena, Karen, …)
  ship alongside iOS 6's as "Name (iOS 3)". On device they reach first audio in
  6–17 ms and run 20–26× faster than real time.

## Architecture (iOS 6)

- `core/thumb_ops.h` holds the Thumb-2 integer semantics (`exec16`/`exec32`
  on a `Core`). The profile showed the engine never uses VFP, NEON, or ARM mode.
- `core/thumb.c` is the interpreter run loop. It also dispatches into
  recompiled code and calls traps for imports.
- `core/vxengine.c` loads the Mach-O, implements libc in C, provides the
  mmap-backed data-mapping interface, and drives Vocalizer.
- `core/vxstream.c` runs synthesis on a worker thread and feeds a lock-free
  ring buffer that the real-time render callback drains.
- `tools/recomp.py` is the static recompiler. For each hot function it emits
  C that calls exec16/exec32 with constant encodings, which clang inlines and
  folds. Registers live in a local `Core`. Direct calls are native, the
  division helpers are inlined, and anything unknown goes back to the
  interpreter. It's driven by a block-start profile (`build/profile` over
  `tools/corpus.txt`).
- Verification: `tools/verify_native.sh <lang>` checks that native and
  interpreted output are bit-identical over the corpus (it currently passes
  for en-US and en-GB). The C interpreter was checked bit-identical against
  the Unicorn/Python reference.

Rebuild everything:
```
build/profile build/profile6.bin            # (slow; only when coverage needs refreshing)
.venv/bin/python -I tools/recomp.py extracted/ios6/VoiceServices.framework/Support/voiced build/profile6.bin build/gen
tools/build_mac.sh                            # Mac CLIs
cd ios && xcodegen generate && xcodebuild ... # app (see project.yml)
```

## Firmware generations (all iPhone2,1)

| Build | Engine | Rate | Voices | Notes |
|---|---|---|---|---|
| iOS 3.1.3 7E18 | Vocalizer 5.2.0, stripped | 16 kHz | 34 | VFP; split broker (common + lang) |
| iOS 4.3.5 8L1 | Vocalizer 5.2.0, stripped | 16 kHz | 34 | new front-end data in most languages; new select DBs for es-MX, fi-FI, ja-JP, zh-HK; ru-RU Katerina became Milena; the lang broker lists only userdct + pipeline |
| iOS 5.1.1 9B206 | Vocalizer 5.2.3, symbols | 22 kHz | 36 | clc format; Samantha's (and Karen's, Zuzana's, Ida's, Julie's, Yuna's, Aylin's) select DB differs from iOS 6 |
| iOS 6.1.6 10B500 | Vocalizer 5.2.3, symbols | 22 kHz | 36 | |

Build profiles (stub address → interface tables and API addresses) are in
`kBuilds` in vxengine.c. iOS 4's API addresses: Init 0xC9618, Open 0xC90F0,
SetParamList 0xCA98C, SetOutDevice 0xC83B0, Process 0xCA738. IPSWs are
downloaded and decrypted with `tools/ipswtool.py ios <ver> iPhone2,1 -y --no-mount`
(the user's script; keys come from The Apple Wiki).

## Enhanced voices (MobileAsset)

- Asset type `com.apple.MobileAsset.VoiceServicesVocalizerVoice`. The catalog
  is still live at mesu.apple.com/assets/com_apple_MobileAsset_VoiceServicesVocalizerVoice/…xml
  and the zips are still on appldnld.apple.com.
- `TTSResources/voice_format_version.plist` says which format a firmware reads:
  **iOS 5 = 3, iOS 6 = 4**. Each format has an enhanced voice for **all 36
  languages**, not just English (the format 3 and 4 Samanthas differ).
- An archive holds `AssetData/<lang>.tmp/`: `broker.hdr.asset` (XML only, no
  defaultvoice line), `clc_*_cfg3.dat`, `uselect_<voice>_full.dat`, and
  `synth_<voice>_full_155mrf22_*.dat` (about 107 MB, needing a 512 MB guest
  address space).
- The app downloads them on demand (EnhancedDownloads.swift: SHA-1 check, zip
  extraction) and hands them to the speech extension's own store (see "Voice
  store" below) at <store>/<build>/<lang>. Engine keys are "ios6e/en-US".
- `tools/fetch_assets.py <catalog> <format> <dir>` mirrors them on the Mac
  (downloads/assets5, downloads/assets6).

## iOS 3 (7E18) differences

- It's the same Vocalizer 5.2 family (5.2.0.8035), but `voiced` is stripped.
  The API was found by call pattern: Initialize 0xC0510, Open 0xBF914,
  SetParamList 0xBECE0, SetOutDevice 0xBDBB0, ProcessText2Speech 0xBF61C.
  The interfaces are heap 0x190C54, critsec 0x190C44, stream 0x190C28 and
  mapping 0x190BFC. These are in the `kBuilds` table in vxengine.c.
- The broker data is `common/broker.hdr` joined with `<lang>/broker.hdr`, and
  the language name comes from `pipeline/<Language>/...`. Audio is 16 kHz,
  resampled to 22.05 kHz in vxstream.c with a 32-tap windowed sinc.
- It uses scalar **VFP** (iOS 6 doesn't). See `exec_vfp` in thumb_ops.h, which
  is verified against Unicorn per encoding by `tests/vfp_diff.py`. VMLA must
  not be fused, hence `#pragma clang fp contract(off)`.
- Inline commands: `ESC\pause=N\` works, but `ESC\eos=1\` and `ESC\pitch=N\`
  are ignored.
- **How the original iOS 3 VoiceOver spoke** (VoiceOverTouch.app/vot, reverse
  engineered): `addString:` makes one output action per piece (label, value,
  each trait, hint). `_handlePerformAction:` sends each piece to
  VSSpeechSynthesizer as its own `startSpeakingString:`. So the break between
  pieces is the engine's end-of-utterance silence, with utterance-final
  intonation and no added punctuation. Its only inline pause for this was
  `ESC\pause=800\` in place of a `....HINT....` marker before hints; the other
  pauses are in its time, phone-number and spelling formatters.
  vxstream's `speak_segmented` reproduces this: each VoiceOver `<s>`
  (ESC\eos=1\) becomes a separate engine call with the natural silence kept.
  Pitch changes inside a sentence also split the call, with the parts joined
  tightly (at most 100 ms).
- It needs more libc than iOS 6 (strncmp/strstr/strtol/…, `_DefaultRuneLocale`
  for ctype).
- Recompiler: function boundaries come from BL targets (`--dis voiced3.dis`).

## Debugging the recompiler

- `VX_TRACE=1` logs every import call. Diff the interpreted run (`VX_INTERP=1`)
  against the native one to find the first divergence.
- Generating with `--debug-calls --debug-budget` gives a build where
  `VX_NATIVE_RANGE=lo-hi` limits which native entries run and `VX_BUDGET=N`
  hands back to the interpreter after N native instructions. Bisecting both
  pinpoints a bad translation down to a single instruction. This is how the
  "computed jump to the next address" bug was found.

## Latency

- The system pulls provider audio faster than real time (256-frame pulls
  milliseconds apart), so any silence we return gets queued in front of the
  speech. The render block now waits (up to 500 ms) for real samples instead
  of padding. The first pull now returns speech about 20–30 ms after the
  request.
- Leading and trailing engine silence is trimmed in vxstream.c, keeping 5 ms
  before speech and 30 ms after.

## Voice store (no App Group needed)

Downloaded and added voices used to live in the App Group. Sideloading tools
(Sideloadly with a free Apple ID at least) strip that entitlement: the iPad
copy reported `App Group ... (NOT available)`, every download failed with
"couldn't create the file", and testers saw the same. macOS also warns that an
ad hoc signed app "tried to access data from other apps" when it opens the
team-prefixed group. So, since 2026-10-18:

- The **extension owns the voices**: `<Synth container>/Library/Application
  Support/EnhancedVoices/` (`VoiceCatalog.extensionStore`), same layout as the
  group had. Its container belongs to the extension bundle, so what it writes
  while the app hosts it is there when VoiceOver hosts it. It survives app
  updates (the container UUID changes, the data stays).
- The **app hosts its own audio unit** (`AVAudioUnit.instantiate` with
  'ausp'/'cvox'/'ClVo'; the component manager lists 0 matches but instantiate
  works, 200-900 ms) and talks to it over `messageChannel(for:
  "com.levigobin.ClassicVoices.files")`. Messages are dictionaries with an
  "op": put (4 MB chunks into .incoming), commit, delete, write/read (small
  files), tree, catalog (the extension's VoiceCatalog.enhanced, JSON), test.
  `Shared/StoreOps.swift` implements them; `Synth/FileChannel.swift` is the
  extension side; `App/VoiceStore.swift` the app side. Measured 600-760 MB/s
  on an iPad Air 3; the extension writes to Application Support, Caches,
  Documents and tmp of its container (not its root).
- **Speaking is untouched**: the channel is only used while the app hosts the
  unit. First audio for a store voice equals a bundled one (80 ms on that
  iPad through AVSpeechSynthesizer; the first use of a voice adds its load
  time wherever the files live).
- **Old voices stay**: at every start the extension links whatever the App
  Group holds into the store (`VoiceCatalog.adoptLegacy`, symlinks refreshed
  because the group path can change). Deleting a linked voice deletes the
  target too. The app never touches the group itself any more (no macOS
  prompt), except `VoiceStore`'s fallback when it can't host the unit.
- The app's view of what's installed is `VoiceStore.snapshot` (tree +
  catalog from the extension); `VoiceCatalog.remoteEnhanced` /
  `remoteMacinTalkEngines` / `remoteHidden` make the shared code read it.
  Hidden voices go to `<store>/hidden.json` (old group defaults still read).
- Downloads finishing in the background can't host the unit, so installs are
  recorded as jobs in the app's Application Support/PendingInstalls and run
  when the app is next in front (`VoiceStore.flush`, on launch and
  scenePhase .active). Rows show 90 % until then.
- Dev flags run off the main thread now (`VoiceStore` blocks): `-report`,
  `-import <folder or Documents-relative path>`, `-latency [a.b,c.d]`,
  `-storetest key,key`. devicectl passes app args after `--`.
- A copy without any group can be built for testing with
  `CODE_SIGN_ENTITLEMENTS=tools/nogroup.entitlements` (an empty plist) on both
  targets; that is what the iPad verification used.

## Apple's pronunciation rules and the compact fallback (2026-10-19)

- iOS 5 and 6 ship `TTSResources/<lang>/user_rules.txt` (29 languages; iOS 3
  and 4 have fewer, without the "iOS" rule): regex rules VoiceServices ran
  over the text before the engine, e.g. `/\biOS\b/ --> " I O S "`,
  `/OS X\b/ --> "OS ten "`, St/Dr before a line end -> Street/Drive, 49er,
  ETA, degree signs, German date ordinals. The engine (voiced) contains the
  string but never asks for the file (VX_FILES trace: it maps `userdct/enu`
  only), so with our engine "iOS" and "ios" rendered identically.
  `ios/Shared/PronunciationRules.swift` parses the file (`/re/flags --> "repl"`,
  `$1`, `\xHH`, trailing `# comment`) into NSRegularExpression and applies it
  to the SSML text tokens in `SpeechJob.from(ssml:rules:)` and to samples in
  the app. iOS 6's file is used for every voice of that language (Mac Nuance,
  MacinTalk, iOS 3-5 included), falling back to the voice's firmware or iOS 5.
  Apple's own quirks are kept (German `06_MTH_` leaves "Juni_").
- iOS 6 VoiceOver (`vot`) has `_useCompactVoice`, `setFootprint:`,
  `_handleUsePitchChange:`; VoiceServices' `-[VSSpeechSynthesizer setFootprint:]`
  picks compact vs premium. An enhanced voice ignores pitch, so pitched speech
  used the compact one. `vxs_start_with_fallback()` does the same: with a
  fallback key, pitch commands always split the text (inline pitch off) and
  every segment whose engine pitch != 50 is spoken by the fallback engine
  (same sample rate required; rate/volume copied). The fallback loads on
  first use (never evicting the primary: `engine_for_opt(..., keep)`) and is
  warmed after each utterance without evicting anything (3 GB devices simply
  get no fallback). Verified on the Mac with `build/fbtest/fbtest`
  (scratch program): the pitched segments go to the compact engine and a
  whole-utterance pitch renders byte-identical to the compact voice itself.
  `VoiceCatalog.compactCounterpart(of:)`: ios6e/<lang> -> ios6/<lang>,
  mac107/Karen -> mac107/KarenCompact; MacinTalk none.
- Which voices actually ignore pitch (`Entry.fixedPitch`), measured 2026-10-20
  with fbtest at 100% vs 140% (F0 by autocorrelation on the float output):
  ios5e/ios6e enhanced, mac107 and mac108 premium -> byte-identical, F0
  unchanged (Vocalizer 5.2.3 unit selection has no pitch control). Every
  compact voice and the mac109 premium voices (iOS 10 engine) -> F0 x1.4.
  So Mavericks premium voices get no fallback (they changed pitch themselves
  and the compact would have spoken for nothing); the fallback's own pitched
  output equals the compact voice at that pitch.

## Heap overflow in speak_segmented (fixed 2026-10-20)

- 13 Synth crashes on the phone in one afternoon, all "BUG IN CLIENT OF
  LIBMALLOC: memory corruption of free block", detected at random malloc
  sites (dumpRenderLog, NSXPC decoding, the ios10 recompiled code, vx_open).
  Cause (pre-existing since the Mavericks voices, 85b1cf4 2026-10-11): for
  the percent-pitch engines (ios7/ios10 = Mavericks voices) speak_segmented
  rewrites inline `ESC\pitch=N\` commands to percent values, which can be a
  byte or two longer than the originals, but the segment buffer was sized to
  the input text and only grew when the command itself didn't fit at that
  moment, so the trailing NUL (and later characters) went past the end. Every
  Mavericks utterance with a capital letter corrupted the heap a little.
  Found in seconds with `tests/fbstress.sh` (Address Sanitizer build of a
  VoiceOver-like stress: fallbacks, pitch tags, cancels, preloads); clean for
  3 x 400 iterations after the fix (buffer tracks its capacity and grows
  before every write). Also fixed: dumpRenderLog could trap on arithmetic
  overflow when a render was logged between the count reset and the new start
  time (Mac crash 2026-10-17).

## Apple Vision Pro, and why not Apple TV (2026-10-20)

- Targets ClassicVoicesVision/SynthVision (visionOS 1.0) share the iOS
  sources through `targetTemplates` in project.yml (same bundle ids,
  entitlements, PRODUCT_NAME ClassicVoices / Synth so packaging and the
  `Synth.appex` lookups don't change). `tools/package_ipa.sh visionpro` ->
  build/ClassicVoicesVision.ipa; the workflow's iphone job builds it when the
  targets input has `visionpro`; the one-line scripts offer it as choice 4
  (several numbers may be typed). Guards are `canImport(UIKit)` /
  `!os(macOS)` rather than `os(iOS)`, which is false on visionOS.
- **tvOS is out.** The tvOS SDK declares AVSpeechSynthesisProviderAudioUnit
  for tvos(16.0) and a tvOS build compiled, but installing it in the tvOS 27
  simulator failed: "NSExtensionPointIdentifier com.apple.AudioUnit ... does
  not correspond to a known extension point". The runtime's own definition,
  `System/Library/ExtensionKit/ExtensionPoints/com.apple.audio.units.appexpt`,
  lists `EXSupportedPlatforms = [iOS, xrOS]` for `com.apple.AudioUnit`: audio
  unit extensions, and so third-party voices, don't exist on Apple TV. (tvOS
  also lacks AUMessageChannel, a Files picker, pasteboard, Slider/Stepper,
  textSelection, and persists only Caches, had it mattered.) The tvOS targets
  and guards were removed the same day.
- Sideloading to Vision Pro: Xcode (Developer Mode on the headset) or
  SideStore; Sideloadly doesn't list it.

## NVDA importer: iOS 7 and 10 engines (fixed 2026-10-23, add-on 0.1.1)

- The add-on's "Import firmware (IPSW)" produced empty engines for iOS 7
  and 10: their `voiced` / `TTSSpeechBundle` are HFS+-compressed (empty data
  fork, com.apple.decmpfs type 4, zlib chunks in the resource fork), and
  iOS 10.3.4's rootfs is HFSX inside a GPT (not an Apple partition map, and
  not APFS). applereaders.py now reads GPT and decmpfs types 3/4; firmware.py
  gained an OpenSSL/cryptography AES path besides CNG and a reusable
  import_rootfs(). Verified with import_ipsw on the real IPSWs: iOS 3, 7 and
  10 engines and voice folders byte-identical to the Mac's hdiutil
  extraction; DLLs and the add-on still build (zig cc for MinGW).
## NVDA on Windows on Arm (tested 2026-10-25)

- World Designer's Windows 11 ARM64 VM (~/VMs/windows; ask that session
  first; work only in C:\classic-voices). NVDA 2026.2 portable there runs as
  ARM64EC and loads cvengine64.dll (x64, emulated) without complaint.
- The VM has no sound card, so NVDA can't open a WavePlayer (our driver,
  like NVDA's own, fails to load and NVDA falls back to OneCore). Tested
  with a test-only global plugin that swaps nvwave.WavePlayer for a
  real-time fake and calls setSynth again: 69 voices, speech, cancel, and
  IndexCommands each reached exactly when their segment's audio had played.
  extensionPoints hold handlers weakly: register module-level functions,
  not lambdas.
- Interpreter under x64 emulation: first sound 105-370 ms, about 1x real
  time. With fast code (cvnative_<build>_64.dll in <data>/Native): 17-55 ms,
  19-24 ms after an interrupt; cvtest output is byte-identical either way.
- The DLLs build on the Mac with zig cc (-target x86_64-windows-gnu /
  x86-windows-gnu) through a wrapper that drops -static, adds
  -Wl,--out-implib for the DLL, and links cvtest against that .lib. The fast
  code cross-compiles the same way from build/gen* (about 90 s per build and
  bitness, 32-bit with -DGUEST_MEM_SIZE=0x20000000u).

## SAPI 5 engine (windows/sapi, 2026-10-25)

- cvsapi64.dll / cvsapi32.dll: in-process COM engines (ISpTTSEngine +
  ISpObjectWithToken) in C over vxstream; README there has the mapping.
  Registering each DLL with its own regsvr32 puts its CLSID and tokens in its
  own registry view, so 64-bit and 32-bit programs each see all voices. On
  Windows on Arm, System32's (ARM64) regsvr32 registers the x64 DLL fine.
- Tested on the VM through SAPI itself (cvsapitest, WAV output), through
  System.Speech in 32-bit PowerShell (bookmarks at 880/1501/2020 ms), and
  through NVDA's sapi5 driver (the WavePlayer stand-in; it calls
  feed(pointer, size)). Output is byte-identical to the interpreter (cvtest)
  with fast code. Fast code, first audio: 64-bit 14-20 ms short, 40-45 ms
  long; 32-bit 21-27 / 44-60 ms; interrupt to next first audio 21-34 ms,
  engine stop 1-5 ms; SAPI itself adds about 0.2 ms.
- SAPI creates the engine object at the first Speak, not at SetVoice, so the
  first utterance also loads the voice (100-330 ms).
- Waiting for samples uses a high-resolution waitable timer: Sleep(1) can be
  a 15.6 ms tick.
- My C client got no events back from GetEvents even for Microsoft's voices
  (a client bug, not the engine); System.Speech receives them, so the bookmark
  test is PowerShell.
- The catalogue scan uses ANSI opendir/fopen, so registration scans through
  the data folder's 8.3 name when it has non-ASCII characters (tested with a
  junction named Données).

## Word positions, rules, Arm, OneCore (2026-10-26)

- **Word markers.** The engine already writes markers into the buffer
  vxengine hands it (VE_OUTDATA's pMrkList): VE_MARKINFO is **40 bytes**
  {?, type, src pos, src len (bytes of the UTF-16 input), dest pos (samples
  into the call), dest len, phoneme, ...}; type 1 sentence, 2 word, 4
  phoneme. The buffer was allotted 0x500 x 32 bytes while the engine was told
  0x500 markers: now 0x500 x 40. Output is byte-identical to before on every
  engine (iOS 3-6, 5/6 enhanced, Lion, Mavericks on iOS 7 and 10).
  iOS 3 and 4 report no word at a sentence's start, only the sentence: the
  stream adds its first word. vxstream maps each marker to an output frame
  through its trimming, held silent runs, resampling and segment joins, and
  to a byte of the request through the pitch/eos segment split
  (vxs_read_words). SAPI places an event where the audio written so far
  ends, so cvsapi writes up to each word, then adds its event.
- **recomp.py --scan-bl** finds a stripped engine's function boundaries (BL
  targets) itself, matching llvm-objdump's set exactly for iOS 3, 4 and 5:
  objdump prints an IT block's conditional BLs as "blne" etc., which the old
  regex skipped, so the scan skips them too. Generated code is identical to
  the --dis output and to build/gen3. llvm-objdump is no longer needed
  anywhere.
- **Apple's rules on Windows.** tools/pcre2_build.py fetches PCRE2 10.45
  (SHA-256 pinned) into build/ and compiles it into cvengine and cvsapi
  (CV_PCRE2_STATIC). cv_rules_apply_mapped keeps a byte map through the
  rewrites (PCRE2_SUBSTITUTE_REPLACEMENT_ONLY|MATCHED, 10.40+). The NVDA
  add-on gained a "pronunciation rules" setting and applies them per string
  before adding ESC commands; SAPI reads HKCU\Software\Classic Voices
  PronunciationRules / PitchFallback.
- **Hidden voices**: <data>/hidden.txt (a key per line), honoured by
  cv_scan_voices (SAPI registration, speechd, Android, cvsay) and the add-on's
  voices.scan; the app's "Use as a system voice".
- **Narrator/OneCore**: Windows.Media.SpeechSynthesis lists only its own
  voices. A token copied into Speech_OneCore\Voices\Tokens (64- or 32-bit
  view), even with Version/DataVersion/Vendor=Microsoft and Microsoft's own
  engine CLSID, never appeared (no reboot tried).
- **ARM64X forwarder (not working)**: x64 and ARM64 programs share COM's
  registration on Windows on Arm. lld 22 (zig lld-link) links /machine:arm64x
  /defarm64native pure forwarders. Without load configs the native view
  works (ARM64 System.Speech spoke) but x64 programs get the native exports
  (error 193 resolving cvsapi_arm64). With load configs (LLVM's
  loadconfig-arm64ec.s / loadconfig-arm64.s test inputs) LoadLibrary fails
  with 193 in both. MSVC 14.44's link on the VM rejects every forwarded .def
  export in /machine:arm64x ("unresolved external symbol Foo (EC Symbol)").
  The pieces are in the scratchpad's arm64x/; the x64 DLL stays registered on
  Arm. cvsapi_arm64.dll and cvnative_*_arm64.dll (loader suffix "arm64") build.

## The desktop app (desktop/, 2026-10-26)

- wxPython, native controls only; desktop/classicvoices/{system,library,ui}.py
  over the shared _classicvoices modules (now with remote.py, the Apple
  streaming moved out of linux/classicvoices-data). Windows: PyInstaller +
  Inno Setup (desktop/build_windows.py, desktop/windows/ClassicVoices.iss,
  .github/workflows/windows.yml); Linux: linux/install.sh installs it as
  `classicvoices` with a .desktop file.
- Tested with real screen readers: on the Windows VM a test add-on logs what
  NVDA speaks (patching speech.speech.speak) and keys go in through QMP
  sendkey (SendKeys from a scheduled task reaches the task's own hidden
  console instead); on the Linux VM Orca's --debug-file "SPEECH OUTPUT" lines
  and AT-SPI generateKeyboardEvent. UIA from PowerShell on the Arm VM shows
  every Win32 control as "Pane" (no client-side proxies there): use NVDA.
- Found that way: re-activating the window left focus on the wx.Frame, where
  Tab does nothing (now a panel holds the notebook and the frame passes focus
  on); a page rebuilt while its tab was hidden let Tab wander into it (only
  the page on screen is rebuilt); rebuilding the page every second for
  progress would re-announce focus (labels now update in place, in 5%
  steps); GTK screen readers missed focus set during a rebuild (CallAfter);
  Ctrl+Tab doesn't change GTK notebook tabs (handled); a slider read as
  "14" (a percentage of its range), now a list of rates.
- NVDA on the Arm VM froze the (emulated) app for ~9 s on focusing a text
  field holding Arabic; English is fine. Not seen elsewhere.
- linux/install.sh never restarted Speech Dispatcher: pkill -x
  speech-dispatcher can't match (process names keep 15 characters); now
  -x speech-dispatch. It also copies over a running module by renaming.

## Downloaded voices after a restart (2026-10-26)

- The user restarted the iPhone with VoiceOver on Tom (mac107, downloaded):
  every downloaded voice, Alex included, failed and VoiceOver showed the
  voice as "(null)" and spoke with Apple's Alex, until the app was opened.
  Cause: VoiceOver starts the extension before the first unlock, when files
  of the default protection class can't be read; scanEnhanced found nothing,
  and the scan was cached by folder modification times, which the unlock
  doesn't change. Opening the app asks the system to update the voices,
  whose speechVoices getter clears the cache.
- Fix: the extension's store (and new files in it) has no data protection,
  and unprotectVoices takes it off older files, each process its own (the
  extension can't change the App Group files the app wrote: 663 "don't have
  permission"). A scan made while a class-C probe file is unreadable is not
  cached; the first complete one afterwards calls
  AVSpeechSynthesisProviderVoice.updateSpeechVoices(). Not on macOS.

## Fast code built where the voices are (2026-10-26)

The user wants fast code everywhere ("so that everyone has an equal
experience"), never shipping Apple's code, as frictionless as possible.

- Windows/Linux app and NVDA add-on: one builder,
  `_classicvoices/fastcode.py` (moved out of desktop/system.py). It runs
  after every firmware import, and the app also at launch for firmware
  imported before; a failed or stopped build turns that off (app setting
  FastCodeAuto, Android pref fast_auto_off) until the user starts one from
  "Speed up the voices". Compiler: clang if there is one (Linux), else Zig
  from ziglang.org, SHA-256 from its index.json. Windows runs every compiler
  with CREATE_NO_WINDOW (a console per compile took the focus). The add-on
  carries recomp.py, the six Vocalizer profiles, thumb.h/thumb_ops.h/
  recomp_rt.h and native_glue.c in `_classicvoices/recompiler/` (added by
  nvda/build.py) and runs recomp.py in NVDA's own process
  (recomp.main(argv)); its dialog gained "Get firmware from Apple" (all
  missing firmware, streamed as the app does) and "Build fast code", can be
  closed while fast code builds, and reloads the synth when done.
- Android builds it on the phone: `Recompiler.java` is recomp.py in Java
  (byte-identical output for all six engines, checked on the Mac with the
  JDK, also with --per-file 1500, which the phone uses to keep compiles
  small); Zig 0.17.0 (aarch64-linux / x86_64-linux tarball, unpacked by
  android/jni/cv_untar.c with XZ Embedded, keeping only zig, lib/include and
  the musl headers: 194 MB) compiles with `-target <arch>-linux-musl` and
  links `-shared -nostdlib` against a stand-in libc.so so the library gets
  DT_NEEDED libc.so (without it dlopen fails on memcpy, RTLD_LOCAL; the
  stand-in must define what's used and the link needs --no-as-needed, or
  the dependency is dropped). Musl and bionic agree on everything the
  generated code touches (Cpu holds only a jmp_buf pointer).
- Android forbids exec of app data files for targetSdk 29+
  (execute_no_trans), but allows mmap PROT_EXEC of them (the avc log says
  "granted { execute }"), and allows exec from the APK's lib folder. So
  `libcvzig.so` (cv_zigrun.c, a PIE program in lib/<abi>/, which needs
  extractNativeLibs=true) maps Zig's static ET_EXEC segments at their link
  addresses (MAP_FIXED_NOREPLACE, 0x1000000 up), builds the stack (argv,
  envp, auxv with AT_PHDR/AT_RANDOM/AT_HWCAP/AT_SYSINFO_EHDR) and jumps to
  the entry point. Zig re-runs itself through /proc/self/exe (the loader),
  which finds Zig again through CV_ZIG; ZIG_LIB_DIR points at its lib.
- Measured on the emulator (4 cores, 3 GB: one compile at a time): iOS 6 in
  7 min, iOS 3 in 5; output WAV identical to the interpreter's; iOS 6 first
  audio 103 ms against 1.5 s, iOS 3 12x real time against 1.6x. A compile
  of the biggest generated file takes ~900 MB, so FastCode runs
  (free memory - 400 MB) / 1.2 GB compiles at once, at most 4. The engine
  is restarted at the next utterance (Native.reload, never mid-speech; a
  rwlock keeps cancel/preload off a stream being replaced). Zig is deleted
  when the build ends. 32-bit Android: no (memory, and the soft-float
  calling convention untested); data packs still work there.
- GitHub's iPhone/Mac build now makes all four MacinTalk generations and
  their fast code: Lion from Apple as before, and Tiger, Leopard and Snow
  Leopard from archive.org with tools/fetch_old_macintalk.py, which reads
  the discs through Panthera Speech's disc reader
  (third_party/panthera/pantherahfs.py, MIT, unchanged) over HTTP range
  requests (4 MB blocks, 8 connections, 64 MB read ahead while a package
  streams; archive.org gives ~1 MB/s per connection, ~10 MB/s in all here).
  It stops reading a package's cpio once it has passed
  ./System/Library/Speech/Voices/ (members are in path order), skips Alex
  unless --alex, and checks every file against tools/profiles/oldmt.sha256
  (made from extracted/ with --manifest). Results, all identical to
  extracted/: Snow Leopard (MacOSX10.6-Snow-Leopard-Retail-2Z691-6428-A,
  UDIF zlib) 1.1 GB read of 5.6, 7 min at 2.7 MB/s before the bigger blocks;
  Leopard (Mac_OS_X_Leopard_Install_DVD_Version_10.5_2Z691-6037-A_Apple_Inc._2007,
  raw APM .iso, so this is mt105's exact source) 1.4 GB of 8.1 in 3 min.
  Tiger (deadmoo-tiger-x86/tiger-x86.tar.bz2) can't be read in the middle:
  the whole 1.4 GB is read once (still in parallel ranges) and the 6.4 GB
  VMware disk inside written as a sparse file, then read (MBR, type 0xAF)
  and deleted.

- Alex (Leopard, Snow Leopard, Lion) is a download in the app
  (ios/App/DiscDownloads.swift): plan in front (read the disc's tables over
  HTTP through DiskImage/HFSVolume, now readers over any RandomAccess with
  `sources()` mapping a range down to bytes of the file on the server;
  11-39 MB, kept in blocks/), then download only the runs
  AdditionalSpeechVoices.pkg's payload is made from (Leopard 674 MB in 2
  runs, Snow Leopard 398 MB in 2, Lion 418 MB in 1; the Lion stack is
  dmg > HFS > InstallMacOSX.pkg > stored xar member InstallESD.dmg > HFS >
  Packages/AdditionalSpeechVoices.pkg) in 64 MB parts, 8 at a time, then
  read the package from blocks + parts (SparseSource) and keep only
  Alex.SpeechVoice. All three were byte-identical to the Alex copies on
  the Mac; Snow Leopard took 45 s, Leopard and Lion 110 s together.
  **Not the background URLSession:** on macOS nsurlsessiond fetched
  archive.org at ~8 KB/s (a plain session: ~1 MB/s per connection). Parts
  that finished are kept, and `resume()` (launch, app back in front) goes
  on from them. Test: `-download disc:mt106/Alex -disc-scratch <dir>`
  (voice to <dir> instead of the store).

## One layout, and progress the screen reader reports (2026-10-26)

- Every app has the same tabs and pages: iOS, macOS, Settings; a version
  menu and languages, a language's voices grouped by version, a voice's page
  (try it, system voice, remove), and on the non-Apple platforms "Get the
  firmware" and "Speed up the voices". Android's MainActivity is now that
  browser (Library.java is the model; the old Voices/Downloads screens are
  gone): tabs are buttons with TalkBack's role extra
  ("AccessibilityNodeInfo.roleDescription") and selected state, pages keep a
  stack per tab with Back and the system back key, and TalkBack's focus goes
  to the location line on a new page and back to the row that opened it.
- Progress (the user's rule): pass it on every 1% and let the screen reader
  decide how to report it. iOS/Mac: a downloading row's label stays "Stop
  downloading X" and the amount is its accessibilityValue with the
  updatesFrequently trait, so VoiceOver polls it at its own pace. wx (Windows,
  Linux, the NVDA add-on's dialog) and Android: a native progress bar under
  the Stop button (wx.Gauge, ProgressBar), set at each whole percent; the
  labels don't change with progress (a focused button's name change would be
  spoken every time).
- Android: a stopped enhanced download left its `<lang>.downloading` folder,
  which the catalogue then listed as a voice; partial folders are now removed
  whenever a download stops or fails. Debuggable builds log every text the
  engine is asked to speak (`adb logcat -s CVSPEAK`): that's how TalkBack's
  wording was checked on the emulator. (TalkBack 14 there ignores injected
  keyboard shortcuts and swipes; restart TalkBack after reinstalling the
  engine, or it stops speaking.)

## Android and Linux (2026-10-22)

- One shared C layer: `ports/posix/` (os_log shim, Darwin rune table,
  dlopen loader for `cvnative_<build>.so`, QoS no-op, force-included
  `vx_posix.h`) and `ports/host/` (voice catalogue after the NVDA add-on's
  voices.py with the iOS app's compact fallbacks, SSML parser after the
  Swift SSMLParser (marks as inline bookmarks since 2026-10-28), PCRE2 pronunciation rules
  loaded by dlopen). MacinTalk is stubbed (nvda/src/mt_stub.c): Panthera
  Speech covers it on both platforms (its Android APK runs Tiger-Lion via
  Box64; its Linux host is a CLI, no speechd module).
- Data layout everywhere: Voices/<build>, Downloads/<build|era>, the NVDA
  add-on's; Mac voice folders get a `locale` file (else the broker's
  langcode is mapped). Native/<abi>/cvnative_<build>.so.
- Output is byte-identical across Mac (arm64), Linux (x86_64, zig cc) and
  Android (arm64 emulator, through the TextToSpeech API), interpreter and
  fast code alike.
- **Firmware facts the importers rely on** (all six fetched and checked):
  every IPSW deflates its root filesystem (no random access into the zip,
  so it is streamed and inflated into a temp file; the IPSW itself is never
  stored). iOS 3-7 rootfs are encrcdsa, and the plaintext is a **UDIF
  (zlib) image**, not a bare volume: the decrypted header starts 78 01.
  iOS 10.3.4's rootfs is unencrypted UDIF holding **HFSX in a GPT** (EFI
  partition + "disk image" Apple_HFSX); it is not APFS (that conversion
  happens on the device). iOS 7's `voiced` and iOS 10's `TTSSpeechBundle`
  are **HFS+-compressed** (empty data fork, com.apple.decmpfs type 4: zlib
  chunks in the resource fork). The NVDA reader (applereaders.py) gained
  GPT and decmpfs support, so iOS 7 and 10 imports work on Windows too
  (before, they produced empty engines). Keys: The Apple Wiki API.
- Enhanced voice URLs are http://appldnld.apple.com; the same files are at
  https://secure-appldnld.apple.com (Android blocks cleartext).
- Linux: `sd_classicvoices` vendors speechd's BSD module helpers
  (linux/speechd/, upstream 5f44f03) with tiny type headers, so it needs no
  dev package. Its own server-audio writer (module_tts_output_server reads
  stdin between chunks, unsafe off the main thread). speechd sends
  `<speak>` SSML with `<mark name="__spd_N"/>` after every sentence; volume
  100 is speechd's default and maps to the voice's own level (80). The
  server then scales samples itself (x0.925 at volume 100). Autodetected in
  ~/.local/libexec/speech-dispatcher-modules (speechd 0.11+). Tested with
  speechd 0.12.0 unpacked into $HOME (SPEECHD_PLUGIN_DIR, -C, -m) and ALSA's
  file plugin as the sink: 138 voices listed, audio = engine output x0.925.
- Android: no Gradle (android/build.sh: NDK clang, aapt2, javac -source 8,
  d8 --min-api 21, zipalign -P 16, apksigner); minSdk 21 is the NDK r30
  floor, targetSdk 34. 16 KB pages: max-page-size=16384, libs stored
  uncompressed. `dlopen` of fast code from the app's data dir works with
  targetSdk 34 on Android 13 when the file is read-only (pack import marks
  it so). 32-bit ABIs: GUEST_MEM_SIZE 512 MB, MAX_ENGINES 1, and the fast
  code for them must be compiled with the same GUEST_MEM_SIZE (the bounds
  checks are inlined). Data in device-protected storage, service
  directBootAware.
- Speed (emulator on M-series, arm64): interpreter 1.1-1.9x real time; iOS 6
  fast code 4.7-8.6x (first audio 42-80 ms); Lion premium 12x. Linux VM
  (2 vCPU x86_64): 0.9x interpreted, 6.1x with fast code.

## Devices with 3 GB of RAM (iPad Air 3, iPhone XR/XS/11, iPad 7-9, mini 5)

A process there may map only ~1.3 GB of anonymous memory (mmap fails with
ENOMEM beyond that, PROT_NONE reservations included; measured on an iPad Air 3
in both the extension and the app). The engines' flat guest spaces hit this:

- Vocalizer reserves 1.06 GB per engine (`GUEST_MEM_SIZE`), so a second engine
  (another language or firmware) failed to open and VoiceOver went silent on
  every voice switch. `engine_for` (vxstream.c) now closes every other engine,
  MacinTalk included, and retries once when an open fails. Switching costs a
  reopen (milliseconds) on such devices; unchanged elsewhere.
- MacinTalk reserved a fixed 2 GB (`X86_MEM_SIZE`), so `mte_open` failed with
  "cannot reserve guest memory". `mt_create` now tries 2 GB, then 1.25 GB
  (heap to 0x20000000, 736 MB of file mappings: Leopard's 669 MB Alex fits),
  then 1 GB (heap to 0x18000000). The layout lives in `Mt` (heap_hi, map_lo,
  map_hi, stack_top) and `X86.mem_size`; `CLASSICVOICES_MT_GUEST_MB=1280`
  forces a smaller layout for testing (`build/mtsay`). Fred and Alex render
  bit-identically in all three.
- `-speaktime a.b,c.d` (speak + didFinish timing) is the reliable device check;
  `AVSpeechSynthesizer.write` returns a lone 256-frame buffer for some engines
  even when speech is fine.

## macOS

- XcodeGen targets `ClassicVoicesMac` and `SynthMac` share all the code. The Mac
  App Group is team-prefixed (`7WV49AN2BX.com.levigobin.ClassicVoices`). The app
  and extension are both sandboxed, and the app has network.client.
- Install with `tools/install_mac.sh`. macOS only takes providers from
  /Applications. After a reinstall, **axassetsd can keep a stale audio
  component** and fail every load with `TextToSpeech.MultiError error 1`
  without launching the extension. `killall axassetsd` fixes it, and the
  script does this.
- Voice files live in Synth.appex/Contents/Resources/Voices
  (`Bundle(url: appex).resourceURL`).
- In this zsh, `log` is a shell builtin: use `/usr/bin/log`.

## iOS integration gotchas

- The extension must use `NSExtensionPointIdentifier` = `com.apple.AudioUnit`
  (no UI) with a plain `AUAudioUnitFactory` NSObject as its principal class.
  With `com.apple.AudioUnit-UI` the unit still loads, but axassetsd never
  asks it for voices, so nothing shows up in Settings.
- iOS prefixes voice identifiers with the extension's bundle ID
  (`com.levigobin.ClassicVoices.Synth.<ours>`), so match them by suffix.
- VoiceOver sends SSML like `<speak><prosody rate="189.99995%" volume="+0.0dB"><s><lang xml:lang="en-US">…</lang></s></prosody></speak>`.
  The rate is a percent of normal; the engine's own limit is 400.
- Device logs: `.venv/bin/pymobiledevice3 syslog live` (needs USB; over Wi-Fi
  only `sudo log collect` works, and it failed with "Device not configured").

## Speech parameters (VE_PARAM ids, iOS 6)

2 = volume (0–100, default 80), 3 = rate (% of normal, 50–400),
4 = pitch (1–100, **50 = normal**; F0 ratio 0.56×–1.58×, mapped in vxstream.c), 7 = language name, 8 = voice name,
1 = sample rate in kHz, 12 = input char type (1 = UTF-16).

```
.venv/bin/python -I tools/vocalizer6.py "text" out.wav [--lang en-GB] [--trace]
```

## Where things are

- Firmware rootfs DMGs (already decrypted) live in `~/ipsw-downloads/*_extracted/`.
- `extracted/ios6/VoiceServices.framework/` was copied out of the 6.1.6 rootfs.
  - `Support/voiced` is a 32-bit armv7 Mach-O daemon. **The whole Vocalizer
    engine is statically linked into it**, and the iOS 6 build keeps about
    2,100 symbol names.
  - `TTSResources/<lang>/` holds `broker.hdr`, `clc_*`, `select_<voice>_bet2f22.dat`
    and `userdct_*`. `TTSResources/common/` holds `lid.dat` and `synth_med_fxd_bet2f22.dat`.
- iOS 3.1.3 uses the same idea with an older engine (`VoiceServicesVocalizerEngine-29`),
  older data files (`depes_`, `sysdct_`, `tokentn_`, `bet2f16`, 16 kHz), and a stripped `voiced`.

## iOS 6 engine API (Vocalizer 5.2, "vauto" = Vocalizer Automotive)

All of these are Thumb functions in `voiced`, which loads at its preferred
base 0x1000 with no rebasing needed.

| fn | addr | call |
|---|---|---|
| `vauto_ttsInitialize` | 0xF82B0 | `(VE_INSTALL*, VE_HSPEECH* out[2 words])` |
| `vauto_ttsOpen` | 0xF7424 | `(hSpeech w0, w1, hHeap=0, hLog=0, [sp]=VE_HINSTANCE* out, [sp+4]=0)` |
| `vauto_ttsSetParamList` | 0xF6620 | `(hInst w0, w1, VE_PARAM*, count)` |
| `vauto_ttsSetOutDevice` | 0xF542C | `(hInst w0, w1, {pUserData, pfCallback}*)` |
| `vauto_ttsProcessText2Speech` | 0xF70B4 | `(hInst w0, w1, {format=0, byteLen, UTF-16LE text}*)` |

**VE_INSTALL** (built by Apple at voiced 0x5c7e):
`+0 u16 0x520 | +4 broker XML char* | +8 heap iface | +0x10 critsec iface |
+0x18 stream iface | +0x1c mapping iface | +0x20 hDataClass`

- The interface tables are in `__DATA`: heap 0x208B08, critsec 0x208B18,
  stream 0x208B28, mapping 0x208B44.
- I replaced the mapping interface with a Python version, because Apple's
  caches mappings in CFDictionary. The Python version does
  open/close/map(h, off, *len, **ptr)/unmap/freeze.
- The broker XML is `broker.hdr` with its first line (`defaultvoice:<Name>\n`)
  stripped.

**hDataClass** (Apple object, 0x1c bytes): `+0x14` = directory count and
`+0x18` = `char*[]` of search directories. Resource names like
`clc/enu/cfg1` become `clc_enu_cfg1.dat`: `/` turns into `_`, and `.dat` is
appended when the name has no dot.

**VE_PARAM** is 0x84 bytes: `u32 id` plus a union of a u16 and `char[128]`.
voiced sets: 7 = language name (e.g. "American English"), 8 = voice,
1 = 22 (kHz), 12 = 1 (UTF-16 input).

**Callback** is `(hInst w0, w1, pUserData, VE_CALLBACKMSG* {u32 msg, ?, pParam})`.
- msg 0x8 means OUTBUFREQ: fill `VE_OUTDATA {fmt, cntPcmBufLen @+4,
  pOutPcmBuf @+8, cntMrkListLen @+0xc, pMrkList @+0x10}`.
- msg 0x10 means OUTBUFDONE: PCM is at `+8`, and its byte count is at `+4`.
- Output is 16-bit mono at 22050 Hz.

## libc surface the engine needs

malloc family, mem*/str*, fopen/fread/fseek/ftell/fclose, open/close/stat/fstat,
mmap/munmap, pthread mutex/once/tls, setjmp/longjmp, qsort (calls back into
emulated code), soft-div helpers (`__divsi3` …), `floor`/`roundf`/`__fixdfdi`/
`__floatundidf` (softfp, so doubles are passed in r0:r1), and `*printf_chk`.
CoreFoundation is never touched once the mapping interface is replaced.

## Next steps

1. Get the iOS 3 engine running. Its `voiced` is stripped, so find the
   `ttsInitialize` call site by matching against the iOS 6 code and the strings.
2. Move from Python to native: either a small ARMv7/Thumb-2 *interpreter*
   (iOS forbids JIT, so Unicorn's TCG won't work in an extension) or static
   recompilation. Either one gets wrapped in an `AVSpeechSynthesisProviderAudioUnit`.
3. Keep firmware-derived files out of anything distributed. The app should
   import them from the user's own IPSW.

## Mac OS X Nuance voices (Lion 10.7, Mountain Lion 10.8, Mavericks 10.9)

The Mac's MultiLingual/Polyglot synthesizers are x86, but their voice data is
the same Vocalizer 5.2.3 family as iOS, so the iOS ARM engines run them.

| Era | Data | Engine we use | Notes |
|---|---|---|---|
| Lion 10.7 (`mac107`) | 5.2.3.102xx, bet2, old layout (depes/pp/tokentn/sysdct) | iOS 6 | Lion's own `lid.dat` (from BaseSystem.dmg) |
| Mountain Lion 10.8 (`mac108`) | 5.2.3.12xxx, bet2, clc layout | iOS 6 | common data = iOS 6's |
| Mavericks 10.9 (`mac109`) | bet3 + new pipeline (pp/text_parser, fe_voice_switch, featextract) | **iOS 7** | iOS 6 rejects these (SetParamList 0x8000000d) |

- Voice bundles: `<Name>.SpeechVoice/Contents/Resources/PCMWave` is a ustar
  archive whose member names are ROT13 (`tools/unpack_macvoice.py`); the
  synthesizer's `CommonData` is the same format. Unpacked compacts are in
  `extracted/mac107|mac108|mac109/<Name>Compact/` with `common/`. Lion's
  Kyoko/Ting-Ting/Virginie/Yannick compacts and CommonData are only in the
  installer's BaseSystem.dmg, not its packages.
- **iOS 7.1.2 (11D257, iPhone3,1)** is used only as an engine; the user
  doesn't want its own voices. `voiced` is a standalone armv7 binary exporting
  `ve_tts*` (same signatures as iOS 6's `vauto_tts*`); VE_INSTALL is still
  0x520. Interfaces: heap 0x281018, critsec 0x281028, stream 0x281038,
  mapping 0x281054; stubs at 0x27F968. It is built with NEON: VLD1/VST1
  (multiple), VMOV/VORR/VBIC immediate, VORR register, VADD/VSUB/VMUL.F32 and
  VCVT F32<->S32/U32 are implemented in thumb_ops.h (flush-to-zero, default
  NaN) and all 954 VFP/NEON encodings in the binary match Unicorn
  (`tests/vfp_diff.py build/voiced7.dis 30 <voiced>`). It also needs
  `__divmodsi4`/`__udivmodsi4`/`__divdi3`, and its pp/text_parser rejects a
  whole input that contains a surrogate pair, so non-BMP characters become
  spaces for that engine (vx_speak_utf8).
- Downloadable voices (System Preferences): Apple's software-update catalog
  (`index-10.9-mountainlion-lion-snowleopard-leopard.merged-1.sucatalog`)
  still lists them and swcdn.apple.com still serves them over https.
  `tools/mac_catalog.py` builds `ios/Shared/MacVoiceCatalog.json` (53 Lion,
  55 Mountain Lion, 76 Mavericks voices) from each product's .dist: Lion/ML
  dists carry `VOICEID:…;VERSION:…;LOCALE:…` and a minimum OS of 10.7 or
  10.8; Mavericks dists only name the voice, so locale/name come from the
  package file name. MLV_<ll>_<CC>_<name> and MLV_<ll>_<name>2.0.0SU are the
  same build posted twice.
- A package is xar → Payload (gzip, stored in the xar heap) → odc cpio → both
  `<Name>.SpeechVoice` (premium, `full_vssq5f22`, up to ~750 MB) and
  `<Name>Compact.SpeechVoice`. `ios/App/MacVoicePackage.swift` streams that
  whole chain (output byte-identical to pkgutil + unpack_macvoice.py).
- Lion and Mountain Lion premium voices run on the iOS 6 engine (Karen premium
  ~47× real time). Mavericks premium voices need the new pipeline (iOS 7+)
  *and* the vssq5 decoder, which iOS 7 dropped (it has `gesmc_vssq5` but not
  `gsmc_vssq5`; error 0x8150600d on `decoder/vssq5`), while iOS 6's front end
  can't read their clc data. **iOS 10.3.4 (14G61, iPhone5,1, unencrypted)**
  has both: `/System/Library/TTSPlugins/TTSSpeechBundle.speechbundle/
  TTSSpeechBundle` is a standalone armv7s MH_BUNDLE with `ve_tts*` exported
  (only its engine is used, as `Voices/ios10/voiced`). It loads at its
  preferred base 0 (no rebasing; the loader now copies any segment with file
  data). Interfaces: heap 0x264958, critsec 0x264968, stream 0x264978,
  mapping 0x264994; stubs 0x263AA4. No armv7s-only instructions are used.
  Its text path (Gryphon `FeatureExtractorOriginalText`) needs libc++
  `std::string`, which is HLE'd for the 32-bit libc++ layout, plus C++
  new/delete. Allison premium: 78× real time recompiled on the Mac, output
  identical to the interpreter.
- **Pitch scale differs by engine**: iOS 3–6 take `pitch` 1–100 with 50 =
  normal; the iOS 7 and iOS 10 engines take percent of normal, 50–200, with
  100 = normal (F0 measured linear; out-of-range values are ignored). Sending
  50 to iOS 7 dropped Mavericks voices an octave. vxstream converts the
  1–100 values (param and inline `ESC\pitch=N\`) for those engines.
- Engine per key (vxstream.c `engine_build`): mac107/mac108 → ios6;
  mac109/*Compact → ios7; other mac109 (premium) → ios10.
- Guest heap (vxengine.c, 40 MB): the iOS 7/10 engines allocate
  phrase-sized buffers, so a large-block free list that only reused exact
  sizes filled the heap after a few hundred varied phrases (live data stays
  ~0.6 MB); from then on every ProcessText2Speech returned 0x80000011 and the
  voice was silent until VoiceOver restarted. Large blocks are now best fit,
  split, and merged with free neighbours (plateaus ~9 MB; output identical).
- Lion Karen/Lee compacts (en-AU, FE 5.2.3.10238 cfg2) mispronounce on
  purpose: words found in `sysdct_ena_cfg2` lose `A`/`A+` (car, park, hot)
  and keep a final `R+` (here, door). Letter-to-sound, phonmap and the voice
  are fine (`ESC\toi=lhp\` input speaks correctly); real Lion did the same,
  so it stays. Lion Lee's select/synth files are identical to Mountain Lion
  Lee's; Lion Karen's select file is iOS 5 Karen's (ML Karen = iOS 6 Karen).
  The voice page says so (VoiceDetail.note).
- Korean/Chinese Mavericks compacts reject an input that is only "(" or ")"
  (pp/sent_parser 0x8d402000); the utterance is silent, nothing crashes.
- Guest address space is 1.06 GB (MAP region 0x04000000–0x44000000) so the
  largest premium synth files (Mikko, Maged, Ting-Ting, Melina, Anna …) fit.
  Mavericks Anna (MultiLingualVoice, 925 MB synth file) needs 992 MB of
  mappings; with the old 1 GB space (960 MB of mappings) vx_open failed with
  "guest map region exhausted" and she was silent.
- Voice keys: `mac107/KarenCompact`, `mac108/Karen` … The voice folder is
  `<root>/<era>/<folder>` when bundled, else `<group>/EnhancedVoices/<era>/
  <folder>`; common data is always `<root>/<era>/common`. The engine is iOS 6
  for mac107/mac108 and iOS 7 for mac109 (vxstream.c `engine_build`).
- Debug aids: `VX_FILES=1` logs every resource the engine maps (and whether it
  was found); `VX_DEBUG=1` also prints the engine's formatted error records
  (`vsnprintf`), e.g. `component{*}synth/bet1{*}lherror{*}8150600d`.

## MacinTalk (Tiger 10.4 / Leopard 10.5 / Snow Leopard 10.6)

Apple's i386 MacinTalk engines run on our own x86 interpreter (iOS allows no
JIT, so Unicorn is out), with the Mac OS APIs they import implemented in
core/mt. Behaviour, struct layouts and loader details follow the user's
reference, panthera-speech by Tamas Geczy (MIT, ~/panthera-speech), which
runs these engines natively on Windows/Linux and under Unicorn on Android.
Its shims assume guest address == host address (it maps the engine into the
low 4 GB); iOS reserves the low 4 GB of a 64-bit process, so this is a
re-implementation over a 2 GB guest space at `m->mem`.

- **core/x86**: i386 interpreter (integer, x87 subset, SSE/SSE2/SSE3,
  pshufb). `tests/x86_diff.py` runs every distinct encoding of the Leopard
  engine, SpeechDictionary and libstdc++ (44,492) against Unicorn: all match
  except where Unicorn is wrong or the comparison is meaningless (#DE on
  divide, movaps alignment faults, segment ops in data). NB: Unicorn keeps
  stale translated code after `mem_write` at the same address --
  `uc.ctl_flush_tb()` each trial (vfp_diff.py too).
- **core/mt**: loader (mt.c: fat slices, classic relocations, indirect
  symbols, self-modifying __IMPORT jump tables, external relocations,
  initializers; mt_dyldinfo.c: 10.6+ rebase/bind streams), and HLE modules:
  mt_libc.c (libSystem, printf, files, mmap, pthreads), mt_mp.c (UpTime /
  Durations on a clock running 128x real time, MP queues/tasks/critical
  regions as host threads -- each guest thread is an MtThread with its own
  CPU over shared memory), mt_cf.c (CoreFoundation in guest memory; bundles
  and URLs are paths; XML plists), mt_audio.c (AUGraph; scheduled audio
  slices collected at their sample times by a pacer thread that also
  completes them -- the engine's clock), mt_aac.c (AudioConverter bridged to
  the host's AudioToolbox, so Alex/Vicki AAC is decoded by Apple's own
  decoder), mt_misc.c (BLAS/vDSP in C, sgesvd via LAPACK, regex, sqlite).
- `build/mtcli <MacinTalk> <SpeechDictionary.framework/Versions/A>
  <Voice.SpeechVoice> text out.wav [dylibs...]`; MT_RATE=wpm, MT_VERBOSE=1/2.
- **Leopard: all 24 voices speak.** Fred "Hello there." at 180 wpm is
  byte-identical to panthera's reference (sha256 ec4be821..., 17360 frames,
  which panthera documents as identical to native x86). Vicki/Alex differ by
  a few frames from panthera's (different AAC decoders; ours is Apple's).
  Interpreter speed on the Mac: 15-30x real time; first audible sample 9 ms
  (Fred) to 79 ms (Alex).
- **Generations** (extracted/mtNNN = {MacinTalk, SpeechDictionary/, lib/,
  Voices/}; the app bundles them minus Alex):
  - mt104 Tiger: **MacinTalk 3.3** from the 10.4.1 developer build 8B1025
    (archive.org `deadmoo-tiger-x86`, an installed raw HFS+ disk; read with
    panthera's pantherahfs.py since macOS won't mount its journal). Every
    retail/restore Intel disc tried, including the original iMac 10.4.4
    (8G1165), carries MacinTalk 3.4, which calls `___commpage_dsmos` (Apple's
    "Don't Steal Mac OS X"); like panthera, we don't fake that. 23 voices.
    Fred "Hello there." 180 wpm is byte-identical to panthera's reference
    (sha256 cef98214..., 15792 frames). SpeechDictionary is prebound and
    split-segment; prebound imports are N_PBUD symbols, which the lookup must
    skip. Vicki decodes through the Sound Manager's SoundConverter (extended
    VBR records, `wave`/esds cookie), bridged to AudioToolbox.
  - mt105 Leopard (from the Leopard installer, + libstdc++.6.0.4): 24 voices.
  - mt106 Snow Leopard (archive.org MacOSX10.6-Snow-Leopard-Retail-
    2Z691-6428-A, md5-checked; engine/dictionary/libstdc++.6.0.9 from the live
    filesystem, voices from Essentials + AdditionalSpeechVoices): 24 voices.
    Uses dyld-info binding, `stat$INODE64` (108-byte stat), gettimeofday on
    the sped-up clock, and GCD timer sources (mt_gcd.c) instead of MP tasks.
- **AAC decoding uses Glint** (third_party/glint, MIT, CrispStrobe/glint at
  the commit panthera pins; bridge in core/mt/mt_glint.cpp, ADTS header added
  per access unit), not AudioToolbox: inside the speech extension iOS routes
  AAC to an out-of-process decoder the extension can't connect to
  ("AudioConverterOOP ... connection severed", NewSpecific doesn't avoid it),
  so Alex/Vicki were silent in VoiceOver while working in the app. Glint +
  2112-sample trim matches Apple's decode (correlation 1.000000, max diff 2).
- A stuck engine thread used to leak its 2 GB reservation ("cannot reserve
  guest memory" for every later MacinTalk voice). The stream now releases its
  cached Vocalizer engines before loading MacinTalk, and engine-thread faults
  go to os_log via mt_log (extension stderr is discarded).
- Embedded commands ([[rate 300]], [[pbas]], [[slnc]] ...) pass through to the
  engine, as with the original voices (the user wants them).
- **Out-of-range command values wrap inside the engine** (measured by PCM hash
  on Fred, Vicki and Alex, 10.4-10.7, all alike). rate is 16.16 fixed: 32768+
  speaks at the floor (Lion: already 32767.99). pbas becomes a 16-bit
  frequency: plateau from about 80 to 155, then it wraps to the bottom (200 =
  0). pmod levels at 200 and volm at 2, but both wrap past 2^32 as parsed.
  Floors don't wrap (rate 0-20, pbas 0-20, -N relative). mtengine's
  clamp_commands sets a value past the top to the top (32767, 127, 200, 2)
  and cuts a relative +N that would pass it; rate and pbas are tracked
  through the text (and across utterances) for that. Relative pbas is not
  quite additive ([[pbas 30; pbas +10]] differs from [[pbas 40]]), so
  relatives are left alone unless they'd overflow. No hex ($28 is 0); names
  are case-insensitive; `pbas+10` (no space) is ignored by the engine.
- **Leopard reads 24-hour times as 12-hour** (SpeechDictionary 3.5, every
  voice): 13:45 "one forty-five PM", 00:30 "twelve thirty AM", 18:05:45
  "eighteen hours five minutes ...". Tiger, Snow Leopard and Lion read them
  as written. mtengine respells times that can only be 24-hour (hour 13-24 or
  a leading zero) to "13 45", "18 oh 5", "0 0 30", "oh 7 30", which give
  Leopard Snow Leopard's exact phonemes. Detected from version.plist (3.4-3.9).
  `mte_phonemes` (SETextToPhonemes / 10.7 SECopyPhonemesFromText) shows what
  an engine makes of text; it is the way to check readings.
- **Rate curve.** The system sends rate as a percent: AVSpeechUtterance rate 0
  -> 12.5%, 0.5 -> 100%, 1.0 -> 400% (linear on each side). Today's Alex speaks
  48.7 + 1.737p wpm up to 100% (222 wpm) and 2.708p - 48.3 above (1035 at
  400%); exactly 0.5 is his default 173. Classic Voices used to speak base
  rate x p (Alex 175 x 0.5-4). "Same as today's Alex" (default) uses Alex's
  curve for every MacinTalk voice (mte_set_modern_rate); measured with
  AVSpeechSynthesizer.write on the Mac.
- **`say` turns embedded commands into SSML** before an Audio Unit voice sees
  them: [[pbas P]] arrives as prosody pitch +(2^((P - 51.18)/12) - 1)*100%
  (pbas 127 = +7883%), [[rate 200]] as rate 112%. "+N%" is a plain multiple;
  read as a power of two it overflowed past pbas 171 and fell back to the
  normal pitch, and Vocalizer's 0.56-1.58 cap held MacinTalk to ~166 Hz.
  MacinTalk keys now get the exact percent (ESC\pitchpct=N\, linear reading)
  and Tiger Fred tracks today's Fred (760 Hz at pbas 127). Vocalizer keeps the
  power-of-two reading of VoiceOver's changes, capped. VoiceOver itself spaces
  out "[[" so it never sends commands.
- A command `say` doesn't know (inpt, cmnt ...) at the very start of the text
  loses its first bracket (" [inpt TUNE]]ppp", read aloud as "inpt tune");
  anywhere else it arrives whole (hence the user's leading-quote trick).
  mtengine's restore_command puts the bracket back.
- **Lion names every sung ([[inpt TUNE]]) word U+266B** (beamed eighth notes).
  Our 10.7 CFStrings are MacRoman bytes and made it "?"; Alex's
  MTMBSelectUnits::FindWordCandidates then found "?" among his recorded words
  and sang "question" for any run of TUNE consonants. Characters MacRoman
  lacks now get spare control bytes that read back as themselves
  (mt_lion.c), and mtengine turns control characters in input into spaces.
- **A voice's rate is not always words per minute** (tools/mt_rate_table.py
  measures it, core/mt/mt_rates.h): Tiger's formant voices run away above
  ~250 (asked 500, Fred speaks 1281; top 2200), Leopard-Lion's compress
  (asked 1000: 553-703), Tiger Vicki/Victoria/Agnes/Bruce level off at
  370-600, Tiger Cellos/Organ/Good/Bad News drop to 32 wpm above 180. The
  modern curve asks each voice for the rate that gives the target speed
  (within ~1% where the voice can reach it, else its own ceiling). Classic
  and embedded [[rate]] are left as the engine takes them.
- Testing the extension path: app launch arg `-voicetest mt105/Alex,...`
  speaks via AVSpeechSynthesizer (= the extension); watch with
  `.venv/bin/pymobiledevice3 syslog live -pn Synth`.
- **AAC priming**: the engines ask for kConverterPrimeMethod_None, which the
  current decoder rejects; without trimming the 2112-frame codec delay every
  Alex/Vicki grain lands 96 ms late and sounds choppy (the user heard it).
  The converter is created with PrimeInfo leading=2112; SoundConverter units
  decode to exactly frameCount*1024-2112 samples.
- MacinTalk 3 divides by zero above ~320 wpm (harmless on PowerPC); the
  interpreter retries with divisor 1 (`div0_as_one`), as panthera does.
- Alex is not bundled (Leopard 669 MB, Snow Leopard 382 MB). iPhone: copy the
  .SpeechVoice into the app's Documents/MacinTalk/<gen>/ (`devicectl device
  copy to --domain-type appDataContainer --domain-identifier
  com.levigobin.ClassicVoices`); the app hands it to the extension's store at
  launch (MacinTalkImport.swift; file sharing is on too). Mac: Add from Files,
  or the same Documents/MacinTalk/<gen>/ inbox in the app's container.
- Engine API: core/mt/mtengine.h (mte_open/speak/close; one generation
  loaded at a time; shutdown stops all guest threads); vxstream keys
  `mt104/Fred` etc.; build/mtsay <gen dir> <voice> text out.wav [rate%].
- iPhone speed: Fred 35-41x real time (first audio ~15 ms), Tiger Vicki 13x,
  Alex 24-27x (first audio 65-120 ms).
- mt107 Lion (from the Lion installer; + libc++abi, libstdc++.6.0.9): 24 voices
  (Alex 402 MB, not bundled; the folder's Alex-sequoia.SpeechVoice is a
  modern Alex and is excluded). Imports in core/mt/mt_lion.c: `_kSpeech*`
  keys as CFStrings, SESpeakCFString/SESetSpeechProperty, blocks, synchronous
  dispatch_async/sync/once, vDSP FFT on the host's Accelerate. End of speech:
  arming the `_MTBEAudioUnitDeferredStopAudioGraph` timer (never fired).
  dispatch_after must run its block: Lion spins on a flag it sets before
  restarting the graph after a recent stop (the old no-op hung voice changes).
  iPhone: Fred 35x, Victoria 42x, Alex 28-32x, first audio 16-63 ms.
- Engine-instance state: anything caching a guest address (Lion's key
  objects, global queue, locale, setlocale's string, FFT setups) is cleared in
  mt_reset_globals. A stale key object once made Lion store the rate as its
  speech-done callback (jump to 0xb5).
- AudioUnitReset waits for the pacer to deliver every queued slice. 10.6/10.7
  reset the unit when their wait for queued slices times out (guest time runs
  128x, so a busy phone hits it) and then retire the slices themselves; the
  pacer completing them too drove the count negative and the retire loop ran
  off guest memory (Snow Leopard Alex cut at 2.2 s on iPhone, engine leaked).
- build/mtswitch <gen dir>:<voice> ... loads engines in turn in one process,
  keeping a generation loaded across consecutive entries like vxstream
  (MT_EXTRA=<group>/EnhancedVoices for the app-group Alex layout). The
  benchmark takes `-bench-only mt107` to run a subset.
- The user does not want iOS 10's ARM MacinTalk used (different sound).
- **Recompiled MacinTalk (2026-10-25).** Same idea as the Vocalizer fast code:
  `tools/build_mt_native.sh` loads each extracted/mtNNN with the host harness
  (tests/mt_golden.c) under `MT_DUMP=<dir>` (the images exactly as the loader
  left them: relocated, imports bound), and `tools/recomp_x86.py` turns the
  hottest functions (`--coverage 0.995` of tools/profiles/mtNNN.txt, recorded
  with `--profile`) into build/mtgenNNN/*.c. Instruction semantics are shared:
  core/x86/x86_ops.h works on an `X86Core` (registers, flags, SSE, x87) and
  takes the instruction's bytes as arguments; each guest instruction becomes
  a small static function calling `x86_exec_<group>` with constant bytes
  (group = m0..mf by opcode>>4, 0f0..0ff, sse, x87, so each compiles only its
  part of the interpreter), which clang simplifies alone and then inlines.
  The guest stack and return addresses are kept as on x86. At run time a set
  registers itself (constructor) and mt_native_attach uses it only if the
  `__text` ranges it was made from hash identically in the loaded engine.
  `MT_NATIVE=0` turns it off. Mac speed-up 3-6x per utterance (Leopard Alex
  long sentence 1112 -> 182 ms), mostly limited by the 128x playback pacing.
- Recompiled-code pitfalls found: (1) guest recursion now uses the C stack,
  so engine threads have 16 MB stacks and functions hand over to the
  interpreter below `X86.stack_limit`; (2) `ret n` (callee pops, e.g. functions
  returning a struct) must count as returning, or every such call leaves a
  nested interpreter frame and the stack runs out (Agnes hung); (3) the
  dispatcher must interpret an instruction when native code hands back without
  moving, or (1) livelocks; (4) loops get a compiler barrier so a wait on
  another thread's store re-reads memory; (5) the prefix loop had to be
  unrolled and the interpreter split by opcode group, or one file took >10 min
  and 5 GB to compile; Xcode's C debug info is off for the engine for the same
  reason.
  (6) clang needs about 1.5 MB per guest instruction in a file and more for
  one long function: Lion's 10000-instruction function took 10 GB, and the
  first GitHub build with all four generations (2026-10-27) swapped on the
  7 GB runner until the 150-minute limit. A function over `--per-file` (600)
  instructions is now split into parts that pass control to one another by
  `musttail` calls (one router per function picks the part by address), each
  free to go in its own file; no file has more than ~900 instructions.
  The C engines and generated code are a static library per platform
  (EngineCodeiOS/Vision/Mac) that the app and extension force-load, so they
  compile once: GitHub build 2:25 -> 1:11 for the Mac, iPhone app 2:16 ->
  1:09 (Vision Pro another hour, in the same job).
- Verification: tests/mt_golden.c prints a hash per utterance (every voice,
  rates 60-250, pitch 40-160, MT_GOLDEN_CORPUS=tools/corpus.txt adds the corpus);
  tests/x86_native_diff.py runs every generated instruction against the
  interpreter from random states (13091 for Leopard, all identical). Tiger:
  all 1104 utterances identical. Elsewhere Alex, Vicki and (in long runs)
  Bells/Boing/Lion voices differ, by pause lengths (e.g. 89 vs 72 ms after a
  semicolon) and +-2 frames at the end: MacinTalk sizes some pauses against
  its audio clock, so the output depends on how far it runs ahead of playback.
  The interpreter does the same when playback is slowed (MT_SPEED test: Alex
  287390 -> 287698 frames at 4x); with random delays the native build matches
  the interpreter exactly. A virtual audio clock would make it deterministic.
- Debugging recompiled code: `--debug-calls` (every call through the
  dispatcher) + `MT_NATIVE_RANGE=lo-hi,lo-hi` (hex) to bisect; `-DX86_TRACE`
  builds print each guest thread's last import and position when the engine
  gives up waiting.
- **Interrupting (2026-10-25).** `vxs_latency_bench` (app `-latbench key,...`,
  `LATBENCH_DETAIL=1` for each run) measures first sound after cancelling a
  long utterance. What it found:
  - Leopard and Snow Leopard Alex/Vicki don't honour a stop until they have
    synthesized the rest (a stop left to finish took 600-800 ms), so a cancel
    restarts the engine after MT_STOP_LIMIT (12 ms, now covering the stop and
    the drain after it). A voice whose last stop was cut off restarts
    straight away next time (every eighth tries a stop again): 30 -> 13 ms
    for Leopard Alex on the Mac.
  - Opening a channel parsed SpeechDictionary's Homophones plist (2086 keys)
    into an O(n^2) CFDictionary: 5-9 ms of every engine open. CF dictionaries
    now keep a hash index (mt_cf.c); open 9.4 -> 0.9 ms.
  - Lion after Snow Leopard in one process: mt_gcd cached the address of
    MTBEAudioUnitDeferredStopAudioGraph keyed on the Mt pointer, and the new
    Mt can reuse the old one's address, so Lion's graph-stop timer went
    unrecognised and every stop waited ~40 ms of synthesis (the phone's
    44 ms). Reset per engine now.
  - pthread keys were numbered across engines: Snow Leopard (a key per open)
    could not open again after 63 restarts in one process. Reset per engine.
  - After a restart with nothing queued, the stream reopens the engine and
    loads the voice at once (mte_prepare), not on the next utterance.
  - All of the above is MacinTalk, which the Windows, Linux and Android ports
    stub out. Their Vocalizer path, measured on an LG V60 (Android 13,
    Snapdragon 865, fast code): first sound 15-47 ms, and an interrupt adds
    about 3 ms over a fresh start (ios6 24.7 vs 21.0 ms for "Settings.
    Button."), so no stop wait there. Glue: Android and speechd poll every
    1 ms and stop at once. The NVDA driver held back each whole chunk until
    the next one came (for the index callback) and polled every 4 ms: 4-8 ms
    of every first sound. It now keeps back only the last 10 ms and polls
    every 1 ms.

## Speech commands inline, bookmarks, phonemes (2026-10-28)

- **What the engines take inside the text** (measured on every build):
  `ESC\tn=spell\ ... ESC\tn=normal\` everywhere (about 250 ms of pause after
  the letters); `ESC\rate=N\` and `ESC\vol=N\` on iOS 5 and later, on the
  parameters' own scale (iOS 3 and 4 ignore them: speak_segmented splits
  there and sets the parameters, joining with at most 100 ms, as it already
  did for pitch); `ESC\toi=lhp\ ... ESC\toi=orth\` (L&H+ phonemes) everywhere
  but iOS 4, which reads the symbols out. iOS 3 says nothing for a lone
  consonant in L&H+, but is fine with it right after a word.
- **Bookmarks.** `ESC\mrk=N\` gives VE_MARKINFO type 8 (src pos/len, dest pos,
  the id at +28) and leaves the audio byte-identical. The engines drop some:
  iOS 3 and 4 one at the very start of a call and the second of two in a
  row, iOS 5-7 one at the very end. So vxstream places each bookmark by its
  place in the text: the first engine marker (word, sentence or bookmark)
  at or past it reaches it, one right after a reported bookmark or sentence
  start (nothing but spaces and commands between) comes with it, and any
  left at the end of a call come at its end. All are reported, in order,
  before their audio (vxs_read_marks). MacinTalk can't say where it is
  inside an utterance, so mte_speak splits there and reports between the
  pieces (mte_set_mark_callback).
- **One utterance everywhere.** The NVDA driver writes each IndexCommand as a
  bookmark into one engine call (engine.py cuts the PCM it feeds at each
  bookmark's frame; a bookmark where the fed audio already ends rides on one
  sample of silence); SAPI speaks everything from the first text fragment to
  the last as one call (bookmarks, silence, spelling, rate/pitch/volume
  inline; leading and trailing silence still written directly, since the
  stream trims silence around speech); cv_ssml (Linux, Android) and the
  Swift SSMLParser put marks, prosody, `say-as` spelling and phonemes
  inline. With indexes or marks the audio is byte-identical to the same text
  without them (NVDA on the VM, SAPI via System.Speech, speechd module).
- **MacinTalk** gets `[[rate]]`, `[[volm]]`, `[[char LTRL]]`/`[[char NORM]]`
  for the same commands, drops L&H+ phonemes, and takes its own phonemes
  (`[[inpt PHON]] ... [[inpt TEXT]]`).
- **Phonemes** (core/vxphonemes.c, shared by every platform): IPA -> L&H+
  checked against the voice's own symbol table (the STMC/STMF key/value
  tables, chunk names XORed with 0xA9, in phonmap_*.dat or the voice's
  clc_*_cfg*.dat; the one whose keys hold ' and #), nearest sound when the
  language lacks one, Apple's iOS 10 phonemeMap-<locale>.json (imported, never
  shipped) first for tones and as a fallback; IPA -> MacinTalk's American
  phonemes for MacinTalk voices. SAPI `<pron>` arrives as phone ids of
  SAPI's American English set (1 - 2 ! 3 & ... 10 aa ... 49 zh, checked with
  SpPhoneConverter for 0x409). Android hands engines text, not SSML: verbatim
  TtsSpans become `say-as characters`.

## iOS 7–12 voices compared; pronunciation packs (2026-10-30)

Root filesystems of 7.0 (11A465), 7.0.6 (11B651), 7.1 (11D169), 7.1.2
(11D257) for iPhone3,1, 8.4.1 (12H321), 9.3.5 (13G36), 10.3.4 (14G61) for
iPhone5,1 and 12.5.7 (16H81, APFS, mounted with hdiutil) for iPhone6,1,
compared file by file (compact voices: TTSResources/<lang>/select_*_bet3f22.dat):

- 7.0 = 7.0.6. 7.1 changed 16 compacts; 11 of them (Samantha, Daniel, Karen,
  Thomas, Kyoko, Ting-Ting, Zuzana, Mariska, Luciana, Joana, Mei-Jia) are
  already the recording iOS 12 has. Tarik, Alice, Xander, Zosia and Alva have
  a 7.1-only version. 7.1.2 = 7.1 (voices and rules), and its voiced is the
  engine we already use.
- iOS 8: 19 more reach their final recording (Hebrew/Carmit new, Tarik ->
  Maged); iOS 9 the last 6 (Paulina, Satu, Alice, Nora, Milena, Carmit).
  10.3.4 = 12.5.7 byte for byte, rules included.
- iOS 7.0 compacts are the Mavericks compacts (select and clc identical)
  except Karen, Zosia and Mei-Jia (Mavericks Mei-Jia = 7.1's); iOS adds a
  per-voice <voice>_userdct_<lang>.dat and user_rules.txt.
- Enhanced (Samantha): format 5 (iOS 7) = iOS 6's synth + select with new clc;
  format 6 (iOS 8) new select DB; format 7 (iOS 9) = iOS 10+ premium,
  byte-identical. voice_format_version.plist: 7.x = 5, 8 = 6, 9-12 = "7,6".
  The catalog keeps one posting per format (format 5 is 7.1's, 2014-03-10).

Pronunciation packs ("Newer pronunciation rules"): VoiceServices.VoiceResources
MobileAssets, one per language. iOS 10 preinstalls compatibility 3, iOS 12
compatibility 8 (in /System/Library/PreinstalledAssets/*.cpio; the catalog's
compat-8 assets are later content, 39 languages, 4.6 MB). voice_configs.plist
loads, in order: vocalizer-user-dict.dat (application/edct-bin-dictionary, the
same format as iOS 6's userdct), vocalizer-user-rules.txt, domain rules (SMS,
music, address: Siri's, left out), vocalizer-override-rules.txt (both
application/x-vocalizer-rettt+text, the user_rules.txt syntax with \e/+...\e/+
phonetic spans).

- `ve_ttsResourceLoad(hInst, mime, size, data, &hRes)` (vx_load_resource):
  exported by iOS 5/6 (vauto_), 7 and 10 (ve_); iOS 3 at 0xBE438, iOS 4 at
  0xCA85C (stripped; same frame as iOS 5's: sub sp,#0xb0, data at [sp+0xc4]).
  All five engines take every file; the engine keeps using the data.
- The old phonetic switch `ESC/+ ... ESC/+` works on iOS 3-6, identical to
  `ESC\toi=lhp\`; iOS 4 ignores toi=lhp but takes ESC/+, so vx_phoneme_text
  now gives iOS 4 phonemes that way.
- Compiling the rule sets used to fill the 40 MB guest heap (fr-FR 44 MB,
  ja-JP > 168 MB high water) though only 3-5 MB stays live: realloc always
  moved, and small exact-size free lists never served other sizes. Now
  realloc stays put when it fits or grows the last block in place, and small
  requests take (and split) large free blocks: 0.7-5.6 MB for every language;
  40 corpus sentences byte-identical on iOS 3/4/5/6/7/10, fbstress clean.
- Loaded into the engine, the rule sets cost 20-137 ms of first-audio latency
  on every utterance (fast code, Mac: en-US 12 -> 33 ms, ja-JP 15 -> 137 ms;
  the rettt matcher isn't in the fast-code profiles) and 0.3-1.2 s per engine
  open; the dictionary alone costs nothing. So only the dictionary goes into
  the engine (vxs_set_rules_pack) and the rule files are applied to the text
  with the voice's own rules (cv_rules_for_voice_pack, PronunciationRules.swift,
  Rules.java), each compiled only when needed, behind a pre-check
  (core/vxrules.c: the literal every match must contain, found in the text
  with a two-byte index). No rule was skipped that matches, over all 211 rule
  files (39 packs x 2, every iOS release's, every Mac voice's) against PCRE2;
  15-66 of thousands run per phrase. Cost: 0.01-0.05 ms per phrase in C
  (worst 0.33), 0.035-0.086 Swift, ~0.05-0.065 Java; loading 3-90 ms once.
- Order: the engine runs the rule set loaded last first. iOS 12 loaded
  user-dict, user-rules, (domain rules), override-rules, so outside the
  engine the overrides go before the user rules ("Cinco de Mayo" proves it);
  then 46 of 46 test lines are byte-identical to loading them into the engine.
  The voice's own user_rules come first (VoiceServices ran them before the
  engine saw the text).
- Default rules are now each voice's own: an iOS voice its release's
  user_rules.txt only (no more iOS 6's for everyone), a Mac voice the
  user_rules.dat in its folder (113 of 154 have one), MacinTalk none
  (cv_rules_for_voice, PronunciationRules.swift, Rules.java).

## iOS 7 voices (iOS 7.0.6, 11B651) on their own engine (2026-10-31)

- Keys: `ios70/<lang>` (compact, bundled or imported) and `ios70e/<lang>`
  (enhanced, downloaded into `<downloads>/ios70/<lang>`), shown as "iOS 7"
  (7.0.6). `ios7` stays iOS 7.1.2, only the engine for the Mavericks compacts.
- 7.0.6's voiced is VoiceServices-225.1 (7.1.2's is 228, which added the
  Chinese DAG segmenter, maxent homographs, FE_PROSODY_WORD ...), so it is a
  build of its own in kBuilds: stubs 0x259978, heap/critsec/stream interfaces
  0x25B008/0x25B018/0x25B028 (found by the same function-pointer deltas as
  7.1.2's 0x281018 table), API by symbol (`_ve_tts*`). With the iOS 7.0
  voices both engines gave byte-identical audio for 20 corpus lines each in
  en-US, zh-CN, ja-JP and de-DE, but the voices run on their own release's
  engine anyway.
- Pitch: percent of normal like 7.1.2 (50 -> 90 Hz, 100 -> 181, 200 -> 361
  for Samantha; 25 is ignored), so vxstream's `percent` path covers `ios70`.
- Enhanced voices: format 5 (`voice_format_version.plist` in 7.0.6 says 5),
  36 languages on appldnld.apple.com/iOS7/031-3752.20140310.35GMf (7.1's
  posting; the catalog keeps one per format). They speak on the 7.0.6 engine
  and change pitch themselves (Samantha 178 -> 350 Hz at 200), unlike the
  iOS 5/6 enhanced voices, so they get no compact fallback (cv_catalog.c,
  VoiceCatalog.fixedPitch).
- Firmware: iPhone3,1_7.0.6_11B651_Restore.ipsw on secure-appldnld
  (1,201,645,522 bytes); the root filesystem is encrypted and its key is on
  The Apple Wiki. remote.import_from_apple("ios70") streams 1111 MB and
  imports in ~2.5 min (64 MB kept), byte-identical to the mounted IPSW's files.
- Fast code: tools/profiles/ios70.txt (corpus over en-US, en-GB, ja-JP and
  all 36 enhanced voices), build/gen70, `vx_native_ios70`. With only enhanced
  Samantha profiled, every other enhanced voice ran 19 M instructions per
  sentence in the interpreter (Tessa: 96-106 ms to first audio on an iPhone 17
  Pro Max against iOS 6 Tessa's 62-72); their unit-selection data takes paths
  Samantha's doesn't. Profiling each enhanced voice (13,254 -> 16,038 block
  starts) brought Tessa to 0.0 M interpreted, output bit-identical. The iOS
  5/6 enhanced voices were checked the same way and are covered.

## Fast code: copying only the integer registers (2026-10-31)

Profiling Tessa (iOS 7 enhanced) and iOS 6 enhanced voices with `sample`
showed `memmove` as two thirds of the engines' busy time: every recompiled
function copied the whole `Core` (r0-r15, flags, FPSCR and 256 bytes of D
registers, ~360 bytes) into a local on entry and back on every exit and
around every call, and the engines call tiny helpers (fxd_S32ShMultRndS32S32,
a fixed-point multiply) millions of times per sentence. tools/recomp.py now
copies only `offsetof(Core, d)` bytes (recomp_rt.h RT_IN / RT_OUT) in
functions with no VFP/NEON instruction (coprocessor encodings 0xEC00-0xEFFF,
0xFC00-0xFFFF, NEON loads/stores 0xF9xx); those never read or write D, so
leaving c->k.d untouched is exact. memmove fell from ~970 to ~130 samples.

Mac, VoiceOver's rate 190, warm first audio / whole sentence, before -> after:
"Home button": iOS 6 9 -> 8 / 55 -> 44 ms, iOS 6 enhanced 16 -> 12 / 81 -> 56,
iOS 7 enhanced Tessa 28 -> 23 / 46 -> 36, Mavericks Ava 11 -> 9 / 13 -> 11.
A long sentence: iOS 6 enhanced 64 -> 56 / 416 -> 302 ms, Ava 84 -> 71 /
94 -> 80. Output bit-identical to the interpreter on 66 corpus lines over
iOS 3, 4, 5, 6, 7.0, iOS 5/6/7 enhanced, Mountain Lion compact, Mavericks
compact and premium. Most of what's left is the engines' own arithmetic
(the fixed-point multiply, uselect_CascadingFlatSearch); a call still costs
two 96-byte copies each way, which passing the Core by pointer could remove.

## Mavericks compacts on iOS 7.0.6; voices that need firmware are listed (2026-10-31)

- The Mavericks compacts run on iOS 7.1.2's engine when it was imported (the
  only one before 0.4.1), else on 7.0.6's (vxstream.c open_engine), so 7.0.6
  alone gives the iOS 7 voices and the Mavericks compacts. Of the 37 compacts,
  34 give byte-identical audio on both engines (3 sentences each, sample text
  in the voice's language plus numbers/dates); Mei-Jia, Sin-Ji and Milena keep
  the same timing but pick some different units on 7.1.2 (7.1 added the
  Chinese DAG segmenter and maxent homographs). lid.dat makes no difference
  (7.0.6's engine with 7.1.2's lid.dat = with its own).
- Common data: the mac108 bet3 synth file and mac109's lid/synth come from
  whichever iOS 7 is there (the synth files are identical). Same rule in
  tools/fetch_firmware.sh, firmware.py MAC_COMMON, Firmware.java,
  cv_catalog.c has_engine, voices.py IOS7, Library.IOS7 (Android).
- Downloads whose firmware isn't imported are listed anyway, saying "requires
  the iOS 5.1.1 and iOS 6.1.6 firmware"; choosing one offers to get the
  firmware from Apple and then the voice (desktop app, NVDA data dialog,
  Android; `classicvoices-data voices` lists them). Of the two iOS 7s, 7.0.6
  is the one suggested; 7.1.2 is still offered once imported.

## Fast code: register lists unrolled (2026-10-31)

PUSH/POP/LDM/STM loop over their register list (thumb_ops.h). In fast code
the list is a constant, but clang kept the 15-16 step loop, and its indexed
`K.r[i]` access kept the whole register file in memory for the function.
`VX_UNROLL` (clang `loop unroll(full)`, GCC `unroll 16`) on those six loops
turns them into straight-line code; the generated code is slightly smaller.
iOS 7 enhanced Tessa, a 70-character sentence at rate 190 (Mac, warm):
first audio 90 -> 79 ms, whole sentence 175 -> 124 ms; enhanced Samantha
whole sentence 140 -> 89. All 66 corpus lines byte-identical to the
interpreter (iOS 3-7, iOS 5/6/7 enhanced, Mountain Lion, Mavericks compact
and premium). The profile before: Tessa's time is mostly three engine
functions (unit selection and fixed-point multiplies); the register copies
were down to ~5%.

## iOS 7's Siri voices (2026-11-01)

- Apple's `com.apple.MobileAsset.VoiceServices.CustomVoice` catalog (mesu,
  the asset type iOS 7's voiced downloads Siri's voices as) still lists four
  postings: compatibility 1 and 2 (appldnld .../iOS7/031-3415.20140310: 1 is
  iOS 7.0's Aaron, Nicky, Daniel, Marie, Helena, Martin; 2 the voices 7.1
  added, Arthur, Martha, Catherine, Gordon, Hattori, O-ren, Li-mu, Yu-shu),
  3 (iOS 8.2) and 5 (iOS 10.0; what macOS 27 offers again). Only 1 and 2 are
  offered (tools/siri_catalog.py -> SiriVoiceCatalog.json): Vocalizer 5.2.3,
  bet3 compacts and full_155mrf22 premium voices, which 7.0.6's engine runs.
  Not Li-mu and Yu-shu: their Mandarin front end (langversion 5.2.3.13310)
  uses fe/fe_pw, the word segmenter 7.1 added in place of fe/fe_wordseg, and
  7.0.6's engine fails ttsSetParamList (0x8000000d). 7.1.2's engine gets
  further but needs an `_sscanf` import we don't provide. Nor the premium
  versions of the other 7.1 voices (Arthur, Martha, Catherine, Gordon,
  Hattori, O-ren): 7.0.6 fails ttsSetParamList (0x80000019) right after
  mapping their pmk file (2014 data; without it, 0x80000014); Martha's speaks
  on 7.1.2's engine. Their compacts run on 7.0.6.
- Recordings (select/synth/uselect/pmk checksums, from the zips' central
  directories): 11 of 14 voices are the same from iOS 7 to 10, only the clc
  front-end data changed. Nicky was rebuilt in iOS 8 and again in 10 (iOS 7's
  enhanced synth is 107 MB, iOS 10's 143 MB); Gordon's 7.1 recording differs
  slightly from 8's (same sizes); Martin's compact changed in 8 and 10. The
  iOS 10 voices on our iOS 10 engine are byte-identical to macOS 27's `say`.
- Key `siri7/<Name>` (enhanced) / `siri7/<Name>Compact`; files in
  Downloads/siri7/<folder>/ (the zip's AssetData, flattened, with a `locale`
  file); engine and common data are ios70's (vxstream.c open_engine). Rules:
  iOS 7.0's user_rules.txt for the language. They change pitch themselves.
  Language switching: never a release's own voice (VoiceOver couldn't use
  them); from a Siri voice, the same family is nearest and the same gender
  wins (Nicky -> Marie, Aaron -> Daniel). Shown as "iOS 7 Siri" (7.0.6) in
  every app; the compact and enhanced are separate downloads.
- The iOS 7.0 voices' broker.hdr lists Siri's own resources, which the engine
  loads itself (VX_FILES shows them mapped): a user dictionary
  (siri_<voice>_pron.dat, siri_enu_prons.dat), rule sets (siri_<voice>_rules.dat,
  ~390 rules, nav_<voice>_rules.dat) and, for the premium voices, two
  active-prompt databases (apdb_tp_*: Domain siri, Mode automatic, ~3,460
  recordings of Siri's phrases, with their text and L&H+). The databases work
  by themselves: wherever text matches a recording's words the engine uses
  the recording (the woodchuck answer, "In three miles, turn right", also
  pieces of ordinary sentences), so they're kept. The rule sets turn Siri's
  canned replies into explicit `\e\prompt=siri::SCAN...\` references, and
  those fail in fe_promptorth (88e02014; it wants Siri's prompt texts,
  enu_yosemite_prompts, which no asset or firmware has): the whole phrase is
  silent (ttsProcessText2Speech 0x80000014, "Now, now."). vxengine.c m_open
  reports `siri/<x>/rules` and `nav/<x>/rules` missing. The 7.1 compacts'
  rlst rule sets have no prompt references and stay. No other voice we offer
  has active prompts (iOS 5-7 enhanced, the Mac voices here: Lion Tom,
  Mavericks Allison and the rest downloaded).
- Fast code: the 18 offered downloads profiled into tools/profiles/ios70.txt
  (16,038 -> 23,287 block starts; profiling through vxstream at VoiceOver's
  settings found 20 more). Enhanced Aaron with the recorded phrases, Mac,
  rate 190, first audio, before -> after the fast-code work below: "Home button"
  44 -> 24 ms (18 without the databases), "Settings, button. Double-tap to
  open." 55 -> 27 (20), a 70-character sentence 292 -> 142 (99). Compact
  Aaron 17 / 15 / 56. Opening an enhanced Siri voice takes ~0.5 s, mostly
  setup the engine does in the interpreter.

## Fast code: host helpers, leaves, a lookup cache (2026-11-01)

Sampling enhanced Aaron (above) found most of its time outside real work:

- The active-prompt lookup calls the engine's own C library (strchr, strlen,
  strcmp, strncmp, strstr, memcpy, memmove) and log_HasTraceTuningData-
  Subscriber, 231,000 times a sentence; that one asks up to six loggers
  through indirect calls whether any wants tuning traces (the last one's
  level check always says no; no trace ever gets past it). tools/recomp.py
  HOST_FUNCS turns BL calls to them into host code (core/recomp_rt.h
  rt_strchr ...), for ios70 and ios7, whose code they were checked against
  (the other engines' copies differ, e.g. strcmp's result range); the same
  for fxd_S32ShMultRndS32S32. Prompt overhead 40% -> 21% of the time.
- Unit selection calls its distance functions (small static functions inside
  uselect_InitForPreselDistFunc) through pointers, ~1.08 million times for
  one 70-character sentence, each through the dispatcher's binary search over
  ~37,000 entries and four register-file copies. Now: Cpu.ncache (512
  direct-mapped lookup_native answers, misses too), rt_icall (straight into
  the target's recompiled function), and leaves: recomp.py emit_leaf writes
  a second version of every call-free, VFP-free piece of code reachable from
  an entry point (direct-call targets, and entries nothing else in their
  function reaches) as lf_<build>_<addr>(Core *), run on the caller's own
  registers with no copies; BL sites call it directly and icall sites through
  a <build>_leaf() switch. An exit other than a return hands over to the
  dispatcher. 125-371 leaves per engine.
- Separately built fast code (NVDA, the Windows and Linux app, Android) gets
  rt_icall through an optional cv_native_bind_icall export (native_glue.c),
  so libraries built before 0.4.1 still load (ABI 1) and use rt_call.
  Android's Recompiler.java writes exactly what recomp.py writes again
  (diff -r over all seven engines empty): it had also missed the
  integer-register copies (ef39126), so phones were 20-35% behind.

All seven engines byte-identical to the interpreter (195 cases: 13 corpus and
Siri lines on iOS 3-7, iOS 5/6/7 enhanced, Mountain Lion, Mavericks compact
and premium, Siri compacts and enhanced). Mac, rate 190, first audio of a
70-character sentence, before -> after: iOS 3 25 -> 20 ms, iOS 6 27 -> 21,
iOS 7 37 -> 29, iOS 6 enhanced 57 -> 41, iOS 7 enhanced 53 -> 38, Mountain
Lion Daniel 34 -> 24, Mavericks Ava 72 -> 43; "Home button" 7-14 -> 5-10.

## Fast code: tiny leaves inlined, decoder helpers forced inline; MacinTalk imports direct (2026-11-01)

- A recompiled function that passes its register copy K's address to a real
  function keeps K in memory: every register access is a load or store, and
  every guest store (a char store through c->mem) forces K to be reloaded.
  Two things leaked it: calls to leaves (lf_*(&K)) and shift_c(..., &K.c),
  which clang left out of line in large functions. Now thumb_ops.h's small
  helpers (g32 ... dp_op) are VX_OPS_INLINE (always_inline in generated code,
  plain static inline in the interpreter), and leaves of at most TINY_LEAF
  (24) instructions are also written as always-inlined lfi_* in the shared
  declarations, used by direct calls (lf_* stays for the icall switch).
  Indirect calls to leaves still pass &K; giving them a copy instead helped
  Ava (51 -> 46 ms) but slowed enhanced Aaron (150 -> 162), so it isn't done.
  Turning off clang's machine outliner or the stack protector made no
  difference. Android's Recompiler.java writes the same (diff -r empty, all
  seven engines); 195/195 cases bit-identical to the interpreter.
  Mac, rate 190, whole 70-character sentence (busy machine, before -> after):
  iOS 3 137 -> 80 ms, iOS 5 204 -> 88, iOS 6 187 -> 86, iOS 7 177 -> 120,
  iOS 6 enhanced 233 -> 175 (inlined leaves alone; 330 -> 220 with both, in
  a busier run), Ava 81 -> 72,
  Siri Aaron compact 230 -> 184; first audio 5-20% lower.
- MacinTalk: calls to imports went through the image's stub (Leopard's
  self-modifying `jmp rel32` jump tables, 10.6+'s `jmp [pointer]` stubs),
  which recompiled code can't run: each call left it, interpreted the jmp
  and trapped. Leopard Alex made ~45,000 such calls per sentence (vDSP_svemg
  and friends, its unit selection). recomp_x86.py stub_target resolves a
  stub as the loader bound it and calls the host function (x86_rt_trap, the
  interpreter's do_trap) or the target's recompiled function directly; the
  stub and pointer sections join the hashed ranges. 790 / 915 / 1113 calls in
  Leopard / Snow Leopard / Lion; Tiger's PIC stubs aren't matched (its voices
  were fast already). Alex: whole sentence 205-227 -> 148-176 ms; no
  interpreter left in its profile (AAC decoding, vDSP_svemg's serial sum,
  which stays serial: reordering it would change the audio). Speech is
  sample-identical; as before, Alex, Vicki and in long runs a few others
  differ from the interpreter only in pause lengths (MacinTalk sizes pauses
  against its audio clock, and faster code runs further ahead: Leopard
  Victoria's four longest corpus lines now do too; their speech segments are
  identical).
- Zip downloads on iPhone/Mac (ZipExtractor, MacVoicePackage): when
  finalizing, Compression can hand out what it holds over several calls with
  no input left; the loop stopped after the first and reported "inflate:
  unexpected end". Every Siri voice zip hit it (compact and enhanced).
- Typed commands: "\toi=lhp\ ... \toi=orth\" written as plain text (no ESC)
  becomes ESC\toi=lhp\ in vxs_start (typed_commands) for Vocalizer voices on
  every platform, exactly as typed: "\toi=LHP\" stays ignored by the engine,
  as on Apple's systems. Text that already has ESC before the backslash is
  left alone.

## iOS 7's Siri voices on iOS 7.1.2's engine; 7.1.2 read in place (2026-11-01)

- All 14 Siri voices, compact and premium, speak on 7.1.2's engine (subagent
  test, interpreter): the 7.1 premiums (2014 pmk data, version 3) and the
  Mandarin pair (fe/fe_pw) need it. Mandarin also needs `_sscanf`, which
  7.1.2's voiced imports (with `_fprintf`; 7.0.6's has `_atoi` instead): the
  fe_pw/maxent model loader reads tags like "#mdl#%d#%u", "[%i,%u%n", 414,000
  calls at open (~4 s interpreted). vxengine.c h_sscanf runs each conversion
  through the host's sscanf and stores at the guest pointers with the guest's
  sizes.
- So the Siri voices run on 7.1.2 (vxstream.c open_engine; 7.0.6's engine
  where only it was imported, which runs all but the voices
  tools/siri_catalog.py marks "needs": "ios7"; cv_catalog.c siri_needs_712,
  voices.py). Rules stay iOS 7.0's. The iOS 7.0 voices' output on 7.1.2 is not
  bit-identical to 7.0.6 (same lengths, pitch and pauses; premiums join units
  1-4 samples apart), and 33 of the 36 iOS 7.0.6 built-in languages are
  identical on 7.1.2 (not pl-PL, ru-RU, zh-HK); the iOS 7 voices themselves
  stay on 7.0.6. Martha premium says "Settings" as "location services settings": Apple's database has a prompt "Settings" (12517) whose units are exactly prompt 12305's, "location services settings" (identical audio). Kept: the same data on the same engine, as iOS 7.1 had it.
- 7.1.2 used to cost the whole root filesystem (1.17 GB streamed). The IPSW
  member is deflated, but the image is encrypted (encrcdsa, 512-byte chunks,
  holding a zlib UDIF), so after a short Huffman start deflate stored it:
  5-byte headers, blocks of 16383-16401 bytes. rangefs.py reads it in place by
  range requests: the start (inflated) and the end (the member ends with a
  stored block, at the image's end) are exact anchors; between two exact
  anchors the header count is exact and the count to any point between is a
  random walk of ~4.6 bytes per block, so it rounds to the exact one (sigma
  0.001-0.05 blocks); a run read on from a placed stretch knows its next
  header. The content confirms (a zlib header where the UDIF table says a
  deflated chunk starts; text/code not noise: a wrong placement is off by
  5-40 bytes, never whole AES blocks, so it decrypts to noise). The image's
  last bytes are a compressed block: inflated with the 32 KB before as the
  dictionary. An inverted Range makes Apple's server send the whole file:
  ranges are clamped. Engine and common files byte-identical, 51 MB read,
  18 s. remote.py uses it for ios7 (ENGINE_ONLY), falling back to the full
  stream on any error; NVDA's "Get from Apple" now includes 7.1.2.
- Fast code: the 28 Siri downloads profiled on 7.1.2 (corpus at VoiceOver's
  settings, as for ios70): tools/profiles/ios7.txt 14,304 -> 25,420 block
  starts. 221/221 cases bit-identical (the usual 195 plus Aaron, Arthur,
  Hattori, Li-mu, Martha on 7.1.2). Enhanced Aaron's first audio on 7.1.2
  matches 7.0.6's.
- iPhone downloads crawled (four Siri zips at ~20 KB/s each for 8 minutes;
  the same file at 2-3 MB/s on the Mac): background-session traffic has the
  lowest priority and yields to anything else on the network (here a Mac
  uploading to iCloud). Downloader.swift now runs downloads in an ordinary
  session while the app is in front and moves them to the background
  session, at the byte they reached (resume data), when it leaves, and back
  when it returns (setActive from the scene phase). A download that finishes
  just as it's handed over is delivered, not restarted.
- Interrupting a long utterance: enhanced Siri Aaron makes a 317-character
  sentence's 8.75 s of audio in 1.17 s, but in a few silent unit searches
  (634 ms before the first audio, 256 ms later on); a cancel waited for the
  engine's next audio callback, so the next phrase took 155-216 ms. Now
  vxs_cancel asks the speaking engine to stop (vx_request_stop): at the
  engine's next library call (on_trap) it makes the engine's own
  ve_ttsStop / vauto_ttsStop on its thread, as iOS did from another thread.
  The engine checks between stages (not inside the search itself): next
  phrase after interrupting 48-83 ms. Other voices were already 8-20 ms.
- Mavericks premium voices (iOS 10's engine): tools/profiles/ios10.txt came
  from a few voices with English text; Petra ran 38 M interpreted
  instructions a sentence (first audio 403 ms), Samantha 14 M, Audrey and
  Zuzana 9 M, others 1-8 M. All 51 downloaded premium voices profiled with
  the corpus plus a phrase in each language: 11,500 -> 19,118 block starts,
  none interpreted now (Petra 94 ms, Samantha 75, Tom 26). recomp.py
  ICALL_COPY_BUILDS (ios10 only): indirect calls to leaves pass a copy of
  the registers (Ava 51 -> 46 ms; slower for 7.0.6). 221/221 bit-identical;
  Recompiler.java the same.
- Guest space 1.06 GB (herwigfelix, PR #2) so Mavericks Anna's mappings fit.
  Fast code checks addresses against the GUEST_MEM_SIZE it was compiled
  with: fast code built on users' machines before 0.4.1 (NVDA, the Windows
  and Linux app, Android) faulted on Anna (read8 0x4038b381). native_glue.c
  now exports cv_native_guest_mem; the loaders take a library without it as
  1 GB and call vx_set_native_limit, and an engine whose files are mapped
  past that limit (only Anna) runs interpreted until the fast code is
  rebuilt. Rebuilt fast code: 221/221 identical, Anna 9 ms to first audio.
- Issue #1's stutter (Monica, iOS 5/6): every voice runs at about real time
  in the interpreter (1.0-1.2x on a loaded Mac, all languages alike) and
  36-43x with fast code; below real time it stutters. No Monica-specific
  cause.
- The worker may run at most LEAD_FRAMES (3 s) ahead of playback (vxstream.c
  ring_write; a reader idle for a second lifts it, so writing to a file never
  stalls). With the old 47 s ring an enhanced voice raced through a long
  post's sentences, each with its silent unit search, and a swipe landed in
  one. A long post played in real time and interrupted after 1-8 s, next
  phrase (enhanced Aaron): 10-68 ms before, mostly 4-9 ms now (a stop still
  waits when it lands in a search).

## Windows self-update: closing the app, voices in use (2026-11-01)

Tested on the ARM64 VM (an x64 app under emulation) with a 0.4.1-labelled build
updating to a 0.4.2-labelled one through a local releases.json.

- The app used to close itself as soon as the setup started, before UAC was
  answered: a No left nothing running. Now it Popens the setup
  (`/SILENT /SUPPRESSMSGBOXES /CVUPDATE=1`), stays, and waits. A declined UAC
  ends the setup with code 2 in about 0.5 s, and the app says it wasn't
  updated and offers to try again. Code 0 with the app still running means
  the new one is open, so the app closes.
- Not the Restart Manager: on Windows on Arm, XtaCache (the x64 translation
  cache service) holds `Classic Voices.exe` open while the app runs. The
  Restart Manager lists it, can't stop it (it stopped the service and left it
  stopped), and the setup aborted: "Some applications could not be shut
  down", then Abort for the suppressed box. So `CloseApplications=no`, and
  PrepareToInstall (elevated, after UAC) closes the app itself: taskkill /IM
  (WM_CLOSE; `frame.updating` skips the "quit anyway?" question), then /F
  after 5 s. The app closed about 1 s after UAC Yes, and the new one opened
  2.6 s after that.
- The reopen line runs only with `/CVUPDATE=1`: an admin's /VERYSILENT install
  from a service session used to open the app in session 0 and hang
  `Start-Process -Wait`.
- A SAPI program (a screen reader) with cvsapi64/32.dll loaded is never
  closed. Each DLL has its own [Files] entry with `BeforeInstall: MoveAside`,
  which renames it to `*.<time>.old` (Windows allows renaming a loaded DLL)
  just before the new copy goes in. After ssPostInstall the renamed copies are
  deleted if free; one still loaded stays until the next install or the
  uninstall ([UninstallDelete]). No RestartReplace: each one added a
  PendingFileRenameOperations entry. If the setup stops partway, rollback
  deletes the new copies and DeinitializeSetup renames the old ones back.
  This was tested by aborting on a locked file while the 32-bit DLL was
  loaded.
  - The renaming used to happen at ssInstall, before the Restart Manager
    abort, so an aborted setup left SAPI with no DLL.
- A SAPI client that reuses a voice token it got before the update gets
  0x800703FA (ERROR_KEY_DELETED), because regsvr32 recreates the tokens.
  Enumerating again works, even with the old DLL still loaded. Any reinstall
  does this.
- `[InstallDelete] {app}\_internal`: files a new build no longer ships go.
- Downloaded updates (`%TEMP%\classicvoices-<version>-<asset>`) are deleted
  at the next start, retried every 10 s while the setup that opened the new
  app is still ending. The NVDA add-on does the same for its downloads,
  including 0.4.0's `classicvoices-<version>.nvda-addon`.

## Siri enhanced voices: long sentences start sooner and stop at once (2026-11-01)

Nicky, rate 190, on the user's example, a 140-character line with a long
path ("the release notes draft at /private/tmp/claude-501/-Users-...md"),
which spells out to well over 100 words. The earlier measurements counted
only audio already playing, so they missed the real problem.
- First sound 638 ms (Aaron 776, compact Aaron 430, iOS 6's voice 59): the
  engine prepares the whole sentence first. Before Nicky's first sound:
  ~40% the sentence parse (fe_pos: mosyntsentana_DoParse, sgram_*,
  mosyntknowl_Unif*), 29% the prompt lookup (fe_prompt:
  activeprompt_Consult), 11% pcre (tokenizer, subtagging), 7% INFERENCE,
  2% unit selection.
- A swipe made in that time: Vocalizer's stop reaches the engine at once
  (vx_request_stop at the next trap), but the engine looks at it only
  between its stages. A swipe 80-150 ms in waited up to 212 ms for the
  parse to end, then the next phrase; 400 ms in, up to 155 ms for the prompt
  lookup and unit selection, which make no library calls for that long.
  The iOS 6 voices stop in 0-1 ms.

Changes (tools/recomp.py and Recompiler.java, identical output):
- HOST_LOOPS: activeprompt_Consult's search, per text position, for the
  first record of type 0x22 there (24-byte records), runs as host code,
  matched by its exact instructions (7.0.6 and 7.1.2). The bullet: 1.43 M
  scans of ~8 records. 638 -> 578 ms.
- COPY_FUNCS: inside activeprompt_Consult, leaf calls (direct and through
  pointers) get a copy of the registers. With the recomp_rt.h helpers now
  always inlined (RT_INLINE), no call takes K's address, and K stays in host
  registers. Neither change alone helps (584, and the earlier 481 ms); both:
  578 -> 517 ms (Aaron 729 -> 670). The same for the parser's hot functions
  gained ~10 ms for Nicky and cost Aaron 5 ms, so it was not kept.
- INTERRUPT_FUNCS: while a stop is pending (Cpu.interrupt, set by
  vx_request_stop, cleared when vx_speak starts) a call to
  mosyntknowl_Unif2 fails at once, as its own failure path does: the
  recorded bindings are undone, 0 is written through its seventh argument,
  and it returns 0. With nothing unifying, the parse ends within a few
  hundred steps through its normal path. A swipe during the parse:
  212 -> 5-12 ms (next phrase 26-38 ms after the swipe).
  - Nuance's own hooks, mosyntpal_CheckInterrupt (every 1000 parse steps;
    negative = abort) and IsAborted, are stubs answering no in Apple's
    build. Answering yes stops the parse in 0 ms, but through its error path,
    which leaks ~100 KB of guest heap per sentence (high-water 13 -> 41 MB
    over 300 cut-off parses, then the engine reopened). With Unif2 instead:
    flat at 13.0 MB over 600.
  - After 40 cut-off sentences (random 20-420 ms, both the path and a long
    prose sentence), phrases are sample-identical to a fresh engine's
    (Nicky, Aaron, compact Aaron).
  - Mavericks' Unif2 is compiled differently, so it isn't included.
- Interrupting a sentence already playing: Nicky's stop takes 2-9 ms. The
  ~58 ms to the next audible sound is "Home button." itself: 28 ms of work
  plus 26 ms of silence at the start of her recording. Aaron's stop took
  36-55 ms there; an earlier measurement that seemed faster counted the old
  sentence's leftover audio.

## Fast code: the prompt lookup's word loop native, more leaves inlined, copies at indirect calls (2026-11-02)

Nicky's first sound on a 253-character post sentence went 225 -> 160 ms, and
on the 147-character path line 516 -> ~390 ms (Mac, rate 190).
- activeprompt_Consult runs once per phrase in the prompt database (58,532
  a sentence, longest first; activeprompt_db_Consult), and each run walks
  the whole text word by word: 225 M guest instructions for the post. The
  second HOST_LOOPS entry (7.1.2 only: 7.0.6's code differs) runs a whole
  try natively: the phrase against one word until a character differs, then
  on past the word and its separators. A try that does anything else (the
  whole phrase matching, a record of type 0x22 at a position, the text's end
  or a bound) is left to the guest code from that try's start, which redoes
  the same stack stores before it reads any. Patterns are now chunks
  (several byte ranges, IT blocks included) and may fall through to the
  guest code. 225 M -> 9 M instructions; 36/36 Siri 7.1.2 lines identical
  to the interpreter (Nicky and Aaron: the bitcheck lines, the post, the
  path line, numbers and times, directions).
- TINY_LEAF 24 -> 160: every leaf up to 160 instructions is inlined at
  its direct calls, so they no longer take K's address. Code +2.4%. Every
  engine the same or faster (iOS 5 28 -> 22 ms on the post; Nicky 186 -> 167).
  Above 160 nothing changes.
- ICALL_COPY_BUILDS: every build. One indirect call site handing K's
  address to a leaf keeps a whole function's registers in memory (pcre_exec2
  had exactly one; its compiled code stored the PC twice per instruction and
  reloaded it after every guest store). Copies at those sites, except in
  unit selection's functions (nocopy_funcs, "_uselect_"), whose distance
  functions are called ~1 M times a sentence. Including uselect cost enhanced
  Aaron 7 ms on the path line. Post: iOS 3 32 -> 26 ms, Nicky 170 -> 160,
  the rest the same or better.
- A third HOST_LOOPS entry, in 7.0.6 and 7.1.2: the sentence parser's
  hash-chain walk (37 buckets; 2.4 M steps on the path line), with two
  exits ("exits": labels the code jumps to). 2-7 ms on long lines.
- Tried and dropped:
  - A switch per TBB/TBH over its own table's targets, instead of the
    dispatcher: no change (40,000 slow dispatches a sentence).
  - Native PCRE: the engine's is Nuance's own (pcre_exec2, frame blocks), so
    the same results couldn't be promised.
- What's left before the post's first sound (193 M guest instructions):
  PCRE 63 M (the tokenizer and the subtagging rules), unit selection 28 M,
  INFERENCE 22 M (and most of the host memmove time), the parser ~25 M.
  Siri's voices use Vocalizer's large front end (clc cfg4, with the parser);
  Mavericks' compacts on the same engine use cfg1 (46 ms).
- Bounds checks on guest memory cost ~9% (162 -> 147 ms without them, as a
  measurement only). Dropping them would need a 4 GB reservation with guard
  pages and fault handling on every platform; not done.

## Voice samples before download, update notice in the Apple apps (2026-11-02)

- "Play sample" (the row's VoiceOver action) on a voice that isn't
  downloaded plays ios/Samples/<identifier without
  com.levigobin.ClassicVoices.>.m4a, bundled as a folder (project.yml).
  tools/make_samples.py makes them: each Siri, enhanced and Mac voice is
  downloaded from Apple with the NVDA add-on's download code, says the row's
  greeting (VoiceItem.greeting) through linux/cvsay.c built for the Mac, is
  encoded as 40 kbps AAC (~25 KB, 4-5 s) and deleted again. The engines come
  from the installed app's Synth.appex/Contents/Resources/Voices. Resumable;
  WORKERS=6 downloads at once. Build cvsay on the Mac without
  -Iports/posix/compat (its runetype.h breaks the SDK's ctype.h).
- Downloaded Siri voices never played their sample in the app:
  DirectPlayer.readableHere took "siri7/..." for a built-in voice, so the app
  ran the engine itself on files only the extension can read (silence).
  They now go through the system, as the other downloaded voices do.
- UpdateCheck.swift: once a day, each newer release offered once (as
  update.py). These apps are built in each person's GitHub account, so the
  alert says to build again; on the Mac, Copy Command copies the build
  command. A Mac app that installs updates itself needs a published Mac
  build with nothing of Apple's in it (engines imported in the app, fast code
  built on the Mac, Developer ID signing and notarization).

## The released Mac app: nothing of Apple's, updates itself (2026-11-02)

- Target ClassicVoicesMacPublic (+ SynthMacPublic, EngineCodeMacPublic):
  same bundle identifiers and App Group as ClassicVoicesMac, Developer ID
  signed with the hardened runtime, CV_PUBLIC in Swift. No Voices folder and
  no build/gen* in it; tools/release_mac.sh refuses to package if anything of
  Apple's is inside, notarizes, and makes ClassicVoices-mac.dmg (first
  install) and ClassicVoices-mac.zip (what the updater installs).
- The app isn't sandboxed (it runs Zig and replaces itself); the extension
  is, with disable-library-validation. Tested on this Mac: a sandboxed
  hardened process loads a Zig-built library the unsandboxed app wrote; a
  file a sandboxed process writes gets com.apple.quarantine (0086), which it
  can't remove, and loading a quarantined library brings up a Gatekeeper
  dialog. So every library is written by the app, into the App Group.
- Engines: MacApp/EngineImport.swift (remote.py + firmware.py in Swift):
  range requests on the IPSW's central directory, the root filesystem
  inflated on the way, encrcdsa decrypted with The Apple Wiki's key, read with
  DiskImage/HFSVolume (now with resource forks and decmpfs for iOS 10), into
  <group>/Voices/<build>. All seven checked identical to the bundled ones
  (iOS 3 30 s ... 7.0.6 7 min). 7.1.2 comes before 7.0.6 so the Mavericks
  lid.dat is 7.1.2's. A dropped connection resumes from its byte.
  VoiceCatalog.builtIn is now reloadable (store op "reload").
- Fast code: MacApp/RecompARM.swift and RecompX86.swift write byte-identical
  output to recomp.py / recomp_x86.py for every engine (0.1-0.3 s each).
  FastCodeBuilder downloads Zig (ziglang.org index SHA-256), compiles with
  the same flags as fastcode.py into <group>/Native/cvnative_<build>.so (iOS
  6: 1 min 50 s on 8 cores; bit-identical speech, ~35x the interpreter) and
  cvmtnative_<gen>.so for MacinTalk: the dump comes from MT_DUMP + mte_open
  in the app; ports/apple/mt_native_glue.c and mt_native_dl.c hand the x86
  runtime in and the set out (Mach-O can't leave the generated code's
  references to the host undefined). A .stamp beside each library (app
  version, engine size and date) rebuilds it after an update.
- vxstream.c: VX_NO_STATIC_NATIVE leaves out the weak static tables (Mach-O
  can't link weak undefined symbols).
- MacUpdater.swift: Update Now downloads the release's
  ClassicVoices-mac.zip, checks its size and GitHub's SHA-256 digest and its
  signature (Developer ID, team 7WV49AN2BX, this bundle identifier), swaps it
  in with replaceItemAt, quits, and a shell waits for the old process,
  re-registers the app, restarts axassetsd and opens it.
- Compile flags for the generated code (fastflags in ios/project.yml,
  FastCodeBuilder, fastcode.py, build_native.py, Android FastCode.java):
  `-fno-slp-vectorize -mllvm -enable-newgvn` (and -g0 for Zig, which adds
  debug info otherwise). With -ftime-report: LLVM's SLP vectorizer spent
  292 of 294 s on one iOS 7.1.2 file (ios7_061.c), and classic GVN 55 of
  65 s on iOS 6's biggest. Whole-engine builds on the Mac (14 jobs): iOS 6
  110 -> 28 s, 7.1.2 290 -> 53 s; Apple clang -O3 iOS 6 90 -> 30 s. And
  the code is faster without the vectorizer: iOS 6 sentences 1.32 -> 1.10 s
  (Apple clang -O3 and Zig -O2 alike), Nicky's first sound ~3% sooner.
  Output bit-identical (WAV compares, full bitcheck). Libraries built before
  are rebuilt (FastCodeBuilder.flagsVersion).
- The Mac app's compiles: every core at utility QoS (still the performance
  cores; gives way to speech), biggest files first, progress per finished
  file (it was reaped in start order and seemed stuck at 51%).
- Firmware comes in 16 MB parts over 6 connections (ParallelFetch), inflated
  in order: 13 MB/s here against 2-3 on one connection.
- vxstream: an engine opened before its fast code existed takes it at its
  next utterance (vx_has_native + install_native on reuse; the loader stats
  the library again when it was missing). MacinTalk: cv_mt_native_refresh
  before each engine opens.
- Tested on this Mac 2026-11-02: the released app imported all seven
  firmwares (13 MB/s) and all four MacinTalk releases, built every
  engine's fast code in 16.5 min (seven iPhone engines ~9 min), and
  updated itself 0.4.0 -> 0.4.1 from a local feed in 4 s
  (`-updateFeed http://localhost:8765/releases.json -updateNow YES`;
  ATS refuses http://127.0.0.1 but allows localhost) without rebuilding
  anything: the libraries' stamp is a hash of FastCode/ (semantics headers,
  glue, profiles) plus flagsVersion, not the app's version.
- Leopard's MacinTalk code uses x86_atomic_begin/end (lock prefixes):
  mt_native_glue.c ABI 2 hands them in. One engine failing no longer stops
  the others' builds. Compiles stop when the app quits (orphaned zig
  processes otherwise kept running). MacinTalk files compile in ~15 s each
  (inlining, jump threading, CSE, SROA; no single pass to blame): ~3 min a
  release.

## The Mac OS X compact voices from Apple's installers, everywhere (2026-11-02)

- Lion, Mountain Lion and Mavericks installed their Nuance compacts with the
  system: they are in the installer's Essentials.pkg (Lion: 24, plus Kyoko,
  Ting-Ting, Virginie and Yannick only in BaseSystem.dmg; Mountain Lion 33;
  Mavericks 36 = 97). Apple's swcdn voice packages mostly hold only the
  premium voice (Ellen, Agata: no compact; Mavericks Diego: compact last in the
  gzip). extracted/mac10x had them from local installers, so only builds made
  here carried them; the released Mac app, CI builds, NVDA, Windows, Linux and
  Android had only compacts that came with a premium download. The released Mac
  app lost them on the user's Mac (VoiceOver kept the old entries: a name-less
  "English" row that does nothing).
- Sources: Lion and Mountain Lion are Apple's 2021 InstallMacOSX.dmg links
  (same files as macOS Installers/), Mavericks archive.org
  macos-tutoriais-mac-os-x-mavericks-10-9-5 (6.5 GB ISO, same size as the local
  one, different MD5 in the HFS journal; the voices are identical).
- Each Essentials.pkg keeps the compacts together near the end of its payload
  (Lion gzip, ML/Mavericks bzip2), so `tools/mac_compacts.py recipe` writes
  MacCompacts.json (ios/Shared and nvda/.../_classicvoices, Android assets):
  the installer byte ranges to fetch (Lion 30.4 MB, ML 36.7, Mavericks 42.5),
  the chain of streams over them (UDIF zlib chunks, HFS file runs, xar offsets
  folded in; only the chunks used), the payload entry and a SHA-256 + locale
  per voice. Nothing of Apple's is in it.
- Entering a gzip stream mid-way: a deflate block boundary is found by trial
  (bit shift 0-7 at each byte), and decoded with a 32 KB dictionary; decoding
  with two complementary dictionaries proves the voices don't depend on the
  unseen window (they don't: the boundary is 0.5 MB before them), so clients
  use zeros. bzip2: the block magics (48-bit, bit-aligned) bound the blocks;
  they're rewrapped as "BZh9" + blocks + end marker + combined CRC (rotl1 ^
  block CRC), as bzip2recover does.
- Clients: nvda/.../maccompacts.py (NVDA "Get voices" list, Linux
  classicvoices-data `all-compacts`, the desktop app fetches each release once
  when its firmware is there, `.compacts` marker so removed voices stay
  removed), ios/MacApp/MacCompacts.swift (released Mac app setup, into the App
  Group Voices root like the bundled ones: same identifiers), android
  MacCompacts.java + Bzip2.java (Android has no bzip2; auto-queued like the
  pronunciation packs). CI (build.yml) fetches them into extracted/ for the
  iPhone/Mac builds and into the NVDA data zip's Downloads/.
- Verified: all 97 byte-identical to extracted/ (Python from the real servers,
  17 s); Java decoder output = Python's for all three, cpio + SHA-256 all match;
  the released Mac app fetched 110 MB on launch and the system lists them.
  `say -v "X (Mavericks Compact)"` gives the same audio for every Mac compact
  (old ones too: a `say` name lookup quirk); AVSpeechSynthesizer by voice gives
  each its own.

## 0.5.0: fast code an older version built is built again (2026-11-02)

Only the Mac app (FastCodeBuilder.stamp) rebuilt fast code after an update;
the Windows and Linux app, NVDA and Android only checked that the files were
there, and 0.4.0's still load (ABI 1), so an update kept the old, slower code
(about 5x slower than 0.5.0's on a paragraph, measured on the Mac).
- fastcode.stamp(): SHA-256 (16 hex) of FLAGS_VERSION ("f2", bump it when
  FAST_FLAGS or anything else not hashed changes the output), recomp.py,
  native_glue.c, thumb.h/thumb_ops.h/recomp_rt.h and the seven engine profiles
  (by name, CRLF folded, so the add-on's copy, the repo and the Linux install
  hash alike). A build writes Native/cvnative_<build>.stamp; up_to_date()
  wants the files and a matching stamp (no recompiler here: whatever is there
  counts).
- Desktop app: fast_code_missing() is "not current", so start_fast_code at
  launch rebuilds (FastCodeAuto, default on); the page says "fast code from an
  older version" and offers "Update the fast code". NVDA: _update_fast_code
  30 s after NVDA starts rebuilds outdated fast code in the background, only
  when cv_paths.app_data_root() is None (the app shares that data and does it
  itself), and says "fast engine code is updated". nvda/build_native.py stamps
  the CI data zip's DLLs. Linux classicvoices-data: native stamps and now uses
  FAST_FLAGS with clang (it had none), status lists outdated builds,
  android-pack stamps too.
- Android: android/build.sh writes assets/fastcode/stamp with fastcode.py's
  stamp (Recompiler.java mirrors recomp.py: a change only to it needs a
  FLAGS_VERSION bump); FastCode.current() compares; missing() includes
  outdated, so startIfNeeded at launch rebuilds. A data pack's stamp is
  read-only like its code: deleted before writing.

## 0.5.1: voice files mapped on Windows, speech ahead of builds, language switching off (2026-11-04)

- Windows guest memory (nvda/src/vx_win.c): vx_open asks vx_mmap_reserve for
  GUEST_MEM_SIZE with the low MAP_LO (64 MB: image, heap, stack) committed and
  the rest a placeholder (VirtualAlloc2, Windows 10 1803+). Each map_file_fd
  takes the next piece: a voice file becomes a copy-on-write view of the file
  (MapViewOfFile3, MEM_REPLACE_PLACEHOLDER), anonymous mappings (fd -1, which
  now call mmap on Windows) committed zero pages. Before, the whole 1.06 GB
  was committed and every file read into private memory: NVDA had 2.7 GB with
  iOS 3 and iOS 6 loaded (a premium Mac voice is a 415 MB file). Probed on
  Windows 11 (x64, x86, ARM64): placeholders split at 4 KB, and a view into
  one takes any page-aligned address and file offset, but its size must not
  pass the end of the file (a page-rounded size fails with error 5): the view
  is the file's exact bytes in a page-rounded placeholder. Pieces go upward
  without gaps; a vectored exception handler gives zero pages to an access
  above the last piece (a read past a mapping), as the committed region did.
  Older Windows, or any failure, reads the file as before; CV_NO_MAP=1 forces
  that. Windows 11 deleted a file while it was mapped (POSIX delete); older
  Windows 10 may refuse while a program has the voice loaded.
  Measured on the UTM Windows 11 ARM64 VM (x64 and x86 builds, the user's own
  data, open + first audio, working set; audio checksums identical mapped or
  read): Mountain Lion premium Samantha 1.0-2.2 s -> 0.23 s, 471 -> 35 MB;
  iOS 7 Siri Catherine 3.0-4.8 s -> 0.57 s, 245 -> 35 MB; iOS 7.0 enhanced
  Karen 0.8-1.9 s -> 0.41 s, 150 -> 30 MB; compacts unchanged when cached.
  SAPI (cvsapitest bench, the test DLL put in front for one user by an HKCU
  CLSID entry, no admin): Catherine's first utterance 1061 -> 447 ms, warm
  phrases a little sooner.
- vxs_wait(stream, timeout_us): a reader that found nothing waits on a
  condition the ring writer signals (only when a reader waits: a seq_cst fence
  then a look at waiters), instead of sleeping 1 ms. NVDA (ctypes lets go of
  Python's lock), SAPI (was a 0.5 ms high-resolution timer), Speech
  Dispatcher and Android use it; the Apple audio unit's render thread keeps
  its short sleeps. Mac, iOS 6 Samantha: first audio 6.4 ms vs 7.4 ms.
- Priorities: vxstream's worker is above normal on Windows and -4 on Android
  (macOS/iOS: QoS user interactive already); NVDA's feeding thread too. Fast
  code compilers run below normal / nice 10 (fastcode.py), at background
  priority on Android, one core fewer everywhere; NVDA's in-process recomp.py
  runs with sys.setswitchinterval(0.0005) so NVDA's threads get Python's lock
  back quickly. NVDA builds the engine of the voice in use first. Interpreted
  (no fast code), iOS 6 is only 1.4x real time on an M-series Mac: slower
  machines stutter until fast code is built, whatever the buffering.
- NVDA: a background rebuild shows its progress in the data window, the busy
  message says what runs and how far; "Get firmware from Apple..." asks which.
  "Voices for other languages" failed to open in 0.5.0 whenever a language
  had no choice (mine.get(lang) None was "in" keys, then mine[lang] raised).
  Tested in NVDA 2026.3rc1 with a test config (-c, volume 1) and a scratchpad
  global plugin that drives the dialogs and the driver and writes a log; the
  installed NVDA has uiAccess, so a scheduled task starts it with
  cmd /c start (CreateProcess fails with 740). Zig as MinGW for local Windows
  builds: drop -static when linking a DLL (zig cc -shared -static makes an ar
  archive), and link exes against the DLL's .lib.
- languages.txt: the language "*" (every language not chosen otherwise, below
  a language's own line) and the voice "-" (keep the voice in use): "* * -" is
  switching off, "<key> * -" off for one voice (a voice's lines win over "*"'s
  as before). The NVDA, Windows/Linux app and Android pages have a "Switch
  voices when the text changes language" checkbox and "Keep the voice reading"
  per language.
- Where first-audio latency goes (2026-11-05, iOS 6 Samantha compact, fast
  code, median of 11; a reader on vxs_read/vxs_wait, so stream + engine):

  | phrase | Mac (M) | Intel i7-10710U, Linux x64 | Win 11 Arm VM, ARM64 | same VM, x64 emulated |
  |---|---|---|---|---|
  | Back. | 2.6 ms | 3.7 | 2.5 | 6.0 |
  | Home button. | 3.9 | 5.0 | 3.3 | 8.2 |
  | Messages, 3 new items. | 8.0 | 10.0 | 6.7 | 16.6 |
  | long (two sentences) | 16.1 | 17.6 | 12.6 | 29 |

  The reader gets its first sample within 0.1 ms of the engine's first
  sound; SAPI adds about 0.2 ms (client Speak to eng_Speak) and cvsapi
  0.5 ms (its log's first audio vs the stream's); NVDA's driver, Android's
  service and the speechd module pass each read on at once. All of it is
  the engine analysing the first sentence before its first sample, so it
  grows with that sentence. The higher Windows numbers on the user's VM are
  x64 code under Prism: 2.4x the native ARM64 time. ARM64 builds
  (zig -target aarch64-windows-gnu, the loader's _arm64 suffix) run in
  ARM64 processes only; NVDA and most SAPI programs on Arm are x64, which
  can load ARM64EC DLLs (llvm-mingw 21+, arm64ec-w64-mingw32; zig has no
  arm64ec), engine and fast code both.
- **ARM64EC on Windows on Arm (2026-11-05).** Every x64 program on Windows 11
  on Arm can load ARM64EC DLLs (Arm code with the x64 calling convention),
  which run natively. cvengine_arm64ec.dll (nvda/build.py --cc-arm64ec,
  llvm-mingw's arm64ec-w64-mingw32-clang; zig has no arm64ec) is what the
  add-on's lib.load and the app take when platform.machine() is ARM64 (x64
  Python says ARM64 there too), falling back to cvengine64.dll; the installer
  puts cvsapi_arm64ec.dll in cvsapi64.dll's place on Arm. Its fast code is
  cvnative_<build>_arm64ec.dll (vx_native_load: __arm64ec__, which defines
  __x86_64__ and not __aarch64__). On the user's VM, an x64 program with the
  ARM64EC engine, iOS 6 Samantha: "Back." 2.7 ms, "Home button." 3.6,
  "Messages, 3 new items." 7.5, the long one 13.9 (x64 engine there: 6.3,
  8.4, 16.8, 29.8); audio checksums identical; open 79 vs 118 ms.
  fastcode.py on Arm: llvm-mingw 20261006's ucrt-aarch64.zip (SHA-256
  pinned in LLVM_MINGW), only what's needed unpacked (clang.exe is a 13 KB
  launcher for clang-23.exe; ld.lld.exe; the aarch64 (ARM64EC links
  against its ARM64X libraries) and i686 sysroots, generic headers, clang's
  headers and builtins), then it builds _arm64ec and _32 (i686-w64-mingw32-
  clang) and removes the Zig an older version fetched. CI fetches
  llvm-mingw 20261006's ubuntu-22.04-x86_64 tarball (SHA-256 checked).
  Until it's built again, the ARM64EC engine loads the x64 fast code
  (cvnative_<build>_64.dll: an ARM64EC DLL calls x64 code and back through
  Windows' thunks), and fastcode.has_fast_code counts that as an older
  version's, so the add-on's update rebuilds it. Measured on the VM, iOS 3:
  the ARM64EC engine on x64 fast code matched the x64 engine exactly
  (8.8 / 8.1 / 16.8 / 23.4 ms, same audio): nothing is slower before the
  rebuild.
- **VoiceOver's items run together (2026-11-05).** VoiceOver on macOS sends
  each item as its own `<voice name="">` with no space between ("In" +
  "list view", "Prompt" + a spelled "i" at +50% pitch, seen in the Synth
  log's ssml=), and SSMLParser joined them: "Inlist view", "Prompti". A
  `</voice>` is now a word break unless there already is one; a prosody
  change inside an item still doesn't split a word ("Mc<prosody>Donald").
  NVDA puts the spaces in itself (as for eSpeak); SAPI fragments keep the
  text's own spacing.
- **How fast each engine starts (2026-11-05).** Mac (M-series), fast code,
  first audio for Back. / Home button. / Messages, 3 new items. / the long
  email: iOS 3-7.0 compacts 2.0-2.5 / 1.8-3.1 / 3.6-5.6 / 5.2-13.7 ms;
  iOS 5 and 6 enhanced 2.0-2.2 / 2.8-2.9 / 8.0-8.5 / 7.9-12.6; the Lion,
  Mountain Lion and Mavericks compacts the same as iOS 6/7; Leopard
  MacinTalk Fred and Victoria about 2 ms whatever the length (MacinTalk
  starts speaking before it has the whole sentence), Alex 3.9-5.8, Vicki
  5.7-11.3 (up to 24). On the Arm VM (ARM64EC): Mountain Lion premium
  Samantha 2.8 / 3.5 / 8.6 / 12.3, Lion Jill 2.7 / 3.7 / 5.6 / 8.1,
  Mavericks Allison 1.9 / 2.8 / 6.6 / 10.4, Siri Catherine 3.8 / 5.5 / 16.6
  / 25.5. `sample` of the Vocalizer engines speaking in a loop: 87-94% of
  the busy time in fast code, none in the interpreter; iOS 6's compact
  spends 60% in one guest function (0x0d74e4). MacinTalk Alex/Vicki: 38-41%
  in the AAC decoder (glint: decode_frame, cbrt, imdct, TNS), 24-37% in
  fast code, 0.2-0.4% interpreted. Two avoidable MacinTalk delays:
  mtengine's speak_one holds back 2048 frames while an utterance runs and
  polls every 500 us. Over 23 phrases x 3 rates, Tiger, Leopard and Snow
  Leopard never rewrote collected audio and Lion rewrote 1 frame (its
  one-frame silent kick); a 64-frame hold and 50 us polling took Fred
  2.0 -> 0.7 ms, Alex 4.5 -> 3.5, Vicki 9.2 -> 8.5. A cbrt table for the
  quantized AAC values saves 0.1-0.5 ms (not done). MacinTalk's output
  depends on timing (Alex changed under CPU load with no code change; an
  instant clock, mt_set_speed(1e9), makes it give up), so it can't be
  checked by one checksum.
- **MacinTalk: 64 frames held back, and a wait instead of polling
  (2026-11-05).** speak_one holds back 64 frames (was 2048) and
  mt_audio_take waits on the pacer's condition variable (the pacer
  broadcasts after each collect) instead of usleep(500). Checked against
  the old code by comparing the PCM (scratchpad wave/dump.c + compare.py):
  one-word phrases, all 24 Leopard voices x 10 words x 3 runs, identical
  to the sample. 10 longer phrases with Fred, Victoria, Alex, Vicki,
  Bruce, Kathy, Agnes, Junior (Leopard), Fred and Vicki (Tiger), Alex
  (Snow Leopard), Alex and Vicki (Lion), quiet and under load (yes on all
  14 cores): every take the new code made is one the old code made too.
  What varies with either: Alex's first run of a fresh process (cold
  voice data) shifts some quiet stretches by 2-3 ms; Lion's Alex and
  Vicki insert or drop one silent sample in the long email; Vicki's
  long email under load sounds different from 3.6 s on. First audio:
  Fred 2.0 -> 0.7 ms, Victoria 2.0 -> 0.8, Alex 4.5 -> 3.4, Vicki
  10 -> 8.5. tests/mt_stress (interpreted, cut-offs counted in frames
  received): no stalls; restarts per cancel that reached a speaking
  engine unchanged (Fred 83/84%, Alex 84/79%), more cancels reach one
  because the frames come ~90 ms sooner. mt_stress.sh was missing ios70.
- **32-bit programs and big voices (2026-11-05).** 32-bit builds have a
  512 MB guest space (GUEST_MEM_SIZE=0x20000000u), about 448 MB of mappings:
  Mountain Lion Samantha (447 MB) just fits, and about 30 of the 184 Mac
  premium voices don't (from their package sizes, x1.15 unpacked: Mavericks
  Anna, Mei-Jia, Audrey, Melina, Ting-Ting, Claire, Ava, Xander, Alva,
  Milena, Samantha; Mountain Lion and Lion Mikko, Maged, Melina, Ting-Ting,
  Anna, Claire ...). Largest free block on the VM (Windows 11 Arm, x86
  under WOW64): plain 32-bit exe 1757 MB (1700 with cvengine32.dll
  loaded), large-address-aware 2038 MB, 32-bit PowerShell 1495 MB; all
  could reserve 1.06 GB. Since vx_open only reserves (placeholders, files
  mapped as views), the full space would fit there; the bounds are
  compile-time in the interpreter, recomp_rt.h and the fast code
  (native_glue's cv_native_guest_mem), about 22 places.
- **Progress per step (2026-11-05).** Each fast code step has its own bar
  from 0: downloading the compiler (bytes), unpacking it (files),
  translating (recomp.py's own functions wrapped from fastcode.py, so its
  file and the stamp stay as they were: exploring a function counts 40%,
  writing it 60%; another interpreter runs `fastcode.py --translate` and
  prints progress lines), then compiling for each kind of program (files
  finished; a compiler run reports nothing inside one file). NVDA's label
  says which firmware of how many; a new message starts its bar at 0 in
  NVDA and the app. Android: Recompiler.run reports the same way, and each
  firmware is translated then compiled, each with its bar. The Mac app's
  bars already started over at each step.
- **Sideloadly 0.71 and Tiger's files (2026-11-06).** Sideloadly 0.71 signs
  every Mach-O in the app and fails on one with no signature: "Failed to
  process app binary (code -69): SignBinary(.../Voices/mt104/MacinTalk):
  macho sign/edit failed (-11)". Tiger's MacinTalk and SpeechDictionary
  (i386+ppc, 2005) are the only unsigned ones; mt105-107 and the iOS
  binaries carry Apple's signatures, and Oct 18's older Sideloadly took
  them. tools/package_ipa.sh now signs unsigned Mach-Os ad hoc, each in a
  temporary folder (in place, codesign took SpeechDictionary/ for a bundle
  and added _CodeSignature). Only bytes 16-2413 of the i386 slice change
  (load commands); __text starts at 4000 and the fast code's lowest range
  is 0x11100fa0, so it still matches; mtsay Fred/Victoria identical. Not yet
  confirmed with Sideloadly itself. Xcode builds are not affected.
- **Update checks while NVDA runs (2026-11-08).** 0.5.1 went up at 04:24 UTC;
  the VM's 0.5.0 add-on had checked at 03:49 and checked only at NVDA start,
  once a day, so it would have offered 0.5.1 a day later at the earliest.
  update.newer now asks GitHub at most every 6 hours (the desktop app and the
  add-on), and the add-on's thread checks 30 s after start and then hourly
  while NVDA runs. Tools > "Check for Classic Voices updates" asks at once
  (asked=True: offers a version announced before again, says when this is the
  newest, and says when GitHub can't be reached). The add-on keeps its own
  update-nvda.json: with the app installed both used update.json in its data
  folder, so whichever offered a version first kept the other from offering
  it. Android still checks once a day when the app opens.
  The user confirmed 0.5.0's check offered 0.5.1 on the Windows VM once its
  update.json was gone.
- **The Speak button did nothing without VoiceOver (2026-11-08, 0.5.2).** A
  voice's Try It row holds Speak and Stop in one HStack inside a Form. On iOS
  a touch on such a row runs every button in it, so Speak started and Stop
  cancelled it at once; VoiceOver activates one element, so with VoiceOver on
  it worked. `.buttonStyle(.borderless)` on the row (not on macOS, where a
  click reaches only one button) makes each take only its own touches.
- **Windows brighter than iOS and the Mac (2026-11-09, fixed in 0.5.2).** The user
  hears iOS 6 Samantha slightly brighter on Windows, "as if the sample rate
  were a little higher": NVDA, SAPI programs, Windows Media Player playing a
  WAV of the engine's output, on the VM and on real PCs, at any volume. The
  same WAV is fine on the Mac. Not our engine (the Windows build's output is
  byte-identical to the Mac's), not QEMU (still there at 44.1 kHz).
  It is the sample-rate converter. White noise at 22,050 Hz through each
  (dB against 1-3 kHz):
      band (kHz)              9-9.5  9.5-10  10-10.5  10.5-10.8  10.8-11
      Mac playback mixer       -1.5   -4.4    -9.8     -17.1     -23.7
      Windows (WASAPI)          0.0   -0.1    -1.4      -5.9     -12.1
  The Mac's mixer (AVAudioEngine, offline manual rendering) equals
  AudioConverter at medium quality (64) to 0.1 dB; max (afconvert's default)
  is -2.8/-14.9/-46.6 there, low and min -3.2/-5.2/-7.9 with images at
  -16 dB. Windows passes 9-11 kHz up to 12 dB louder than any Apple setting.
  iOS 6 (extracted/ios6, voiced): speech goes to AudioQueueNewOutput as
  16-bit mono lpcm at the engine's rate, with no filter, converter or DSP of
  its own (no AudioConverter or vDSP imports). The only queue properties it
  sets are 'srcq' = 127 (max quality) on its recording queue and 'aqme'
  (metering): the playback queue converted at AudioQueue's default quality.
  So the roll-off the voices had on iPhones came from iOS's converter.
  Which quality iOS 6's AudioQueue used by default isn't known (needs its
  AudioToolbox); today's Mac mixer is medium.
  Ruled out on the way: Windows' converter adds no images worth hearing
  (-61 dB at 11-13 kHz, loopback with the endpoint muted, C:\classic-voices\t052);
  a 48 kHz converter of our own was written, measured and taken out. QEMU's
  audio (UTM: -audiodev coreaudio, no frequency) runs at 44,100 Hz and
  converts linearly (audio/rate_template.h), but isn't this.
  Volume (separate): NVDA hands its slider to the engine as is; iOS, the
  Mac, SAPI and Linux top out at 80. Engine 100 = +6.02 dB over 80 and clips
  inside the engine (iOS 6 Samantha: 257 flat tops up to 8 samples in 10 s,
  distortion 24 dB under the speech, 12 dB in the worst 20 ms; 90: 15 tiny
  ones; 80 peaks at 27476). Left as is; the user decides.
  The fix: "Tone as on iPhone and Mac" (vxs_set_apple_tone, on by default
  on Windows (NVDA's own setting; the app's checkbox for SAPI and the app,
  HKCU AppleTone), Linux (settings.conf AppleTone; classicvoices-say -T) and
  Android (apple_tone); never on iOS or the Mac, where the system does it).
  A 24-tap minimum-phase FIR at 22,050 Hz in ring_write, latched per
  utterance in the Sink (tools/apple_tone_filter.py measures afconvert -r 64
  and prints the table): within 0.01 dB of the curve, group delay 0.1 sample.
  Off, every voice's output is byte-identical to before. On, against
  afconvert medium on the same audio: within 0.02 dB up to 10.5 kHz for iOS
  3/6/6e, Mac Samantha compact, Fred, Alex, Victoria. First sound unchanged
  (iOS 6 Samantha 3.07 ms on, 3.08 off, 60 phrases; 6e, Fred, Alex alike).
  Windows on the VM (arm64ec build, byte-identical to the Mac's output),
  through NVDA's WASAPI path: within 0.1 dB of the Mac's playback to 10 kHz;
  Windows' own roll-off takes 0.6 dB more at 10-10.5 kHz, 4.6 at 10.5-11
  (where the voice is 30-44 dB down).
  Every voice type has energy there (8.5-11 kHz, dB of the whole sound, and
  what Apple's curve takes off it): iOS 5/6/7.0 compact and enhanced,
  Siri 7, Mac compacts and premium (Mavericks' premium = the iOS 10 engine)
  -2 to -3.6 dB; en-GB voices and Siri Catherine the brightest (8.5-9.5 kHz
  at -14 to -19 dB); MacinTalk Victoria -3.5, Fred -2 to -2.6, Alex and
  Vicki -1; iOS 3 and 4 (16 kHz voices) have nothing there.
- **The Mac app updates itself automatically (2026-11-09, 0.5.2).** The
  released Mac app already downloaded, checked (size, GitHub's SHA-256,
  Developer ID of this team and app) and swapped in a new version when asked
  (MacUpdater.install). Now, as Sparkle's automatic mode does: UpdateCheck
  asks every 6 hours at most (was a day; the iPhone app too), at launch and
  hourly while RootView is up; with "Update automatically" on (default,
  UserDefaults update.automatic) and the app's folder writable, a new release
  is prepared quietly (MacUpdater.prepare: fetch + verify into the Update
  folder, no announcement) and put in place at quit (installOnQuit, from
  MacSetup's willTerminate observer: replaceItemAt, lsregister -f, killall
  axassetsd); "Update ready" on the voice pages has Restart Now
  (installReady). A failed download is retried at the next check and shown
  once as the old alert. Off, or not writable: the old ask-first alert.
  cleanUpIfIdle keeps the launch clean-up off an update in progress. Test
  without GitHub: -updateFeed <url> -updateQuiet YES -updateQuitWhenReady YES
  (quits once ready, so installOnQuit runs). Not yet run end to end: launching
  a test copy registers its speech extension and may rebuild fast code in the
  shared App Group, so it waits for the user. Not Sparkle: it would add a
  framework, EdDSA keys and an appcast for what this already does.
- **Pauses at high rates, spelling, voice order (2026-11-09, 0.5.2).**
  The user, NVDA with iOS 6 Samantha at 90% (325%): the pause between a
  character and its phonetic too short, a pause before a spelled letter
  mid-sentence, MathCAT's pauses all alike; then: no spelling pauses at all,
  on every platform.
  - The engines shorten ESC\pause=N\ by the rate: 1000 ms is 305 ms at 325%,
    measured on iOS 3-7 compacts, the Mac compacts, iOS 7 enhanced, Siri 7
    and Mavericks premium (the iOS 10 engine). The iOS 5 and 6 engines' large
    voices (iOS 5/6 enhanced, Lion/Mountain Lion premium) keep the time
    asked. NVDA's delayed character description is BreakCommand(1000);
    MathCAT already scales its pauses by NVDA's rate (180 / (2 * rate)), so
    at 90% they reached the engine as asked and came out under a third.
  - Spelling: ESC\spell=N\ is the pause before each spelled letter, and the
    switch into tn=spell and out pauses twice that (~310 ms at 100%, 95 at
    325%). The value that counts is the last one in the call, and it doesn't
    carry to the next call. iOS 3/4 read ESC\spell\ aloud.
  - core/vxstream.c timing_commands (vxs_start, all platforms, not MacinTalk):
    each ESC\pause\ from the request becomes ms * rate / 100 (the rate in
    effect there: the call's, then ESC\rate\) where the voice shortens it, up
    to 6550 (the engines keep no longer, about 6.5 s at 100%; pauses in a row
    don't add); text with ESC\tn=spell\ gets ESC\spell=0\ first (not iOS
    3/4). Typed commands (\pause=500\) are left as typed: they're converted
    after. At 325%: the description pause 1000 ms on every voice; "cap" to
    "B" 115 -> 60 ms on iOS 6, 20 on iOS 7 (plain "cap b" 20-30); a spelled
    "bcdf" on iOS 7 times exactly as the plain word, iOS 6 20-45 ms between
    letters. iOS 3/4 still drop a segment that is only a pause after an
    inline rate change (speak_segmented's has_text): as before.
  - Voice lists: by language, voice, release (iOS 3-7, Siri, Lion, Mountain
    Lion, Mavericks), then compact/enhanced/premium: NVDA (by NVDA's language
    name; NVDA keeps availableVoices' order), Speech Dispatcher and
    classicvoices-say -l (cv_list_order, indexes only: cv_pick_voice breaks
    ties by list order), Android onGetVoices. Not SAPI: Windows lists tokens
    by registry name (ClassicVoices_<key>), and renaming them would make
    programs forget the chosen voice. Not the apps' browsers (by release).
  - Both are settings (the user asked, same day): "Pauses keep their length
    at any rate" (on) and "Pauses when spelling" (off), vxs_set_steady_pauses
    / vxs_set_spelling_pauses, zero-initialised fields so callers that never
    set them get the defaults. NVDA (cvengine ABI 5), SAPI and the
    Windows/Linux app (SteadyPauses / SpellingPauses in HKCU or
    settings.conf), Speech Dispatcher (same keys), Android (Native.setPauses),
    iPhone/Mac (SpeechSettings steadyPauses / spellingPauses, read by the
    extension). Off and on, the text the engine gets is exactly what it was
    before 0.5.2.
- **Big voices in 32-bit programs; a voice that won't open (2026-11-11).** A
  forum user's Ava premium was silent. Mavericks Ava's synth file is 484 MB,
  past the 512 MB guest the 32-bit builds had (432 MB for voice data): "guest
  map region exhausted", nothing said, in 32-bit NVDA (before 2026.1), 32-bit
  SAPI programs and 32-bit Android. Reproduced with a 512 MB build on Linux.
  - Every build now has the 1.06 GB guest (GUEST_MEM_SIZE no longer set for
    32-bit; MAX_ENGINES stays 1 there). vx_open reserves it, and when a 32-bit
    program has no free block that big, 768 MB, then 512 MB (vx->mem_size,
    map_hi 16 MB below the end): every voice but the largest still opens
    rather than none. gstr/check_range use the size reserved.
    CV_GUEST_MEM_MB=N (tests) acts as if no more than N MB could be reserved:
    Ava speaks at 1024 (768 MB reserved), not at 512.
  - Fast code built for 512 MB keeps running until rebuilt (native_limit: past
    it, the interpreter; Ava in 32-bit cvtest on the VM: first audio 417 ms,
    754 interpreted, 30 with new fast code). The stamp is unchanged, so 64-bit
    and Arm users (and Linux, Android) rebuild nothing. Each Windows build
    writes cvnative_<build>_32.guest ("full"); a build without it counts as
    out of date only for 32-bit NVDA, which runs the 32-bit file: in it, or
    where one is installed (NVDA before 2026.1 in the 32-bit uninstall view),
    since with the app installed the app (64-bit) does the rebuilding
    (fastcode.py _old_32bit). Otherwise 32-bit SAPI programs keep the old
    32-bit file until the next rebuild. Android data packs for 32-bit ABIs get the full guest when next
    made.
  - A voice that won't open (any reason: too big, files missing, firmware
    not imported) is spoken by another (vxstream.c engine_or_stand_in): its
    compact version, else the last voice that opened in any stream, else the
    program's safe voice (vxs_set_safe_voice; NVDA: a built-in iOS compact of
    the voice's language, else English). Known failures go straight to the
    stand-in and are tried again after 5 minutes; preload goes the same way.
    Each failed voice is reported once (vxs_take_notice; os_log_error too,
    which is stderr on Linux, so Speech Dispatcher's module log, and logcat
    on Android).
  - Logs: NVDA's log as an error ("Classic Voices: mac109/Ava could not be
    loaded (...); speaking with mac109/AvaCompact instead"), so NVDA plays its
    error sound when "Play a sound for logged errors" is on; "opens again" is
    info. SAPI: %LOCALAPPDATA%\Classic Voices\sapi-log.txt (program name and
    bitness; sapi-log-old.txt past 256 KB). The Windows/Linux app: its
    log.txt ("Voice: ..."). cvsay -S SAFE sets the safe voice. cvengine ABI 6.
  - Mavericks premium voices run on iOS 10's engine, compacts on iOS 7's. The
    voice lists leave out a premium voice whose engine isn't imported
    (voices.py has_engine), so that isn't what the forum user hit.
  - Tested in NVDA on the UTM VM with test configs (-c, the 0.5.3 add-on, Ava
    selected, volume 0): 64-bit NVDA 2026.3 (ARM64EC engine) and a portable
    32-bit NVDA 2025.3.2 both speak Ava premium with no error; with her synth
    file hidden both log "ERROR ... Classic Voices: mac109/Ava could not be
    loaded (ttsSetParamList failed: 0x80000014); speaking with
    mac109/AvaCompact instead". CV_GUEST_MEM_MB doesn't reach NVDA started
    from a task (cvtest covers it). Notices are read after each utterance, so
    a voice that fails at preload is logged with the first thing said.
- **NVDA's delayed character description, and the voice list order
  (2026-11-12, Nico).** NVDA speaks the letter (in CharacterModeCommands) and
  then, as its own utterance, BreakCommand(1000) + "Alfa". The engines make
  that leading pause, but the stream's leading-silence trim dropped it, so the
  description followed the letter in ~4 ms. vxstream now keeps a pause a
  request starts with (leading_pause_ms; bookmarks and rate/pitch/volume
  commands may come first): as asked with "Pauses keep their length at any
  rate" on (1000 ms at 100, 200 and 300 %), or as long as the voice makes it
  with that setting off (501 ms at 200 %, 340 at 300 %). Measured with a
  harness calling vxs_start as the add-on does. The SSML layer (cv_ssml) still
  drops a leading <break> on purpose (latency). The NVDA voice list is now
  ordered by language code (ar_SA ... zh_TW) instead of the languages' names.
- **Letters in MathCAT's speech flow on (2026-11-12, Nico).** MathCAT's NVDA
  add-on sends each letter of an expression as
  <say-as interpret-as='characters'>x</say-as> -> CharacterModeCommand, so
  "x^2+2x-5" reached the voice as ESC\tn=spell\ x ESC\tn=normal\ squared plus
  2 ...; going into spelling and out is a phrase break each time (iOS 6
  Samantha: 2740 ms with breaks around each x; plain text 2079 ms, none).
  vxstream (speak_segmented) now says a single character spelled among other
  words with the phonemes the voice itself spells it with, as L&H+ input
  (ESC\toi=lhp\'E k s ESC\toi=orth\): the voice is asked once per character
  (spelled_lhp: it spells it silently and its phoneme markers, new
  vx_set_phoneme_callback, give the codes; the codes become symbols by the
  voice's own STMC/STMF tables, load_symbols) and the answer stays with the
  engine slot. Measured with the add-on's text: x^2+2x-5 and a^2+2ab+b^2 now
  take exactly as long as the plain sentences with the same silences (only
  the stops before "b"): Samantha, Siri Nicky (2643 -> 1855 ms); the iOS 7
  engine (Mavericks Ava) never broke there. A letter spoken alone (NVDA's
  character navigation, spelling) still uses spelling mode; iOS 3/4 (no
  toi=lhp) and the pitch fallback keep it too. The SSML path (<say-as>) gets
  the same.
- **Greetings in the voice's language (2026-11-13, Nico).** The iPhone and Mac
  app's test text (VoiceItem.greeting) was English for every voice, read with
  the voice's own language's rules. It now comes from ios/Shared/Greetings.json
  (bundled by the Engine template, as EnhancedCatalog.json): per language (or
  locale: pt-BR, zh-TW, zh-HK) a compact and an enhanced/premium sentence with
  {name} and {version}; where the version would need inflecting (fi, pl, cs,
  sk, ru, tr, hu) it says "from the system {version}" instead, and French and
  Catalan say "du système / del sistema" (no "de iOS"). English keeps
  "Siri in iOS 7"; other languages say "iOS 7 Siri". tools/make_samples.py
  reads the same file. The Windows/Linux app and Android already spoke a
  sentence in each language (library.py SAMPLES, Samples.java). The 254
  non-English recorded samples (ios/Samples) were made again the same day
  (WORKERS=4, about 20 minutes): engines linked from extracted/ as the Synth
  target lays them out, cvsay built with PCRE2 (-DPCRE2_STATIC
  -DPCRE2_CODE_UNIT_WIDTH=8 for cv_rules.c). make_samples.py now finds a
  package folder whose case differs from the catalog's (Sin-ji) by listing
  the folder: on the Mac's disk isdir() ignores case.

## Community pronunciation dictionaries (2026-11-13, Nico; NVDA first, uncommitted)

- Nico's repository github.com/nicopn/classicvoices-dicts (CC0): one file
  per language code (en.dic, en-us.dic ...) for the Vocalizer voices and
  macintalk.dic for MacinTalk, in NVDA's speech dictionary format (pattern,
  replacement, case, type 0 anywhere / 1 regex / 2 whole word). In a
  replacement, ~~...~~ is X-SAMPA (English r is r\; plain r is the trill,
  which the converter turns into the flap). The closing mark is the last two
  tildes of a run, so a nasal vowel can end a span (~~bo~~~).
- ports/host/cv_dict.c: reads the files (narrowest first; a wider file's
  entry with the same pattern and type is left out; <dir>/Local/<file>
  replaces <dir>/<file>), turns each entry into a PCRE2 rule (cv_rules_new /
  cv_rules_add), Python's \1 and \g<1> into ${1}. Each span becomes a
  private-use placeholder (U+F0000 + n) when the file is read, so later
  entries and Apple's rules can't match inside it; after the dictionary
  (cv_rules_apply_mapped, for positions) each placeholder becomes the voice's
  phonemes (vx_phoneme_text), and Apple's rules then run only outside phoneme
  input. X-SAMPA -> IPA table: cv_xsampa_to_ipa.
- Splicing: Vocalizer reads letters right after phonemes as a word of their
  own (toi=lhp 'bust + "ed" = /bu:st Ed/). A span followed by letters gets
  ESC\cvsp=<original word>|<stem bytes>\ before it; core/vxstream.c
  (spliced_suffix) has the voice say the whole word and the stem silently and
  appends the whole word's phonemes past the stem's count (boosted -> b u s t
  I d), cached per engine slot. The command never reaches the engine.
- Syllables (Nico): phonetic input without syllable marks gets a falling,
  sentence-final pitch and a pause after each word of several syllables
  (measured: F0 down to ~100 Hz mid-sentence on iOS 6 Samantha; with marks it
  matches the plain-text contour; secondary stress made no difference).
  core/vxphonemes.c syllabify() adds them to any word whose IPA has none:
  between two vowels (not inside eɪ, aʊ, a non-syllabic glide ...) and inside
  a run of consonants before the longest legal onset (pl, str, sk ...); a
  stress mark already starts its syllable. NVDA's own PhonemeCommands
  (MathCAT) get the same. iOS 4's ESC/+ input takes the marks too.
- Secondary stress (Nico): words with '2 got the same falling pitch, so
  vxphonemes wrote a secondary stress as a plain syllable mark. Back as '2 since 2026-11-15 (see "English r
  and aspiration" below): with syllable marks it made no pitch difference mid-sentence or at the end.
- Spliced words had the falling pitch too: the rest went in as "I d" after
  a space and without syllable marks. spliced_word() now reads the start back
  as the voice's symbols (longest match over the phoneme table), joins the
  rest without spaces and marks syllables from the start's last vowel on
  (di.$'nA.n$.ma&I.ze&I.S$n); the contour then matches plain text. Stress
  shift (deanonymiZAtion, archiTECturally) isn't done: the phoneme markers
  carry no stress (40-byte VE_MARKINFO: type, text pos/len, audio pos,
  phoneme code; nothing else set), and neither vowel length (a word's last
  vowel is always longest) nor pitch (Samantha's citation peak comes early)
  shows it.
- Stress marks inside a word follow a syllable mark (so&U.l$.'d@d, as
  Nuance writes them): without one Samantha pauses inside the word.
- English: Samantha reads a syllabified "bu." or "bus." with the u of
  "book" ('bu.stId -> b U s t I d; 'mu., 'ru., unmarked 'bustId are fine).
  vxphonemes writes u as "u:" for English voices whose table has no "u:"
  (the mark changes nothing else: same timing and pitch), and spliced_word
  does the same for the voice's own rest.
- Vocalizer re-reads phoneme input that spells a known word: 'jus is said
  /juz/ ("use"); a syllable dot ('ju.s) keeps /s/.
- NVDA: cv_speech_text (ABI 7) replaces cv_rules_text in speak();
  _classicvoices/dicts.py fetches a voice's files from the repository's main
  branch into <data root>/Dictionaries in the background, at most every 6
  hours each (ETag; a 404 removes the local copy). Android, Linux and SAPI
  don't read the dictionaries yet; editing them in Classic Voices is Nico's
  to design.
- iPhone/Mac (2026-11-14, Levi asked for it on his devices):
  ios/Shared/CommunityDictionary.swift does what cv_dict.c does with
  NSRegularExpression (Python's \1 / \g<1> -> $1, (?P<n> -> (?<n>), the same
  placeholders, splice commands and rules outside phoneme input; its output
  was checked identical to cv_dict's on test sentences). The X-SAMPA table
  moved to core/vxphonemes.c (vx_xsampa_to_ipa) for both. The app fetches
  every .dic of the repository (GitHub contents API, then raw files with
  ETags; at most every 6 hours, when it comes to the front) into the App
  Group's Dictionaries folder (Local/ overrides); the extension only reads
  there and never goes on the network. A first try had the extension fetch
  for itself with com.apple.security.network.client on the Mac: that build
  made Levi's MacBook Pro's axassetsd crash-loop ("_voices() tried to resume
  its continuation more than once", every ~10 s, through a reboot) until the
  published 0.5.0 went back. Confirmed on the Mac mini (macOS 27.0), each
  installed as an update over 0.5.0: the published 0.5.3, the same code
  without the entitlement, and the app-fetching build all keep 298 voices
  with no crash; the build whose Synth.appex has
  com.apple.security.network.client lists 0 voices, hangs `say -v '?'` and
  crashes axassetsd 26 times in 80 s. Never give the speech extension the
  network entitlement. SSML <say-as> spelling and the app's own test player
  don't use the dictionaries.
- Mac findings from the same night: (1) installing the published app over a
  differently signed build (a developer or per-user GitHub build) makes
  secinitd wait on a "data from other apps" consent prompt before the
  extension can start; until someone answers it, no Classic Voices voice
  appears and Diagnostics never finishes. (2) Diagnostics stayed "Checking…"
  for VoiceOver although the report was done (Copy Report copied it): the
  Text now gets .id(text) and "Report ready" is announced. (3) `-speaktime`
  and command-line AVSpeechSynthesizer programs never reach the extension on
  the Mac; test with `say -v '?'` / `say -v NAME` and the axassetsd log.
- Testing the Mac extension from a command-line AVSpeechSynthesizer program
  doesn't work: the system never starts the extension for the request
  ("Utterance encountered error ... retryFallbackVoice") and speaks its
  fallback voice; the 0.5.0 app behaves the same. Such a program also has to
  spin the main run loop, or write() never calls back.
- Mac test harnesses that include core/vxstream.c must link
  build/hosttest/logstub.c, not vx_posix.o: its __DefaultRuneLocale replaces
  macOS's ctype table and isalnum() says no to every letter.

## Forum reports after 0.5.3 (2026-11-14, uncommitted)

- NVDA forgot the chosen voice (Ava) after switching synths or using a
  voice-slot add-on (aziz1media, #48). NVDA's SynthDriver.loadSettings
  treats any exception from changeVoice as "Invalid voice", falls back to the
  current (first) voice and saves that over the person's choice. Not
  reproduced; the driver's _set_voice now also takes a voice's name or its key
  in another case, and logs the value it can't place. His NVDA log ("Invalid
  voice: ...") would say what he was handed.
- zig.exe at 100% CPU (#48): fast-code builds now run at Windows' idle
  priority (nice 19 elsewhere) on half the cores at most (was below normal,
  all cores but one). A build cut short by an NVDA restart starts over.
- Android downloads "stuck at 0%" (#47): one queue runs imports, downloads
  and fast-code builds, and the app queues a fast-code build each time it
  opens, so a download waited behind it at 0%. A job someone asks for now
  goes ahead of a waiting build, and a running build stops (pausedForOther:
  not a failure, so automatic fast code stays on) and is queued again after.
- Windows app (#46): fast code is per engine, never per voice. After a
  download, SAPI programs needed "Update the voices for Windows programs" (the
  app did it after a removal, not after downloads). Now, once the downloads
  and imports asked for are done, the app registers again (one administrator
  prompt for the lot) when Windows lists fewer or more voices than there are
  (system_voices_current: the ClassicVoices_ tokens against the same scan
  registration uses). Not run on Windows yet (the prompt is a security
  dialog). Idea for later: a SAPI token enumerator would list voices live,
  with no re-registration and no prompt.
- Mac: Diagnostics stayed "Checking…" for VoiceOver (see the dictionaries
  section).

## Dictionary latency (2026-11-14)

- Measured with build/dictbench (generated 10,000 and 50,000-entry files:
  60% whole words with spans, 20% anywhere, 10% regex + splice, 10% regex
  alternations). Per string, worst on a 260-character paragraph: Nico's
  218 entries 0.05 ms (C) / 0.09 ms (Swift), 50,000 entries 0.5 ms in both;
  without a dictionary 0.01 ms.
- core/vxrules.c: a pattern with no single literal is indexed under each
  branch's literal of an alternation every match goes through (the whole
  pattern's, else a non-optional top-level group), so "\b(colour|color)\b"
  no longer runs on every text (50,000 entries: 2 ms -> 0.5 ms). Apple's
  ios6 en-US rules over 2,713 lines: identical output with the old index.
- Loading never delays speech: files up to 64 KB are read when first needed
  (Nico's 7 KB: 1 ms in C, 5 ms in Swift); bigger ones, and any changed
  file, load in the background while the voice speaks with the earlier copy
  (or none). Speech waits 0.02 ms (C) / 0.03 ms (Swift) on the lookup;
  50,000 entries are ready after 135 ms (C) / 260 ms (Swift). Swift compiles
  each expression the first time a text could match (it compiled all of them
  up front) and creates the Dictionaries folder once per process (it did on
  every request: 1.6 ms each).

## Resuming a paused MacinTalk voice mid-sentence: not possible on iPhone/Mac (2026-11-14)

- Old Mac OS X MacinTalk paused and continued the same utterance
  (SEPauseSpeechAt / SEContinueSpeech), so resumed speech kept its place in
  the sentence. Levi asked whether our MacinTalk voices could do the same.
- Measured with VoiceOver pausing and resuming (iPad two-finger tap, Mac
  Control) and the extensions' logs: the system never tells a speech
  extension about a pause, and it doesn't cancel and resend either: the
  request just continues (iPad: a 7.5 s request, next request 11.7 s later,
  nothing resent; Mac likewise). And it pulls audio ahead of playback (the
  7.5 s sentence was synthesized after 1.2 s, the first renders at about twice
  real time), so it plays the paused rest from its own buffer: the extension
  can neither see the pause nor replay the word. Scrapped for Apple. NVDA
  could (it calls SynthDriver.pause), Vocalizer voices never did it.

## Dictionaries opt-in, refreshed in the background (2026-11-14, uncommitted)

- Opt in (Levi): SpeechSettings.communityDictionaries (default off; a toggle
  in the app's Settings, "Community pronunciation dictionaries") and NVDA's
  "Community pronunciation dictionaries" checkbox (communityDictionaries,
  default off). Off: nothing is fetched and the voices don't read them.
  Turning it on in the app fetches at once.
- Updates without opening the app, no server or push needed: iPhone/iPad a
  BGAppRefreshTask (com.levigobin.ClassicVoices.dictionaries, scheduled ~6 h
  ahead when the app goes to the background; ios/Info-Device.plist adds
  UIBackgroundModes fetch and BGTaskSchedulerPermittedIdentifiers, merged into
  the generated Info.plist), Mac an NSBackgroundActivityScheduler every ~6 h
  while the app runs (the Mac app has no background helper; a login item
  would need Levi's OK). A changed file swaps in by itself.
- Linux: cv_ssml.c applies the dictionary to text pieces (cv_parse_ssml_dict;
  never to spelled text or markup); the Speech Dispatcher module reads
  CommunityDictionaries from settings.conf (files in <data>/Dictionaries),
  cvsay has -D. The desktop app (Windows and Linux) has the setting
  (CommunityDictionaries; HKCU on Windows, settings.conf on Linux) and fetches
  every .dic (dicts.refresh_all) at start, when turned on and every 6 hours
  while it runs.
- SAPI: cv_dict_speech_text_mapped keeps SAPI's word positions (phonemes map
  to the word they stand for; checked with build/dictbench/maptest), behind
  the HKCU CommunityDictionaries setting; cv_dict.c is compiled with
  vx_win.h (UTF-8 fopen/stat) like cv_rules.c. Checked on Levi's Windows VM
  (32-bit System.Speech, a per-user CLSID override, cleaned up after): the
  dictionary applies and word events keep the whole word ("boosted" at 2,
  length 7; "Nico" at 18, length 4). The word's length needed two things:
  phonemes from the dictionary map their last sound and the switch back to
  text to the replaced text's end (cv_dict.c), and a splice maps its
  ESC\toi=orth\ to the end of the word's letters (vxstream.c), since the
  engine's word ends there. A comma after a phoneme word is its own word
  event (the engine's).
- Splice cost: the voice's phonemes for the whole word and its stem are found
  by speaking both with the audio thrown away, now at ESC\rate=400\ (same
  phonemes on 16 words, about a third of the time). With fast code (Linux VM)
  about 6 ms per new spliced word, cached after (32 per engine); a sentence
  of 12 new ones adds about 90 ms before the first audio, since a request is
  segmented whole. Plain phoneme entries cost nothing measurable.
- Android (Levi chose the rules in C, 2026-11-14): PCRE2 is built into
  libclassicvoices.so (android/build.sh, tools/pcre2_build.py; the app can't
  load a system copy) and Native.begin applies the community dictionary and
  Apple's rules (own release's when "rules" is on, then the pack's) with
  cv_parse_plain_dict / cv_parse_ssml_dict, as Linux does; Rules.java and the
  rule pre-check bridge are gone. Dictionaries.java fetches every .dic (GitHub
  contents API, ETags, removes files gone) into <data>/Dictionaries when the
  switch ("community_dictionaries", off by default) is turned on, when the
  app opens and when the voices speak, at most every 6 hours; no scheduler
  needed, since TalkBack keeps the TTS service running. Checked on cv33: rules
  off changes the audio, the app fetched en.dic by itself and used it; a new
  spliced word costs about 80 ms there the first time (13 ms first audio
  after), plain phoneme entries nothing. APK 3.5 MB with all four ABIs.

## Dictionary editor, own entries, publishing with git (2026-11-14, Nico's design, uncommitted)

- Layers (ports/host/cv_dict.c, CommunityDictionary.swift): Dictionaries/Mine/<file> holds the person's own
  entries (NVDA .dic format), used even with the community switch off (they were used first until 2026-11-16; see
  "Entry order" below); Mine/<file>.removed lists
  fetched entries they took out (pattern TAB type). The fetched files count only when the switch is on
  (cv_dict_for_voice_ex(..., community)). Every caller now always passes the folder plus the switch (NVDA,
  SAPI, Linux speechd/cvsay, Android, the Apple extension). Local/ (a whole-file replacement) is gone.
  cv_dict_from_text builds a dictionary from text (trying one entry out).
- NVDA (ABI 8): cv_speech_text(..., dict_dir, community, dic_text, text); vx_xsampa_to_ipa and
  vx_ipa_has_vowel exported. Checked from Python on Levi's Windows VM.
- NVDA dialog (globalPlugins/classicvoicesDicts.py; Preferences > Speech dictionaries > Classic Voices
  pronunciation dictionaries, access key C, since 2026-11-15; the Tools menu if that submenu isn't found): file choice (the voice's language file,
  its region's, any other), entries list with whose they are (Community / Yours / Yours (changed) /
  Removed by you), Add / Edit / Remove / Restore the community's / Source / Publish now. While it's open
  dicts.EDITING makes the voices use no dictionary. Entry dialog: pattern, replacement, Insert phoneme
  (the current voice's sounds with Nico's phonemes/<lang>.txt examples, Space hears sound + word),
  test text with Hear it / Hear without it, case, type.
- Source: any GitHub owner/repo + branch (Dictionaries/source.json); phonemes/*.txt fetched with the .dic
  files. dicts.tidy() drops own entries the repository has caught up with.
- gitsync.py: git only where installed (Mac: Homebrew git or Apple's with Command Line Tools, never
  /usr/bin/git's install dialog); never prompts (GIT_TERMINAL_PROMPT=0, GCM_INTERACTIVE=never, ssh
  BatchMode). Work copy Dictionaries/.git-work, reset to the remote's latest, the person's changes applied
  afresh (no merge conflicts), one commit per file ("en.dic: add 3 entries - a, b, c; modify 1 entry - d;
  remove 1 entry - e", over 5 names: "and N more" with the full list in the body), one push; checked hourly,
  published once a day, and from Publish now. Tested against a local bare repository.
- Publishing without git, iPhone/iPad/Mac (Nico, 2026-11-15): ios/App/GitHubPublishing.swift (GitHub: device
  flow, keys in the Keychain "Classic Voices GitHub", refresh, contents GET/PUT one commit per file with
  DictionaryChanges.message, the git messages; 409 -> again on the new copy; 401 -> refreshed once; 403/404 on the
  source -> needsFork; makeFork -> POST forks, polled, UserDefaults dictionaries.fork, forgotten on sign-out) and
  ios/App/PublishingViews.swift (DictionaryPublisher: git on the Mac when installed, else the API; the Publishing
  sheet RootView presents: how it publishes, Sign In with GitHub / Sign Out, what's waiting, Publish My Changes
  Now, once a day, last published; SignInPage: the code read letter by letter, Copy Code and Open GitHub; alerts
  Dictionaries Published / Nothing to Publish / Couldn't Publish, Publish to Your Own Copy?, Allow Classic Voices
  on GitHub). Publish with no way to publish -> the sign-in page, then publishing. Leaving the Dictionaries tab
  (iPhone: the tab; Mac: the tab, or quitting from it via MacAppDelegate) with unpublished changes, no way to
  publish, GitHub set up and not "don't ask": Yes / No / Don't Show Again. Phone: More > Publishing…; Mac: a
  Publishing row on the Dictionaries page (it replaced the git-only section). Once a day: the Mac's loop, the
  phone when the app comes to the front. DictionaryStore.applyChanges: an added entry the file already has
  goes in its place (as dicts.py). Tests: the job's tmp/ghtest (mock.py + a swiftc harness over the real
  GitHubPublishing/CommunityDictionary/DictionaryStore code, CV_DICT_TEST), all passing. CLIENT_ID/APP_SLUG come
  from CV_GITHUB_CLIENT_ID/CV_GITHUB_APP_SLUG until Nico registers the app: then the constants get its values.
- Publishing without git, NVDA (Nico, 2026-11-15): synthDrivers/_classicvoices/ghpublish.py publishes
  through GitHub's API where git isn't installed (git stays first where it is). Sign-in: GitHub App device
  flow (CLIENT_ID / APP_SLUG constants, empty until Nico registers the app: then no sign-in is offered), the
  key and refresh key in <data root>/github.dat (DPAPI for the Windows user), refreshed 5 minutes before the
  8-hour expiry (device-flow tokens refresh without the client secret; refresh keys rotate; a refused one signs
  out). Publish: per file GET contents (sha) -> dicts.apply_changes -> PUT with the sha and gitsync.message's
  text; 409/422 sha mismatch -> once more on the new copy; to the source: community copy written + tidy.
  403/404 on the source -> NeedsFork: "Publish to your own copy?" (Make my copy / Cancel) -> POST forks
  (default_branch_only), polled until readable, remembered in Dictionaries/publish.json ("fork": source,
  repo, login; forgotten on sign-out), later publishes go there (Mine kept: the source hasn't got them).
  Fork 403/404 -> "Allow Classic Voices on GitHub" -> {web}/apps/<slug>/installations/new (GitHub needs the
  app on the person's account with All repositories to fork). Pull requests are the person's, on GitHub.
  Dialog: "&Publish now" always (no git and not signed in -> the sign-in dialog, then publishing); "Sign
  in/out of &GitHub" without git; sign-in dialog (code, "&Copy code and open GitHub", closes itself once
  signed in, "Signed in as <login>"); results "Dictionaries Published" ("3 entries added, 1 changed and 1
  removed in en.dic", "... across 2 files", "Published to your copy, <repo>."), "Nothing to Publish",
  "Couldn't Publish". Closing the dialog with unpublished changes, no git, not signed in: "Sign in to GitHub
  to publish your changes?" &Yes / &No / &Don't show again (publish.json "dontAskSignIn"). The daily publish
  uses the API when signed in and git is missing. dicts.apply_changes now puts an added entry the file
  already has in its place instead of adding it twice (publishing to a fork again). Tests: a mock GitHub
  (device flow, refresh, contents with sha/409, forks, 403) in the job's tmp/ghmock, 41 checks.
- Phoneme example files: build/phoncheck (checker: each line's sound, as the voice says it, must be in the
  voice's own reading of the example word; check.sh merges a base and an override file). Drafts for all
  iOS 6 languages in build/phoncheck/files (X-SAMPA only). The checks found converter gaps (diphthongs as
  one voice symbol, non-syllabic glides, Danish b d g, fr-CA nasals, es-MX T, Romanian ə, Czech ř and _r,
  ɐ, ʏ, short ʉ, ɕ) to fix in core/vxphonemes.c.
- Converter gaps fixed (core/vxphonemes.c, 2026-11-14): vowel pairs try the voice's one-symbol diphthong
  (nearest first, the voice's own first vowel unless it glides to ɪ/ʊ or a non-syllabic vowel); ̯ kept
  (non-syllabic mark, rising pairs never merged, w/j ending a diphthong); voiced stops fall back to
  voiceless; nasal vowels try every nasal before an oral one; fallbacks for ɐ ʏ ʉ ɕ ə(ro) ɸ o(th) tɕ/tʃ(ko)
  murmured stops and ɽ(hi) ˤ/ˠ(ar) ɚ and ʈʂ(zh); X-SAMPA _r and r̝ (Czech ř); a small per-language table
  (kLang: German ɐ, Dutch ʏ, es-MX θ→s) and Danish p/t/k aspiration as the voice places it; zh-HK reads the
  voice's real phoneme table (the file's first table is a Jyutping-like one). build/phoncheck: 106 flagged
  lines -> 29 (merges in the voices, a few for Nico), conv_diff.txt lists every changed output (631 of
  7,423; none from an English example line; English: IPA "o" alone now GOAT, British ɪə/eə/ʊə one
  diphthong). All 209 spans of Nico's en.dic still convert. Drafts for Nico: ~/Downloads/"Classic Voices
  phonemes drafts"/phonemes (en-au/ie/za.txt are copies of en-gb.txt).
- Decided for Nico (he asked for "what works best"): no remove syntax in regional phoneme files (the
  picker shows a sound once when the voice says two symbols alike); no Turkish ğ line; Russian ы and
  Japanese ɸ kept; Hindi dental and retroflex both kept; Slovak ô stays `wo` (u_^o comes out as two
  vowels); Romanian glide written i_^; Cantonese 杯 line dropped (uy would become another diphthong).
  Korean tense consonants: X-SAMPA extension `*` (p* t* k* tS* s*) -> IPA U+0348 -> the voice's tense
  symbols; ko.txt has them, all pass.
- Mac editor (2026-11-14, installed on Levi's Mac, arm64 Release of ClassicVoicesMacPublic, Developer ID,
  not notarized; previous copy kept in the job's tmp): a Dictionaries tab (macOS only; the phone's will be
  Nico's own design) with the browser's drill-down: files (the installed voices' languages first) → a
  file's entries (whose they are) → an entry (pattern, replacement, Insert a sound…, case, type, test
  text with Hear It / Hear Without It, Save / Remove / Restore the Community's) → the voice's sounds (Nico's
  phonemes/<lang>.txt examples; the Hear action plays sound + word). Source page (any GitHub repo/branch),
  Publishing section (git only, Publish Now; daily from RootView while the app runs). ios/Shared/
  DictionaryStore.swift (Mine layer, as dicts.py), ios/App/GitPublisher.swift (as gitsync.py; work copy in
  ~/Library/Application Support/Classic Voices/dictionaries-git, outside the App Group so git never touches
  it; tested against a local bare repository), ios/App/DictionaryEditor.swift, DirectPlayer.tryOut (the
  in-app engine plays the test text with only that entry; built-in voices only, downloaded ones live in the
  extension's store). While the tab is open the app touches Dictionaries/editing every 30 s and
  CommunityDictionary.forVoice returns nil (stale after 90 s). Sounds insert at the end of the
  replacement (into its last span). Levi's git can push to nicopn/classicvoices-dicts (dry run).
- Dictionary fixes and choices (2026-11-14, Nico): a group that took no part ((ed)?) is empty in a
  replacement, not an error (PCRE2_SUBSTITUTE_UNSET_EMPTY; C only, NSRegularExpression already did that).
  Letters right before a span join it: ESC\cvpp=<word>|<letters>\ (letters inside the command, out of
  Apple's rules' reach); vxstream spliced_prefix = the voice's phonemes for the whole word less as many at
  the end as it says for the rest alone ("decompile" -> d), put at the start of the following phoneme
  block. Choices in spans: (a|b|c) = the n-th choice of a replacement follows capture group n, taking the
  option in the place of the alternative the group matched (each top-level alternative matched whole
  against what it captured, cv_regex_full_match / NSRegularExpression); the option after them when it
  matched none or took no part; none given: empty. The captured text rides between U+10FF00/U+10FF01 after
  the span's placeholder. C and Swift give identical output; ASan clean; Nico's en.dic has no
  parentheses in spans, so nothing of his changes.
- 2026-11-14 afternoon: the Mac's daily publish ran by itself at 13:16 and pushed Levi's 18 general entries
  to nicopn/classicvoices-dicts (4141367; also dropped the file's leading BOM). Automatic publishing is now
  a switch, off by default ("Publish automatically once a day"); Publish Now stays. The editor's
  "no dictionary" flag is only held while the app is in front with the tab shown (scenePhase), removed on
  quit, renewed every 15 s, stale after 45 s (closing the window had left the voices without dictionaries).
  "Check for New Dictionaries Now" next to the community switch (Settings, iPhone and Mac) and on the
  Dictionaries tab. `-printdicts` prints Dictionaries/Mine (the app reads its own container).
- Entry edits save themselves (2026-11-14): the entry page kept changes in memory until Save, so a toggle
  followed by Back (or the app quitting for a reinstall) was lost while reopening the entry showed the
  stale draft. Now EntryDraft.autosave writes 0.6 s after the last change, when the page closes and on
  quit (willTerminate), under the entry's current key (savedKey); invalid states and empty replacements
  wait (Save asks about an empty one). Buttons renamed: "Download the Latest Community Dictionaries" (only
  fetches) and "Publish My Changes Now". `-dictput <file> <pattern> <replacement> <case> <type> [<old
  pattern> <old type>]` edits an entry through the app.
- Spelled characters said through phonemes (ESC\tn=spell\x ESC\tn=normal\ inline, vxstream spelled_lhp)
  went in as "'d ^ b l%) j u": spaces and no syllable marks, so a letter of several syllables fell in pitch
  piece by piece (Nico, 2026-11-14). Now joined and syllabified as dictionary splices are (spliced_word,
  which also counts a syllabic consonant, %), as a syllable): w is "'d^.bl%).ju:", the same length and pitch
  curve as the voice's own spelling (542 ms; the old one 866 ms with two pitch resets). Two-word names
  (question mark, percent sign) stay one joined word: closer to the voice's own than split into two.
- "Don't say "capital" when spelling" (Nico, 2026-11-14; off by default): vxs_set_spell_lowercase lowercases
  what ESC\tn=spell\ ... spells, in the final engine text (after typed_commands, so a typed \tn=spell\ counts),
  same byte length (ASCII, Latin-1, Latin Extended-A, Greek, Cyrillic) so positions stay. Settings: Apple
  spellLowercase, NVDA spellLowercase (engine ABI 9), Android spell_lowercase, SAPI HKCU SpellLowercase,
  desktop app / Linux settings.conf SpellLowercase, cvsay -c.
- Download the Latest Community Dictionaries failed when the app's own refresh (on coming to the front) was
  still running: a second fetch returned false at once. Now it waits for the running one (a shared Task) and
  reports its result. "Apple's rules off" seen once on Levi's iPhone after an install: not reproduced (Mac
  and iPad read the extension's settings with rules on); the likely path is VoiceStore falling back to the
  App Group's possibly old settings when the extension doesn't answer at first. It now asks the extension
  three times (2 s apart) before falling back, and from the fallback asks again after 10 s. Test options:
  -storeinfo (store mode and settings), -fetchdicts (a fetch, as the button does).
- Update channels (Nico, approved by Nico and Levi 2026-11-14): stable (the numbered releases, as before) or
  dev (every push to the dev branch). .github/workflows/dev.yml builds each push (the Windows and Linux
  workflows, now also workflow_call, plus an Android job signed with the ANDROID_KEYSTORE_B64 secret) and
  replaces the files of the pre-release tagged dev-latest, with dev.json {commit, time, version}. Each build
  records its own commit and time (tools/buildinfo.py: buildinfo.json in _classicvoices, Android BuildInfo,
  the Mac app's Resources/buildinfo.json); the dev channel offers dev-latest when its commit is newer. Stable
  checks never see dev-latest (its tag has no version number). Settings: NVDA Tools menu "Classic Voices
  development builds" (no access key: one item per key), desktop app Updates section, Android "Development builds", Mac Settings > Updates.
  A build from the dev branch (buildinfo "channel": "dev") switches its install to dev the first time it
  runs; the person's choice holds after that until another dev build is put in. Dev checks hourly. The Mac
  app isn't in the dev builds yet: needs Levi's Developer ID and notarization in
  the repo secrets (the private key can't be exported without a keychain dialog).
- iPhone/iPad dictionary editor (Nico's approved design, 2026-11-14; ios/App/MobileDictionaryEditor.swift):
  a Dictionaries tab with a file picker, a searchable entry list (double-tap edits; Preview, Remove,
  Restore the Community's as VoiceOver actions and swipe actions), an entry sheet in the NVDA order
  (pattern, replacement + Insert Phoneme, case, type, test text + Preview; Cancel/Save; empty replacement
  asks first), the phoneme sheet (double-tap inserts, Preview action), More: Download the Latest
  Dictionaries and Source. No publishing on the phone (no git). Shared helpers in DictionaryEditor.swift
  (voices(for:in:), PhonemePage.sounds/hear, EntryDraft.inserting/problem, holdEditingFlag).
- Dictionary update notices (Nico, 2026-11-14): each fetch counts entries added, changed and removed (by
  pattern + type, against the copy on the device) and the languages touched: "3 entries added, 1 changed and
  2 removed across 2 languages" (parts with nothing left out; "entry/entries" on the first). iPhone/iPad and
  Android: opt-in notification "Dictionaries Updated" when they change by themselves (local notifications,
  no push service). Manual downloads (Apple apps, NVDA): the same text in an alert with OK; "Dictionaries
  Up to Date" when nothing changed.
- Convert to Phonemes (Nico, 2026-11-15): a button in the three entry editors turning the replacement's words
  into ~~X-SAMPA~~ as the voice says them, keeping existing spans and (regular expressions) \1 / \g<name>
  groups; a word that can't be converted stays as text. vxs_text_xsampa (a stream that isn't speaking: the
  editors keep one of their own) gets the voice's symbols for a word (plain_phonemes) and
  vx_lhp_to_xsampa maps them back: each symbol to the sound whose first spelling it is (a few preferred for
  ambiguous ones; English E0 is ɝ), & pairs split, suffixes as modifiers (English aspiration left out), then
  IPA to X-SAMPA. No stress marks (the engine doesn't report stress). NVDA engine interface 10.
- Convert to Phonemes fixes (Levi, 2026-11-19: "search" gave no phonemes): three bugs, found with cvsay -W on
  every voice. (1) iOS 3 and 4 write VE_MARKINFO 36 bytes apart, not 40 (Build.mark_size): every marker after the
  first in an output buffer was read at the wrong place, so the first phonemes of a word were lost (search ->
  3`tS) and those engines' word marks and bookmarks were garbled (made-up types 0/38/320, words missing), which
  also fed NVDA's and SAPI's word positions. (2) load_symbols read only the voice's own clc_<lang>_<voice>_cfg;
  iOS 6 Karen's has no t&S or d&Z, so any word with them (search, church, judge) had no phonemes. The language's
  clc_<lang>_cfg now fills codes the voice's leaves out (priority +1000, so the voice's own symbols still win),
  and of several symbols for one code the one spelled as the code's own letter wins (Czech 109: m over its
  allophone M, which converted mama to FaFa). (3) The reverse converter took L&H+ l as the first sound spelled l
  in kBase, which is ɬ, so every l came out as X-SAMPA K (hello -> hEKoU); l is now in kPrefer. Checked: 138
  voices with radio/mama/chocolate/kilometer/taxi/hello, every change an improvement; speech audio byte-identical
  before and after on five voices.
- Dialect conventions (Nico, 2026-11-23): Convert to Phonemes writes what a dialect merges as the dialect that
  keeps it apart says it, since a community dictionary is for every voice of its language: US English takes Q
  and t/d from a British voice where it says A or a flap; Latin American Spanish takes T from Spain's; Canadian
  French takes t, d, i, y, u from France's for its ts, dz, I, Y, U, and French French takes Canada's A (pâte);
  Netherlands Dutch takes Belgium's G (kDialect in vxstream.c). The two are lined up sound by sound (fewest
  changes). The reference voice is the same release's compact, else iOS 6, 5, 4, 3; without one, nothing
  changes. Each voice turns the written sound back into its own (Samantha flaps a written t, Monica says T as s,
  Amelie t before y as ts, Xander G as x); Brazilian Portuguese doesn't (t before i stays t), so it's left out.
  A voice without ɒ (Samantha) now says Q as A, not O ("lot" was "lawt"). Insert Phoneme's Hear: a period
  before the example word, and a consonant between two a's with the second stressed.
- r-coloured vowels (Nico, 2026-12-04: "conversion to phonemes ... should use a US voice to determine r-colored
  vowels, as in par, pear, peer, pour, poor, pure, pur, and upper"). A British voice converts par as pA, peer as
  pI@, poor = pour as pO; written back as a US voice converts them (pir, pEr), Daniel says them as pi, pE (no
  r, US vowel), so the US forms can't be the convention. Convert writes the British vowel and an r: pAr, pE@r,
  pI@r, pOr, pU@r, pjU@r, p3`, Vp@r, fArD@r, faI@r, aU@r. The US voice says where an r follows a vowel (not
  before another vowel: carry, here is, hurry stay as each voice has them), and an E i I U u before it becomes
  E@ I@ I@ U@ U@ (poor U@, from the US voice's U); a US 3` against a British @ is @r (upper). en-GB/AU/ZA/NZ take
  en-US as their reference (kDialect); en-US already takes en-GB. Saying it (vxphonemes.c english_r): a US voice
  turns ɪəɹ ɛəɹ ʊəɹ into iɹ ɛɹ ʊɹ and əɹ not before a vowel into ɝ (it said pI3`, two vowels), except after a
  diphthong (faI@r, aU@r: as written); a British/Australian/South African voice drops an r between a vowel and
  a consonant (iOS 3/4 Serena, iOS 4 GB and Tessa said it: "farther" as far-ther, "bird" b3`rd) and says ɝ ɚ as
  ɜ ə (kBase writes them E0 R+). A word-final r is left to the voice: iOS 6 Daniel says "wire" written waIr as
  waI@ and links r before a vowel (far away fAr@weI). Checked by round trip (-P engine text, said back, -W) on
  iOS 3-6 Samantha, Serena, Daniel, Karen, Tessa, Moira: each says the 20 test words exactly as it converts the
  plain word itself, except British "poor", now pU@ (Daniel merges it with pour, pO; the written form can't tell
  poor from tour). Moira (rhotic, converts as pI@r herself) is unchanged. Nico's en.dic: the US voices and iOS 6
  Daniel say all 146 test lines bit-identically; iOS 3 Serena drops r before consonants (sharepoint, forcefield...).
- Stale dictionary after an edit (Nico, 2026-11-23): cv_dict knew a set of files by path, size and mtime in
  seconds, so an edit that kept the length within the same second (or anywhere the time isn't reliable) read
  the old copy. Files up to SYNC_BYTES now add an FNV-1a hash of their contents to the key (microseconds). The
  Apple apps' loader keeps sub-second times and wasn't affected.
- Android playback start (issue 4, 2026-11-27): a 60 ms head start before an utterance's first audio
  (b699232) was taken out again. Measured on the cv33 emulator (API 33): the TTS framework's AudioTrack has a
  4096-frame (186 ms) buffer and AudioFlinger starts it only once that is full (or the utterance has ended),
  so the engine's small first pieces never ran dry: 0 underruns with and without it, for Samantha, Daniel
  enhanced, Aaron (Siri 7) and Lion Daniel, and the head start cost ~1 ms of first audio. Every voice's first
  sound is 5-6 ms in (PREROLL_FRAMES). SelfTest --ez play true now speaks through the speaker; while it plays,
  adb shell dumpsys media.audio_flinger lists each track's Underruns.
  Again after the reporter's reply (German iOS 7 Siri, "a millisecond, then a short cut, then it goes on"):
  Helena compact on API 33 and on Android 17 with 16 KB pages (android-37.1 google_apis_ps16k; our ELFs are
  16 KB aligned, Zig builds and the fast code loads there, Helena ~46x real time, first audio 9-16 ms), on the
  media and the accessibility stream (SelfTest --ez a11y true, as TalkBack plays), and without fast code
  (API 33, 1.8x real time, first audio ~200 ms): every track starts with its 4096 frames full and underruns
  only after its last frame. The audio itself is the same everywhere (same gaps). Not reproduced; whatever it
  is happens past the mixer on the real phone, or with something the emulator doesn't have.
  With TalkBack itself too (built from github.com/google/talkback 16.2: NDK pinned to 27, Kotlin JVM-target check
  set to warning; build/talkback-16.2-debug.apk, ignored by git), Classic Voices the default engine, on cv33:
  Samantha (English) and Helena (system language de-DE, default_de-DE set), with and without fast code, Settings
  and Home in turn every 4 s and every 0.4 s (each utterance cutting off the last): every TalkBack utterance got
  its own track, which started with its 4096 frames full and had no underrun before its last frame.
- English r and aspiration (Nico, 2026-11-15): in English X-SAMPA, r is now the English r (what r\ is; r\
  still works), since the trill doesn't exist there and the flap has its own symbol, 4 (kLang en 'r').
  Convert to Phonemes writes r for it. Aspiration: the L&H+ engine ignores a written one (t{ and t%{ sound
  the same as t) and aspirates p/t/k itself at the start of a stressed syllable, primary or secondary, unless
  s comes before it in that syllable ("stime"). A first try had _h move the syllable start and add '2; Nico
  chose instead to bring secondary stress back: % is the voice's '2 again (after a syllable mark, like '),
  and English _h is left out. So "feIs%taIm says FaceTime with an aspirated t ('fe&Is.'2ta&Im). Measured
  first: Samantha (all 168 en.dic spans with %, by ear), all five English voices sentence-final, and mid-
  sentence (metaphor, screenshot, exponential: the same audio as without '2); every iOS 6 voice takes '2
  as stress (nothing read out, durations the same).
- Entry order (Levi, 2026-11-16): within each file, entries apply in the order they're written, as they will be
  once published: the fetched file's entries in order, one the person changed in its place, one they removed left
  out, then their own additions in their order (so an entry added to fix the output of a community one, like
  "youtu dot be" after the dot rule, sees that output). Before, the person's entries all ran first. Files: the
  narrower first (en-us.dic, then en.dic), an entry of a later file with an earlier file's pattern and type left
  out, as before. ports/host/cv_dict.c build() (DictFile: path, removed, mine) and CommunityDictionary.merged();
  tested together on the same folder (C under ASan, the Swift harness): identical.
- Previews (Levi, 2026-11-16): the entry alone (Preview), with the entries before it (Preview with Earlier
  Entries) or with the whole file (Preview with All Entries), in the order the voice applies them, the draft in
  the place of the entry it edits (a new one last); community entries only with the switch on
  (DictionaryStore.previewEntries). iPhone/iPad: actions on each row and on the sheet's Preview button; Mac: actions
  on the entry list's rows and on the entry page's Preview button. Preview buttons have the startsMediaSession
  trait, so VoiceOver doesn't speak or click when they start; actions-menu items can't be silenced that way (no
  traits on custom actions).
- Dictionary editor in the Windows and Linux app (2026-11-17): desktop/classicvoices/dicteditor.py, Settings >
  Edit the pronunciation dictionaries..., the NVDA dialog on the same shared code (dicts.py, gitsync.py,
  ghpublish.py); a "Voice for previews" choice (your voices of the file's language; Frame.last_voice first);
  entries in a list box (wx's ListCtrl on GTK is the generic one, which Orca can't read): "pattern: replacement;
  type[, case sensitive]; whose", Enter edits, Delete removes, the Applications key has
  Edit/Remove/Restore/Preview/Preview with earlier entries/Preview with all entries (dicts.preview_entries =
  DictionaryStore.previewEntries); the entry dialog has the three previews. No ui.message in wx: results are
  message boxes or focus moving to what changed; the sign-in code has its own read-only field. While the dialog
  is open, dicts.EDITING plus <data>/Dictionaries/editing, touched every 15 s; ports/host/cv_dict.c returns no
  dictionary while that file is under 45 s old, so SAPI, Speech Dispatcher, cvsay and the NVDA add-on sharing the
  app's data read uncorrected text too. Publishing: git only when gitsync.can_push says yes (checked when the
  dialog opens, cached per repository), else the GitHub API (NVDA uses git whenever it's installed; Linux nearly
  always has git but rarely the right to push); Sign in to GitHub always shown; daily publishing is a switch, off
  by default (PublishDictionaries; HKCU or settings.conf), checked hourly. Key: Windows <data>/github.dat with
  DPAPI (the file NVDA uses when it shares the app's data; a second Windows user signing in replaces it), Linux
  ghpublish.TOKEN_DIR = $XDG_CONFIG_HOME/classicvoices (file 0600, folder 0700, CVP1 marker; no Secret Service).
  The app's own samples now apply the dictionaries (own entries always, community with the switch).
  classicvoices-say: -E FILE (only these entries; empty file means none), -e (engine text), -P / -W (X-SAMPA
  symbols' engine text / words' X-SAMPA, from stdin) for the Linux app's previews, phoneme list and Convert to
  phonemes. The Windows build adds ctypes.wintypes (ghpublish's DPAPI) to PyInstaller's hidden imports. Tests:
  tests/desktop_dicts_test.py (wxPython; a stand-in GitHub on 127.0.0.1 and a local bare repository through git's
  insteadOf: sign-in dialog, fork, own repository, closing question, git, daily; 35 checks); cvsay built on the
  Mac for the flag and the new options. Not yet run on real Windows or Linux, or against the real GitHub App.
- Android dictionary editor and publishing (2026-11-17/18; Nico's iPhone design; 390337b..9ec63a9): a
  Dictionaries tab (shown iOS, macOS, Dictionaries, Settings; internal tab 3, so stored tab numbers keep their
  meaning) in DictionaryEditor.java, drawn with MainActivity's page helpers (Back and where-you-are, drill-down
  pages: entry, phonemes, source, publishing, signin). List: Dictionary choice (the phone's language file until
  one is chosen), Add entry, search (updates 300 ms after typing pauses; en.dic's 536 lines take about 180 ms to
  build on cv33), rows "pattern, replaced by …, whose" that edit when activated; Preview / with earlier / with
  all, Remove, Restore the community's as TalkBack custom actions (res/values/ids.xml) and a long-press menu;
  More: Download the latest dictionaries (switch or not; Updated / Up to date alert), Source
  (Dictionaries/source.json as on iOS/NVDA), Publishing. Entry page in the NVDA order, with Insert phoneme
  (phonemes/<lang>.txt or the generic list, kept to the sounds vx_phoneme_text gives the voice, a Preview action
  each) and Convert to phonemes (vxs_text_xsampa on a stream of its own); Save checks pattern, unclosed ~~, and
  the regex through PCRE2 (Native.regexCompiles), and asks before an empty replacement. DictionaryStore.java
  ports DictionaryStore.swift and DictionaryChanges (Mine/, .removed, put keeps place, tidy, previewEntries,
  message, Summary); Dictionaries.java fetches phonemes/*.txt too and tidies after a fetch; while the tab is on
  screen and the app is in front the voices use no dictionary (Dictionaries.editing, the same process as
  TtsService). Previews go through the app's own TextToSpeech with the request parameter
  com.levigobin.classicvoices.previewEntries (TtsService -> Native.beginWithEntries -> cv_dict_from_text), so
  they queue behind TalkBack's speech. GitHub.java = GitHubPublishing.swift (device flow riding out dropped
  connections and 5xx, refresh 5 min early, 401 renews once, contents API PUT with sha, 409 or 422-sha tried
  again on the new copy, NEEDS_FORK -> "Publish to your own copy?" -> POST forks, polled, remembered per source
  and login in the "publishing" prefs, forgotten on sign-out; NEEDS_INSTALL -> "Allow Classic Voices on GitHub");
  tokens in files/github.dat as "CVK1" + IV + AES-GCM with an AndroidKeyStore key, so publishing needs Android
  6+. Publish with no sign-in opens the sign-in, then publishes; leaving the tab (or Back at its root) with
  unpublished changes and no sign-in asks Yes / No / Don't show again; "Publish automatically once a day" (off by
  default) runs when the app comes to the front. Test builds: --es github_api/github_web <mock> (also used for
  fetching: <api>/raw/<repo>/<branch>/), --ei tab 3, --ez a11ylog / --es a11yact "Action|description" (logcat
  CVA11Y), CVSPEAK shows "[preview: …]" and "[no dictionaries]"; DEBUG=1 build.sh allows plain http in its own
  manifest copy (the release manifest has neither cleartext nor debuggable). Also: MainActivity's Delegate drops
  a Spinner's TYPE_VIEW_SELECTED unless it has TalkBack's focus (pages no longer read out "All versions" when
  built). Tested on cv33 with real TalkBack against a Python mock GitHub (sign-in with a dropped poll, fork path,
  409 retry, 401 refresh, tidy after publishing); not tested against the real GitHub, with TalkBack's gesture
  actions menu, the daily publish, Android 5, 32-bit ABIs at run time, or by ear (the emulator has no audio).
- iOS 7 Tessa ignored dictionary phonemes (Levi, 2026-11-27: "Nico" said as nothing): in iOS 7.0's
  clc_enz_tessa_cfg1.dat (and clc_enz_cfg1, Kyoko's, zh-CN's, Kanya's) the symbol table with ' and # has 4 stray
  bytes after m's row, so every later row is shifted: names read empty or as pieces of codes (":67" for u). The
  voice said n, p, s, t... as usual, but the inventory (vxphonemes.c) had none of them, so 'ni.ko&U had no
  spelling and the span was dropped, and Convert to Phonemes (load_symbols) named those codes "" or ":67"
  ("nico" -> IkoU, "music" failed). Both now stop at a table's first empty row (no intact table has one) and
  take the rest from the voice's other tables (the phoneme set, the code table). Convert across every iOS 6 and
  7.0 voice: only Tessa 7 (now identical to iOS 6's), Kyoko 7 and Kanya changed. Kanya's Thai words still
  convert to nothing (her tone codes were only named in the shifted rows; Narisa's aren't shifted).
- Leading punctuation (Levi, 2026-11-27: ", test" read as "comma test"): every Vocalizer voice reads an
  utterance's first punctuation out (", test" 812 ms vs 467 for "test"; "! test" 1549). Dropping it in the core
  (cb3ef77) was reverted the same day: Levi would rather it be a dictionary entry, so anyone who likes the
  original reading can remove it. The entry (regular expression, not case sensitive, empty replacement):
  ^\s*[,;:.!?]+\s+(?=\S)  -- each platform applies the dictionaries to plain text pieces (no commands in them)
  and never to spelled text, so ^ is the start of the text and spelled marks are left alone. With it (cvsay
  -E): ", test", "! test", "... test" as long as "test"; ",", "?", ".5 test" and a comma mid-text as before.
- One entry listed three times (Levi, 2026-11-27, psst; Mac and iPhone): a tab in a field (the .dic line pasted
  into Pattern) was written into the line, which then read back as another entry under another key, so the Mac
  editor's autosave (600 ms after each change, keyed on the entry it last wrote) added instead of replacing:
  his Mine/en.dic got the entry three times (one as "anywhere", one with the pattern and replacement run
  together), all published to nicopn/classicvoices-dicts in ab23a19; rows with the same key made SwiftUI's list
  misbehave (Remove showing two, one with Restore). Now: Entry.line writes tabs and line breaks as spaces and
  DictionaryStore.put stores the entry as it reads back (Swift, Java DictionaryStore, Python dicts.py; their keys
  likewise), a whole .dic line pasted into Pattern goes into the fields it names (Mac and iPhone editors), and
  the lists show an entry once even when a file has it twice (Swift and Python; Java already did). Checked with a
  harness on DictionaryStore.swift (CommunityDictionary stubbed). The stray "anywhere" line is still in Nico's
  en.dic (9a9043d removed the other two): removing it in the editor and publishing takes it out.
- Mac entry list (Levi, 2026-11-27: the English file's 540 entries made the page slow, a VStack of bordered
  SwiftUI buttons in a ScrollView): an AppKit NSTableView (ios/App/EntryTable.swift) that makes only the rows it
  shows. Selecting a row (arrows, VoiceOver moving) never opens it; Return, a double-click or VO-Space (the row's
  AXPress) does; the row's custom actions are the three previews. A filter field narrows it by pattern or
  replacement; coming back from an entry selects and focuses the row opened (under its new key if it changed).
  iPhone keeps its List (lazy already).
- Long first sentences start sooner (Levi, 2026-11-27: "longer utterances take longer to start in iOS 7 and
  Mavericks"). Measured on the cv33 emulator with fast code, warm: the engine works sentence by sentence and its
  first audio waits for the whole first sentence, not the whole text (1,019 characters of short sentences start
  as fast as 254), and grows with that sentence: one of 20 words 26 ms (iOS 6), 49 (iOS 7 enhanced Samantha),
  55 (Mavericks Allison), 233 (Siri Aaron); 55 words without punctuation 45, 118, 112, 684. The iOS 7.0 engine
  (iOS 7 and Mavericks Vocalizer voices) takes about twice iOS 6's time. Not the dictionaries: all 540 entries
  and Apple's rules take 0.5 ms on 2,000 characters in C, 2 ms in the Swift path (which grows faster than the
  text: 23 ms at 8,000; worth fixing some day); not Apple's newer pack either (Levi's iPhone: 4,751 rules, 2.2 ms
  on 2,000 characters; its 1.1 MB engine dictionary at most +10% first audio). Tried and taken out the same day
  (24e303f, reverted): speak_segmented said a long first sentence's first clause on
  its own (clause_split_here: after , ; or : with 40 bytes before it in the piece and 40 more before the
  sentence ends; not in phonemes, not while spelling, only before the utterance's first audio), the rest
  following as a piece of the same sentence with 200 ms of silence between (the engine's own comma pause there
  is 189-225 ms). First audio on the Mac interpreter: iOS 7 enhanced Samantha 734 -> 484, 506 -> 350,
  628 -> 442, 558 -> 457 ms; iOS 6 261 -> 155 and the like; the pauses within 10 ms of the engine's, the
  length within 50 ms. CV_NO_CLAUSE_SPLIT=1 turns it off. fbstress (ASan, 400 iterations): clean. Samples for
  Levi's ears in ~/Downloads/clause-split-samples (before/after). Levi couldn't hear much difference but wants
  the voices as close to the real ones as can be, so it's out.
- Choppiness on the iPhone (Levi, 2026-11-27: iOS 7 enhanced Samantha choppy once when a notification came, once
  when music started, once after a cold start): not reproduced on the emulator (enhanced Samantha makes speech
  13x real time even with the page cache dropped, 19x warm; first audio +150 ms cold). The render block waits up
  to 500 ms for samples, then fills the rest with silence, which the system queues as a break; the synthesis
  thread is already QOS_CLASS_USER_INTERACTIVE. Now recorded: per request, the render block keeps (lock- and
  file-free) the time to first audio, the longest wait once speech began, waits over 20 ms and the silence filled
  in mid-speech; at the next request SpeechLog (ios/Shared/SpeechLog.swift) appends a line to Logs/speech.txt in
  the App Group (last 40), and the Diagnostics report lists them. Next time it chops, that report tells whether
  the engine fell behind (and by how much) or the break came from elsewhere. Each line also says whether it was
  the extension's first request since it started, and (iOS) the memory os_proc_available_memory() said was left
  at the request: under pressure the enhanced voice's mapped data can be dropped and read again mid-sentence.
  Levi: it comes at random and only with iOS 7 enhanced Samantha.
- iOS 4 voices crashed on a long utterance (found 2026-11-27 while training speed profiles; every platform, the
  iPhone extension included): fast code makes each guest call a C call, and iOS 4.3.5's engine recursed deep
  enough on 1.4 KB of text (the corpus with its lines run together) to pass the speech thread's 16 MB stack
  (bus error; it needed 16-64 MB, 32-48 MB for twice the text; iOS 3, 5, 6 and 7.0 stayed within 16 MB). The
  interpreter runs guest calls without the C stack. Now each recompiled function in a cycle of C calls between
  recompiled functions (recomp.py recursive_functions: direct calls, tail exits, fallthroughs into another's
  entry; Tarjan's SCCs) starts with RT_STACK_CHECK (recomp_rt.h): below Cpu.stack_low it hands back to the
  interpreter at its start; thumb.c run() then interprets from there instead of asking for the same fast code
  again. cpu_call sets stack_low per thread from the OS's stack bounds (pthread_get_stackaddr_np / getattr_np /
  GetCurrentThreadStackLimits, looked up for Windows 7), keeping a quarter (at least 1 MB). 15-189 functions
  per engine get the check (iOS 6 41 of 631, iOS 4 79 of 584, 7.0 175 of 1,349); a check in all of them cost
  ~5% (iOS 7.0 Samantha), these cost nothing measurable. The long text now speaks on the 16 MB thread and on
  an 8 MB main thread, bit-identical to the interpreter; iOS 7.0's 59 test utterances bit-identical to before.
  recomp.py, Recompiler.java and RecompARM.swift: byte-identical output for all seven engines (diff -r).
- Speed profiles for the fast code (Levi, 2026-11-27: "make the engine code even faster ... all platforms and
  builds for all languages"): clang's profile-guided optimization. tools/pgo/train.sh compiles build/gen*/ with
  counters, has every voice of a data folder with all engines (280: iOS 3-7 compacts of every language,
  enhanced iOS 5/6/7.0, Lion/Mountain Lion/Mavericks, Siri Aaron and Helena, Allison) say its language's
  sample sentence, a numbers line and tools/corpus.txt through a cvsay linked with them, and writes
  tools/pgo/<build>.profdata.gz per engine (sparse, indexed v12; 160-330 KB). The output is bit-identical (every
  engine's test lines, checksummed); the speed, Mac, fast code, warm, against the same compile without:
  first sound iOS 6 -29%, iOS 6 enhanced -21%, iOS 7.0 -20% (German -20%, untrained languages gain too),
  iOS 5 -17%, iOS 7.0 enhanced Samantha -14%, Siri Aaron -12%, Allison -9%, iOS 4 -4%; whole sentences 3-10%
  faster. iOS 3 gained nothing (total +1.5%), so it has no profile. Every builder uses them: ios/project.yml
  (each build/gen* folder its engine's, unpacked by tools/pgo/prepare.sh, which writes an empty profile when
  this Xcode's llvm-profdata can't read one: never a failed build), the Mac app (FastCode/pgo, gunzipped by
  FastCodeBuilder; flagsVersion f3), Android (assets/fastcode/pgo, FastCode.java), fastcode.py (NVDA, the
  Windows and Linux apps: tried on a small file first, so a compiler that can't read it builds without),
  linux/classicvoices-data and nvda/build_native.py the same way. The stamps include them, so fast code is
  built again with them. Zig 0.17 (clang 22) reads Xcode's profiles. Train again after recomp.py's output
  changes (a changed function just compiles as without a profile). Also measured: -O3 adds nothing; the SLP
  vectorizer costs 16% (as noted before); today's Apple clang 21 and Zig make the same speed (Nov 2's objects,
  from an older clang, were ~5% faster still). On a device: the iPad Air 3 (A12), Xcode builds with and without
  (CV_NO_PGO=1 in a derived data of its own; -benchmark -bench-only ios6/ -bench-repeat 7, alternated twice):
  iOS 6 only 1-2% faster (the app's benchmark text, short sentences: 235 -> 232 ms for 11.7 s of speech; first
  sound 5 ms either way), so the A12 gains much less than the Mac's cores. Android emulator (cv33), its old
  October fast code rebuilt with today's recompiler and the profiles, the same audio (checksums): iOS 6 first
  sound 36 -> 20 ms, sentence done 647 -> 111 ms; iOS 7.0 enhanced 56 -> 29, 260 -> 71; Siri Aaron 310 -> 45,
  566 -> 121 (most of it the fuller coverage of today's recompiler: 7.0's 23,493 -> 37,257 functions).
  Xcode doesn't see a changed profile file: after train.sh, delete the EngineCode intermediates (or build clean)
  for local builds; CI builds clean.


## NEON VSUB.F32 decoded; Mach-O bind opcodes (2026-11-27, found by the SiriTTS Port session)

- exec_neon_dp tested VADD/VSUB/VMUL.F32 with `(hw1 & 0xEFA0) == 0xEF00`, which
  requires bit 5 (op, the bit that selects VSUB) to be 0, so every NEON
  `vsub.f32` was UNDEF. Mask now 0xEF80. The engines contain some (iOS 10
  TTSSpeechBundle 19, 7.1.2 voiced 1, iOS 6 voiced 1), evidently never reached
  by our voices (outputs were bit-identical and nothing ever hit vx_undef);
  the iOS 10 Gryphon back end does reach them. Checked directly: vsub/vadd/vmul
  .f32 on d registers give the right lanes. tests/vfp_diff.py segfaults before
  testing anything (with or without this change; the harness predates later
  Core changes) and counts unsupported encodings apart from mismatches, which
  is how the earlier "954 encodings match" missed this.
- Not changed: load_macho binds only the symbol-pointer sections. Imported
  C++ virtuals in vtables are bound through LC_DYLD_INFO bind opcodes (ULEB
  offsets may be negative, 64-bit two's complement); the SiriTTS Port copy of
  core/ added that pass. Our engines haven't needed it.

## "boosted" on iOS 3: the length mark; splicing on iOS 4 (2026-12-04)

- Levi: Nico's `\bboost(e[dr]s?|ing)\b` -> `~~"bust~~\1` said "bsted" on iOS 3 Samantha. vxphonemes writes an
  English `u` as `u:` where the inventory has no `u:` (iOS 6 reads a syllable-final `u` as in "book"), but the
  iOS 3, 4 and 5 engines don't take the length mark: `u:`, `i:`, `A:` ... leave out the whole vowel (voiced
  frames: 'bu:.st 2 against 'bu.st 12). They read `'bu.stId` as they read "boosted" themselves (F1 398 vs 389 Hz
  on iOS 3, iOS 5 the same), so the mark is now only written for other engines (vx_phoneme_text: not ios3*,
  ios4*, ios5*). Also fixed by it: "schoology", "foobar", "kahoot" (Nico's entries) on iOS 3 and 5.
- iOS 4 never spliced: its phonetic input is ESC/+ ... ESC/+, and cv_dict.c / CommunityDictionary.swift
  emitted ESC\cvsp= and ESC\cvpp= only before ESC\toi=lhp\, and vxstream.c only took them there, so the rest
  went in as a word of its own ('bust + "ed"). All three take ESC/+ now (vxstream.c phonetic_in); iOS 4 says
  the same phonemes as iOS 3 ("boosted", "sensors", "rewriting", "denoising", "decompile").
- Nico's en.dic over 10 lines, old and new builds: iOS 6 byte-identical on all.
- "propelled" (Nico, 2026-12-04): `\bpropell(ed|ing|ers?)` -> `~~pr@"pEl~~\1` said "propel-led": the voice says
  the stem "propell" alone as p r Q p l= (5 sounds) but "propelled" as p r Q p @ l d (7), so the ending by count
  was "l d". An ending that starts with the consonant the phonemes end with now drops it (vxstream.c, at the
  splice): pR+$.'pEld, 'pE.lInK, 'pE.lE0z on iOS 3, 4 and 6. Nothing else in the 11-line set changed.
- Mac app: NSAutomaticQuoteSubstitutionEnabled / NSAutomaticDashSubstitutionEnabled off in the app's own
  defaults (ClassicVoicesApp.init), for the dictionary fields (Nico).
- Open (Nico, 2026-12-04), measured on iOS 6 Samantha, p's voice onset after "alt +": plain text "p" 57 ms
  (aspirated); IPA with stress (ˈpiː) 57; IPA without stress (piː, -> lhp "pi") 39; the engine's own spelling
  (tn=spell) 17, and ours ('p{i) 14 - so spelled letters match the engine. Since bbf6621 a written ʰ is left
  out, so unstressed IPA (MathCAT?) loses aspiration. Not yet: "capital a" stress; Convert to Phonemes with a
  US voice for r-coloured vowels.
- Spelled letters (Nico, 2026-12-04): Nico was right, the weak p was ours. (My first "engine" measurement had gone
  through cvsay -e, which still converts spelled letters; vxcli is the raw engine.) Raw engine, "alt + " and a
  spelled p/k/t: 54/70/67 ms to the vowel; ours 14/36/25. The engine reports a spelled p as `p{`, which written
  back is the unaspirated p ('p{i 20 ms, 'pi 55). spelled_lhp now writes p{ t{ k{ as p t k: 57/69/70 ms.
- "capital A" was one phoneme word with one stress ('k@.p$.r6l%).e&I). The engine reports no pause between
  the words, so spelled_lhp spells the small letter too and starts a new word where its sounds begin, each word
  stressed: 'k@.p$.r6l%) 'e&I (iOS 5 and 6; A-Z).
- spliced_word's English long u (a u in a spliced ending written u:) is off for iOS 3-5 as well.
- Tones (Nico, 2026-12-14): X-SAMPA takes a syllable's tone as Chao's numbers after `_` (`ma_214`, `man_55`;
  `_1`-`_5` are unused in X-SAMPA, `_0` is voiceless) and as X-SAMPA's tone letters `_T _H _M _L _B` (+ `_R` `_F`);
  Convert to Phonemes and the rules screen write numbers. Each voice's tones come from its data: a STMC/STMF table
  whose names are all 1-5 digits (Mandarin 11 214 35 51 55 with descriptions "tone:falling-rising"...; Cantonese
  13 21 22 33 35 55; Thai 1-5; Swedish and Norwegian 1 2 = word accents 1/2, e.g. A:2), else (iOS 3) the numbers
  on at least three symbols. Thai's are not pitches; checked against Thai words' audio (กา ก่า ก้า ก๊า ก๋า):
  1 rising, 2 low, 3 mid, 4 high, 5 falling (vxphonemes.c kToneNames: 14 21 33 45 51). (The Thai data's own tone
  descriptions are Mandarin's, wrong for Thai.) A tone the voice lacks maps to the nearest by start/turn/end,
  with going the same way (rise/fall by 2+) first. The tone is written into the syllable's vowel: before its &
  (a55&I, Cantonese a21&i, iOS 7 Kanya i:1&a), else its % ($55%r), else at its end (Thai's a:1, i:&a1) - the
  first form the voice's symbol table has; Cantonese's (iOS 5/6) and iOS 7 Kanya's tables have no toned symbols
  but the voices take them. Verified exact audio against text: 妈 麻 马 骂 买, 買, เมีย. Pitch measurement of
  the tones was tried and dropped (a short syllable's F0 read Mandarin 35 as falling). Insert Phoneme offers
  _55 _35 _214 _51 _11 _33 _21 _13 _22 _45 _14 after the language's list; a tone alone is said on ma and only
  when the voice has exactly that pitch, so each voice lists its own.
- Apple's iOS 10 phonemeMap-<locale>.json read backwards agree with symbol_ipa except where our dictionaries
  follow other conventions (English ɹ/ɝ vs Apple's ɻ/ɜ, German/French ʁ vs ʀ, Korean tense ͈ vs ʼ), so they
  don't replace it. Filled from them: devoicing %> (Japanese u-%> i%>, X-SAMPA _0; です is de'su-%>), %r
  (Mandarin's $%r), grouped marks (k%"w{").
- The voice's own stress, syllables and tones (voice_marks, Nico 2026-12-14): the phoneme reports carry none,
  but a word said as phonemes is byte-identical to the word said as text exactly when they're the voice's
  (mayúscula ma.'Jus.ku.la on Monica iOS 3-10, iOS 3's ma.'Ju.sku.la; banana b$.'n@.n$; 谢谢 c~jE51.c~jE).
  Holds at rate 400 too, so probes run there. Search: each word's stress first set to the nearest (tried once
  each with the starting syllables); then, word by word, its stresses from nearest to farthest and none last
  (none can come nearer than the right one while the syllables are wrong), each followed by syllable starts and
  tones by coordinate descent, guided by a distance (phoneme lengths + pitch at 1/4, 1/2, 3/4). Each arrangement
  is said once (remembered by its text). Symbols the engine reports but reads back differently (English t{ - it
  aspirates by itself; Mandarin U+) are written without the last mark when that brings them back. Cost: a probe
  is ~130 ms on the M4 host (synthesis ~3/4, pitch ~1/4); tries: banana 2, activities 3, mayúscula 7,
  arquitectura 4, 谢谢 9, "ese mayúscula" 14 (was 19-48 before the ranking and memo). Only exact matches are
  used: spelled letters among words (budget 16, once per character per engine: "ese mayúscula", French S
  majuscule 'Es_ma.Zys.'kyl, w du.bl$.'ve), Convert to Phonemes (240: {k."tI.v@.tiz, pr@.nVn.si."eI.S@n).
  Not splices: syllable breaks inside a spliced word's pieces (Spanish ras.kal) were tried and dropped, a stall
  on every new word in speech for dots. Mandarin words of 2+ syllables, German Großbuchstabe and Spanish "uve
  doble" don't match exactly (the nearest has the right tones for 中国 and สวัสดี but not 北京), so they get no
  marks / the old ones.
- A side of a cut the voice spells when said alone is told by the engine, not by ASCII vowel letters (Czech krk
  is a word): read plainly, it has as many vowels as its tn=spell reading (a vowel per letter's name), where a
  word has fewer. Not equality: German reads "pr" p e: ? ER (spelled p e: ER), "ss" E s t s E t. A lone letter always reads as its name, so the
  engine can't tell a vowel letter's from a consonant's (British "r" is just A, which matched rock's vowel and
  took it): a one-letter side keeps the old rule (a vowel letter or any non-ASCII letter).
- Splice endings after a dictionary's phonemes for a word's start (Nico, 2026-12-14: `\breconfigur(e[ds]?|ing)\b`
  -> `~~%rik@n"fIgj@r~~\1` said reconfigure's u R+ again after the phonemes). The letters said alone were the
  only guide to where the ending starts: "reconfigur" alone is R+ I k A n f I g E0, its "e" alone i, and the tie
  went to the e taking the u of -ure for its vowel. Now the phonemes themselves are lined up with the voice's
  whole word (phonemes_end) and the ending starts after the last of its sounds they match: a global alignment
  against the word's first k sounds (2 the same, 1 a vowel for a vowel, -1 any other or a sound left out on
  either side), the first k scoring best, used when that's at least a point per symbol (else the letters decide,
  as before). Same also: British aspirated t%{ for t, American English's flap r6 for t or d (download|ed). Only
  when the phonemes start the word (not letters before them, not letters between spans). Tried and dropped:
  short sides matching only exactly ("ve", "fi", "co" need their vowel's partial match: version, first, control
  broke); consonant-for-consonant credit (configured's R+ took the d of -ed; the voice folds r into E0); the
  plain in-order score without penalties (an r's r6 r6 skipped all of "rugged" to match its d).
