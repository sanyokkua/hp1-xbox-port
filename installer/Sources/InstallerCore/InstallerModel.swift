// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

/// What an install run ended with. `failed` carries the plain message the player sees.
public enum RunOutcome: Equatable {
    case success
    case failed(String)
    case stopped
}

/// What was found in the player folder at start.
public enum ExistingInstall: Equatable {
    case none
    case manifest(Manifest)
    /// Built by the port's old installer: no install.json, only the default app and data folder are known.
    case legacy(Manifest)
    /// install.json that this installer must not touch (newer schema, or unreadable); the text says why.
    case unusable(String)
}

public enum CloseAction: Equatable {
    case quit
    case askStop
    case wait
}

/// The installer's screen logic, without any UI and without any file or process access.
/// The app and the headless runner both drive it.
public struct InstallerModel {
    public enum Screen: Equatable {
        case starting, choose, found, paths, installing, stopping, done, failed, stopped
        case alreadyInstalled, cannotManage, removing, removed
    }
    public enum Mode: String { case install, rebuild, reinstall }
    public enum StepState: Equatable { case waiting, running, done, failed }

    public struct StepStatus: Equatable, Identifiable {
        public var id: String
        public var title: String
        public var weight: Int
        public var state: StepState = .waiting
        public var seconds: Double?
        var startedAt: Date?
    }

    public struct Failure: Equatable {
        public var stepID: String?
        public var stepTitle: String?
        public var message: String
    }

    public let config: PortConfig
    /// The game this run installs, rebuilds or removes.
    public let game: PortConfig.Game
    public private(set) var screen: Screen = .starting
    public private(set) var source: String?
    public private(set) var probe: ProbeResult?
    public var targets: ResolvedTargets
    public private(set) var mode: Mode = .install
    public private(set) var steps: [StepStatus]
    public private(set) var stepText: String?
    public private(set) var log: [String] = []
    /// The most lines `log` keeps; the oldest go first. A long build can print a great many.
    public static let logLimit = 2_000
    public private(set) var failure: Failure?
    public private(set) var existing: Manifest?
    public private(set) var unusableText = ""
    public private(set) var doneSeconds = 0
    public private(set) var leftovers: [String] = []
    public private(set) var removedSaves = false
    /// Why the last Remove changed nothing (the game runs); shown on the Already installed screen.
    public private(set) var removeRefusal: String?
    public private(set) var isLegacy = false
    /// The run failed after its last step: its files stay in place (see SessionEvent.filesKept), nothing was removed.
    public private(set) var filesKept = false

    public var openAfter = true
    public var showInfo = false
    public var removeSaves = false
    public private(set) var askingStop = false
    public private(set) var askingCancel = false
    public private(set) var askingRemove = false

    private var current: (id: String, percent: Int)?
    private var currentStarted: Date?
    private var pending: RunOutcome = .stopped
    private var startedAt = Date()

    /// `game` defaults to the config's first game (the only one in a schema 1 config).
    public init(config: PortConfig, game: PortConfig.Game? = nil, targets: ResolvedTargets) {
        self.config = config
        self.game = game ?? config.games[0]
        self.targets = targets
        steps = config.steps.map { StepStatus(id: $0.id, title: $0.title, weight: $0.weight) }
    }

    // MARK: start, choose, found, paths

    public mutating func start(existing found: ExistingInstall) {
        switch found {
        case .none: screen = .choose
        case .legacy(let m): existing = m; targets = m.targets; isLegacy = true; screen = .alreadyInstalled
        case .manifest(let m): existing = m; targets = m.targets; screen = .alreadyInstalled
        case .unusable(let why): unusableText = why; screen = .cannotManage
        }
    }

    public mutating func chose(source: String, probe: ProbeResult) {
        guard screen == .choose || screen == .found else { return }
        self.source = source; self.probe = probe; screen = .found
    }

    @discardableResult
    public mutating func proceed() -> Bool {
        guard screen == .found, probe?.canContinue == true else { return false }
        screen = .paths
        return true
    }

    public mutating func back() {
        if screen == .paths { screen = .found } else if screen == .found { screen = .choose }
    }

    // MARK: install run

    /// From Where it goes (install), Already installed (rebuild or reinstall) or Failed (try again).
    @discardableResult
    public mutating func beginInstall(now: Date = Date()) -> Bool {
        switch screen {
        case .paths:
            guard probe?.canContinue == true else { return false }
            mode = .install
        case .alreadyInstalled:
            mode = installerIsNewer ? .rebuild : .reinstall
        case .failed:
            break          // same mode as before
        default: return false
        }
        askingCancel = false
        failure = nil; log = []; stepText = nil; current = nil; currentStarted = nil; filesKept = false
        for i in steps.indices { steps[i].state = .waiting; steps[i].seconds = nil; steps[i].startedAt = nil }
        startedAt = now
        screen = .installing
        return true
    }

    public mutating func apply(_ line: ProtocolLine, now: Date = Date()) {
        guard screen == .installing else { return }
        switch line {
        case .step(let id):
            guard let i = index(id) else { append("(unknown step) \(id)"); return }
            steps[i].state = .running; steps[i].startedAt = now
            current = (id, 0); currentStarted = now; stepText = nil
            if !canStop { askingStop = false }          // the last step is not stopped: an open question goes
            append("Step: \(steps[i].title)")
        case .progress(let n, let text):
            if let c = current { current = (c.id, n) }
            if let text { stepText = text }
        case .done(let id):
            guard let i = index(id) else { append("(unknown step) \(id)"); return }
            steps[i].state = .done
            steps[i].seconds = steps[i].startedAt.map { now.timeIntervalSince($0) }
            append("Done: \(steps[i].title) (\(Int((steps[i].seconds ?? 0).rounded())) s)")
            if current?.id == id { current = nil; currentStarted = nil; stepText = nil }
        case .error(let message):
            append(message)
            if let c = current, let i = index(c.id) { steps[i].state = .failed }
            failure = Failure(stepID: current?.id, stepTitle: current.flatMap { index($0.id) }.map { steps[$0].title }, message: message)
        case .log(let text): append(text)
        case .created: break
        }
    }

    private mutating func append(_ text: String) {
        log.append(text)
        if log.count > Self.logLimit { log.removeFirst(log.count - Self.logLimit) }
    }

    /// The script exited (or was killed). Failure and stop both go through undoing first.
    public mutating func runEnded(_ outcome: RunOutcome, now: Date = Date()) {
        // a success or a failure also from Stopping: the script outlived a late Stop (a stopped run ends .stopped)
        guard screen == .installing || (screen == .stopping && outcome != .stopped) else { return }
        switch outcome {
        case .success:
            doneSeconds = Int(now.timeIntervalSince(startedAt).rounded())
            screen = .done
        case .failed(let message):
            if failure == nil {
                failure = Failure(stepID: current?.id, stepTitle: current.flatMap { index($0.id) }.map { steps[$0].title }, message: message)
                if let c = current, let i = index(c.id) { steps[i].state = .failed }
            }
            pending = outcome
            screen = .stopping
        case .stopped:
            pending = .stopped
            screen = .stopping
        }
    }

    public mutating func keptFiles() { if screen == .installing || screen == .stopping { filesKept = true } }

    public mutating func rollbackFinished() {
        guard screen == .stopping else { return }
        if case .failed = pending { screen = .failed } else { screen = .stopped }
    }

    // MARK: stop, cancel, close

    /// Stop is offered while the install runs, but not in its last step (the swap and the settings move: an upgrade
    /// that takes effect there is never rolled back half way, docs/release-and-installer.md section 2.4).
    public var canStop: Bool { screen == .installing && steps.last.map { $0.state == .waiting } ?? true }

    public mutating func askStop() { if canStop { askingStop = true } }
    public mutating func cancelStop() { askingStop = false }
    public mutating func askCancel() { if screen == .found || screen == .paths { askingCancel = true } }
    public mutating func dismissAsk() { askingStop = false; askingCancel = false; askingRemove = false }

    /// The player confirmed Stop. The run is told to stop by the caller.
    @discardableResult
    public mutating func confirmStop() -> Bool {
        guard canStop else { askingStop = false; return false }
        askingStop = false; pending = .stopped; screen = .stopping
        return true
    }

    /// Window close or Cmd+Q.
    public mutating func closeRequested() -> CloseAction {
        switch screen {
        case .installing:
            guard canStop else { return .wait }         // the last step: the app quits when it is done
            askingStop = true; return .askStop
        case .stopping, .removing: return .wait
        default: return .quit
        }
    }

    // MARK: remove

    public mutating func askRemove() { if screen == .alreadyInstalled { askingRemove = true; removeSaves = false; removeRefusal = nil } }

    public mutating func confirmRemove() {
        guard screen == .alreadyInstalled else { return }
        askingRemove = false; screen = .removing
    }

    public mutating func removeFinished(leftovers: [String]) {
        guard screen == .removing else { return }
        self.leftovers = leftovers; removedSaves = removeSaves; screen = .removed
    }

    /// Remove changed nothing: back to the installed game, with the reason.
    public mutating func removeRefused(_ why: String) {
        guard screen == .removing else { return }
        removeRefusal = why; screen = .alreadyInstalled
    }

    // MARK: derived

    public var overall: Double {
        OverallProgress.fraction(steps: config.steps, finished: Set(steps.filter { $0.state == .done }.map(\.id)), current: current)
    }

    /// The running step's own progress, 0 to 100 (nil when no step runs).
    public var stepPercent: Int? { current?.percent }

    /// Seconds the running step has been going (nil when no step runs). The screen asks again every second.
    public func stepElapsed(now: Date = Date()) -> Double? {
        currentStarted.map { max(0, now.timeIntervalSince($0)) }
    }

    /// "42 s" or "3 min 05 s".
    public static func clock(_ seconds: Double) -> String {
        let s = max(0, Int(seconds.rounded(.down)))
        return s < 60 ? "\(s) s" : "\(s / 60) min \(String(format: "%02d", s % 60)) s"
    }

    public var installerIsNewer: Bool {
        if isLegacy { return true }
        guard let m = existing, let a = SemVer(config.version), let b = SemVer(m.portVersion) else { return false }
        return a > b
    }

    public var rebuildLabel: String {
        installerIsNewer ? "Rebuild with \(config.version) (recommended)" : "Reinstall"
    }

    /// Text for "Copy details".
    public func detailsText(installerVersion: String? = nil) -> String {
        var lines = ["\(config.title) installer \(installerVersion ?? config.version)"]
        if config.isMultiGame { lines.append("Game: \(game.title)") }
        if let f = failure {
            if let t = f.stepTitle { lines.append("Step: \(t)") }
            lines.append("Problem: \(f.message)")
        }
        if let s = source { lines.append("Source: \(s)") }
        lines.append(contentsOf: log.suffix(30))
        return lines.joined(separator: "\n")
    }

    private func index(_ id: String) -> Int? { steps.firstIndex { $0.id == id } }
}
