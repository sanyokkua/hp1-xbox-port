// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Darwin
import Foundation

/// Remove was asked while the game runs; nothing was changed.
public struct GameRunning: LocalizedError {
    public let title: String
    public var errorDescription: String? { "Quit \(title) first (it is running), then press Remove again." }
}

enum RunningPrograms {
    /// True while a program from inside `app` runs. It asks for the program file of each process and compares folders by
    /// identity, not by name, so neither the way the game was started nor another spelling of the path matters.
    /// (Rebuild has its own check in install_steps.sh: game_running.)
    static func any(inApp app: String) -> Bool {
        guard let bundle = identity(app) else { return false }        // no app: nothing runs from it
        let room = 2 * Int(proc_listallpids(nil, 0)) + 64             // programs start between the two calls
        var pids = [pid_t](repeating: 0, count: room)
        let count = Int(proc_listallpids(&pids, Int32(room * MemoryLayout<pid_t>.size)))
        var path = [CChar](repeating: 0, count: 4 * Int(MAXPATHLEN))  // PROC_PIDPATHINFO_MAXSIZE
        return pids.prefix(max(0, count)).contains { pid in
            guard proc_pidpath(pid, &path, UInt32(path.count)) > 0 else { return false }
            var folder = (String(cString: path) as NSString).deletingLastPathComponent
            while folder.count > 1 {
                if identity(folder) == bundle { return true }
                folder = (folder as NSString).deletingLastPathComponent
            }
            return false
        }
    }

    private static func identity(_ path: String) -> [UInt64]? {
        var s = stat()
        return stat(path, &s) == 0 ? [UInt64(bitPattern: Int64(s.st_dev)), s.st_ino] : nil
    }
}
