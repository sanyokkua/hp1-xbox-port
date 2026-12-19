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
}
