// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct ManifestTests {
    func sample() -> Manifest {
        Manifest(title: "G", portVersion: "0.4.0", installerVersion: "0.4.0", installedAt: "2026-12-14T10:00:00Z",
                 source: .init(path: "/d/x.iso", hash: "abc", region: "USA"),
                 targets: ResolvedTargets(app: "/a/G.app", data: "/p/game", saves: "/p/saves", logs: "/p/logs"),
                 created: ["/p/game", "/a/G.app"])
    }

    @Test func roundTrip() throws {
        let d = TempDir()
        let f = URL(fileURLWithPath: d.sub("p/install.json"))
        try sample().write(to: f)
        #expect(try Manifest.read(from: f) == sample())
    }

    @Test func writeLeavesNoTemporaryFile() throws {
        let d = TempDir()
        let f = URL(fileURLWithPath: d.sub("install.json"))
        try sample().write(to: f)
        try sample().write(to: f)
        #expect(try FileManager.default.contentsOfDirectory(atPath: d.path) == ["install.json"])
    }

    @Test func newerSchemaIsRefused() throws {
        let d = TempDir()
        let p = d.write("install.json", #"{"schema": 99, "something": "new"}"#)
        #expect(throws: ManifestError.newerSchema(99)) { try Manifest.read(from: URL(fileURLWithPath: p)) }
    }

    @Test func brokenFileIsUnreadable() throws {
        let d = TempDir()
        let p = d.write("install.json", "{ nope")
        #expect(throws: ManifestError.unreadable) { try Manifest.read(from: URL(fileURLWithPath: p)) }
    }

    @Test func createdKeepsOrderWithoutDuplicates() {
        var m = sample()
        m.addCreated("/a/new"); m.addCreated("/p/game"); m.addCreated("/a/new")
        #expect(m.created == ["/p/game", "/a/G.app", "/a/new"])
    }

    @Test func pathsIniHasTheSixKeys() {
        let ini = sample().pathsIni()
        #expect(ini == """
        game=/p/game
        saves=/p/saves
        logs=/p/logs
        port_version=0.4.0
        installer_version=0.4.0
        installed=2026-12-14T10:00:00Z

        """)
    }
}
