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

/// One line of the "What changed" list. `id` is its place in the section: two games can have the same line.
public struct ChangelogRow: Equatable, Identifiable {
    public enum Kind { case summary, heading, item }
    public var id: Int
    public var kind: Kind
    public var text: String
}

public struct ChangelogEntry: Equatable {
    public var version: String
    public var date: String
    public var rows: [ChangelogRow] = []
    public var items: [String] { rows.filter { $0.kind == .item }.map(\.text) }

    mutating func add(_ kind: ChangelogRow.Kind, _ text: String) {
        rows.append(ChangelogRow(id: rows.count, kind: kind, text: text))
    }
}

/// Reads `## <version> (<date>)` sections of the bundled CHANGELOG.md: the summary, the `### ` headings and the `- ` lines.
/// Older sections without headings show only their lines; their other text ("Fixes:") is left out.
public enum Changelog {
    public static func parse(_ text: String) -> [ChangelogEntry] {
        var entries: [ChangelogEntry] = []
        var inItem = false          // the last line was part of an item: a plain next line continues it (a wrapped item)
        var summary: [String] = []  // the first paragraph under the version; shown only when a heading follows it
        var summaryOpen = false
        var heading: String?        // shown with its first line, so a heading without lines is left out
        for raw in text.split(omittingEmptySubsequences: false, whereSeparator: \.isNewline) {
            let line = raw.trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("## ") {
                let head = line.dropFirst(3).trimmingCharacters(in: .whitespaces)
                var version = head, date = ""
                if let open = head.firstIndex(of: "("), head.hasSuffix(")") {
                    version = head[..<open].trimmingCharacters(in: .whitespaces)
                    date = String(head[head.index(after: open)..<head.index(before: head.endIndex)])
                }
                if SemVer(version) == nil { version = ""; date = "" }   // a section to skip
                entries.append(ChangelogEntry(version: version, date: date))
                (inItem, summary, summaryOpen, heading) = (false, [], true, nil)
            } else if entries.isEmpty {
                continue
            } else if line.hasPrefix("### ") {
                heading = line.dropFirst(4).trimmingCharacters(in: .whitespaces)
                (inItem, summaryOpen) = (false, false)
            } else if line.hasPrefix("- ") || line.hasPrefix("* ") {
                let n = entries.count - 1
                if let title = heading {
                    if entries[n].rows.isEmpty, !summary.isEmpty { entries[n].add(.summary, summary.joined(separator: " ")) }
                    entries[n].add(.heading, title)
                    heading = nil
                }
                entries[n].add(.item, String(line.dropFirst(2)))
                (inItem, summaryOpen) = (true, false)
            } else if line.isEmpty || line.hasPrefix("#") {
                inItem = false
                if !summary.isEmpty { summaryOpen = false }
            } else if inItem {
                let n = entries.count - 1
                entries[n].rows[entries[n].rows.count - 1].text += " " + line
            } else if summaryOpen {
                summary.append(line)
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
