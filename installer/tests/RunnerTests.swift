// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct ProcessRunnerTests {
    func script(_ d: TempDir, _ body: String) -> String {
        let p = d.write("s.sh", "#!/bin/bash\n" + body)
        chmod(p, 0o755)
        return p
    }

    @Test func readsStdoutStderrAndExitCode() throws {
        let d = TempDir()
        let s = script(d, "echo one; echo err >&2; printf 'no newline'; exit 7")
        var out: [String] = [], err: [String] = []
        let lock = NSLock()
        let code = try ProcessRunner().run(executable: s, environment: ["PATH": "/usr/bin:/bin"],
                                           onStdout: { out.append($0) }, onStderr: { lock.lock(); err.append($0); lock.unlock() })
        #expect(code == 7)
        #expect(out == ["one", "no newline"])
        #expect(err == ["err"])
    }

    @Test func environmentIsOnlyWhatWeGive() throws {
        let d = TempDir()
        let s = script(d, "echo \"[$PORT_X][${HOME:-unset}]\"")
        var out: [String] = []
        _ = try ProcessRunner().run(executable: s, environment: ["PORT_X": "1", "PATH": "/usr/bin:/bin"], onStdout: { out.append($0) })
        #expect(out == ["[1][unset]"])
    }

    @Test func stopEndsTheWholeGroupWithSigterm() throws {
        let d = TempDir()
        let s = script(d, "sleep 30 & sleep 30; echo late")
        let runner = ProcessRunner()
        // a thread of its own: with many tests in parallel the shared Dispatch pool can be busy for seconds
        Thread.detachNewThread { Thread.sleep(forTimeInterval: 0.4); runner.stop() }
        let t0 = Date()
        var out: [String] = []
        let code = try runner.run(executable: s, environment: ["PATH": "/usr/bin:/bin"], onStdout: { out.append($0) })
        #expect(Date().timeIntervalSince(t0) < 5)
        #expect(code == 128 + Int32(SIGTERM))
        #expect(out.isEmpty)
    }

    @Test func stopFallsBackToSigkill() throws {
        let d = TempDir()
        // "ready" only once the trap is set: a Stop before it would end the script with SIGTERM
        let s = script(d, "trap '' TERM; echo ready; sleep 30; echo late")
        let runner = ProcessRunner(graceSeconds: 0.4)
        let t0 = Date()
        let code = try runner.run(executable: s, environment: ["PATH": "/usr/bin:/bin"],
                                  onStdout: { if $0 == "ready" { runner.stop() } })
        #expect(Date().timeIntervalSince(t0) < 10)
        #expect(code == 128 + Int32(SIGKILL))
    }

    @Test func missingProgramThrows() {
        #expect(throws: (any Error).self) {
            try ProcessRunner().run(executable: "/nonexistent/prog", environment: [:], onStdout: { _ in })
        }
    }
}

/// The real session, runner and fake scripts, in a temp HOME. Nothing outside the temp folder is touched.
struct HeadlessEndToEndTests {
    struct Rig {
        let d = TempDir()
        var home: URL { URL(fileURLWithPath: d.sub("home")) }
        var apps: String { d.sub("Apps") }
        var player: String { d.sub("home/Library/Application Support/Sample Racer (PS2)") }
        func disc(_ text: String = "GOOD") -> String { d.write("disc.iso", text) }
        func env(_ extra: [String: String]) -> [String: String] {
            var e = ["SR_NO_UI": "1", "SR_INSTALL_DIR": apps]
            e.merge(extra) { _, n in n }
            return e
        }
        func run(_ extra: [String: String], fake: [String: String] = [:]) throws -> (code: Int32, lines: [String]) {
            var lines: [String] = []
            let code = HeadlessRunner.run(config: try Fixtures.config(), resources: Fixtures.dir, env: env(extra), home: home,
                                          extraEnvironment: fake) { lines.append($0) }
            return (code, lines)
        }
        func everything() -> [String] {
            let it = FileManager.default.enumerator(atPath: d.path)
            return (it?.allObjects as? [String] ?? []).filter { $0 != "disc.iso" }.sorted()
        }
    }

    @Test func successWritesManifestAndPathsIni() throws {
        let r = Rig()
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc()])
        #expect(code == 0)
        #expect(lines.contains("state: done"))
        #expect(lines.contains("done: finish"))
        // the script's PROGRESS and LOG lines are shown with the step, the percents and the elapsed time
        #expect(lines.contains { $0.hasPrefix("progress: translate 50% overall ") && $0.hasSuffix(" half of translate") && $0.contains(" elapsed ") })
        #expect(lines.contains("log: translated 1 file"))
        #expect(r.d.exists(r.apps + "/Sample Racer (PS2).app/run"))
        let m = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        #expect(m.portVersion == "0.4.0")
        #expect(m.source.hash == "3f1c")
        #expect(m.created.contains(m.targets.app))
        #expect(m.created.contains(m.targets.work + "/game.o"))
        let ini = try String(contentsOfFile: r.player + "/paths.ini", encoding: .utf8)
        #expect(ini.contains("game=" + m.targets.data))
        #expect(ini.contains("installed="))
        // the install log is in the logs folder and is part of the manifest
        let logs = try FileManager.default.contentsOfDirectory(atPath: m.targets.logs)
        #expect(logs.count == 1 && logs[0].hasPrefix("install-"))
        let log = try String(contentsOfFile: m.targets.logs + "/" + logs[0], encoding: .utf8)
        #expect(log.contains("stderr: mode=install"))   // stderr goes to the install log
        #expect(log.contains("DONE finish"))
    }

    @Test func wrongEditionExitsTwoAndWritesNothing() throws {
        let r = Rig()
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc("EU")])
        #expect(code == 2)
        #expect(lines.contains { $0.contains("wrong_edition") })
        #expect(r.everything().isEmpty)
    }

    @Test func folderSourceWorks() throws {
        let r = Rig()
        _ = r.d.write("folder/disc.txt", "GOOD")
        #expect(try r.run(["SR_IMPORT_ISO": r.d.sub("folder")]).code == 0)
    }

    @Test func failureExitsThreeAndLeavesNothing() throws {
        let r = Rig()
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc()], fake: ["FAKE_FAIL_AT": "compile"])
        #expect(code == 3)
        #expect(lines.contains("state: failed"))
        #expect(lines.contains { $0.contains("xcode-select --install") })
        #expect(!r.d.exists(r.apps + "/Sample Racer (PS2).app"))
        #expect(!r.d.exists(r.player + "/install.json"))
        #expect(!r.d.exists(r.player + "/paths.ini"))
        #expect(!r.d.exists(r.player + "/game"))
        #expect(!r.d.exists(r.player + "/saves"))
        // only the install log stays, so Show log works
        let left = r.everything().filter { !$0.hasPrefix("home/Library/Application Support/Sample Racer (PS2)/logs") }
        #expect(left == ["Apps", "home", "home/Library", "home/Library/Application Support", "home/Library/Application Support/Sample Racer (PS2)"])
    }

    @Test func stopAfterAStepExitsFourAndLeavesNothing() throws {
        let r = Rig()
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc(), "SR_STOP_AFTER": "copy"])
        #expect(code == 4)
        #expect(lines.contains("state: stopped"))
        #expect(!lines.contains("step: compile"))
        #expect(!r.d.exists(r.apps + "/Sample Racer (PS2).app"))
        #expect(!r.d.exists(r.player + "/game"))
        #expect(!r.d.exists(r.player + "/install.json"))
    }

    @Test func removeKeepsSavesUnlessAsked() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let save = r.d.write("home/Library/Application Support/Sample Racer (PS2)/saves/slot1.sav")
        let (code, lines) = try r.run(["SR_ACTION": "remove"])
        #expect(code == 0)
        #expect(lines.contains("state: removed"))
        #expect(r.d.exists(save))
        #expect(!r.d.exists(r.apps + "/Sample Racer (PS2).app"))
        #expect(!r.d.exists(r.player + "/game"))
        #expect(!r.d.exists(r.player + "/install.json"))
        #expect(!r.d.exists(r.player + "/paths.ini"))

        // install again, then remove with the tick
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        #expect(try r.run(["SR_ACTION": "remove", "SR_DELETE_SAVES": "1"]).code == 0)
        #expect(!r.d.exists(save))
        #expect(!r.d.exists(r.player + "/saves"))
    }

    @Test func rebuildKeepsSavesAndFailedRebuildKeepsTheOldInstall() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let before = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        let save = r.d.write("home/Library/Application Support/Sample Racer (PS2)/saves/slot1.sav")
        #expect(try r.run(["SR_ACTION": "rebuild"]).code == 0)
        #expect(r.d.exists(save))
        // a failing rebuild rolls back to the manifest it started from
        let (code, _) = try r.run(["SR_ACTION": "rebuild"], fake: ["FAKE_FAIL_AT": "app"])
        #expect(code == 3)
        let after = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        #expect(after.created.count >= before.created.count)
        #expect(r.d.exists(save))
        #expect(r.d.exists(r.apps + "/Sample Racer (PS2).app/run"))
    }

    /// A copy of the fixtures whose install script is fake_swap_steps.sh (the app swap rule).
    func swapResources() throws -> TempDir {
        let res = TempDir()
        for f in ["installer.json", "fake_probe.sh"] {
            try FileManager.default.copyItem(at: Fixtures.dir.appendingPathComponent(f), to: res.url.appendingPathComponent(f))
        }
        try FileManager.default.copyItem(at: Fixtures.dir.appendingPathComponent("fake_swap_steps.sh"),
                                         to: res.url.appendingPathComponent("fake_steps.sh"))
        return res
    }

    @Test func aRebuildThatFailsBeforeTheSwapLeavesTheEarlierAppUntouched() throws {
        let r = Rig(), res = try swapResources()
        func run(_ extra: [String: String], _ fake: [String: String]) throws -> Int32 {
            var lines: [String] = []
            return HeadlessRunner.run(config: try Fixtures.config(), resources: res.url, env: r.env(extra), home: r.home,
                                      extraEnvironment: fake) { lines.append($0) }
        }
        let run1 = r.apps + "/Sample Racer (PS2).app/run"
        #expect(try run(["SR_IMPORT_ISO": r.disc()], ["FAKE_BUILD": "1"]) == 0)
        #expect(try String(contentsOfFile: run1, encoding: .utf8) == "build 1\n")
        let manifest = try Data(contentsOf: URL(fileURLWithPath: r.player + "/install.json"))

        // fails after the new app is built in the work folder, before the swap
        #expect(try run(["SR_ACTION": "rebuild"], ["FAKE_BUILD": "2", "FAKE_FAIL_AT": "finish"]) == 3)
        #expect(try String(contentsOfFile: run1, encoding: .utf8) == "build 1\n")     // byte-identical, still there
        #expect(!r.d.exists(r.player + "/game/work/app.new"))                          // the half-built copy is cleaned up
        #expect(!r.d.exists(r.player + "/game/work"))                                  // and so is the build folder itself
        #expect(try Data(contentsOf: URL(fileURLWithPath: r.player + "/install.json")) == manifest)

        // and a rebuild that gets through swaps in the new app
        #expect(try run(["SR_ACTION": "rebuild"], ["FAKE_BUILD": "3"]) == 0)
        #expect(try String(contentsOfFile: run1, encoding: .utf8) == "build 3\n")
        #expect(!r.d.exists(r.player + "/game/work/app.old"))
    }

    /// Stop pressed while Finish runs (the swap, then the settings move): ignored, so the upgrade the player now has is
    /// the one install.json records. The fake Finish ignores SIGTERM and takes a moment after the swap, as the real one.
    @Test func aStopDuringFinishIsIgnoredAndTheUpgradeIsRecorded() throws {
        let r = Rig(), res = try swapResources()
        let config = try Fixtures.config()
        #expect(HeadlessRunner.run(config: config, resources: res.url, env: r.env(["SR_IMPORT_ISO": r.disc()]), home: r.home,
                                   extraEnvironment: ["FAKE_BUILD": "1"]) { _ in } == 0)
        var old = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        old.portVersion = "0.3.0"; old.installerVersion = "0.3.0"          // the earlier version, so this is an upgrade
        let enc = JSONEncoder(); enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try Manifest.atomicWrite(try enc.encode(old), to: URL(fileURLWithPath: r.player + "/install.json"))
        let session = InstallerSession(config: config, resources: res.url, home: r.home,
                                       extraEnvironment: ["FAKE_BUILD": "2", "FAKE_FINISH_SECONDS": "1"],
                                       overrides: TargetOverrides(installDir: r.apps))
        var accepted: Bool?
        let outcome = session.install(InstallRequest(mode: .rebuild, source: nil, probe: nil, targets: old.targets)) { e in
            if case .line(.step("finish")) = e { accepted = session.requestStop() }
        }
        #expect(accepted == false)
        #expect(outcome == .success)
        #expect(try String(contentsOfFile: r.apps + "/Sample Racer (PS2).app/run", encoding: .utf8) == "build 2\n")
        #expect(try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json")).portVersion == "0.4.0")
    }

    /// The record cannot be written after the swap: the files are in place, so nothing is rolled back (a rollback would
    /// put back the earlier record over the new app); the player is told to run the installer again.
    @Test func aRecordThatCannotBeWrittenAfterTheSwapRollsNothingBack() throws {
        let r = Rig(), res = try swapResources()
        let config = try Fixtures.config()
        #expect(HeadlessRunner.run(config: config, resources: res.url, env: r.env(["SR_IMPORT_ISO": r.disc()]), home: r.home,
                                   extraEnvironment: ["FAKE_BUILD": "1"]) { _ in } == 0)
        var old = try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json"))
        old.portVersion = "0.3.0"; old.installerVersion = "0.3.0"          // the earlier version, so this is an upgrade
        let enc = JSONEncoder(); enc.outputFormatting = [.prettyPrinted, .sortedKeys]
        try Manifest.atomicWrite(try enc.encode(old), to: URL(fileURLWithPath: r.player + "/install.json"))
        let paths = r.player + "/paths.ini"
        try FileManager.default.removeItem(atPath: paths)
        _ = r.d.write("home/Library/Application Support/Sample Racer (PS2)/paths.ini/blocker")   // a folder: the rename fails
        var lines: [String] = []
        let code = HeadlessRunner.run(config: config, resources: res.url, env: r.env(["SR_ACTION": "rebuild"]), home: r.home,
                                      extraEnvironment: ["FAKE_BUILD": "2"]) { lines.append($0) }
        #expect(code == 3, "\(lines)")
        #expect(lines.contains { $0.hasPrefix("failed: ") && $0.contains("installer again") })
        #expect(lines.contains("kept: the new files stay in place"))
        #expect(try String(contentsOfFile: r.apps + "/Sample Racer (PS2).app/run", encoding: .utf8) == "build 2\n")
        #expect(try Manifest.read(from: URL(fileURLWithPath: r.player + "/install.json")).portVersion == "0.4.0")
    }

    /// A Stop that comes before the run has its process (the window has just switched to Installing) is not lost.
    @Test func aStopBeforeTheRunStartsIsKept() throws {
        let r = Rig()
        let session = InstallerSession(config: try Fixtures.config(), resources: Fixtures.dir, home: r.home,
                                       overrides: TargetOverrides(installDir: r.apps))
        #expect(session.requestStop())
        let outcome = session.install(InstallRequest(mode: .install, source: r.disc(), probe: ProbeResult(verdict: .ok),
                                                     targets: session.defaultTargets())) { _ in }
        #expect(outcome == .stopped)
        #expect(!r.d.exists(r.apps + "/Sample Racer (PS2).app"))
        // the next run starts clean: it is not stopped by the old request, and Stop works in it again
        var accepted: Bool?
        let again = session.install(InstallRequest(mode: .install, source: r.disc(), probe: ProbeResult(verdict: .ok),
                                                   targets: session.defaultTargets())) { e in
            if case .line(.step("clt")) = e { accepted = session.requestStop() }
        }
        #expect(accepted == true && again == .stopped)
    }

    /// A Stop the script outlived (it ignored SIGTERM and ran to its end): the install is done and recorded, not
    /// rolled back over files that are already in place.
    @Test func aStopTheScriptOutlivedEndsDone() throws {
        let r = Rig()
        let session = InstallerSession(config: try Fixtures.config(), resources: Fixtures.dir, home: r.home,
                                       extraEnvironment: ["FAKE_IGNORE_TERM": "1"], overrides: TargetOverrides(installDir: r.apps))
        let t = session.defaultTargets()
        let outcome = session.install(InstallRequest(mode: .install, source: r.disc(), probe: ProbeResult(verdict: .ok), targets: t)) { e in
            if case .line(.done("app")) = e { _ = session.requestStop() }
        }
        #expect(outcome == .success)
        #expect(r.d.exists(r.apps + "/Sample Racer (PS2).app/run"))
        #expect(r.d.exists(r.player + "/install.json"))
    }

    @Test func scriptWritingOutsideItsFoldersFailsTheInstall() throws {
        let r = Rig()
        let outside = r.d.write("outside/precious.txt")
        let res = TempDir()
        // a copy of the fixtures whose install script reports a path it does not own
        for f in ["installer.json", "fake_probe.sh"] {
            try FileManager.default.copyItem(at: Fixtures.dir.appendingPathComponent(f), to: res.url.appendingPathComponent(f))
        }
        let bad = res.write("fake_steps.sh", "#!/bin/bash\necho 'STEP clt'\necho 'CREATED \(outside)'\nsleep 5\necho 'DONE clt'\n")
        chmod(bad, 0o755)
        var lines: [String] = []
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: res.url, env: r.env(["SR_IMPORT_ISO": r.disc()]),
                                      home: r.home) { lines.append($0) }
        #expect(code == 3, "\(lines)")
        #expect(r.d.exists(outside))
        #expect(lines.contains { $0.contains("outside the folders") })
    }

    @Test func noUiFlagNeedsThePortPrefix() throws {
        let c = try Fixtures.config()
        #expect(HeadlessRunner.isRequested(config: c, env: ["SR_NO_UI": "1"]))
        #expect(!HeadlessRunner.isRequested(config: c, env: ["OTHER_NO_UI": "1"]))
    }
}
