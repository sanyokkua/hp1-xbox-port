// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

/// Remove on an install made by this app (not a legacy one): what the game wrote after the install
/// (saves, player/settings.ini, cache/) is not in the manifest, so Remove must know these places itself.
struct RemoveTests {
    typealias Rig = HeadlessEndToEndTests.Rig
    let folder = "home/Library/Application Support/Sample Racer (PS2)"

    /// What the game writes while it runs.
    func play(_ r: Rig) -> (save: String, settings: String, cache: String) {
        (r.d.write(folder + "/saves/s.sav"), r.d.write(folder + "/player/settings.ini"),
         r.d.write(folder + "/cache/shaders.bin"))
    }

    @Test func removeKeepsSavesAndSettingsButNotTheCache() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let f = play(r)
        let (code, lines) = try r.run(["SR_ACTION": "remove"])
        #expect(code == 0, "\(lines)")
        #expect(r.d.exists(f.save) && r.d.exists(f.settings))
        #expect(!r.d.exists(f.cache))
        #expect(!r.d.exists(r.player + "/install.json"))
    }

    @Test func removeWithTheTickDeletesSavesSettingsAndCache() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let f = play(r)
        let (code, lines) = try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"])
        #expect(code == 0, "\(lines)")
        #expect(!r.d.exists(f.save) && !r.d.exists(f.settings) && !r.d.exists(f.cache))
        #expect(!r.d.exists(r.player + "/saves") && !r.d.exists(r.player + "/player"))
    }

    /// The pending migration mark (install_steps.sh migrate.pending) belongs to the saves and settings it would move:
    /// it stays without the tick and goes with it.
    @Test func thePendingMigrationMarkGoesOnlyWithTheTick() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        _ = play(r)
        let mark = r.d.write(folder + "/migrate.pending")
        #expect(try r.run(["SR_ACTION": "remove"]).code == 0)
        #expect(r.d.exists(mark))
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"]).code == 0)
        #expect(!r.d.exists(mark) && !r.d.exists(r.player))
    }

    @Test func removeWithTheTickLeavesNoEmptyPlayerFolder() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        _ = play(r)
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"]).code == 0)
        #expect(!r.d.exists(r.player))
    }

    @Test func removeNeverTouchesOtherFilesInThePlayerFolder() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        _ = play(r)
        let mine = r.d.write(folder + "/notes.txt")
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"]).code == 0)
        #expect(r.d.exists(mine))
    }

    // MARK: the game is running

    /// A program run from inside the installed app, as the game is. `path` is relative to the app.
    func start(_ r: Rig, app: String, _ path: String = "Contents/MacOS/game") throws -> Process {
        let exe = app + "/" + path
        let source = r.d.write("game.c", "#include <unistd.h>\nint main(void) { sleep(60); return 0; }\n")
        try FileManager.default.createDirectory(atPath: (exe as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        let cc = try Process.run(URL(fileURLWithPath: "/usr/bin/clang"), arguments: ["-o", exe, source])
        cc.waitUntilExit()
        #expect(cc.terminationStatus == 0)
        return try Process.run(URL(fileURLWithPath: exe), arguments: [])
    }

    /// Every path with its bytes (empty for a folder).
    func files(_ r: Rig) -> [String: Data] {
        let all = (try? FileManager.default.subpathsOfDirectory(atPath: r.d.path)) ?? []
        return Dictionary(uniqueKeysWithValues: all.map { ($0, FileManager.default.contents(atPath: r.d.path + "/" + $0) ?? Data()) })
    }

    func installedApp(_ r: Rig) throws -> String {
        try JSONDecoder().decode(Manifest.self, from: Data(contentsOf: URL(fileURLWithPath: r.player + "/install.json"))).targets.app
    }

    @Test(arguments: ["0", "1"]) func removeChangesNothingWhileTheGameRuns(tick: String) throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        _ = play(r)
        let game = try start(r, app: installedApp(r))
        defer { game.terminate() }
        let before = files(r)
        let (code, lines) = try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": tick])
        #expect(code == 3, "\(lines)")
        #expect(lines.contains("failed: Quit Sample Racer (PS2) first (it is running), then press Remove again."), "\(lines)")
        #expect(files(r) == before)
        #expect(!lines.contains("state: removed"))

        game.terminate(); game.waitUntilExit()
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": tick]).code == 0)
        #expect(!r.d.exists(r.player + "/install.json"))
    }

    /// The recorded path may be spelled another way than the system reports the program's.
    @Test func aRunningGameIsSeenThroughAnotherSpellingOfItsPath() throws {
        let r = Rig()
        let app = r.d.sub("Apps/Game.app")
        let game = try start(r, app: app)
        defer { game.terminate() }
        try FileManager.default.createSymbolicLink(atPath: r.d.sub("link"), withDestinationPath: r.d.sub("Apps"))
        #expect(RunningPrograms.any(inApp: app))
        #expect(RunningPrograms.any(inApp: r.d.sub("link/Game.app")))
        #expect(RunningPrograms.any(inApp: "/System/Volumes/Data/private" + app))
        #expect(!RunningPrograms.any(inApp: r.d.sub("Apps/None.app")))
        game.terminate(); game.waitUntilExit()
        #expect(!RunningPrograms.any(inApp: app))
    }

    /// Only a program inside this app counts: not one of an app whose name starts the same.
    @Test func removeIsNotStoppedByAnotherApp() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let game = try start(r, app: installedApp(r) + " 2.app")
        defer { game.terminate() }
        #expect(try r.run(["SR_ACTION": "remove"]).code == 0)
    }
}
