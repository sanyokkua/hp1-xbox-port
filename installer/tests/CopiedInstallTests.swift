// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

/// install.json holds absolute paths. In a copy of a player folder (or of a whole HOME) they name the original's
/// files, so the installer must not act on that record.
struct CopiedInstallTests {
    typealias Rig = HeadlessEndToEndTests.Rig
    let title = "Sample Racer (PS2)"

    func copyHome(_ r: Rig) -> URL { URL(fileURLWithPath: r.d.sub("copy")) }
    func record(_ home: String) -> URL { URL(fileURLWithPath: home + "/Library/Application Support/\(title)/install.json") }

    /// Every path under `dirs` with its bytes (empty for a folder).
    func files(_ dirs: [String]) -> [String: Data] {
        var all: [String: Data] = [:]
        for dir in dirs {
            for p in (try? FileManager.default.subpathsOfDirectory(atPath: dir)) ?? [] {
                all[dir + "/" + p] = FileManager.default.contents(atPath: dir + "/" + p) ?? Data()
            }
        }
        return all
    }

    /// An install with saves and settings in `home`, then a copy of the whole HOME. `old` drops the recorded player
    /// folder first, as every release so far wrote no such field.
    func installAndCopy(_ r: Rig, old: Bool) throws {
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        _ = r.d.write("home/Library/Application Support/\(title)/saves/s.sav")
        _ = r.d.write("home/Library/Application Support/\(title)/player/settings.ini")
        if old {
            var json = try #require(try JSONSerialization.jsonObject(with: Data(contentsOf: record(r.home.path))) as? [String: Any])
            json["player_folder"] = nil
            try JSONSerialization.data(withJSONObject: json).write(to: record(r.home.path))
        }
        try FileManager.default.copyItem(at: r.home, to: copyHome(r))
    }

    func run(_ r: Rig, home: URL, _ extra: [String: String]) throws -> (code: Int32, lines: [String]) {
        var lines: [String] = []
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: Fixtures.dir, env: r.env(extra), home: home) { lines.append($0) }
        return (code, lines)
    }

    func expectRefused(old: Bool) throws {
        let r = Rig()
        try installAndCopy(r, old: old)
        let original = [r.home.path, r.apps]
        let before = files(original), copyBefore = files([copyHome(r).path])
        for extra in [["SR_ACTION": "remove"], ["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"],
                      ["SR_ACTION": "rebuild"], ["SR_IMPORT_ISO": r.disc()]] {
            let (code, lines) = try run(r, home: copyHome(r), extra)
            #expect(code == 3, "\(extra) \(lines)")
            #expect(lines.contains { $0.hasPrefix("error: ") && $0.contains(r.player) && $0.contains("Nothing was changed") }, "\(lines)")
            #expect(files(original) == before, "\(extra)")
            #expect(files([copyHome(r).path]) == copyBefore, "\(extra)")
        }
        // the session itself refuses too, whatever the caller does
        let config = try Fixtures.config()
        let session = InstallerSession(config: config, resources: Fixtures.dir, home: copyHome(r))
        let m = try Manifest.read(from: record(copyHome(r).path))
        #expect(throws: (any Error).self) { try session.remove(m, deleteSaves: true) }
        for mode in [InstallerModel.Mode.install, .rebuild] {
            let outcome = session.install(InstallRequest(mode: mode, source: r.disc(), probe: nil, targets: m.targets)) { _ in }
            guard case .failed(let why) = outcome else { Issue.record("\(mode) ran: \(outcome)"); continue }
            #expect(why.contains(r.player), "\(why)")
        }
        #expect(files(original) == before)
        #expect(files([copyHome(r).path]) == copyBefore)
        // the original stays manageable
        let (code, lines) = try run(r, home: r.home, ["SR_ACTION": "rebuild"])
        #expect(code == 0, "\(lines)")
    }

    @Test func testCopiedInstallIsRefused() throws { try expectRefused(old: false) }

    @Test func testOldRecordInCopiedInstallIsRefused() throws { try expectRefused(old: true) }

    @Test(arguments: [false, true]) func testMovedHomeStillWorks(old: Bool) throws {
        let r = Rig()
        try installAndCopy(r, old: old)
        try FileManager.default.removeItem(at: r.home)       // only the moved home is left
        let (code, lines) = try run(r, home: copyHome(r), ["SR_ACTION": "rebuild"])
        #expect(code == 0, "\(lines)")
        let (code2, lines2) = try run(r, home: copyHome(r), ["SR_ACTION": "remove"])
        #expect(code2 == 0, "\(lines2)")
        #expect(!FileManager.default.fileExists(atPath: record(copyHome(r).path).path))
    }

    @Test(arguments: [false, true]) func testCopyDoesNotDeleteSavesOfARemovedOriginal(old: Bool) throws {
        let r = Rig()
        try installAndCopy(r, old: old)
        #expect(try run(r, home: r.home, ["SR_ACTION": "remove"]).code == 0)     // the saves stay
        #expect(!FileManager.default.fileExists(atPath: record(r.home.path).path))
        let original = files([r.home.path])
        #expect(original.keys.contains(r.player + "/saves/s.sav"))
        let (code, lines) = try run(r, home: copyHome(r), ["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"])
        #expect(code == 3, "\(lines)")
        #expect(lines.contains { $0.contains(r.player) && $0.contains("Nothing was changed") }, "\(lines)")
        #expect(files([r.home.path]) == original)
        // what the message says to do: without its record the copy is set up on its own, the original stays
        try FileManager.default.removeItem(at: record(copyHome(r).path))
        let (code2, lines2) = try run(r, home: copyHome(r), ["SR_IMPORT_ISO": r.disc(), "SR_INSTALL_DIR": r.d.sub("CopyApps")])
        #expect(code2 == 0, "\(lines2)")
        #expect(files([r.home.path]) == original)
    }

    /// A player may choose a folder named after the game on another disk: that is not a copy's sign.
    @Test func anOldRecordWithAFolderNamedAfterTheGameIsNoCopy() throws {
        let r = Rig()
        let data = r.d.sub("disk/\(title)/game")
        #expect(try r.run(["SR_IMPORT_ISO": r.disc(), "SR_DATA_DIR": data]).code == 0)
        var json = try #require(try JSONSerialization.jsonObject(with: Data(contentsOf: record(r.home.path))) as? [String: Any])
        json["player_folder"] = nil
        try JSONSerialization.data(withJSONObject: json).write(to: record(r.home.path))
        let (code, lines) = try run(r, home: r.home, ["SR_ACTION": "remove"])
        #expect(code == 0, "\(lines)")
    }

    /// A record without the field whose only clue is the data folder: an override must not hide it.
    @Test func anOverrideDoesNotHideWhoseRecordItIs() throws {
        let r = Rig()
        try installAndCopy(r, old: true)
        var m = try Manifest.read(from: record(copyHome(r).path))
        m.targets.saves = r.d.sub("Elsewhere/saves"); m.targets.logs = r.d.sub("Elsewhere/logs")
        try m.write(to: record(copyHome(r).path))
        let before = files([r.home.path, r.apps, copyHome(r).path])
        for action in ["remove", "rebuild"] {
            let (code, lines) = try run(r, home: copyHome(r), ["SR_ACTION": action, "SR_DATA_DIR": r.d.sub("mine/game")])
            #expect(code == 3, "\(action) \(lines)")
            #expect(files([r.home.path, r.apps, copyHome(r).path]) == before, "\(action)")
        }
        // remove() is handed targets that are overridden already: it looks at the record on disk
        let session = InstallerSession(config: try Fixtures.config(), resources: Fixtures.dir, home: copyHome(r))
        let overridden = TargetOverrides(dataDir: r.d.sub("mine/game")).apply(to: m.targets)
        m.targets = overridden
        #expect(throws: AnotherInstall.self) { try session.remove(m, deleteSaves: true) }
        #expect(files([r.home.path, r.apps, copyHome(r).path]) == before)
    }

    /// The copy holds the file an old installer is known by, so without install.json it would pass for that
    /// installer's game, whose Rebuild and Remove use the default places: the message names that file too.
    @Test func followingTheMessageLeavesTheOriginalAlone() throws {
        let r = Rig()
        try installAndCopy(r, old: false)
        // the game folder of a real upgraded install holds that file, so its copy does too
        _ = r.d.write("copy/Library/Application Support/\(title)/game/legacy.bin", "old")
        let original = files([r.home.path, r.apps])
        let (code, lines) = try run(r, home: copyHome(r), ["SR_ACTION": "remove"])
        #expect(code == 3, "\(lines)")
        let mine = copyHome(r).path + "/Library/Application Support/\(title)"
        let named = [mine + "/install.json", mine + "/game/legacy.bin"]
        let message = lines.first { $0.hasPrefix("error: ") } ?? ""
        #expect(named.allSatisfy { message.contains($0) } && message.contains("app, game data and saves"), "\(message)")
        for file in named { try FileManager.default.removeItem(atPath: file) }
        let (code2, lines2) = try run(r, home: copyHome(r), ["SR_IMPORT_ISO": r.disc(), "SR_INSTALL_DIR": r.d.sub("CopyApps")])
        #expect(code2 == 0, "\(lines2)")
        #expect(files([r.home.path, r.apps]) == original)
    }

    @Test func theSameFolderUnderAnotherSpellingIsNotACopy() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        try FileManager.default.createSymbolicLink(atPath: r.d.sub("link"), withDestinationPath: r.home.path)
        let (code, lines) = try run(r, home: URL(fileURLWithPath: r.d.sub("link")), ["SR_ACTION": "rebuild"])
        #expect(code == 0, "\(lines)")
        #expect(try run(r, home: r.home, ["SR_ACTION": "remove"]).code == 0)
    }

    @Test func theRecordNamesItsPlayerFolder() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let json = try #require(try JSONSerialization.jsonObject(with: Data(contentsOf: record(r.home.path))) as? [String: Any])
        #expect(json["player_folder"] as? String == r.player)
        #expect(json["schema"] as? Int == 1)      // an added optional key: older installers still read the record
    }
}
