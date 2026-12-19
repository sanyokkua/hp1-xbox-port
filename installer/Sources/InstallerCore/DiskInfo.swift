// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

public enum DiskInfo {
    /// The path itself, or its nearest parent that exists (what Reveal opens).
    public static func nearestExistingFolder(of path: String) -> URL {
        var url = URL(fileURLWithPath: path)
        let fm = FileManager.default
        while url.path != "/" {
            var isDir: ObjCBool = false
            if fm.fileExists(atPath: url.path, isDirectory: &isDir) { return isDir.boolValue ? url : url.deletingLastPathComponent() }
            url.deleteLastPathComponent()
        }
        return url
    }

    public static func freeBytes(at path: String) -> Int64? {
        let url = nearestExistingFolder(of: path)
        let v = try? url.resourceValues(forKeys: [.volumeAvailableCapacityForImportantUsageKey])
        return v?.volumeAvailableCapacityForImportantUsage
    }

    /// Size of a file or folder tree. Links are counted as links, never followed.
    public static func sizeOf(_ path: String) -> Int64 {
        var st = stat()
        guard lstat(path, &st) == 0 else { return 0 }
        if (st.st_mode & S_IFMT) != S_IFDIR { return Int64(st.st_size) }
        var total: Int64 = 0
        let names = (try? FileManager.default.contentsOfDirectory(atPath: path)) ?? []
        for n in names { total += sizeOf(path + "/" + n) }
        return total
    }

    public static func format(_ bytes: Int64) -> String {
        let gb = Double(bytes) / 1_000_000_000
        if gb >= 1 { return String(format: "%.1f GB", gb) }
        let mb = Double(bytes) / 1_000_000
        if mb >= 1 { return String(format: "%.0f MB", mb) }
        return String(format: "%.0f KB", max(1, Double(bytes) / 1000))
    }

    /// Performance cores (PORT_JOBS); all cores when the Mac does not report them.
    public static func jobs() -> Int {
        var n: Int32 = 0
        var size = MemoryLayout<Int32>.size
        if sysctlbyname("hw.perflevel0.logicalcpu", &n, &size, nil, 0) == 0, n > 0 { return Int(n) }
        return max(1, ProcessInfo.processInfo.activeProcessorCount)
    }
}
