// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import CryptoKit

public enum SessionEvent {
    case line(ProtocolLine)
    case ended(RunOutcome)
    case rollbackFinished
    /// Sent before `ended(.failed)` when the failure came after the last step: the new files stay in place, nothing is
    /// rolled back (the record of the install could not be written).
    case filesKept
}

public struct InstallRequest {
    public var mode: InstallerModel.Mode
    public var source: String?
    public var probe: ProbeResult?
    public var targets: ResolvedTargets
    public init(mode: InstallerModel.Mode, source: String?, probe: ProbeResult?, targets: ResolvedTargets) {
        self.mode = mode; self.source = source; self.probe = probe; self.targets = targets
    }
}

/// `<PREFIX>_INSTALL_DIR` and `<PREFIX>_DATA_DIR` (headless runs and tests). They win over the default targets
/// and over the targets an earlier install recorded, for every action.
public struct TargetOverrides: Equatable {
    public var installDir: String?
    public var dataDir: String?
    public static let none = TargetOverrides()
    public init(installDir: String? = nil, dataDir: String? = nil) { self.installDir = installDir; self.dataDir = dataDir }
    /// From the environment; an empty value is no override.
    public init(prefix: String, env: [String: String]) {
        func v(_ key: String) -> String? { env[prefix + "_" + key].flatMap { $0.isEmpty ? nil : $0 } }
        self.init(installDir: v("INSTALL_DIR"), dataDir: v("DATA_DIR"))
    }

    public func apply(to t: ResolvedTargets) -> ResolvedTargets {
        var t = t
        if let dir = installDir { t.app = URL(fileURLWithPath: dir).appendingPathComponent(URL(fileURLWithPath: t.app).lastPathComponent).path }
        if let dir = dataDir { t.data = dir }
        return t
    }
}

/// Remove was asked for a record that belongs to another install.
public struct AnotherInstall: LocalizedError {
    let why: String
    public var errorDescription: String? { why }
}

/// The file and process side of the installer for one game: probe, run the install script, keep the manifest,
/// roll back, remove. Blocking calls; the app runs them on a background queue.
/// Every path it reads or deletes comes from `game`, so a session never touches another game's folders.
public final class InstallerSession {
    public let config: PortConfig
    public let game: PortConfig.Game
    public let resources: URL
    public let home: URL
    /// Extra variables for the probe and the install script (tests only; the player's run adds none).
    public let extraEnvironment: [String: String]
    public let overrides: TargetOverrides
    /// The player's own home folder. With another `home` the app may not go to /Applications; nil switches that
    /// check off (the unit tests of the session itself).
    public let realHome: String?

    private let lock = NSLock()
    private var runner: ProcessRunner?
    private var stopRequested = false
    /// The last step (the swap and the settings move) has started: a Stop is no longer taken (see `requestStop`).
    private var committing = false

    /// `game` defaults to the config's first game (the only one in a schema 1 config).
    public init(config: PortConfig, game: PortConfig.Game? = nil, resources: URL, home: URL,
                extraEnvironment: [String: String] = [:], overrides: TargetOverrides = .none, realHome: String? = nil) {
        self.config = config; self.game = game ?? config.games[0]; self.resources = resources; self.home = home; self.extraEnvironment = extraEnvironment
        self.overrides = overrides; self.realHome = realHome
    }

    /// The session of a run by the player, the same for the window and headless: the folder overrides come from
    /// `env`, and the /Applications check is on.
    public static func forRun(config: PortConfig, game: PortConfig.Game? = nil, resources: URL, home: URL,
                              env: [String: String], realHome: String, extraEnvironment: [String: String] = [:]) -> InstallerSession {
        InstallerSession(config: config, game: game, resources: resources, home: home, extraEnvironment: extraEnvironment,
                         overrides: TargetOverrides(prefix: config.prefix, env: env), realHome: realHome)
    }

    // MARK: another HOME

    /// A run with another HOME (a test) must not reach the real /Applications. A plain message when `app` is in it.
    public func applicationsRefusal(app: String) -> String? {
        guard let realHome, PathGuard.normalize(home.path) != PathGuard.normalize(realHome),
              PathGuard.normalize(app).lowercased().hasPrefix("/applications/") else { return nil }
        return "This run uses another HOME, but the app is in /Applications. Set \(config.prefix)_INSTALL_DIR."
    }

    /// The same for the app folder this run would use: the earlier install's, else the default of a new one.
    public func applicationsRefusal() -> String? {
        switch existingInstall() {
        case .manifest(let m), .legacy(let m): return applicationsRefusal(app: m.targets.app)
        case .none: return applicationsRefusal(app: defaultTargets().app)
        case .unusable: return nil       // nothing runs on it
        }
    }

    /// What a run starts from: the earlier install, or why the game cannot be used.
    public func startState() -> ExistingInstall {
        applicationsRefusal().map { .unusable($0) } ?? existingInstall()
    }

    public var playerFolder: URL { game.playerFolder(home: home) }
    public var manifestURL: URL { playerFolder.appendingPathComponent("install.json") }
    public var pathsIniURL: URL { playerFolder.appendingPathComponent("paths.ini") }
    public var kitURL: URL { resources.appendingPathComponent("kit") }

    public func defaultTargets() -> ResolvedTargets {
        overrides.apply(to: game.resolvedTargets(home: home, applicationsWritable: FileManager.default.isWritableFile(atPath: "/Applications")))
    }

    public func existingInstall() -> ExistingInstall {
        guard FileManager.default.fileExists(atPath: manifestURL.path) else {
            return legacyInstalled() ? .legacy(legacyManifest(defaultTargets())) : .none
        }
        do {
            var m = try Manifest.read(from: manifestURL)
            // the record as written: an override would hide where it points
            if let why = anotherInstallsRecord(m) { return .unusable(why) }
            m.targets = overrides.apply(to: m.targets)
            return .manifest(m)
        }
        catch ManifestError.newerSchema { return .unusable("\(game.title) was installed by a newer installer. Open that installer to change it.") }
        catch { return .unusable("The record of the earlier install could not be read. Nothing was changed.") }
    }

    // MARK: a copied record

    /// install.json holds absolute paths: in a copy of a player folder (or of a whole HOME) they name the original's
    /// files. A plain message when `m` is such a copy's record, else nil. A moved or renamed folder is not a copy:
    /// the folder it was written in is gone. While that folder is there, even with only saves left, it is protected.
    private func anotherInstallsRecord(_ m: Manifest) -> String? {
        let original: String?
        if let recorded = m.playerFolder {
            original = isAnotherFolder(recorded) ? recorded : nil
        } else {
            // Earlier releases recorded no folder. A target gives it away when it lies in another HOME's player
            // folder (".../Application Support/<title>"; only its saves may be left), or in a folder with a record of
            // this game. The title alone is not enough: a player may name a folder on another disk after the game.
            let ending = "/" + playerFolder.pathComponents.suffix(2).joined(separator: "/").lowercased()
            original = [m.targets.data, m.targets.saves, m.targets.logs, m.targets.app].lazy.compactMap { target in
                sequence(first: PathGuard.normalize(target)) { $0 == "/" ? nil : ($0 as NSString).deletingLastPathComponent }
                    .first {
                        ($0.lowercased().hasSuffix(ending) || self.holdsRecordOfThisGame($0)) && self.isAnotherFolder($0)
                    }
            }.first
        }
        return original.map {
            // without install.json the file of an old installer would still count as an install, at the default places
            var delete = "the file \(manifestURL.path)"
            if let l = game.legacyInstall, legacyInstalled() { delete = "the files \(manifestURL.path) and \(game.expand(l.marker, home: home))" }
            return "\(game.title) here is a copy: its record belongs to the folder \($0), which is still there. Changing the copy would change the files in that folder. Nothing was changed. To set this copy up on its own, delete \(delete) and run the installer again. For the app, game data and saves choose places the original does not use."
        }
    }

    /// `folder` exists and is not this player folder. The file system says whether two paths are one folder, so links
    /// and letter case do not matter.
    private func isAnotherFolder(_ folder: String) -> Bool {
        var there = stat(), here = stat()
        guard stat(folder, &there) == 0, (there.st_mode & S_IFMT) == S_IFDIR else { return false }
        guard stat(playerFolder.path, &here) == 0 else { return true }
        return (there.st_dev, there.st_ino) != (here.st_dev, here.st_ino)
    }

    private func holdsRecordOfThisGame(_ folder: String) -> Bool {
        struct Head: Decodable { var title: String }
        guard let data = FileManager.default.contents(atPath: folder + "/install.json") else { return false }
        return (try? JSONDecoder().decode(Head.self, from: data))?.title == game.title
    }

    // MARK: old installer

    private func legacyInstalled() -> Bool {
        guard let l = game.legacyInstall else { return false }
        let path = game.expand(l.marker, home: home)
        var st = stat()
        guard lstat(path, &st) == 0, (st.st_mode & S_IFMT) == S_IFREG else { return false }
        guard let want = l.sha1?.lowercased(), !want.isEmpty else { return true }
        guard let h = try? FileHandle(forReadingFrom: URL(fileURLWithPath: path)) else { return false }
        defer { try? h.close() }
        var sha = Insecure.SHA1()
        while let chunk = try? h.read(upToCount: 1 << 20), !chunk.isEmpty { sha.update(data: chunk) }
        return sha.finalize().map { String(format: "%02x", $0) }.joined() == want
    }

    /// There is no record of what the old installer made, so only the app and the game data are listed.
    private func legacyManifest(_ t: ResolvedTargets) -> Manifest {
        Manifest(title: game.title, portVersion: "earlier installer", installerVersion: "earlier installer", installedAt: "",
                 source: .init(path: "", hash: "", region: ""), targets: t, created: [t.app, t.data])
    }

    // MARK: probe

    public func probe(source: String) -> ProbeResult {
        let exe = resolve(config.probe)
        var out: [String] = []
        let code: Int32
        do {
            code = try ProcessRunner().run(executable: exe, arguments: [source], environment: baseEnvironment(),
                                           onStdout: { out.append($0) })
        } catch { return .unreadable("The disc check could not start.") }
        guard code == 0, let r = try? ProbeResult.decode(Data(out.joined(separator: "\n").utf8)) else {
            return .unreadable("The disc check did not give an answer. The file may be damaged or of a type this port cannot read.")
        }
        return r
    }

    // MARK: install

    /// Runs the install script and, on stop or failure, rolls back. `sink` is called from this thread,
    /// in order; for `CREATED` lines the manifest is already written when the sink sees the line.
    public func install(_ request: InstallRequest, sink: (SessionEvent) -> Void) -> RunOutcome {
        let fm = FileManager.default
        let t = request.targets
        if let m = try? Manifest.read(from: manifestURL), let why = anotherInstallsRecord(m) {
            sink(.ended(.failed(why))); sink(.rollbackFinished); return .failed(why)
        }
        // an existing install keeps the places it has, so this is looked at for a new one only
        if let why = t.overlap() ?? otherGamesOverlap(t) ?? (request.mode == .install ? savesInOwnFolder(t) : nil) { sink(.ended(.failed(why))); sink(.rollbackFinished); return .failed(why) }
        // the folders the targets sit in belong to the player's Mac: made here, never recorded, never removed
        for p in [t.app, t.data, t.saves, t.logs] {
            try? fm.createDirectory(at: URL(fileURLWithPath: p).deletingLastPathComponent(), withIntermediateDirectories: true)
        }
        var previous: Manifest? = request.mode == .install ? nil : (try? Manifest.read(from: manifestURL))
        // a rebuild of a game the old installer made: start from its two known paths; a failure must not leave an install.json
        let legacy = request.mode != .install && previous == nil
        if legacy { previous = legacyManifest(request.targets) }
        let source = request.source ?? previous?.source.path ?? ""
        var manifest = previous ?? Manifest(
            title: game.title, portVersion: config.version, installerVersion: config.version, installedAt: Self.now(),
            source: .init(path: source, hash: request.probe?.hash?.value ?? "", region: request.probe?.region ?? ""),
            targets: t, created: [])
        manifest.targets = t
        manifest.playerFolder = playerFolder.path
        let before = manifest.created.count
        // paths this run announced inside PORT_WORK, also when an earlier run had announced them (see `undo`)
        var workAnnounced: [String] = []
        let guardian = PathGuard(roots: t.roots)

        // A Stop asked for before this point (the window switched to Installing a moment ago) is kept: the new runner
        // stops at its spawn. The flags are cleared when the run ends, so the next run starts clean.
        lock.lock(); let runner = ProcessRunner(); self.runner = runner; if stopRequested { runner.stop() }; lock.unlock()
        defer { lock.lock(); stopRequested = false; committing = false; self.runner = nil; lock.unlock() }
        let lastStep = config.steps.last?.id
        var lastDone = false

        do { try Manifest.atomicWrite(try encode(manifest), to: manifestURL) }
        catch { return fail("The record of this install could not be written in \(playerFolder.path).", t, manifest, before, workAnnounced, previous, legacy, sink) }

        // the install log: written to, never rolled back, so "Show log" works after a failure
        let logsExisted = fm.fileExists(atPath: t.logs)
        try? fm.createDirectory(atPath: t.logs, withIntermediateDirectories: true)
        let logPath = t.logs + "/install-" + Self.stamp() + ".log"
        fm.createFile(atPath: logPath, contents: nil)
        let logFile = FileHandle(forWritingAtPath: logPath)
        let logLock = NSLock()
        func writeLog(_ s: String) { logLock.lock(); logFile?.write(Data((s + "\n").utf8)); logLock.unlock() }
        writeLog("installer \(config.version), \(game.title), mode \(request.mode.rawValue)")
        self.logPath = logPath

        var env = baseEnvironment()
        env["PORT_SOURCE"] = source
        env["PORT_APP"] = t.app; env["PORT_DATA"] = t.data; env["PORT_SAVES"] = t.saves; env["PORT_LOGS"] = t.logs
        env["PORT_KIT"] = kitURL.path; env["PORT_WORK"] = t.work
        if !game.id.isEmpty { env["PORT_GAME"] = game.id }
        env["PORT_KEEP"] = (game.legacyInstall?.keep ?? []).joined(separator: "\n")
        env["PORT_MODE"] = request.mode.rawValue; env["PORT_JOBS"] = String(DiskInfo.jobs())

        var lastError: String?
        var aborted = false
        var exit: Int32 = -1
        do {
            exit = try runner.run(executable: resolve(config.install), environment: env, onStdout: { raw in
                writeLog(raw)
                let line = ProtocolLine.parse(raw)
                switch line {
                case .created(let path):
                    guard guardian.isAllowed(path) else {
                        let msg = "The install script tried to write outside the folders it may use: \(path)"
                        writeLog("ERROR " + msg)
                        lastError = msg; aborted = true
                        sink(.line(.error(msg)))
                        runner.stop()
                        return
                    }
                    manifest.addCreated(path)
                    // PORT_WORK itself counts too: a rebuild's rollback must not leave the build folder behind
                    let announced = PathGuard.normalize(path), work = PathGuard.normalize(t.work)
                    if announced == work || announced.hasPrefix(work + "/") { workAnnounced.append(path) }
                    try? Manifest.atomicWrite(try encode(manifest), to: manifestURL)
                case .error(let msg):
                    lastError = msg
                case .step(let id) where id == lastStep:
                    // From here the script puts the new app in place (it ignores SIGTERM there): a Stop now would roll
                    // back the record of an upgrade that took effect. A Stop that came just before is outlived
                    // (the script ignores the SIGTERM), so its SIGKILL is called off and the run may finish.
                    lock.lock(); committing = true; runner.cancelKill(); lock.unlock()
                case .done(let id) where id == lastStep:
                    lastDone = true
                default: break
                }
                if !aborted { sink(.line(line)) }
            }, onStderr: { writeLog("stderr: " + $0) })
        } catch {
            lastError = "The install script could not start. This installer may be damaged."
        }
        try? logFile?.close()

        // A run that reached its end is a success, also after a Stop it outlived: its files are in place.
        let clean = exit == 0 && lastError == nil && !aborted
        lock.lock(); let stopped = stopRequested && !(clean && lastDone); lock.unlock()
        if stopped {
            sink(.ended(.stopped))
            undo(t, manifest, before, workAnnounced, previous, legacy, sink)
            return .stopped
        }
        if clean {
            if !logsExisted { manifest.addCreated(t.logs) }
            manifest.addCreated(logPath)
            manifest.portVersion = config.version; manifest.installerVersion = config.version
            manifest.installedAt = Self.now()
            do {
                try Manifest.atomicWrite(try encode(manifest), to: manifestURL)
                try Manifest.atomicWrite(Data(manifest.pathsIni().utf8), to: pathsIniURL)
            } catch {
                let msg = "The record of this install could not be written in \(playerFolder.path)."
                // A rebuild over a recorded install: the new app and the moved settings are in place, and a rollback
                // would put the earlier record back over them. Nothing is undone; the next run writes the record.
                // A first install (or one over the old installer's) rolls back as any failure: nothing stays.
                guard previous != nil, !legacy else { return fail(msg, t, manifest, before, workAnnounced, previous, legacy, sink) }
                let kept = "\(game.title) is installed, but the record of the install could not be written in \(playerFolder.path). Run the installer again to write it."
                sink(.filesKept); sink(.ended(.failed(kept))); sink(.rollbackFinished)
                return .failed(kept)
            }
            sink(.ended(.success))
            return .success
        }
        return fail(lastError ?? "The install script stopped with an error (code \(exit)). The install log has the details.",
                    t, manifest, before, workAnnounced, previous, legacy, sink)
    }

    /// Path of the newest install log (for Show log).
    public private(set) var logPath: String?

    /// Safe from any thread. The running install ends as stopped and is rolled back. Not taken (false) once the last
    /// step runs: that step makes the upgrade take effect and is never cut off half way.
    @discardableResult
    public func requestStop() -> Bool {
        lock.lock(); defer { lock.unlock() }   // the signal goes under the lock too: never after the last step began
        if committing { return false }
        stopRequested = true
        runner?.stop()
        return true
    }

    private func fail(_ message: String, _ t: ResolvedTargets, _ m: Manifest, _ before: Int, _ workAnnounced: [String], _ previous: Manifest?, _ legacy: Bool,
                      _ sink: (SessionEvent) -> Void) -> RunOutcome {
        sink(.ended(.failed(message)))
        undo(t, m, before, workAnnounced, previous, legacy, sink)
        return .failed(message)
    }

    /// Deletes what this run created. A first install loses install.json and paths.ini too; a rebuild gets
    /// its earlier manifest back.
    ///
    /// Which paths: the manifest entries added by this run, plus every path this run announced inside PORT_WORK.
    /// A rebuild's `CREATED` for a path that an earlier run already listed (the app folder, or a leftover in PORT_WORK)
    /// adds nothing new to the manifest, so it must not delete what the player already had: the earlier app stays.
    /// Work files are only build leftovers, so those go even when an earlier run listed them.
    private func undo(_ t: ResolvedTargets, _ m: Manifest, _ before: Int, _ workAnnounced: [String], _ previous: Manifest?, _ legacy: Bool, _ sink: (SessionEvent) -> Void) {
        let again = workAnnounced.filter { !m.created.dropFirst(before).contains($0) }
        _ = Rollback.perform(created: again + Array(m.created.dropFirst(before)), targets: t, work: t.work, saves: .rollback,
                                 keep: game.keepPaths(data: t.data))
        if let previous, !legacy { try? Manifest.atomicWrite(try encode(previous), to: manifestURL) }
        else {
            try? FileManager.default.removeItem(at: manifestURL)
            try? FileManager.default.removeItem(at: pathsIniURL)
        }
        sink(.rollbackFinished)
    }

    // MARK: remove

    /// Removes everything in the manifest. Saves go only when asked. install.json goes last.
    /// Returns what was left (for example a saves folder that is not empty).
    /// Throws GameRunning, with nothing changed, while the game runs: it writes its saves and settings on quit.
    /// Throws AnotherInstall, with nothing changed, for the record of a copied player folder.
    public func remove(_ m: Manifest, deleteSaves: Bool) throws -> [String] {
        // the record on disk: `m` may carry overridden targets
        if let why = anotherInstallsRecord((try? Manifest.read(from: manifestURL)) ?? m) { throw AnotherInstall(why: why) }
        if RunningPrograms.any(inApp: m.targets.app) { throw GameRunning(title: game.title) }
        // The game writes its saves after the install, so they are never in the record: with the tick the saves
        // folder is added here (legacy or not). Logs and other files of the player stay.
        let list = m.created + (deleteSaves ? [m.targets.saves] : [])
        let r = Rollback.perform(created: list, targets: m.targets, work: m.targets.work,
                                 saves: deleteSaves ? .delete : .keep, keep: game.keepPaths(data: m.targets.data))
        // The game's own folders in the player folder (docs/project-structure.md): the shader cache always goes,
        // settings (player/) and the install script's pending migration mark (migrate.pending: the saves and settings
        // it would still move) only with the tick. Fixed names, never a target the player chose.
        let fm = FileManager.default
        // An older install allowed the saves in cache/, or the game folder, which may hold saves of 0.1.x.
        let cache = !deleteSaves && [m.targets.saves, m.targets.data].contains { isIn("cache", $0) } ? [] : ["cache"]
        for name in cache + (deleteSaves ? ["player", "migrate.pending", "migrate.pending.tmp"] : []) {
            try? fm.removeItem(at: playerFolder.appendingPathComponent(name))
        }
        try? fm.removeItem(at: pathsIniURL)
        try? fm.removeItem(at: manifestURL)
        // the player folder itself goes only when nothing is left in it (rmdir refuses a folder that is not empty)
        _ = playerFolder.withUnsafeFileSystemRepresentation { $0.map { rmdir($0) } }
        return r.kept + r.refused
    }

    /// The saves are the one target Remove leaves behind, so they must not be in a folder of the player folder that this
    /// installer, or a game's migration, deletes or writes by name. A plain message when they are, else nil.
    public func savesInOwnFolder(_ t: ResolvedTargets) -> String? {
        ["build", "cache", "player"].first { isIn($0, t.saves) }.map {
            "The installer uses the folder \(playerFolder.path)/\($0) itself, so the saves cannot be in it. Choose a different place."
        }
    }

    private func isIn(_ name: String, _ path: String) -> Bool {
        let folder = PathGuard.normalize(playerFolder.appendingPathComponent(name).path)
        return (PathGuard.normalize(path) + "/").lowercased().hasPrefix((folder + "/").lowercased())   // most Mac disks ignore case
    }

    // MARK: every game

    /// A plain message when a target is the same as, inside, or around another game's player folder or recorded
    /// targets: then this game's install, rollback or Remove could reach that game's files. nil when they are apart.
    public func otherGamesOverlap(_ t: ResolvedTargets) -> String? {
        let mine = [("app", t.app), ("game data", t.data), ("saves", t.saves), ("logs", t.logs)]
        for other in config.games where other != game {
            var theirs = [other.playerFolder(home: home).path]
            switch InstallerSession(config: config, game: other, resources: resources, home: home).existingInstall() {
            case .manifest(let m), .legacy(let m): theirs += [m.targets.app, m.targets.data, m.targets.saves, m.targets.logs]
            default: break
            }
            for (name, path) in mine {
                let a = PathGuard.normalize(path)
                for p in theirs {
                    let b = PathGuard.normalize(p)
                    if a == b || a.hasPrefix(b + "/") || b.hasPrefix(a + "/") {
                        return "The \(name) folder \(path) overlaps the folders of \(other.title). Choose a different place."
                    }
                }
            }
        }
        return nil
    }

    /// Each game of the config with what is installed of it, in the config's order.
    public static func installs(config: PortConfig, resources: URL, home: URL,
                                overrides: TargetOverrides = .none) -> [(game: PortConfig.Game, existing: ExistingInstall)] {
        config.games.map { g in
            (g, InstallerSession(config: config, game: g, resources: resources, home: home, overrides: overrides).existingInstall())
        }
    }

    // MARK: helpers

    private func resolve(_ rel: String) -> String { resources.appendingPathComponent(rel).standardizedFileURL.path }

    private func baseEnvironment() -> [String: String] {
        var e = ["PATH": "/usr/bin:/bin:/usr/sbin:/sbin:/usr/local/bin", "HOME": home.path, "LANG": "en_US.UTF-8"]
        let process = ProcessInfo.processInfo.environment
        for k in ["USER", "TMPDIR"] { if let v = process[k] { e[k] = v } }
        return e.merging(extraEnvironment) { _, new in new }
    }

    private func encode(_ m: Manifest) throws -> Data {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        return try enc.encode(m)
    }

    private static func now() -> String { ISO8601DateFormatter().string(from: Date()) }

    private static func stamp() -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX"); f.dateFormat = "yyyyMMdd-HHmmss"
        return f.string(from: Date())
    }
}
