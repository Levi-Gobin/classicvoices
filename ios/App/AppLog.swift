import Foundation

/// A few lines about what the app did to the voices (deletes and their outcome), in the app's own container
/// (Library/Logs/voices.txt), where a Mac can read it (devicectl) without the app being opened.
enum AppLog {
    private static let lock = NSLock()
    private static let url: URL? = FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask).first?
        .appendingPathComponent("Logs/voices.txt")

    static func write(_ line: String) {
        guard let url else { return }
        lock.lock(); defer { lock.unlock() }
        let fm = FileManager.default
        try? fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        // kept small: the newest half when it passes 256 KB
        if let size = (try? fm.attributesOfItem(atPath: url.path))?[.size] as? Int, size > 256 * 1024,
           let data = try? Data(contentsOf: url) {
            try? data.suffix(128 * 1024).write(to: url)
        }
        let stamp = ISO8601DateFormatter().string(from: Date())
        let data = Data("\(stamp) \(line)\n".utf8)
        if let h = try? FileHandle(forWritingTo: url) {
            _ = try? h.seekToEnd()
            try? h.write(contentsOf: data)
            try? h.close()
        } else {
            try? data.write(to: url)
        }
    }
}
