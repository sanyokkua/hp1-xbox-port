// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

/// A version number such as 0.10.0 or 1.0.0-beta.1.
public struct SemVer: Comparable, Equatable {
    let core: [Int]
    let pre: String

    public init?(_ text: String) {
        var s = text.trimmingCharacters(in: .whitespaces)
        if s.hasPrefix("v") { s.removeFirst() }
        let halves = s.split(separator: "-", maxSplits: 1, omittingEmptySubsequences: false)
        guard let head = halves.first, !head.isEmpty else { return nil }
        var nums: [Int] = []
        for part in head.split(separator: ".", omittingEmptySubsequences: false) {
            guard let n = Int(part), n >= 0 else { return nil }
            nums.append(n)
        }
        while nums.count > 3, nums.last == 0 { nums.removeLast() }
        while nums.count < 3 { nums.append(0) }
        core = nums
        pre = halves.count == 2 ? String(halves[1]) : ""
    }

    public static func < (a: SemVer, b: SemVer) -> Bool {
        if a.core != b.core { return a.core.lexicographicallyPrecedes(b.core) }
        if a.pre == b.pre { return false }
        if a.pre.isEmpty { return false }       // a release is newer than its pre-release
        if b.pre.isEmpty { return true }
        return a.pre.compare(b.pre, options: .numeric) == .orderedAscending
    }
}

public struct ChangelogEntry: Equatable {
    public var version: String
    public var date: String
    public var items: [String]
}

/// Reads `## <version> (<date>)` sections of the bundled CHANGELOG.md.
public enum Changelog {
    public static func parse(_ text: String) -> [ChangelogEntry] {
        var entries: [ChangelogEntry] = []
        var inItem = false      // the last line was part of an item: a plain next line continues it (a wrapped item)
        for raw in text.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline) {
            let line = raw.trimmingCharacters(in: .whitespaces)
            defer { inItem = inItem && !line.isEmpty && !line.hasPrefix("#") }
            if line.hasPrefix("## ") {
                let head = line.dropFirst(3).trimmingCharacters(in: .whitespaces)
                var version = head, date = ""
                if let open = head.firstIndex(of: "("), head.hasSuffix(")") {
                    version = head[..<open].trimmingCharacters(in: .whitespaces)
                    date = String(head[head.index(after: open)..<head.index(before: head.endIndex)])
                }
                if SemVer(version) != nil { entries.append(ChangelogEntry(version: version, date: date, items: [])) }
                else { entries.append(ChangelogEntry(version: "", date: "", items: [])) }   // a section to skip
            } else if (line.hasPrefix("- ") || line.hasPrefix("* ")), !entries.isEmpty {
                entries[entries.count - 1].items.append(String(line.dropFirst(2)))
                inItem = true
            } else if inItem, !line.isEmpty, !line.hasPrefix("#"), !entries.isEmpty {
                let n = entries[entries.count - 1].items.count - 1
                entries[entries.count - 1].items[n] += " " + line
            }
        }
        return entries.filter { !$0.version.isEmpty }
    }

    /// The sections newer than `installed`, newest first as in the file.
    public static func newer(than installed: String, in text: String) -> [ChangelogEntry] {
        guard let base = SemVer(installed) else { return [] }
        return parse(text).filter { (SemVer($0.version) ?? base) > base }
    }
}
