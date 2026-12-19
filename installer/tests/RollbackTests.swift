// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import Testing
@testable import InstallerCore

struct RollbackTests {
    /// targets under a temp "player folder"; returns them and the work folder
    func setup(_ d: TempDir) -> (ResolvedTargets, String) {
        let t = ResolvedTargets(app: d.sub("Apps/G.app"), data: d.sub("player/game"),
                                saves: d.sub("player/saves"), logs: d.sub("player/logs"))
        return (t, t.data + "/work")
    }

    @Test func removesOnlyWhatWasCreatedInReverseOrder() throws {
        let d = TempDir(); let (t, work) = setup(d)
        _ = d.write("player/game/a.bin"); _ = d.write("player/game/work/x.o"); _ = d.write("Apps/G.app/run")
        let created = [t.data, work, work + "/x.o", t.data + "/a.bin", t.app, t.app + "/run"]
        let r = Rollback.perform(created: created, targets: t, work: work, saves: .rollback)
        #expect(!d.exists(t.app))
        #expect(!d.exists(work))
        #expect(!d.exists(t.data + "/a.bin"))
        #expect(r.refused.isEmpty)
        // order: a child is gone before its parent is looked at
        #expect(r.removed.first == t.app + "/run")
    }

    @Test func symlinkIsNotFollowed() throws {
        let d = TempDir(); let (t, work) = setup(d)
        let outside = d.write("outside/precious.txt", "keep me")
        try FileManager.default.createDirectory(atPath: t.data, withIntermediateDirectories: true)
        try FileManager.default.createSymbolicLink(atPath: t.data + "/link", withDestinationPath: d.sub("outside"))
        // a created path that is itself a link, and a created folder that contains a link
        try FileManager.default.createDirectory(atPath: t.app, withIntermediateDirectories: true)
        try FileManager.default.createSymbolicLink(atPath: t.app + "/inner", withDestinationPath: d.sub("outside"))
        _ = Rollback.perform(created: [t.data + "/link", t.app], targets: t, work: work, saves: .rollback)
        #expect(!d.exists(t.data + "/link"))
        #expect(!d.exists(t.app))
        #expect(d.exists(outside))
    }

    @Test func aSymlinkedTargetParentCannotEscape() throws {
        let d = TempDir(); let (t, work) = setup(d)
        let outside = d.write("outside/precious.txt")
        try FileManager.default.createDirectory(atPath: d.sub("player"), withIntermediateDirectories: true)
        // the data folder itself is a link to an outside folder
        try FileManager.default.createSymbolicLink(atPath: t.data, withDestinationPath: d.sub("outside"))
        let r = Rollback.perform(created: [t.data + "/precious.txt"], targets: t, work: work, saves: .rollback)
        #expect(d.exists(outside))
        #expect(r.refused == [t.data + "/precious.txt"])
    }

    @Test func nonEmptySavesIsKept() throws {
        let d = TempDir(); let (t, work) = setup(d)
        let save = d.write("player/saves/slot1.sav")
        _ = d.write("player/logs/x.log")
        let r = Rollback.perform(created: [t.saves, t.logs], targets: t, work: work, saves: .rollback)
        #expect(d.exists(save))
        #expect(!d.exists(t.logs))
        #expect(r.kept == [t.saves])
    }

    @Test func emptySavesIsRemoved() throws {
        let d = TempDir(); let (t, work) = setup(d)
        try FileManager.default.createDirectory(atPath: t.saves, withIntermediateDirectories: true)
        _ = Rollback.perform(created: [t.saves], targets: t, work: work, saves: .rollback)
        #expect(!d.exists(t.saves))
    }

    @Test func removeKeepsSavesUnlessAsked() throws {
        let d = TempDir(); let (t, work) = setup(d)
        let save = d.write("player/saves/slot1.sav")
        _ = Rollback.perform(created: [t.saves, t.saves + "/slot1.sav"], targets: t, work: work, saves: .keep)
        #expect(d.exists(save))
        let r = Rollback.perform(created: [t.saves, t.saves + "/slot1.sav"], targets: t, work: work, saves: .delete)
        #expect(!d.exists(t.saves))
        #expect(r.refused.isEmpty)
    }

    @Test func parentOfATargetIsNeverRemoved() throws {
        let d = TempDir(); let (t, work) = setup(d)
        let player = d.sub("player")
        _ = d.write("player/game/a.bin")
        let r = Rollback.perform(created: [player, d.sub("Apps"), d.path], targets: t, work: work, saves: .delete)
        #expect(d.exists(player + "/game/a.bin"))
        #expect(Set(r.refused) == [player, d.sub("Apps"), d.path])
    }

    @Test func dotDotPathsAreRefused() throws {
        let d = TempDir(); let (t, work) = setup(d)
        let victim = d.write("victim.txt")
        let r = Rollback.perform(created: [t.data + "/../../victim.txt"], targets: t, work: work, saves: .rollback)
        #expect(d.exists(victim))
        #expect(r.refused.count == 1)
    }

    @Test func missingPathsAreSkipped() {
        let d = TempDir(); let (t, work) = setup(d)
        let r = Rollback.perform(created: [t.app], targets: t, work: work, saves: .rollback)
        #expect(r.removed.isEmpty && r.refused.isEmpty && r.kept.isEmpty)
    }

    @Test func keptPathsInsideTheDataFolderSurviveRemoveAndRollback() throws {
        for mode in [Rollback.Saves.keep, .rollback] {
            let d = TempDir(); let (t, work) = setup(d)
            let sav = d.write("player/game/UDATA/x.sav"); _ = d.write("player/game/media/a.bin"); _ = d.write("Apps/G.app/run")
            let r = Rollback.perform(created: [t.app, t.data], targets: t, work: work, saves: mode, keep: [t.data + "/UDATA"])
            #expect(d.exists(sav))
            #expect(!d.exists(t.data + "/media"))
            #expect(!d.exists(t.app))
            #expect(r.kept == [t.data])
        }
    }

    @Test func keptPathsGoWhenSavesAreDeleted() throws {
        let d = TempDir(); let (t, work) = setup(d)
        _ = d.write("player/game/UDATA/x.sav")
        _ = Rollback.perform(created: [t.data], targets: t, work: work, saves: .delete, keep: [t.data + "/UDATA"])
        #expect(!d.exists(t.data))
    }

    @Test func aKeptPathAndTheSavesFolderAreBothProtected() throws {
        let d = TempDir()
        let t = ResolvedTargets(app: d.sub("Apps/G.app"), data: d.sub("player/game"), saves: d.sub("player/game/saves"), logs: d.sub("logs"))
        let a = d.write("player/game/UDATA/x.sav"), b = d.write("player/game/saves/s.sav"), c = d.write("player/game/junk")
        _ = Rollback.perform(created: [t.data], targets: t, work: t.work, saves: .keep, keep: [t.data + "/UDATA"])
        #expect(d.exists(a) && d.exists(b) && !d.exists(c))
    }
}
