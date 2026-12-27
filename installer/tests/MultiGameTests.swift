// SPDX-License-Identifier: MIT
// Copyright (c) 2026 sanyokkua and contributors

import Foundation
import Testing
@testable import InstallerCore

/// installer.json schema 2: one installer, several games, each with its own app and player folder.
/// Schema 1 (one game, NFSU's installer.json) keeps working unchanged.
struct MultiGameConfigTests {
    let home = URL(fileURLWithPath: "/home/tester")

    func load(_ name: String) throws -> PortConfig {
        try PortConfig.decode(Data(contentsOf: Fixtures.dir.appendingPathComponent(name)))
    }

    @Test func schema1IsOneGameMadeFromTheTopLevel() throws {
        let c = try load("nfsu_schema1.json")
        #expect(c.title == "NFS Underground" && c.prefix == "NFSU1" && c.version == "0.2.0")
        #expect(!c.isMultiGame)
        let g = try #require(c.games.first)
        #expect(c.games.count == 1)
        #expect((g.id, g.title, g.spaceNeededMB) == ("", "NFS Underground", 2500))
        #expect(g.legacyInstall?.keep == ["UDATA", "TDATA"])
        let t = g.resolvedTargets(home: home, applicationsWritable: true)
        #expect(t.app == "/Applications/NFS Underground.app")
        #expect(t.data == "/home/tester/Library/Application Support/NFS Underground/game")
        // its probe prints no game_id: the one game answers to none
        #expect(c.game(for: ProbeResult(verdict: .ok)) == g)
        #expect(c.game("other") == nil)
    }

    @Test func twoGamesEachWithTheirOwnFolders() throws {
        let c = try load("two_games.json")
        #expect(c.isMultiGame)
        #expect(c.title == "Twin Racers" && c.prefix == "TR")
        #expect(c.games.map(\.id) == ["one", "two", "wip"])
        let one = try #require(c.game("one")), two = try #require(c.game("two"))
        #expect((one.prefix, one.bundleId, one.spaceNeededMB) == ("R1", "io.github.example.twinracers.one", 3500))
        // no targets: the kit's defaults with the game's own title
        let t1 = one.resolvedTargets(home: home, applicationsWritable: true)
        let t2 = two.resolvedTargets(home: home, applicationsWritable: true)
        #expect(t1 == ResolvedTargets(app: "/Applications/Racer One.app",
                                      data: "/home/tester/Library/Application Support/Racer One/game",
                                      saves: "/home/tester/Library/Application Support/Racer One/saves",
                                      logs: "/home/tester/Library/Application Support/Racer One/logs"))
        #expect(t2.app == "/Applications/Racer Two.app")
        #expect(two.targets.data.changeable == false && two.targets.data.why == "Fixed.")
        #expect(one.playerFolder(home: home).lastPathComponent == "Racer One")
        #expect(one.legacyInstall?.marker == "~/Library/Application Support/{title}/game/legacy.bin")
        #expect(two.legacyInstall == nil)
        #expect(c.game(nil) == nil && c.game("") == nil)    // several games: an id is needed
    }

    /// The port's own installer.json: schema 2, and each game agrees with its games/<id>/game.json.
    @Test func thePortsConfigMatchesTheGameFiles() throws {
        let installer = Fixtures.dir.deletingLastPathComponent().deletingLastPathComponent()
        let c = try PortConfig.load(from: installer.appendingPathComponent("installer.json"))
        #expect(c.schema == 2 && !c.prefix.isEmpty)
        let version = try String(contentsOf: installer.deletingLastPathComponent().appendingPathComponent("VERSION"), encoding: .utf8)
        #expect(c.version == version.trimmingCharacters(in: .whitespacesAndNewlines))
        // 0.1.x kept the game's own saves in game/UDATA and game/TDATA: Remove and rollback must never delete them
        // (a port whose first release has this installer names no legacy install)
        if let legacy = c.games.first?.legacyInstall {
            if legacy.marker.contains("/game/data/SLUS_") {     // a PS2 port: its saves were never inside game/
                #expect(legacy.marker.hasPrefix("~/Library/Application Support/{title}/game/data/SLUS_"))
                #expect(legacy.keep == nil)
            } else {
                #expect(legacy.marker == "~/Library/Application Support/{title}/game/default.xbe")
                #expect(legacy.keep == ["UDATA", "TDATA"])
            }
        }
        let gamesDir = installer.deletingLastPathComponent().appendingPathComponent("games")
        struct GameFile: Decodable {
            var id: String, title: String, prefix: String, bundle_id: String, space_needed_mb: Int
        }
        let files = try FileManager.default.contentsOfDirectory(atPath: gamesDir.path).sorted().compactMap { name -> GameFile? in
            let url = gamesDir.appendingPathComponent(name).appendingPathComponent("game.json")
            guard let data = FileManager.default.contents(atPath: url.path) else { return nil }
            return try JSONDecoder().decode(GameFile.self, from: data)
        }
        #expect(c.games.map(\.id) == files.map(\.id))
        // a port of one game: the installer's own prefix is that game's
        if files.count == 1 { #expect(c.prefix == files[0].prefix) }
        for (g, f) in zip(c.games, files) {
            #expect((g.title, g.prefix, g.bundleId, g.spaceNeededMB) == (f.title, f.prefix, f.bundle_id, f.space_needed_mb))
        }
    }

    @Test func theProbeAnswerPicksTheGame() throws {
        let c = try load("two_games.json")
        #expect(c.game(for: ProbeResult(verdict: .ok, gameId: "two"))?.title == "Racer Two")
        #expect(c.game(for: ProbeResult(verdict: .ok, gameId: "ghost")) == nil)
        #expect(c.game(for: ProbeResult(verdict: .ok)) == nil)
    }

    @Test func badGameListsAreRefused() throws {
        func config(_ games: String) -> String {
            """
            {"schema":2,"title":"T","prefix":"T","version":"1.0.0","accepts":{"extensions":["iso"]},
             "probe":"p","install":"i","steps":[],"games":\(games)}
            """
        }
        for games in ["[]", #"[{"id":"a","title":"A"},{"id":"a","title":"B"}]"#,
                      #"[{"id":"a","title":"A"},{"id":"b","title":"A"}]"#, #"[{"id":"","title":"A"}]"#,
                      #"[{"id":"a","title":"A/B"}]"#] {
            #expect(throws: (any Error).self, "\(games)") { try PortConfig.decode(Data(config(games).utf8)) }
        }
        #expect(throws: (any Error).self) { try PortConfig.decode(Data(config("[]").replacingOccurrences(of: "\"schema\":2", with: "\"schema\":3").utf8)) }
    }

    @Test func theProbeAnswerCarriesTheGameAndNotReady() throws {
        let r = try ProbeResult.decode(Data(#"{"verdict":"not_ready","game_id":"wip","message":"Later."}"#.utf8))
        #expect(r.verdict == .notReady && r.gameId == "wip" && !r.canContinue)
        #expect(try ProbeResult.decode(Data(#"{"verdict":"ok"}"#.utf8)).gameId == "")
    }

    @Test func aNotReadyGameCannotContinue() throws {
        let c = try load("two_games.json")
        var m = InstallerModel(config: c, game: c.game("wip"), targets: c.games[2].resolvedTargets(home: home, applicationsWritable: true))
        m.start(existing: .none)
        m.chose(source: "/d.iso", probe: ProbeResult(verdict: .notReady, gameId: "wip", message: "Later."))
        let proceeded = m.proceed()
        #expect(!proceeded)
        #expect(m.screen == .found)
    }
}

/// End to end without a window: the probe picks the game, each game installs into its own folders, and
/// Remove and Rebuild act on one game only.
struct MultiGameHeadlessTests {
    struct Rig {
        let d = TempDir()
        var home: URL { URL(fileURLWithPath: d.sub("home")) }
        var apps: String { d.sub("Apps") }
        func player(_ title: String) -> String { d.sub("home/Library/Application Support/" + title) }
        func disc(_ text: String) -> String { d.write("disc-\(text).iso", text) }
        func config() throws -> PortConfig {
            try PortConfig.decode(Data(contentsOf: Fixtures.dir.appendingPathComponent("two_games.json")))
        }
        func run(_ extra: [String: String]) throws -> (code: Int32, lines: [String]) {
            var e = ["TR_NO_UI": "1", "TR_INSTALL_DIR": apps]
            e.merge(extra) { _, n in n }
            var lines: [String] = []
            let code = HeadlessRunner.run(config: try config(), resources: Fixtures.dir, env: e, home: home) { lines.append($0) }
            return (code, lines)
        }
        /// Every file under `path` with its bytes (to prove a game's folders did not change).
        func snapshot(_ path: String) -> [String: Data] {
            var out: [String: Data] = [:]
            let it = FileManager.default.enumerator(atPath: path)
            while let rel = it?.nextObject() as? String {
                if let data = FileManager.default.contents(atPath: path + "/" + rel) { out[rel] = data }
            }
            return out
        }
    }

    @Test func theProbePicksTheGameAndItsFolders() throws {
        let r = Rig()
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("TWO")])
        #expect(code == 0, "\(lines)")
        #expect(r.d.exists(r.apps + "/Racer Two.app/run"))
        #expect(!r.d.exists(r.apps + "/Racer One.app"))
        let m = try Manifest.read(from: URL(fileURLWithPath: r.player("Racer Two") + "/install.json"))
        #expect(m.title == "Racer Two")
        #expect(m.source.hash == "aa02")
        #expect(m.targets.data == r.player("Racer Two") + "/game")
        let ini = try String(contentsOfFile: r.player("Racer Two") + "/paths.ini", encoding: .utf8)
        #expect(ini.contains("game=" + r.player("Racer Two") + "/game"))
        #expect(!r.d.exists(r.player("Racer One")))
        // the install script was told which game
        let logs = try FileManager.default.contentsOfDirectory(atPath: m.targets.logs)
        let log = try String(contentsOfFile: m.targets.logs + "/" + #require(logs.first), encoding: .utf8)
        #expect(log.contains("game=two"))
    }

    @Test func aMatchingGameIdIsFine() throws {
        let r = Rig()
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("ONE"), "TR_GAME": "one"]).code == 0)
        #expect(r.d.exists(r.apps + "/Racer One.app/run"))
    }

    @Test func aGameIdThatDisagreesWithTheProbeIsRefused() throws {
        let r = Rig()
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("ONE"), "TR_GAME": "two"])
        #expect(code == 2)
        #expect(lines.contains { $0.hasPrefix("error: the disc is Racer One (one), but TR_GAME is two") })
        #expect(!r.d.exists(r.apps) && !r.d.exists(r.d.sub("home/Library")))
    }

    @Test func anUnknownGameIdIsRefused() throws {
        let r = Rig()
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("ONE"), "TR_GAME": "three"])
        #expect(code == 2)
        #expect(lines.contains { $0.contains("TR_GAME=three is not a game of this installer. Known: one, two, wip") })
    }

    @Test func aGameTheProbeNamesButTheConfigDoesNotIsRefused() throws {
        let r = Rig()
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("GHOST")])
        #expect(code == 2)
        #expect(lines.contains { $0.contains("does not know: ghost") })
        #expect(!r.d.exists(r.apps))
    }

    @Test func aNotReadyGameIsRefusedWithItsMessage() throws {
        let r = Rig()
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("WIP")])
        #expect(code == 2)
        #expect(lines.contains("probe: not_ready Racer WIP is recognised, but its port is not finished yet."))
        #expect(!r.d.exists(r.apps) && !r.d.exists(r.player("Racer WIP")))
    }

    @Test func aRefusedDiscIsNotReportedAsAlreadyInstalled() throws {
        let r = Rig()
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("ONE")]).code == 0)
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("WIP")])
        #expect(code == 2)
        #expect(lines.contains { $0.hasPrefix("probe: not_ready") })
        #expect(!lines.contains { $0.contains("already installed") })
    }

    @Test func theSameGameTwiceIsAlreadyInstalled() throws {
        let r = Rig()
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("ONE")]).code == 0)
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("TWO")]).code == 0)     // another game: fine
        let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("ONE")])
        #expect(code == 2)
        #expect(lines.contains("error: Racer One is already installed. Use TR_ACTION=rebuild or remove."))
    }

    @Test func removingOneGameLeavesTheOtherByteIdentical() throws {
        let r = Rig()
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("ONE")]).code == 0)
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("TWO")]).code == 0)
        _ = r.d.write("home/Library/Application Support/Racer Two/saves/slot1.sav", "progress")
        let twoPlayer = r.snapshot(r.player("Racer Two")), twoApp = r.snapshot(r.apps + "/Racer Two.app")
        #expect(!twoPlayer.isEmpty && !twoApp.isEmpty)

        let (code, lines) = try r.run(["TR_ACTION": "remove", "TR_GAME": "one", "TR_DELETE_SAVES": "1"])
        #expect(code == 0, "\(lines)")
        #expect(!r.d.exists(r.apps + "/Racer One.app"))
        #expect(!r.d.exists(r.player("Racer One")))
        #expect(r.snapshot(r.player("Racer Two")) == twoPlayer)
        #expect(r.snapshot(r.apps + "/Racer Two.app") == twoApp)
    }

    @Test func rebuildAndRemoveNeedAGameWhenSeveralAreInstalled() throws {
        let r = Rig()
        #expect(try r.run(["TR_ACTION": "rebuild"]).code == 3)          // nothing installed
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("ONE")]).code == 0)
        // one game installed: it is the one
        let (code1, lines1) = try r.run(["TR_ACTION": "rebuild"])
        #expect(code1 == 0, "\(lines1)")
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("TWO")]).code == 0)
        let (code2, lines2) = try r.run(["TR_ACTION": "remove"])
        #expect(code2 == 2)
        #expect(lines2.contains("error: set TR_GAME to one of: one, two, wip"))
        #expect(r.d.exists(r.apps + "/Racer One.app") && r.d.exists(r.apps + "/Racer Two.app"))
        // a game that is not installed
        let (code3, lines3) = try r.run(["TR_ACTION": "remove", "TR_GAME": "wip"])
        #expect(code3 == 3)
        #expect(lines3.contains("error: nothing is installed"))
        let (code4, lines4) = try r.run(["TR_ACTION": "rebuild", "TR_GAME": "two"])
        #expect(code4 == 0, "\(lines4)")
    }

    @Test func targetsInsideAnotherGamesFoldersAreRefused() throws {
        let r = Rig()
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("ONE")]).code == 0)
        let onePlayer = r.snapshot(r.player("Racer One"))
        for data in [r.player("Racer One") + "/game", r.player("Racer One") + "/other", r.player("Racer One") + "/game/sub",
                     r.player("Racer One")] {
            let (code, lines) = try r.run(["TR_IMPORT_ISO": r.disc("TWO"), "TR_DATA_DIR": data])
            #expect(code == 3, "\(data): \(lines)")
            #expect(lines.contains { $0.hasPrefix("failed: ") && $0.contains("Racer One") }, "\(lines)")
            #expect(r.snapshot(r.player("Racer One")) == onePlayer)
        }
        #expect(!r.d.exists(r.player("Racer Two") + "/install.json"))
    }

    @Test func anUnknownActionIsRefusedFirst() throws {
        let r = Rig()
        let (code, lines) = try r.run(["TR_ACTION": "rebiuld"])
        #expect(code == 2)
        #expect(lines.contains("error: unknown action rebiuld"))
    }

    @Test func installsListsEachGame() throws {
        let r = Rig()
        #expect(try r.run(["TR_IMPORT_ISO": r.disc("TWO")]).code == 0)
        let list = InstallerSession.installs(config: try r.config(), resources: Fixtures.dir, home: r.home,
                                             overrides: TargetOverrides(installDir: r.apps))
        #expect(list.map(\.game.id) == ["one", "two", "wip"])
        #expect(list[0].existing == .none && list[2].existing == .none)
        guard case .manifest(let m) = list[1].existing else { Issue.record("not installed"); return }
        #expect(m.title == "Racer Two")
    }

    @Test func aLegacyInstallBelongsToItsOwnGame() throws {
        let r = Rig()
        _ = r.d.write("home/Library/Application Support/Racer One/game/legacy.bin")
        let c = try r.config()
        let one = InstallerSession(config: c, game: c.game("one"), resources: Fixtures.dir, home: r.home)
        let two = InstallerSession(config: c, game: c.game("two"), resources: Fixtures.dir, home: r.home)
        guard case .legacy = one.existingInstall() else { Issue.record("not legacy"); return }
        #expect(two.existingInstall() == .none)
    }
}
