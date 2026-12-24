// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

/// What the window does with the environment: it makes its sessions with `InstallerSession.forRun` and asks
/// `startState` what to show. Headless uses the same two.
struct WindowEnvironmentTests {
    typealias Rig = HeadlessEndToEndTests.Rig
    let appName = "Sample Racer (PS2).app"

    func session(_ r: Rig, env: [String: String], realHome: String) throws -> InstallerSession {
        InstallerSession.forRun(config: try Fixtures.config(), resources: Fixtures.dir, home: r.home, env: env,
                                realHome: realHome)
    }

    @Test func testWindowUsesInstallDirOverride() throws {
        let r = Rig()
        let s = try session(r, env: ["SR_INSTALL_DIR": r.apps, "SR_DATA_DIR": r.d.sub("elsewhere")], realHome: "/home/tester")
        #expect(s.defaultTargets().app == r.apps + "/" + appName)
        #expect(s.defaultTargets().data == r.d.sub("elsewhere"))
        #expect(s.startState() == .none)
        // an empty value is no override
        let plain = try session(r, env: ["SR_INSTALL_DIR": ""], realHome: r.home.path)
        #expect(plain.overrides == .none)
    }

    @Test func testWindowRefusesApplicationsUnderAnotherHome() throws {
        let r = Rig()
        let s = try session(r, env: [:], realHome: "/home/tester")
        guard case .unusable(let why) = s.startState() else { Issue.record("\(s.startState())"); return }
        #expect(why.contains("SR_INSTALL_DIR") && why.contains("/Applications"), "\(why)")
        var model = InstallerModel(config: try Fixtures.config(), targets: s.defaultTargets())
        model.start(existing: s.startState())
        #expect(model.screen == .cannotManage && model.unusableText == why)
        // a folder picked with Change... is refused the same way, in any letter case
        #expect(s.applicationsRefusal(app: "/applications/" + appName) != nil)
        #expect(s.applicationsRefusal(app: r.apps + "/" + appName) == nil)
        // the player's own HOME may use /Applications
        #expect(try session(r, env: [:], realHome: r.home.path).startState() == .none)
    }

    /// What counts is the place the run will use: the recorded app, not the default of a new install.
    @Test func aRecordedAppElsewhereIsAllowedUnderAnotherHome() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let s = try session(r, env: [:], realHome: "/home/tester")
        #expect(s.defaultTargets().app.hasSuffix("/Applications/" + appName))
        guard case .manifest = s.startState() else { Issue.record("\(s.startState())"); return }
        #expect(s.applicationsRefusal() == nil)
    }

    @Test func aRecordedAppInApplicationsIsRefusedWithASafeDefault() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let url = URL(fileURLWithPath: r.player + "/install.json")
        var m = try Manifest.read(from: url)
        m.targets.app = "/Applications/" + appName       // only read: nothing runs on this record
        try m.write(to: url)
        var config = try Fixtures.config()
        config.games[0].targets.app.defaultPath = r.apps + "/{title}.app"
        let s = InstallerSession.forRun(config: config, resources: Fixtures.dir, home: r.home, env: [:], realHome: "/home/tester")
        guard case .unusable(let why) = s.startState() else { Issue.record("\(s.startState())"); return }
        #expect(why.contains("SR_INSTALL_DIR"), "\(why)")
    }

    @Test func windowRefusesARecordedAppInApplicationsUnderAnotherHome() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let url = URL(fileURLWithPath: r.player + "/install.json")
        var m = try Manifest.read(from: url)
        m.targets.app = "/Applications/" + appName       // only read: nothing runs on this record
        try m.write(to: url)
        let s = try session(r, env: [:], realHome: "/home/tester")
        guard case .unusable(let why) = s.startState() else { Issue.record("\(s.startState())"); return }
        #expect(why.contains("SR_INSTALL_DIR"), "\(why)")
        #expect(try session(r, env: ["SR_INSTALL_DIR": r.apps], realHome: "/home/tester").startState() != s.startState())
    }
}
