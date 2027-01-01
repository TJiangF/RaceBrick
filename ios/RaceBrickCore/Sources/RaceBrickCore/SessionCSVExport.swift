import Foundation

/// Helpers for exporting a Race Log session's raw CSV to a shareable file.
public enum SessionCSVExport {
    /// Max length of the sanitized track segment inside the exported file name.
    public static let maxTrackNameLength = 40

    /// Safe file name for an exported CSV, e.g. `racebrick-Shanghai-Kart-L15.csv`.
    /// Falls back to `session` when the track name has no usable characters.
    public static func fileName(trackName: String, slot: Int) -> String {
        let safe = sanitize(trackName)
        let base = safe.isEmpty ? "session" : safe
        return "racebrick-\(base)-L\(slot).csv"
    }

    /// Keep letters/numbers/CJK, fold every other run of characters into a single "-",
    /// trim leading/trailing "-" and cap the length.
    public static func sanitize(_ raw: String) -> String {
        var out = ""
        for ch in raw.trimmingCharacters(in: .whitespacesAndNewlines) {
            if ch.isLetter || ch.isNumber {
                out.append(ch)
            } else if !out.isEmpty && out.last != "-" {
                out.append("-")
            }
        }
        while out.hasSuffix("-") { out.removeLast() }
        if out.count > maxTrackNameLength {
            out = String(out.prefix(maxTrackNameLength))
            while out.hasSuffix("-") { out.removeLast() }
        }
        return out
    }
}
