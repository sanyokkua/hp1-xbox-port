// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
import CryptoKit
@testable import InstallerCore

struct LegacyTests {
    struct Rig {
        let d = TempDir()
        var home: URL { URL(fileURLWithPath: d.sub("home")) }
        var apps: String { d.sub("Apps") }
        var player: String { d.sub("home/Library/Application Support/Sample Racer (PS2)") }
        func session(_ c: PortConfig? = nil) throws -> InstallerSession {
            InstallerSession(config: try c ?? Fixtures.config(), resources: Fixtures.dir, home: home)
        }
        func oldInstall() { _ = d.write("home/Library/Application Support/Sample Racer (PS2)/game/legacy.bin", "old") }
        func run(_ extra: [String: String]) throws -> (code: Int32, lines: [String]) {
            var lines: [String] = []
            var e = ["SR_NO_UI": "1", "SR_INSTALL_DIR": d.sub("Apps")]
            e.merge(extra) { _, n in n }
            let code = HeadlessRunner.run(config: try Fixtures.config(), resources: Fixtures.dir, env: e, home: home) { lines.append($0) }
            return (code, lines)
        }
    }

    @Test func configReadsTheMarker() throws {
        let c = try Fixtures.config()
        #expect(c.games[0].legacyInstall?.marker == "~/Library/Application Support/{title}/game/legacy.bin")
        #expect(c.games[0].legacyInstall?.sha1 == nil)
    }

    @Test func markerPresentMeansAlreadyInstalled() throws {
        let r = Rig(); r.oldInstall()
        guard case .legacy(let m) = try r.session().existingInstall() else { Issue.record("not legacy"); return }
        #expect(m.portVersion == "earlier installer")
        #expect(m.created == [m.targets.app, m.targets.data])
        var model = InstallerModel(config: try Fixtures.config(), targets: m.targets)
        model.start(existing: .legacy(m))
        #expect(model.screen == .alreadyInstalled && model.isLegacy && model.installerIsNewer)
        #expect(model.rebuildLabel == "Rebuild with 0.4.0 (recommended)")
    }

    @Test func noMarkerMeansNormalChoose() throws {
        #expect(try Rig().session().existingInstall() == .none)
    }

    @Test func shaMismatchMeansNormalChoose() throws {
        let r = Rig(); r.oldInstall()
        var c = try Fixtures.config()
        c.games[0].legacyInstall?.sha1 = String(repeating: "0", count: 40)
        #expect(try r.session(c).existingInstall() == .none)
        c.games[0].legacyInstall?.sha1 = Insecure.SHA1.hash(data: Data("old".utf8)).map { String(format: "%02x", $0) }.joined()
        if case .legacy = try r.session(c).existingInstall() {} else { Issue.record("sha should match") }
    }

    @Test func manifestWinsOverMarker() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.d.write("d.iso", "GOOD")]).code == 0)
        r.oldInstall()
        if case .manifest = try r.session().existingInstall() {} else { Issue.record("expected manifest") }
    }

    @Test func rebuildWritesANormalManifest() throws {
        let r = Rig(); r.oldInstall()
        let (code, lines) = try r.run(["SR_ACTION": "rebuild"])
        #expect(code == 0, "\(lines)")
        let m = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        #expect(m.portVersion == "0.4.0")
        #expect(m.created.contains(m.targets.app) && m.created.contains(m.targets.work + "/game.o"))
        #expect(FileManager.default.fileExists(atPath: r.player + "/paths.ini"))
    }

    /// Folders the installer or the game's migration deletes by name: saves kept there by Remove would be lost.
    @Test func savesInsideTheInstallersOwnFoldersAreRefused() throws {
        let r = Rig(); let s = try r.session()
        let t = s.defaultTargets()
        #expect(s.savesInOwnFolder(t) == nil)
        for name in ["build", "cache", "player", "Cache"] {
            var bad = t; bad.saves = r.player + "/" + name + "/saves"
            #expect(s.savesInOwnFolder(bad)?.contains(name.lowercased()) == true, "\(name)")
            let out = s.install(InstallRequest(mode: .install, source: r.d.write("d.iso", "GOOD"), probe: nil, targets: bad)) { _ in }
            guard case .failed = out else { Issue.record("installed into \(name)"); return }
        }
        var near = t; near.saves = r.player + "/cache2/saves"
        #expect(s.savesInOwnFolder(near) == nil)
        var data = t; data.data = r.player + "/build/game"          // nothing of it is kept, so nothing can be lost
        #expect(s.savesInOwnFolder(data) == nil)
    }

    /// An install made before that check may have its saves there: Remove without the tick keeps them.
    @Test func removeKeepsSavesInsideTheCacheFolder() throws {
        for (app, saves) in [("/Apps/SR.app", "cache"), ("/build/SR.app", "cache"), ("/Apps/SR.app", "Cache")] {
            let r = Rig(); let s = try r.session()
            var t = s.defaultTargets(); t.app = r.player + app; t.saves = r.player + "/\(saves)/saves"
            let save = r.d.write("home/Library/Application Support/Sample Racer (PS2)/\(saves)/saves/s.sav", "s")
            let m = Manifest(title: "Sample Racer (PS2)", portVersion: "0.4.0", installerVersion: "0.4.0", installedAt: "",
                             source: .init(path: "", hash: "", region: ""), targets: t, created: [])
            _ = try s.remove(m, deleteSaves: false)
            #expect(FileManager.default.fileExists(atPath: save), "\(app) \(saves)")
            _ = try s.remove(m, deleteSaves: true)
            #expect(!FileManager.default.fileExists(atPath: save))
        }
    }

    /// The game folder in cache/ with an old save that a migration left in it.
    @Test func removeKeepsOldSavesOfAGameFolderInsideTheCacheFolder() throws {
        let r = Rig(); let s = try r.session()
        var t = s.defaultTargets(); t.data = r.player + "/cache/game"
        let base = "home/Library/Application Support/Sample Racer (PS2)/cache/game/"
        let keep = try #require(s.game.keepPaths(data: "/x").first).replacingOccurrences(of: "/x/", with: "")
        let save = r.d.write(base + keep + "/s.sav", "s")
        let m = Manifest(title: "Sample Racer (PS2)", portVersion: "0.4.0", installerVersion: "0.4.0", installedAt: "",
                         source: .init(path: "", hash: "", region: ""), targets: t, created: [t.data])
        _ = try s.remove(m, deleteSaves: false)
        #expect(FileManager.default.fileExists(atPath: save))
    }

    @Test func failedRebuildLeavesNoManifestAndKeepsOldFiles() throws {
        let r = Rig(); r.oldInstall()
        var lines: [String] = []
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: Fixtures.dir,
                                      env: ["SR_NO_UI": "1", "SR_ACTION": "rebuild", "SR_INSTALL_DIR": r.d.sub("Apps")],
                                      home: r.home, extraEnvironment: ["FAKE_FAIL_AT": "app"]) { lines.append($0) }
        #expect(code == 3)
        #expect(!r.d.exists(r.player + "/install.json"))
        #expect(r.d.exists(r.player + "/game/legacy.bin"))
    }

    @Test func legacyRemoveKeepsSavesUnlessAsked() throws {
        let r = Rig(); r.oldInstall()
        let save = r.d.write("home/Library/Application Support/Sample Racer (PS2)/saves/s.sav")
        let other = r.d.write("home/Library/Application Support/Sample Racer (PS2)/logs/x.log")
        #expect(try r.run(["SR_ACTION": "remove"]).code == 0)
        #expect(!r.d.exists(r.player + "/game"))
        #expect(r.d.exists(save) && r.d.exists(other))
        r.oldInstall()
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"]).code == 0)
        #expect(!r.d.exists(save))
        #expect(r.d.exists(other))      // logs are not in the old installer's record: never touched
    }

    @Test func legacyRemoveKeepsTheGamesOwnSavesInsideTheDataFolder() throws {
        let r = Rig(); r.oldInstall()
        let udata = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/UDATA/x.sav")
        let tdata = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/TDATA/y.sav")
        let other = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/media/a.bin")
        #expect(try r.run(["SR_ACTION": "remove"]).code == 0)
        #expect(r.d.exists(udata) && r.d.exists(tdata))     // the data folder stays, because something kept is inside
        #expect(!r.d.exists(other))
        #expect(!r.d.exists(r.player + "/game/legacy.bin"))
        #expect(!r.d.exists(r.apps + "/Sample Racer (PS2).app"))
        // with the tick they go too
        r.oldInstall()
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"]).code == 0)
        #expect(!r.d.exists(udata) && !r.d.exists(tdata))
        #expect(!r.d.exists(r.player + "/game"))
    }

    /// The upgrade path of a port whose old installer kept saves both in saves/ and in the data folder (HP1 0.1.x):
    /// a Rebuild, then a Remove without the tick, never touch either, nor the settings in player/.
    @Test func legacyRebuildThenRemoveKeepsSavesAndSettings() throws {
        let r = Rig(); r.oldInstall()
        let save = r.d.write("home/Library/Application Support/Sample Racer (PS2)/saves/xboxrecomp/UserData/s.sav", "s")
        let udata = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/UDATA/t/save.bin", "u")
        let settings = r.d.write("home/Library/Application Support/Sample Racer (PS2)/player/settings.ini", "k=v")
        let (code, lines) = try r.run(["SR_ACTION": "rebuild"])
        #expect(code == 0, "\(lines)")
        #expect(r.d.exists(save) && r.d.exists(udata) && r.d.exists(settings))
        #expect(try r.run(["SR_ACTION": "remove"]).code == 0)
        #expect(r.d.exists(save) && r.d.exists(udata) && r.d.exists(settings))
        #expect(!r.d.exists(r.player + "/game/legacy.bin") && !r.d.exists(r.player + "/install.json"))
        #expect(!r.d.exists(r.apps + "/Sample Racer (PS2).app"))
    }
}
