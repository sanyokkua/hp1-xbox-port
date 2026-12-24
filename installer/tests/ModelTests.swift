// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct ModelTests {
    let t0 = Date(timeIntervalSince1970: 1_000)

    func model() throws -> InstallerModel {
        let c = try Fixtures.config()
        return InstallerModel(config: c, targets: c.games[0].resolvedTargets(home: URL(fileURLWithPath: "/h"), applicationsWritable: true))
    }
    func probe(_ v: Verdict) -> ProbeResult { ProbeResult(verdict: v) }
    func manifest(version: String = "0.3.0") -> Manifest {
        Manifest(title: "Sample Racer (PS2)", portVersion: version, installerVersion: version, installedAt: "2026-11-02T10:00:00Z",
                 source: .init(path: "/d/x.iso", hash: "abc", region: "USA"),
                 targets: ResolvedTargets(app: "/a/G.app", data: "/p/game", saves: "/p/saves", logs: "/p/logs"), created: [])
    }
    func installing() throws -> InstallerModel {
        var m = try model()
        m.start(existing: .none)
        m.chose(source: "/d/x.iso", probe: probe(.ok))
        let r1 = m.proceed()
        #expect(r1)
        let r2 = m.beginInstall(now: t0)
        #expect(r2)
        return m
    }

    @Test func happyPath() throws {
        var m = try model()
        #expect(m.screen == .starting)
        m.start(existing: .none)
        #expect(m.screen == .choose)
        m.chose(source: "/d/x.iso", probe: probe(.ok))
        #expect(m.screen == .found)
        let r3 = m.proceed()
        #expect(r3)
        #expect(m.screen == .paths)
        let r4 = m.beginInstall(now: t0)
        #expect(r4)
        #expect(m.screen == .installing)
        #expect(m.steps.map(\.state) == Array(repeating: .waiting, count: 7))
        m.apply(.step("clt"), now: t0)
        #expect(m.steps[0].state == .running)
        m.apply(.done("clt"), now: t0.addingTimeInterval(2))
        #expect(m.steps[0].state == .done)
        #expect(m.steps[0].seconds == 2)
        for s in m.steps.dropFirst() { m.apply(.step(s.id), now: t0.addingTimeInterval(3)); m.apply(.done(s.id), now: t0.addingTimeInterval(100)) }
        #expect(m.overall == 1)
        m.runEnded(.success, now: t0.addingTimeInterval(100))
        #expect(m.screen == .done)
        #expect(m.doneSeconds == 100)
    }

    @Test func notOkCannotContinue() throws {
        for v in Verdict.allCases where v != .ok {
            var m = try model()
            m.start(existing: .none)
            m.chose(source: "/d/x.iso", probe: probe(v))
            #expect(m.screen == .found)
            let r5 = m.proceed()
            #expect(!r5)
            #expect(m.screen == .found)
            let r6 = m.beginInstall(now: t0)
            #expect(!r6)
        }
    }

    @Test func backAndChooseAnother() throws {
        var m = try model()
        m.start(existing: .none)
        m.chose(source: "/d/x.iso", probe: probe(.ok)); _ = m.proceed()
        m.back(); #expect(m.screen == .found)
        m.back(); #expect(m.screen == .choose)
        m.chose(source: "/d/y.iso", probe: probe(.wrongEdition))
        #expect(m.screen == .found && m.source == "/d/y.iso")
    }

    @Test func stopThenRollbackEndsStopped() throws {
        var m = try installing()
        m.apply(.step("clt"), now: t0)
        m.askStop()
        #expect(m.askingStop && m.screen == .installing)
        m.cancelStop()
        #expect(!m.askingStop)
        m.askStop()
        let r7 = m.confirmStop()
        #expect(r7)
        #expect(m.screen == .stopping)
        m.runEnded(.stopped, now: t0)
        #expect(m.screen == .stopping)          // still undoing
        m.rollbackFinished()
        #expect(m.screen == .stopped)
    }

    /// The last step (Finish) puts the new app in place and moves the settings: it is not stopped, so the player never
    /// sees "rolled back" for an upgrade that took effect. An open Stop question goes, a close waits for the end.
    @Test func theLastStepCannotBeStopped() throws {
        var m = try installing()
        m.apply(.step("app"), now: t0)
        #expect(m.canStop)
        m.askStop()
        #expect(m.askingStop)
        m.apply(.done("app"), now: t0)
        m.apply(.step("finish"), now: t0)
        #expect(!m.canStop && !m.askingStop)
        m.askStop()
        #expect(!m.askingStop)
        #expect(!m.confirmStop() && m.screen == .installing)
        #expect(m.closeRequested() == .wait && !m.askingStop)
        m.apply(.done("finish"), now: t0)
        #expect(!m.canStop)                         // nor while the record is written after it
        m.runEnded(.success, now: t0)
        #expect(m.screen == .done)
    }

    /// A Stop that came too late (the script still finished): the run is done, not rolled back.
    @Test func aRunThatFinishedAfterAStopIsDone() throws {
        var m = try installing()
        m.apply(.step("app"), now: t0)
        m.askStop(); _ = m.confirmStop()
        #expect(m.screen == .stopping)
        m.runEnded(.success, now: t0)
        #expect(m.screen == .done)
    }

    /// The record could not be written after the last step: the files stay (no rollback), and a late Stop does not
    /// hide the failure.
    @Test func aFailureWithTheFilesKeptIsShownAsSuch() throws {
        var m = try installing()
        m.apply(.step("app"), now: t0)
        m.askStop(); _ = m.confirmStop()
        m.keptFiles()
        m.runEnded(.failed("The record could not be written."), now: t0)
        m.rollbackFinished()
        #expect(m.screen == .failed && m.filesKept && m.failure?.message == "The record could not be written.")
        #expect(m.beginInstall(now: t0) && !m.filesKept)
    }

    @Test func linesAfterStopDoNotChangeSteps() throws {
        var m = try installing()
        m.askStop(); _ = m.confirmStop()
        m.apply(.step("disc"), now: t0)
        #expect(m.steps[1].state == .waiting)
    }

    @Test func failureIsRolledBackThenShown() throws {
        var m = try installing()
        m.apply(.step("compile"), now: t0)
        m.apply(.error("The code could not be compiled."), now: t0)
        m.runEnded(.failed("The code could not be compiled."), now: t0)
        #expect(m.screen == .stopping)
        m.rollbackFinished()
        #expect(m.screen == .failed)
        #expect(m.failure?.stepID == "compile")
        #expect(m.failure?.stepTitle == "Compile")
        #expect(m.failure?.message == "The code could not be compiled.")
        #expect(m.steps[4].state == .failed)
        #expect(m.detailsText().contains("The code could not be compiled."))
        // Try again
        let r8 = m.beginInstall(now: t0)
        #expect(r8)
        #expect(m.screen == .installing)
        #expect(m.steps.allSatisfy { $0.state == .waiting })
        #expect(m.failure == nil)
    }

    @Test func existingManifestShowsAlreadyInstalled() throws {
        var m = try model()
        m.start(existing: .manifest(manifest()))
        #expect(m.screen == .alreadyInstalled)
        #expect(m.installerIsNewer)
        #expect(m.rebuildLabel == "Rebuild with 0.4.0 (recommended)")
        let r9 = m.beginInstall(now: t0)
        #expect(r9)
        #expect(m.mode == .rebuild)
        #expect(m.targets.app == "/a/G.app")   // the installed targets are used
    }

    @Test func sameVersionOffersReinstall() throws {
        var m = try model()
        m.start(existing: .manifest(manifest(version: "0.4.0")))
        #expect(!m.installerIsNewer)
        #expect(m.rebuildLabel == "Reinstall")
        _ = m.beginInstall(now: t0)
        #expect(m.mode == .reinstall)
    }

    @Test func newerSchemaOffersOnlyClose() throws {
        var m = try model()
        m.start(existing: .unusable("The game was installed by a newer installer."))
        #expect(m.screen == .cannotManage)
        let r10 = m.beginInstall(now: t0)
        #expect(!r10)
        let r11 = m.closeRequested()
        #expect(r11 == .quit)
    }

    @Test func removeFlow() throws {
        var m = try model()
        m.start(existing: .manifest(manifest()))
        m.askRemove()
        #expect(m.askingRemove && !m.removeSaves)
        m.removeSaves = true
        m.confirmRemove()
        #expect(m.screen == .removing)
        m.removeFinished(leftovers: [])
        #expect(m.screen == .removed)
        #expect(m.removedSaves)
    }

    @Test func aRefusedRemoveGoesBackToTheInstalledGame() throws {
        var m = try model()
        m.start(existing: .manifest(manifest()))
        m.askRemove(); m.confirmRemove(); m.removeRefused("Quit it first.")
        #expect(m.screen == .alreadyInstalled && m.removeRefusal == "Quit it first.")
        m.askRemove()                                    // a new try: the old reason goes
        #expect(m.askingRemove && m.removeRefusal == nil)
        m.confirmRemove(); m.removeFinished(leftovers: [])
        #expect(m.screen == .removed)
    }

    @Test func removeKeepsSavesByDefault() throws {
        var m = try model()
        m.start(existing: .manifest(manifest()))
        m.askRemove(); m.confirmRemove(); m.removeFinished(leftovers: ["/p/saves"])
        #expect(m.screen == .removed && !m.removedSaves)
        #expect(m.leftovers == ["/p/saves"])
    }

    @Test func closeDuringInstallAsksTheStopQuestion() throws {
        var m = try installing()
        let r12 = m.closeRequested()
        #expect(r12 == .askStop)
        #expect(m.askingStop)
        _ = m.confirmStop()
        #expect(m.closeRequested() == .wait)   // cannot quit while undoing
        m.rollbackFinished()
        let r13 = m.closeRequested()
        #expect(r13 == .quit)
    }

    @Test func closeBeforeInstallJustQuits() throws {
        var m = try model()
        m.start(existing: .none)
        let r14 = m.closeRequested()
        #expect(r14 == .quit)
        m.chose(source: "/d/x.iso", probe: probe(.ok)); _ = m.proceed()
        let r15 = m.closeRequested()
        #expect(r15 == .quit)
    }

    @Test func cancelButtonAsksBeforeLeavingFoundOrPaths() throws {
        var m = try model()
        m.start(existing: .none)
        m.chose(source: "/d/x.iso", probe: probe(.ok))
        m.askCancel()
        #expect(m.askingCancel)
        m.dismissAsk()
        #expect(!m.askingCancel)
    }

    @Test func overallProgressUsesWeightsAndPercent() throws {
        var m = try installing()
        m.apply(.step("clt"), now: t0); m.apply(.done("clt"), now: t0)     // 2 of 100
        m.apply(.step("disc"), now: t0); m.apply(.progress(50, "half"), now: t0)  // + 2
        #expect(abs(m.overall - 0.04) < 0.0001)
        #expect(m.stepText == "half")
    }

    @Test func unknownStepIdIsLoggedNotFatal() throws {
        var m = try installing()
        m.apply(.step("nope"), now: t0)
        #expect(m.steps.allSatisfy { $0.state == .waiting })
        #expect(m.log.last?.contains("nope") == true)
    }

    // MARK: live feedback (progress, elapsed time, details)

    @Test func stepPercentAndElapsedFollowTheRunningStep() throws {
        var m = try installing()
        #expect(m.stepPercent == nil)
        #expect(m.stepElapsed(now: t0) == nil)
        m.apply(.step("translate"), now: t0)
        #expect(m.stepPercent == 0)
        m.apply(.progress(37, "Translating: 3000 of 8000 functions"), now: t0.addingTimeInterval(61))
        #expect(m.stepPercent == 37)
        #expect(m.stepText == "Translating: 3000 of 8000 functions")
        #expect(m.stepElapsed(now: t0.addingTimeInterval(125)) == 125)
        m.apply(.done("translate"), now: t0.addingTimeInterval(130))
        #expect(m.stepPercent == nil)
        #expect(m.stepElapsed(now: t0.addingTimeInterval(131)) == nil)
    }

    @Test func overallBarMovesInsideALongStep() throws {
        var m = try installing()
        for id in ["clt", "disc", "copy"] { m.apply(.step(id), now: t0); m.apply(.done(id), now: t0) }   // 24 of 100
        m.apply(.step("translate"), now: t0)                                                              // weight 22
        var last = m.overall
        for n in stride(from: 5, through: 100, by: 5) {
            m.apply(.progress(n, nil), now: t0)
            #expect(m.overall > last)
            last = m.overall
        }
        #expect(abs(last - 0.46) < 0.0001)
    }

    @Test func clockText() {
        #expect(InstallerModel.clock(0) == "0 s")
        #expect(InstallerModel.clock(59.9) == "59 s")
        #expect(InstallerModel.clock(60) == "1 min 00 s")
        #expect(InstallerModel.clock(185) == "3 min 05 s")
        #expect(InstallerModel.clock(-4) == "0 s")
    }

    @Test func detailsShowStepsAndLogLinesWhileRunningAndAfterwards() throws {
        var m = try installing()
        m.apply(.step("translate"), now: t0)
        m.apply(.progress(10, "text only"), now: t0)
        m.apply(.log("Disassembling the program"), now: t0)
        m.apply(.log("  [501/8000] Translating sub_00012345..."), now: t0)
        #expect(m.log == ["Step: Translate the game code to C", "Disassembling the program", "  [501/8000] Translating sub_00012345..."])
        m.apply(.done("translate"), now: t0.addingTimeInterval(90))
        #expect(m.log.last == "Done: Translate the game code to C (90 s)")
        // the lines stay after the run ended, on Done and on Failed
        m.runEnded(.success, now: t0.addingTimeInterval(91))
        #expect(m.screen == .done)
        #expect(m.log.count == 4)
    }

    @Test func detailsStayAfterAFailure() throws {
        var m = try installing()
        m.apply(.step("compile"), now: t0)
        m.apply(.log("Compiled 100 of 800 files"), now: t0)
        m.apply(.error("The game code could not be compiled."), now: t0)
        m.runEnded(.failed("x"), now: t0)
        m.rollbackFinished()
        #expect(m.screen == .failed)
        #expect(m.log.contains("Compiled 100 of 800 files"))
        #expect(m.detailsText().contains("Compiled 100 of 800 files"))
    }

    @Test func logKeepsOnlyTheNewestLines() throws {
        var m = try installing()
        for i in 0..<(InstallerModel.logLimit + 50) { m.apply(.log("line \(i)"), now: t0) }
        #expect(m.log.count == InstallerModel.logLimit)
        #expect(m.log.first == "line 50")
        #expect(m.log.last == "line \(InstallerModel.logLimit + 49)")
    }

    @Test func tryAgainClearsTheOldLogAndProgress() throws {
        var m = try installing()
        m.apply(.step("compile"), now: t0); m.apply(.progress(40, "x"), now: t0); m.apply(.log("a"), now: t0)
        m.runEnded(.failed("boom"), now: t0); m.rollbackFinished()
        let again = m.beginInstall(now: t0.addingTimeInterval(10))
        #expect(again)
        #expect(m.log.isEmpty && m.stepPercent == nil && m.stepElapsed(now: t0) == nil)
    }
}
