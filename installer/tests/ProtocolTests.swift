// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct ProtocolTests {
    @Test func parsesEveryLineKind() {
        #expect(ProtocolLine.parse("STEP disc") == .step("disc"))
        #expect(ProtocolLine.parse("PROGRESS 42") == .progress(42, nil))
        #expect(ProtocolLine.parse("PROGRESS 42 copying files") == .progress(42, "copying files"))
        #expect(ProtocolLine.parse("CREATED /tmp/a b/c") == .created("/tmp/a b/c"))
        #expect(ProtocolLine.parse("LOG hello world") == .log("hello world"))
        #expect(ProtocolLine.parse("ERROR Something broke.") == .error("Something broke."))
        #expect(ProtocolLine.parse("DONE disc") == .done("disc"))
    }

    @Test func unknownLinesAreLogged() {
        #expect(ProtocolLine.parse("compiling foo.c") == .log("compiling foo.c"))
        #expect(ProtocolLine.parse("") == .log(""))
        #expect(ProtocolLine.parse("STEP") == .log("STEP"))
        #expect(ProtocolLine.parse("STEPX disc") == .log("STEPX disc"))
        #expect(ProtocolLine.parse("PROGRESS abc") == .log("PROGRESS abc"))
    }

    @Test func progressIsClamped() {
        #expect(ProtocolLine.parse("PROGRESS 250") == .progress(100, nil))
        #expect(ProtocolLine.parse("PROGRESS -5") == .progress(0, nil))
    }

    @Test func trailingCarriageReturnIsDropped() {
        #expect(ProtocolLine.parse("DONE disc\r") == .done("disc"))
    }

    @Test func createdOutsideRootsIsRejected() {
        let g = PathGuard(roots: ["/tmp/x/app", "/tmp/x/data"])
        #expect(g.isAllowed("/tmp/x/app"))
        #expect(g.isAllowed("/tmp/x/data/sub/file"))
        #expect(!g.isAllowed("/tmp/x"))
        #expect(!g.isAllowed("/tmp/x/database"))
        #expect(!g.isAllowed("/etc/passwd"))
        #expect(!g.isAllowed("relative/path"))
        #expect(!g.isAllowed("/tmp/x/data/../../etc"))
        #expect(!g.isAllowed("/tmp/x/data/.."))
    }
}

struct PathGuardCanonicalTests {
    /// Roots that do not exist yet must still match after the script creates them, also under a symlinked
    /// temp folder (/tmp, /var are links into /private).
    @Test func rootsCreatedAfterInitStillMatch() throws {
        for base in ["/private/tmp", "/tmp", FileManager.default.temporaryDirectory.path] {
            let dir = base + "/installer-guard-" + UUID().uuidString
            defer { try? FileManager.default.removeItem(atPath: dir) }
            let app = dir + "/app/Sample Racer (PS2).app", data = dir + "/data"
            let g = PathGuard(roots: [app, data])
            #expect(g.isAllowed(app))                      // before anything exists
            try FileManager.default.createDirectory(atPath: app, withIntermediateDirectories: true)
            try FileManager.default.createDirectory(atPath: data, withIntermediateDirectories: true)
            #expect(g.isAllowed(app), "\(base)")          // the .app folder itself
            #expect(g.isAllowed(app + "/run"), "\(base)")
            #expect(g.isAllowed(data + "/sub/new"), "\(base)")
            #expect(!g.isAllowed(dir + "/app"), "\(base)")
            #expect(!g.isAllowed(dir))
        }
    }

    @Test func rollbackRemovesFoldersUnderSymlinkedBase() throws {
        let dir = "/private/tmp/installer-guard-" + UUID().uuidString
        defer { try? FileManager.default.removeItem(atPath: dir) }
        let t = ResolvedTargets(app: dir + "/app/G.app", data: dir + "/data", saves: dir + "/saves", logs: dir + "/logs")
        try FileManager.default.createDirectory(atPath: t.app + "/Contents", withIntermediateDirectories: true)
        let r = Rollback.perform(created: [t.app, t.app + "/Contents"], targets: t, work: t.work, saves: .rollback)
        #expect(r.refused.isEmpty)
        #expect(!FileManager.default.fileExists(atPath: t.app))
    }
}

struct ProgressTests {
    let steps = [PortConfig.Step(id: "a", title: "A", weight: 1),
                 PortConfig.Step(id: "b", title: "B", weight: 3)]

    @Test func weightedSum() {
        #expect(OverallProgress.fraction(steps: steps, finished: [], current: nil) == 0)
        #expect(OverallProgress.fraction(steps: steps, finished: ["a"], current: nil) == 0.25)
        #expect(OverallProgress.fraction(steps: steps, finished: ["a"], current: ("b", 50)) == 0.625)
        #expect(OverallProgress.fraction(steps: steps, finished: ["a", "b"], current: nil) == 1)
    }

    @Test func zeroWeightsDoNotDivideByZero() {
        let z = [PortConfig.Step(id: "a", title: "A", weight: 0)]
        #expect(OverallProgress.fraction(steps: z, finished: ["a"], current: nil) == 0)
    }

    @Test func unknownCurrentStepAddsNothing() {
        #expect(OverallProgress.fraction(steps: steps, finished: [], current: ("zzz", 100)) == 0)
    }
}
