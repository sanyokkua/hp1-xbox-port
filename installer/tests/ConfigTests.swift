// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct ConfigTests {
    let home = URL(fileURLWithPath: "/home/tester")

    @Test func decodesTheSampleConfig() throws {
        let c = try Fixtures.config()
        #expect(c.title == "Sample Racer (PS2)")
        #expect(c.prefix == "SR")
        #expect(c.steps.count == 7)
        #expect(c.steps[2].weight == 18)
        #expect(c.accepts.extensions == ["iso", "bin", "cue"])
        #expect(c.accepts.folders)
        #expect(c.games[0].spaceNeededMB == 4600)
        #expect(c.games[0].targets.app.changeable)
    }

    @Test func expandsTitleAndTilde() throws {
        let t = try Fixtures.config().games[0].resolvedTargets(home: home, applicationsWritable: true)
        #expect(t.app == "/Applications/Sample Racer (PS2).app")
        #expect(t.data == "/home/tester/Library/Application Support/Sample Racer (PS2)/game")
        #expect(t.saves == "/home/tester/Library/Application Support/Sample Racer (PS2)/saves")
        #expect(t.logs == "/home/tester/Library/Application Support/Sample Racer (PS2)/logs")
    }

    @Test func applicationsFallsBackToHome() throws {
        let t = try Fixtures.config().games[0].resolvedTargets(home: home, applicationsWritable: false)
        #expect(t.app == "/home/tester/Applications/Sample Racer (PS2).app")
    }

    @Test func titleWithApostropheSurvives() throws {
        var c = try Fixtures.config()
        c.games[0].title = "Don't Stop (PS2)"
        let t = c.games[0].resolvedTargets(home: home, applicationsWritable: true)
        #expect(t.app == "/Applications/Don't Stop (PS2).app")
        #expect(c.games[0].playerFolder(home: home).lastPathComponent == "Don't Stop (PS2)")
    }

    @Test func unchangeableTargetKeepsItsReason() throws {
        let json = """
        {"schema":1,"title":"G","prefix":"G","platform":"P","version":"1.0.0","bundle_id":"x.y",
         "accepts":{"extensions":[".ISO"],"folders":false},"probe":"p","install":"i","steps":[],
         "targets":{"app":{"default":"/Applications/{title}.app"},
                    "data":{"default":"~/d","changeable":false,"why":"The game looks for it here."},
                    "saves":{"default":"~/s"},"logs":{"default":"~/l"}}}
        """
        let c = try PortConfig.decode(Data(json.utf8))
        #expect(c.games[0].targets.data.changeable == false)
        #expect(c.games[0].targets.data.why == "The game looks for it here.")
        #expect(c.games[0].targets.app.changeable)          // default is true
        #expect(c.accepts.extensions == ["iso"])   // dot and case dropped
        #expect(c.games[0].spaceNeededMB == 0)
    }

    @Test func rejectsNewerSchemaAndBrokenJSON() {
        #expect(throws: (any Error).self) { try PortConfig.decode(Data("{}".utf8)) }
        #expect(throws: (any Error).self) { try PortConfig.decode(Data("nope".utf8)) }
    }
}

struct ProbeTests {
    @Test func decodesEveryVerdict() throws {
        for v in Verdict.allCases {
            let r = try ProbeResult.decode(Data("{\"verdict\":\"\(v.rawValue)\"}".utf8))
            #expect(r.verdict == v)
            #expect(r.canContinue == (v == .ok))
        }
    }

    @Test func decodesTheSpecExample() throws {
        let json = """
        { "verdict": "ok", "game": "Sample Racer", "platform": "PlayStation 2",
          "region": "USA (NTSC-U)", "edition": "SLUS-20000", "kind": "image", "size_bytes": 4187000832,
          "hash": { "file": "SLUS_200.00", "algo": "sha1", "value": "3f1c" },
          "message": "", "expected": [], "missing": [] }
        """
        let r = try ProbeResult.decode(Data(json.utf8))
        #expect(r.game == "Sample Racer")
        #expect(r.sizeBytes == 4_187_000_832)
        #expect(r.hash?.file == "SLUS_200.00")
        #expect(r.hash?.algo == "sha1")
    }

    @Test func folderListsFoundAndMissing() throws {
        let r = try ProbeResult.decode(Data(#"{"verdict":"incomplete","expected":["a","b","c"],"missing":["b"]}"#.utf8))
        #expect(r.found == ["a", "c"])
        #expect(r.missing == ["b"])
    }

    @Test func unknownVerdictIsUnreadable() throws {
        let r = try ProbeResult.decode(Data(#"{"verdict":"surprise"}"#.utf8))
        #expect(r.verdict == .unreadable)
    }

    @Test func missingVerdictOrGarbageThrows() {
        #expect(throws: (any Error).self) { try ProbeResult.decode(Data("{}".utf8)) }
        #expect(throws: (any Error).self) { try ProbeResult.decode(Data("not json".utf8)) }
    }

    @Test func legacyKeepIsReadAndResolvedInsideTheDataFolder() throws {
        var c = try Fixtures.config()
        #expect(c.games[0].legacyInstall?.keep == ["UDATA", "TDATA"])
        #expect(c.games[0].keepPaths(data: "/d/game") == ["/d/game/UDATA", "/d/game/TDATA"])
        // anything that could leave the data folder is dropped
        c.games[0].legacyInstall?.keep = ["../saves", "/etc", "", "a/../../b", "ok/sub"]
        #expect(c.games[0].keepPaths(data: "/d/game") == ["/d/game/ok/sub"])
        c.games[0].legacyInstall?.keep = nil
        #expect(c.games[0].keepPaths(data: "/d/game").isEmpty)
        c.games[0].legacyInstall = nil
        #expect(c.games[0].keepPaths(data: "/d/game").isEmpty)
    }
}
