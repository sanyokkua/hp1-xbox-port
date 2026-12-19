// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

/// One line of the install script's stdout (docs/release-and-installer.md section 2.4).
public enum ProtocolLine: Equatable {
    case step(String)
    case progress(Int, String?)
    case created(String)
    case log(String)
    case error(String)
    case done(String)

    /// Any line that is not one of the known kinds (or is malformed) becomes a log line.
    public static func parse(_ raw: String) -> ProtocolLine {
        var line = raw
        if line.hasSuffix("\r") { line.removeLast() }
        let parts = line.split(separator: " ", maxSplits: 1, omittingEmptySubsequences: false)
        guard parts.count == 2, !parts[1].isEmpty else { return .log(line) }
        let arg = String(parts[1])
        switch parts[0] {
        case "STEP": return .step(arg)
        case "DONE": return .done(arg)
        case "CREATED": return .created(arg)
        case "LOG": return .log(arg)
        case "ERROR": return .error(arg)
        case "PROGRESS":
            let p = arg.split(separator: " ", maxSplits: 1, omittingEmptySubsequences: false)
            guard let n = Int(p[0]) else { return .log(line) }
            let text = p.count == 2 && !p[1].isEmpty ? String(p[1]) : nil
            return .progress(min(100, max(0, n)), text)
        default: return .log(line)
        }
    }
}

/// Overall progress = finished step weights + the current step's share.
public enum OverallProgress {
    public static func fraction(steps: [PortConfig.Step], finished: Set<String>, current: (id: String, percent: Int)?) -> Double {
        let total = steps.reduce(0) { $0 + $1.weight }
        guard total > 0 else { return 0 }
        var done = 0.0
        for s in steps {
            if finished.contains(s.id) { done += Double(s.weight) }
            else if let c = current, c.id == s.id { done += Double(s.weight) * Double(c.percent) / 100 }
        }
        return min(1, done / Double(total))
    }
}

/// Which absolute paths the script may report (and rollback may delete).
public struct PathGuard {
    public let roots: [String]

    public init(roots: [String]) { self.roots = roots }

    /// One spelling per place, whether or not it exists yet: the deepest existing ancestor of the parent folder is
    /// resolved with realpath(3), the rest is appended as written. The last component is never resolved: a link
    /// there is the thing itself. (resolvingSymlinksInPath drops /private only for paths that exist, which made a
    /// root and the same path after creation differ.)
    public static func normalize(_ path: String) -> String {
        let url = URL(fileURLWithPath: path).standardizedFileURL
        let last = url.lastPathComponent
        if last == "/" { return "/" }
        var base = url.deletingLastPathComponent().path
        var rest: [String] = []
        while true {
            if let real = realpath(base, nil) {
                defer { free(real) }
                base = String(cString: real)
                break
            }
            if base == "/" { break }
            rest.insert(URL(fileURLWithPath: base).lastPathComponent, at: 0)
            base = URL(fileURLWithPath: base).deletingLastPathComponent().path
        }
        return (([base == "/" ? "" : base] + rest + [last]).joined(separator: "/"))
    }

    /// Absolute, no `..` component (checked before standardizing), inside a root. Roots are normalized at each
    /// check, so they may be created after this guard was made.
    public func isAllowed(_ path: String) -> Bool {
        guard path.hasPrefix("/"), !path.split(separator: "/").contains("..") else { return false }
        let n = PathGuard.normalize(path)
        return roots.contains { let r = PathGuard.normalize($0); return n == r || n.hasPrefix(r + "/") }
    }
}
