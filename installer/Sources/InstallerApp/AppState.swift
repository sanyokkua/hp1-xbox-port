// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import AppKit
import InstallerCore
import UniformTypeIdentifiers

/// Glue between the screens and InstallerCore: runs the probe and the install on a background queue and
/// feeds what happens into the model on the main queue. Used from the main thread only.
final class AppState: ObservableObject {
    static var shared: AppState!

    @Published var model: InstallerModel
    @Published var probing = false
    @Published var dropTargeted = false  // SwiftUI's @State macro is not available with the Command Line Tools
    @Published var chooseError: String?
    @Published var removeSizes: [(label: String, bytes: Int64)] = []
    @Published var notice: String?
    @Published var freeBytes: Int64?
    @Published var showDetails = false   // "Show details" on the installing, done and failed screens

    /// With several games: the installed games, and whether the list of them is on screen.
    @Published var installs: [(game: PortConfig.Game, existing: ExistingInstall)] = []
    @Published var showList = false

    /// The game being installed, rebuilt or removed: its session and model are swapped together (`select`).
    private(set) var session: InstallerSession
    let config: PortConfig
    let resources: URL
    let home: URL
    let changelog: String
    private var quitWhenStopped = false

    init(config: PortConfig, resources: URL, home: URL) {
        self.config = config; self.resources = resources; self.home = home
        session = Self.makeSession(config, config.games[0], resources, home)
        model = InstallerModel(config: config, targets: session.defaultTargets())
        changelog = (try? String(contentsOf: resources.appendingPathComponent("CHANGELOG.md"), encoding: .utf8)) ?? ""
        startAgain()
    }

    // MARK: games

    private static func makeSession(_ config: PortConfig, _ game: PortConfig.Game, _ resources: URL, _ home: URL) -> InstallerSession {
        InstallerSession.forRun(config: config, game: game, resources: resources, home: home,
                                env: ProcessInfo.processInfo.environment, realHome: HeadlessRunner.systemHome())
    }

    /// The start of a new install: Choose, or why the game cannot be used.
    private func startNew() {
        model.start(existing: session.applicationsRefusal(app: session.defaultTargets().app).map { .unusable($0) } ?? .none)
    }

    /// A fresh session and model for `game`; the model still has to be started.
    private func select(_ game: PortConfig.Game) {
        session = Self.makeSession(config, game, resources, home)
        model = InstallerModel(config: config, game: game, targets: session.defaultTargets())
    }

    /// One game of the list: its Already installed screen, then Rebuild, Remove or Info on it.
    func manage(_ game: PortConfig.Game, then action: String) {
        select(game)
        model.start(existing: session.startState())
        showList = false
        switch action {
        case "rebuild": install()
        case "remove": askRemove()
        default: model.showInfo = true
        }
    }

    func installAnother() {
        select(config.games[0])
        startNew()
        showList = false
    }

    // MARK: choose

    /// A disc can be chosen only on the Choose and What we found screens, one at a time (a drop while the probe runs is
    /// ignored), so a late answer can never swap the game under a running install.
    private var canChoose: Bool { !probing && !showList && (model.screen == .choose || model.screen == .found) }

    func choose(_ url: URL) {
        guard canChoose else { return }
        chooseError = nil
        var isDir: ObjCBool = false
        FileManager.default.fileExists(atPath: url.path, isDirectory: &isDir)
        if isDir.boolValue {
            if !config.accepts.folders { chooseError = "This installer needs a disc image, not a folder."; return }
        } else if !config.accepts.extensions.contains(url.pathExtension.lowercased()) {
            let list = config.accepts.extensions.map { ".\($0)" }.joined(separator: ", ")
            chooseError = "That kind of file cannot be used. Accepted: \(list)\(config.accepts.folders ? ", or a folder" : "")."
            return
        }
        probing = true
        DispatchQueue.global().async { [session] in
            let result = session.probe(source: url.path)
            DispatchQueue.main.async {
                self.probing = false
                self.found(source: url.path, probe: result)
            }
        }
    }

    /// The probe's game picks the session: its targets, its player folder. A game that is installed already
    /// goes to its Already installed screen.
    private func found(source: String, probe: ProbeResult) {
        guard !showList, model.screen == .choose || model.screen == .found else { return }
        var probe = probe
        if probe.canContinue {
            if let g = config.game(for: probe) {
                if g != model.game { select(g); model.start(existing: .none) }
                let existing = session.startState()
                if existing != .none {
                    model.start(existing: existing)
                    notice = "\(g.title) is already installed."
                    return
                }
            } else {
                probe = .unreadable("The disc check named a game this installer does not know (\(probe.gameId)). This installer may be damaged.")
            }
        }
        model.chose(source: source, probe: probe)
    }

    func openChoosePanel() {
        let panel = NSOpenPanel()
        panel.message = "Choose your disc image or game folder"
        panel.canChooseFiles = true
        panel.canChooseDirectories = config.accepts.folders
        panel.allowsMultipleSelection = false
        panel.allowedContentTypes = config.accepts.extensions.compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK, let url = panel.url { choose(url) }
    }

    func handleDrop(_ providers: [NSItemProvider]) -> Bool {
        guard let p = providers.first(where: { $0.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier) }) else { return false }
        p.loadItem(forTypeIdentifier: UTType.fileURL.identifier) { item, _ in
            guard let data = item as? Data, let url = URL(dataRepresentation: data, relativeTo: nil) else { return }
            DispatchQueue.main.async { self.choose(url) }
        }
        return true
    }

    // MARK: paths

    func refreshFree() { freeBytes = DiskInfo.freeBytes(at: model.targets.data) }

    func change(_ key: String) {
        let panel = NSOpenPanel()
        panel.canChooseFiles = false; panel.canChooseDirectories = true; panel.canCreateDirectories = true
        panel.message = "Choose a folder"
        guard panel.runModal() == .OK, let dir = panel.url else { return }
        let leaf: (String) -> String = { URL(fileURLWithPath: $0).lastPathComponent }
        var t = model.targets
        switch key {
        case "app": t.app = dir.appendingPathComponent(leaf(t.app)).path
        case "data": t.data = dir.appendingPathComponent(leaf(t.data)).path
        case "saves": t.saves = dir.appendingPathComponent(leaf(t.saves)).path
        default: t.logs = dir.appendingPathComponent(leaf(t.logs)).path
        }
        if let why = t.overlap() ?? session.savesInOwnFolder(t) ?? session.applicationsRefusal(app: t.app) { notice = why; return }     // keep the earlier choice
        notice = nil
        model.targets = t
        refreshFree()
    }

    func reveal(_ path: String) {
        NSWorkspace.shared.activateFileViewerSelecting([DiskInfo.nearestExistingFolder(of: path)])
    }

    // MARK: install

    func install() {
        guard model.beginInstall() else { return }
        let request = InstallRequest(mode: model.mode, source: model.source, probe: model.probe, targets: model.targets)
        DispatchQueue.global().async { [session] in
            _ = session.install(request) { event in
                DispatchQueue.main.async { self.handle(event) }
            }
        }
    }

    private func handle(_ event: SessionEvent) {
        switch event {
        case .line(let l): model.apply(l)
        case .ended(let o):
            model.runEnded(o)
            if o == .success {
                if model.openAfter { play() }
                if quitWhenStopped { NSApp.terminate(nil) }   // a close during the last step waited for its end
            }
        case .filesKept: model.keptFiles()
        case .rollbackFinished:
            model.rollbackFinished()
            if quitWhenStopped { NSApp.terminate(nil) }
        }
    }

    func confirmStop(thenQuit: Bool = false) {
        if thenQuit { quitWhenStopped = true }
        // the session decides first: it refuses once the last step has begun, even before the model has seen that line
        // refused: the run ends by itself, and a close asked for (quitWhenStopped) quits then
        guard model.canStop, session.requestStop() else { model.cancelStop(); return }
        model.confirmStop()
    }

    /// Window close or Cmd+Q. True when the app may quit now.
    func mayQuit() -> Bool {
        switch model.closeRequested() {
        case .quit: return true
        case .askStop: quitWhenStopped = true; return false
        case .wait: quitWhenStopped = true; return false
        }
    }

    func dismissStopQuestion() { model.cancelStop(); quitWhenStopped = false }

    // MARK: after install

    var appURL: URL { URL(fileURLWithPath: model.targets.app) }

    func play() { NSWorkspace.shared.open(appURL) }

    func showLog() {
        if let p = session.logPath { NSWorkspace.shared.open(URL(fileURLWithPath: p)) }
        else { reveal(model.targets.logs) }
    }

    func copyDetails() {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(model.detailsText(), forType: .string)
        notice = "Details copied"
        DispatchQueue.main.asyncAfter(deadline: .now() + 2) { self.notice = nil }
    }

    // MARK: remove

    func askRemove() {
        guard let m = model.existing else { return }
        model.askRemove()
        removeSizes = []
        DispatchQueue.global().async {
            let sizes = [("The app", DiskInfo.sizeOf(m.targets.app)),
                         ("Game data and the build", DiskInfo.sizeOf(m.targets.data)),
                         ("Logs", DiskInfo.sizeOf(m.targets.logs)),
                         ("Saves and settings", DiskInfo.sizeOf(m.targets.saves))]
            DispatchQueue.main.async { self.removeSizes = sizes.map { (label: $0.0, bytes: $0.1) } }
        }
    }

    func confirmRemove() {
        guard let m = model.existing else { return }
        let deleteSaves = model.removeSaves
        model.confirmRemove()
        DispatchQueue.global().async { [session] in
            let result = Result { try session.remove(m, deleteSaves: deleteSaves) }
            DispatchQueue.main.async {
                switch result {
                case .success(let left): self.model.removeFinished(leftovers: left)
                case .failure(let why):
                    self.quitWhenStopped = false         // Cmd+Q during the check: stay open and show the reason
                    self.model.removeRefused(why.localizedDescription)
                }
            }
        }
    }

    /// The first screen: with one game, its own state; with several, the list when any is installed, else Choose.
    func startAgain() {
        notice = nil
        guard config.isMultiGame else {
            select(config.games[0])
            model.start(existing: session.startState())
            return
        }
        installs = InstallerSession.installs(config: config, resources: resources, home: home, overrides: session.overrides)
            .filter { $0.existing != .none }
        select(config.games[0])
        startNew()
        showList = !installs.isEmpty
    }
}
