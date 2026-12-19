// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct GroupCleanupTests {
    func script(_ d: TempDir, _ body: String) -> String {
        let p = d.write("s.sh", "#!/bin/bash\n" + body)
        chmod(p, 0o755)
        return p
    }
    func alive(_ pid: pid_t) -> Bool { kill(pid, 0) == 0 }

    @Test func aGrandchildThatIgnoresTermIsKilledWhenTheScriptExits() throws {
        let d = TempDir()
        let pidFile = d.sub("pid")
        // the script exits at once; its grandchild ignores SIGTERM and has no pipe to the app
        let s = script(d, "bash -c 'trap \"\" TERM; sleep 30' >/dev/null 2>&1 &\necho $! > '\(pidFile)'\nexit 0\n")
        let code = try ProcessRunner(graceSeconds: 0.4).run(executable: s, environment: ["PATH": "/usr/bin:/bin"], onStdout: { _ in })
        #expect(code == 0)
        let pid = pid_t(try String(contentsOfFile: pidFile, encoding: .utf8).trimmingCharacters(in: .whitespacesAndNewlines))!
        #expect(!alive(pid))          // gone before run() returned, so rollback cannot race it
    }

    @Test func stopBeforeTheSpawnIsNotLost() throws {
        let d = TempDir()
        let s = script(d, "sleep 20; echo late\n")
        let runner = ProcessRunner(graceSeconds: 0.4)
        runner.stop()
        // wait for the run to end (the event), not for a tight wall-clock limit; the script would sleep 20 s
        let ended = DispatchSemaphore(value: 0)
        var result: (code: Int32, out: [String])?
        DispatchQueue.global().async {
            var out: [String] = []
            let code = try? runner.run(executable: s, environment: ["PATH": "/usr/bin:/bin"], onStdout: { out.append($0) })
            result = (code ?? 0, out)
            ended.signal()
        }
        #expect(ended.wait(timeout: .now() + 60) == .success)
        #expect(result.map { $0.code != 0 && $0.out.isEmpty } == true)
    }
}

struct ReviewFixEndToEndTests {
    typealias Rig = HeadlessEndToEndTests.Rig

    func customSteps(_ body: String) throws -> TempDir {
        let res = TempDir()
        for f in ["installer.json", "fake_probe.sh"] {
            try FileManager.default.copyItem(at: Fixtures.dir.appendingPathComponent(f), to: res.url.appendingPathComponent(f))
        }
        chmod(res.write("fake_steps.sh", "#!/bin/bash\n" + body), 0o755)
        return res
    }

    @Test func parentFoldersOfTargetsAreCreatedByTheApp() throws {
        let r = Rig()
        // the script does not create parents and does not announce them
        let res = try customSteps("echo 'STEP app'; mkdir \"$PORT_APP\" && echo \"CREATED $PORT_APP\"; echo 'DONE app'\n")
        var lines: [String] = []
        let apps = r.d.sub("not/yet/there")
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: res.url,
                                      env: r.env(["SR_IMPORT_ISO": r.disc(), "SR_INSTALL_DIR": apps]), home: r.home) { lines.append($0) }
        #expect(code == 0, "\(lines)")
        #expect(r.d.exists(apps + "/Sample Racer (PS2).app"))
    }

    @Test func theExampleScriptDoesNotAnnounceTheAppsParent() throws {
        let example = Fixtures.dir.deletingLastPathComponent().deletingLastPathComponent().appendingPathComponent("install_steps.example.sh")
        let text = try String(contentsOf: example, encoding: .utf8)
        #expect(!text.contains("make_dir \"$(dirname"))
    }

    @Test func installOverAnExistingInstallIsRefused() throws {
        let r = Rig()
        #expect(try r.run(["SR_IMPORT_ISO": r.disc()]).code == 0)
        let before = try Data(contentsOf: URL(fileURLWithPath: r.player + "/install.json"))
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc()])
        #expect(code == 2)
        #expect(lines.contains { $0.contains("rebuild") && $0.contains("remove") })
        #expect(try Data(contentsOf: URL(fileURLWithPath: r.player + "/install.json")) == before)
    }

    @Test func overlappingTargetsAreRefusedBeforeAnythingIsWritten() throws {
        let r = Rig()
        let data = r.player + "/saves/inner"          // game data inside the saves folder
        let (code, lines) = try r.run(["SR_IMPORT_ISO": r.disc(), "SR_DATA_DIR": data])
        #expect(code == 3)
        #expect(lines.contains { $0.contains("cannot be inside") })
        #expect(!r.d.exists(r.player + "/install.json"))
        #expect(!r.d.exists(data))
    }
}

/// docs/release-and-installer.md section 2.4: a first install into a data folder that already holds files announces
/// only the paths that did not exist before. A stop rolls those back and never touches what the player had.
struct ExistingDataFolderTests {
    typealias Rig = HeadlessEndToEndTests.Rig

    @Test func aStoppedFirstInstallKeepsTheFilesThePlayerAlreadyHad() throws {
        let r = Rig()
        let mine = r.d.write("home/Library/Application Support/Sample Racer (PS2)/game/player_notes.txt", "mine")
        let res = TempDir()
        for f in ["installer.json", "fake_probe.sh"] {
            try FileManager.default.copyItem(at: Fixtures.dir.appendingPathComponent(f), to: res.url.appendingPathComponent(f))
        }
        // the data folder exists (not announced); an existing file is left alone, a new one is announced
        let body = """
        #!/bin/bash
        echo 'STEP copy'
        [ -d "$PORT_DATA" ] || { mkdir -p "$PORT_DATA"; echo "CREATED $PORT_DATA"; }
        [ -e "$PORT_DATA/player_notes.txt" ] || { echo new > "$PORT_DATA/player_notes.txt"; echo "CREATED $PORT_DATA/player_notes.txt"; }
        [ -e "$PORT_DATA/game.bin" ] || { echo data > "$PORT_DATA/game.bin"; echo "CREATED $PORT_DATA/game.bin"; }
        echo 'DONE copy'
        sleep 5
        """
        chmod(res.write("fake_steps.sh", body), 0o755)
        var lines: [String] = []
        let code = HeadlessRunner.run(config: try Fixtures.config(), resources: res.url,
                                      env: r.env(["SR_IMPORT_ISO": r.disc(), "SR_STOP_AFTER": "copy"]), home: r.home) { lines.append($0) }
        #expect(code == 4, "\(lines)")
        #expect(try String(contentsOfFile: mine, encoding: .utf8) == "mine")     // the player's file is still there, unchanged
        #expect(!r.d.exists(r.player + "/game/game.bin"))                           // the announced new file is rolled back
    }
}

struct SavesAncestorTests {
    @Test func overlapMessageNamesBothFolders() {
        let t = ResolvedTargets(app: "/a/G.app", data: "/p/game", saves: "/p/game/saves", logs: "/p/logs")
        #expect(t.overlap()?.contains("cannot be inside") == true)
        #expect(ResolvedTargets(app: "/a/G.app", data: "/p/game", saves: "/p/saves", logs: "/p/logs").overlap() == nil)
        #expect(ResolvedTargets(app: "/a/G.app", data: "/p/x", saves: "/p/x", logs: "/p/logs").overlap() != nil)
    }

    @Test func removingAnAncestorOfSavesKeepsTheSaves() throws {
        let d = TempDir()
        let t = ResolvedTargets(app: d.sub("Apps/G.app"), data: d.sub("player/game"), saves: d.sub("player/game/saves"), logs: d.sub("player/logs"))
        let save = d.write("player/game/saves/s.sav")
        _ = d.write("player/game/other/x.bin"); _ = d.write("player/game/work/y.o")
        for policy in [Rollback.Saves.rollback, .keep] {
            _ = Rollback.perform(created: [t.data], targets: t, work: t.work, saves: policy)
            #expect(d.exists(save))
            #expect(!d.exists(t.data + "/other") && !d.exists(t.work))
            _ = d.write("player/game/other/x.bin")
        }
        _ = Rollback.perform(created: [t.data], targets: t, work: t.work, saves: .delete)
        #expect(!d.exists(t.data))
    }
}
