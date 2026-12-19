// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

/// Deletes what an install created, and nothing else (docs/release-and-installer.md section 2.5).
public enum Rollback {
    public enum Saves {
        /// Stop or failure: delete created paths inside saves; the saves folder itself only if empty.
        case rollback
        /// Remove without the tick: leave everything in saves; the folder itself only if empty.
        case keep
        /// Remove with the tick: delete saves too.
        case delete
    }

    public struct Report: Equatable {
        public var removed: [String] = []
        /// Left on purpose (a saves folder that is not empty).
        public var kept: [String] = []
        /// Not allowed by the rules (outside the targets, `..`, a link in the way) or failed to delete.
        public var refused: [String] = []
    }

    /// `created` is deleted in reverse order. `work` is the one extra root next to the four targets.
    /// `keep` are paths (the game's own saves inside the data folder) that stay unless `saves` is `.delete`;
    /// a folder that holds one is emptied around it and kept, like the ancestors of the saves folder.
    public static func perform(created: [String], targets: ResolvedTargets, work: String, saves: Saves,
                               keep: [String] = []) -> Report {
        let guardian = PathGuard(roots: [targets.app, targets.data, targets.saves, targets.logs, work])
        let savesRoot = PathGuard.normalize(targets.saves)
        let fm = FileManager.default
        let keepRoots = saves == .delete ? [] : keep.map(PathGuard.normalize)
        var report = Report()
        for path in created.reversed() {
            guard guardian.isAllowed(path) else { report.refused.append(path); continue }
            let n = PathGuard.normalize(path)
            var st = stat()
            guard lstat(n, &st) == 0 else { continue }                   // already gone
            let isSavesRoot = n == savesRoot
            let insideSaves = n.hasPrefix(savesRoot + "/")
            let protected = (saves == .delete ? [] : [savesRoot]) + keepRoots
            if keepRoots.contains(where: { n == $0 || n.hasPrefix($0 + "/") }) {
                report.kept.append(path)
            } else if isSavesRoot && saves != .delete {
                if isEmptyDirectory(n) { remove(n, path, fm, &report) } else { report.kept.append(path) }
            } else if insideSaves && saves == .keep {
                report.kept.append(path)
            } else if protected.contains(where: { $0.hasPrefix(n + "/") }) {
                // an ancestor of the saves folder or of a kept path: remove everything around them, never them
                if removeAround(n, protected, fm) { report.removed.append(path) } else { report.kept.append(path) }
            } else {
                remove(n, path, fm, &report)
            }
        }
        return report
    }

    private static func remove(_ path: String, _ reported: String, _ fm: FileManager, _ report: inout Report) {
        // removeItem unlinks a symlink without touching its target, and does not follow links inside a folder
        do { try fm.removeItem(atPath: path); report.removed.append(reported) }
        catch { report.refused.append(reported) }
    }

    /// Deletes the content of `dir` except the way down to each path in `keep`. Returns true when `dir` itself could go.
    private static func removeAround(_ dir: String, _ keep: [String], _ fm: FileManager) -> Bool {
        for name in (try? fm.contentsOfDirectory(atPath: dir)) ?? [] {
            let child = dir + "/" + name
            if keep.contains(child) { continue }
            if keep.contains(where: { $0.hasPrefix(child + "/") }) { _ = removeAround(child, keep, fm) }
            else { try? fm.removeItem(atPath: child) }
        }
        return ((try? fm.contentsOfDirectory(atPath: dir)) ?? ["x"]).isEmpty && (try? fm.removeItem(atPath: dir)) != nil
    }

    private static func isEmptyDirectory(_ path: String) -> Bool {
        var st = stat()
        guard lstat(path, &st) == 0, (st.st_mode & S_IFMT) == S_IFDIR else { return false }
        return ((try? FileManager.default.contentsOfDirectory(atPath: path)) ?? ["x"]).isEmpty
    }
}
