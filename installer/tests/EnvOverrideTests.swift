// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

/// The <PREFIX>_INSTALL_DIR and _DATA_DIR overrides win for every action, on a legacy and on a manifest install.
/// A test run must never reach the real /Applications or the real HOME.
struct EnvOverrideTests {
    typealias Rig = HeadlessEndToEndTests.Rig
    let appName = "Sample Racer (PS2).app"

    func legacyRig() -> Rig {
        let r = Rig()
        _ = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/legacy.bin")
        _ = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/UDATA/keep.sav")
        _ = r.d.write("Apps/" + appName + "/run")
        return r
    }

    @Test func aGameIdIsIgnoredWithOneGame() throws {
        let r = Rig()
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc(), "SR_GAME": "anything"])
        #expect(code == 0, "\(lines)")
    }

    @Test func sessionDefaultTargetsFollowTheOverrides() throws {
        let r = Rig()
        let o = TargetOverrides(installDir: r.apps, dataDir: r.d.sub("elsewhere/game"))
        let s = InstallerSession(config: try Fixtures.config(), resources: Fixtures.dir, home: r.home, overrides: o)
        #expect(s.defaultTargets().app == r.apps + "/" + appName)
        #expect(s.defaultTargets().data == r.d.sub("elsewhere/game"))
    }

    @Test func aLegacyInstallIsFoundAtTheOverriddenTargets() throws {
        let r = legacyRig()
        let o = TargetOverrides(installDir: r.apps, dataDir: nil)
        let s = InstallerSession(config: try Fixtures.config(), resources: Fixtures.dir, home: r.home, overrides: o)
        guard case .legacy(let m) = s.existingInstall() else { Issue.record("not legacy"); return }
        #expect(m.targets.app == r.apps + "/" + appName)
        #expect(m.created.contains(r.apps + "/" + appName))
    }

    @Test func removeOnALegacyInstallUsesTheOverrides() throws {
        let r = legacyRig()
        let (code, lines) = try r.run(["SR_ACTION": "remove"])
        #expect(code == 0, "\(lines)")
        #expect(!r.d.exists(r.apps + "/" + appName))
        #expect(!r.d.exists(r.player + "/game/legacy.bin"))
        #expect(r.d.exists(r.player + "/game/UDATA/keep.sav"))     // the port's own saves stay
    }

    @Test func rebuildOnALegacyInstallUsesTheOverrides() throws {
        let r = legacyRig()
        let (code, lines) = try r.run(["SR_ACTION": "rebuild"])
        #expect(code == 0, "\(lines)")
        #expect(r.d.exists(r.apps + "/" + appName + "/run"))
        let m = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        #expect(m.targets.app == r.apps + "/" + appName)
    }

    @Test func rebuildAndRemoveOnAManifestInstallFollowTheOverrides() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        // a second place for the app: the override wins over what the manifest recorded
        let other = r.d.sub("OtherApps")
        let (code, lines) = try r.run(["SR_ACTION": "rebuild", "SR_INSTALL_DIR": other])
        #expect(code == 0, "\(lines)")
        #expect(r.d.exists(other + "/" + appName + "/run"))
        let m = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        #expect(m.targets.app == other + "/" + appName)
        let (code2, lines2) = try r.run(["SR_ACTION": "remove", "SR_INSTALL_DIR": other])
        #expect(code2 == 0, "\(lines2)")
        #expect(!r.d.exists(other + "/" + appName))
    }

    @Test func aDataDirOverrideWinsOnRebuild() throws {
        let r = legacyRig()
        let data = r.d.sub("elsewhere/game")
        _ = r.d.write("elsewhere/game/legacy.bin")
        let (code, lines) = try r.run(["SR_ACTION": "rebuild", "SR_DATA_DIR": data])
        #expect(code == 0, "\(lines)")
        let m = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        #expect(m.targets.data == data)
    }

    @Test func aThrowawayHomeNeverReachesTheRealApplicationsFolder() throws {
        let r = Rig()
        var lines: [String] = []
        // no INSTALL_DIR: the default app folder is /Applications, which a test HOME must not use
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: Fixtures.dir,
                                      env: ["SR_NO_UI": "1", "SR_IMPORT_ISO": r.disc()], home: r.home,
                                      realHome: "/home/tester") { lines.append($0) }
        #expect(code == 2, "\(lines)")
        #expect(lines.contains { $0.contains("SR_INSTALL_DIR") })
        #expect(r.everything().isEmpty)
        #expect(!FileManager.default.fileExists(atPath: "/Applications/" + appName))
    }

    @Test func theRealHomeMayUseTheDefaultApplicationsFolder() throws {
        let r = Rig()
        var lines: [String] = []
        // the guard is only for a HOME that is not the player's own; "remove" with nothing installed ends at once
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: Fixtures.dir,
                                      env: ["SR_NO_UI": "1", "SR_ACTION": "remove"], home: r.home,
                                      realHome: r.home.path) { lines.append($0) }
        #expect(code == 3, "\(lines)")
        #expect(lines.contains { $0.contains("nothing is installed") })
    }
}
