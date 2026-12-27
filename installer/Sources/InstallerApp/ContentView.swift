// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import InstallerCore
import SwiftUI

struct ContentView: View {
    @EnvironmentObject var state: AppState

    var body: some View {
        let m = state.model
        VStack(alignment: .leading, spacing: 0) {
            if state.showList { GamesView() } else {
            switch m.screen {
            case .starting, .choose: ChooseView()
            case .found: FoundView()
            case .paths: PathsView()
            case .installing: InstallingView(rollback: false)
            case .stopping: InstallingView(rollback: true)
            case .done: DoneView()
            case .failed: FailedView()
            case .stopped: StoppedView()
            case .alreadyInstalled: AlreadyInstalledView()
            case .cannotManage: CannotManageView()
            case .removing: BusyView(text: "Removing \(m.game.title)…")
            case .removed: RemovedView()
            }
            }
        }
        .padding(24)
        .alert("Stop installing?", isPresented: Binding(get: { m.askingStop }, set: { if !$0 { state.dismissStopQuestion() } })) {
            Button("Keep installing", role: .cancel) {}
            Button("Stop and remove", role: .destructive) { state.confirmStop(thenQuit: false) }
        } message: { Text("Everything this installer wrote so far is removed. Your disc image and other files are not touched.") }
        .alert("Close the installer?", isPresented: Binding(get: { m.askingCancel }, set: { if !$0 { state.model.dismissAsk() } })) {
            Button("Stay", role: .cancel) {}
            Button("Close") { NSApp.terminate(nil) }
        } message: { Text("Nothing has been installed yet, so nothing needs to be removed.") }
        .sheet(isPresented: Binding(get: { m.askingRemove }, set: { if !$0 { state.model.dismissAsk() } })) { RemoveSheet() }
    }
}

// MARK: pieces

struct Heading: View {
    let title: String
    var lead: String?
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(title).font(.title2.bold())
            if let lead { Text(lead).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
        }.padding(.bottom, 14)
    }
}

struct Footer<Buttons: View>: View {
    var note: String?
    @ViewBuilder var buttons: Buttons
    var body: some View {
        HStack {
            if let note { Text(note).font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true) }
            Spacer()
            buttons
        }.padding(.top, 12)
    }
}

struct VerdictBox<Content: View>: View {
    let good: Bool
    @ViewBuilder var content: Content
    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Image(systemName: good ? "checkmark.circle.fill" : "exclamationmark.triangle.fill")
                .foregroundStyle(good ? .green : .orange).font(.title3)
            VStack(alignment: .leading, spacing: 4) { content }
            Spacer(minLength: 0)
        }
        .padding(12)
        .background((good ? Color.green : Color.orange).opacity(0.12), in: RoundedRectangle(cornerRadius: 8))
    }
}

struct BusyView: View {
    let text: String
    var body: some View {
        VStack { Spacer(); ProgressView(text); Spacer() }.frame(maxWidth: .infinity)
    }
}

struct CenterMessage: View {
    let symbol: String
    let color: Color
    let title: String
    let text: String
    var body: some View {
        VStack(spacing: 10) {
            Spacer()
            Image(systemName: symbol).font(.system(size: 44)).foregroundStyle(color)
            Text(title).font(.title2.bold())
            Text(text).foregroundStyle(.secondary).multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
            Spacer()
        }.frame(maxWidth: .infinity)
    }
}

func shortPath(_ p: String) -> String {
    let home = NSHomeDirectory()
    return p.hasPrefix(home) ? "~" + p.dropFirst(home.count) : p
}

func prettyDate(_ iso: String) -> String {
    if iso.isEmpty { return "" }
    guard let d = ISO8601DateFormatter().date(from: iso) else { return iso }
    let f = DateFormatter(); f.dateFormat = "d MMM yyyy"
    return f.string(from: d)
}

func duration(_ seconds: Int) -> String {
    seconds >= 60 ? "\(seconds / 60) min \(seconds % 60) s" : "\(seconds) s"
}

// MARK: Choose

struct ChooseView: View {
    @EnvironmentObject var state: AppState

    var body: some View {
        let c = state.config
        let accepted = c.accepts.extensions.map { ".\($0)" }.joined(separator: ", ")
        Heading(title: "Install \(c.title)", lead: "Use your own disc image or a folder with the game's files. The game is built on this Mac.")
        VStack(spacing: 10) {
            Image(systemName: "opticaldisc").font(.system(size: 44)).foregroundStyle(.secondary)
            Text("Drop your disc image or game folder here").font(.headline)
            Text("or click to choose it. Accepted: \(accepted)\(c.accepts.folders ? ", or a folder copied from the disc" : ""). Your files are only read, never changed or sent anywhere.")
                .font(.callout).foregroundStyle(.secondary).multilineTextAlignment(.center)
            if state.probing { ProgressView("Reading it…") }
            else { Button("Choose…") { state.openChoosePanel() }.keyboardShortcut(.defaultAction) }
            if let e = state.chooseError { Text(e).foregroundStyle(.red).font(.callout) }
            Text("No need to copy this installer to Applications: it runs from its disk image.")
                .font(.footnote).foregroundStyle(.secondary).multilineTextAlignment(.center)
        }
        .padding(24)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .background(RoundedRectangle(cornerRadius: 12).strokeBorder(style: StrokeStyle(lineWidth: 2, dash: [6]))
            .foregroundStyle(state.dropTargeted ? Color.accentColor : Color.secondary.opacity(0.5)))
        .contentShape(Rectangle())
        .onTapGesture { if !state.probing { state.openChoosePanel() } }
        .onDrop(of: [.fileURL], isTargeted: Binding(get: { state.dropTargeted }, set: { state.dropTargeted = $0 })) { state.handleDrop($0) }
        .accessibilityElement(children: .contain)
        .accessibilityLabel("Drop a disc image or folder here, or choose one")
        Footer(note: "Needs Apple's Command Line Tools. If they are missing, the installer says how to get them.") {
            Button("Close") { NSApp.terminate(nil) }
        }
    }
}

// MARK: What we found

struct FoundView: View {
    @EnvironmentObject var state: AppState

    var body: some View {
        let m = state.model, p = m.probe ?? .unreadable("")
        Heading(title: "What we found", lead: "Check that this is your game before you go on.")
        Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 6) {
            row("Game", p.game.isEmpty ? "Unknown" : p.game)
            row("Platform", p.platform.isEmpty ? m.config.platform : p.platform)
            row("Region, edition", [p.region, p.edition].filter { !$0.isEmpty }.joined(separator: " · "))
            row("Source", [p.kind == "image" ? "Disc image" : p.kind == "folder" ? "Folder of game files" : p.kind,
                           p.sizeBytes.map { DiskInfo.format($0) } ?? ""].filter { !$0.isEmpty }.joined(separator: ", "))
            row("Path", shortPath(m.source ?? ""), mono: true)
            if let h = p.hash { row("\(h.algo.uppercased()) of \(h.file)", h.value, mono: true) }
        }.padding(.bottom, 12)
        verdict(p, m)
        Spacer()
        Footer(note: "Nothing is written until you press Install.") {
            Button("Choose another…") { state.model.back() }
            Button("Cancel") { state.model.askCancel() }
            Button("Continue") { state.model.proceed(); state.refreshFree() }
                .disabled(!p.canContinue).keyboardShortcut(.defaultAction)
        }
    }

    @ViewBuilder func row(_ k: String, _ v: String, mono: Bool = false) -> some View {
        if !v.isEmpty {
            GridRow {
                Text(k).foregroundStyle(.secondary).gridColumnAlignment(.trailing)
                Text(v).font(mono ? .system(.body, design: .monospaced) : .body).textSelection(.enabled).lineLimit(2).truncationMode(.middle)
            }
        }
    }

    @ViewBuilder func verdict(_ p: ProbeResult, _ m: InstallerModel) -> some View {
        VerdictBox(good: p.canContinue) {
            Text(headline(p, m)).bold()
            Text(detail(p)).fixedSize(horizontal: false, vertical: true)
            if p.verdict == .incomplete, !p.expected.isEmpty {
                ScrollView {
                    VStack(alignment: .leading, spacing: 2) {
                        ForEach(p.expected, id: \.self) { f in
                            let miss = p.missing.contains(f)
                            Text(miss ? "✕ missing: \(f)" : "✓ \(f)").font(.system(.callout, design: .monospaced))
                                .foregroundStyle(miss ? .red : .secondary)
                        }
                    }.frame(maxWidth: .infinity, alignment: .leading)
                }.frame(maxHeight: 130)
            }
        }
    }

    func headline(_ p: ProbeResult, _ m: InstallerModel) -> String {
        switch p.verdict {
        case .ok: return "This port can use it."
        case .wrongEdition: return "This is not the edition this port supports."
        case .wrongGame: return m.config.isMultiGame ? "This is a \(m.config.platform) disc, but not a game this installer supports."
                                                     : "This is a \(m.config.platform) disc, but not \(m.config.title)."
        case .notReady: return "\(p.game.isEmpty ? "This game" : p.game) cannot be installed yet."
        case .notPlatform: return "This is not a \(m.config.platform) disc."
        case .incomplete: return "\(p.missing.count) of \(p.expected.count) expected files are missing."
        case .unreadable: return "This could not be read."
        }
    }

    func detail(_ p: ProbeResult) -> String {
        if !p.message.isEmpty { return p.message }
        switch p.verdict {
        case .ok: return "It is the disc this port is built for. The hash matches."
        case .incomplete: return "Copy the whole disc again, or drop the disc image instead."
        default: return "Choose your own disc image or game folder. Your files were not changed."
        }
    }
}

// MARK: Where it goes

struct PathsView: View {
    @EnvironmentObject var state: AppState

    var body: some View {
        let m = state.model, c = m.game
        let rows: [(String, String, PortConfig.Target, String, String)] = [
            ("App", "app", c.targets.app, m.targets.app, "The game you open from Launchpad and Applications."),
            ("Game data", "data", c.targets.data, m.targets.data, "A copy of your disc's files and the translated game.\(c.spaceNeededMB > 0 ? " About \(DiskInfo.format(Int64(c.spaceNeededMB) * 1_000_000))." : "")"),
            ("Saves", "saves", c.targets.saves, m.targets.saves, "Your progress and settings. Kept when you remove or rebuild the game."),
            ("Logs", "logs", c.targets.logs, m.targets.logs, "Text files that help when something goes wrong.")]
        Heading(title: "Where it goes", lead: "The default places work for most people. You can change any of them.")
        VStack(alignment: .leading, spacing: 10) {
            ForEach(rows, id: \.1) { name, key, target, path, help in
                VStack(alignment: .leading, spacing: 2) {
                    HStack {
                        Text(name).bold().frame(width: 80, alignment: .leading)
                        Text(shortPath(path)).font(.system(.callout, design: .monospaced)).lineLimit(1).truncationMode(.middle)
                        Spacer()
                        Button("Reveal") { state.reveal(path) }.controlSize(.small)
                        if target.changeable { Button("Change…") { state.change(key) }.controlSize(.small) }
                    }
                    Text(target.changeable ? help : (target.why ?? "This place cannot be changed.")).font(.caption).foregroundStyle(.secondary)
                }
            }
        }
        HStack {
            Text("Needs \(DiskInfo.format(Int64(c.spaceNeededMB) * 1_000_000))")
            ProgressView(value: min(1, Double(c.spaceNeededMB) * 1_000_000 / Double(max(1, state.freeBytes ?? 1))))
            Text(state.freeBytes.map { "\(DiskInfo.format($0)) free" } ?? "")
        }.font(.callout).padding(.top, 14)
        Toggle("Open the game when it is ready", isOn: Binding(get: { state.model.openAfter }, set: { state.model.openAfter = $0 }))
            .padding(.top, 8)
        Spacer()
        Footer(note: state.notice) {
            Button("Back") { state.model.back() }
            Button("Cancel") { state.model.askCancel() }
            Button("Install") { state.install() }.keyboardShortcut(.defaultAction)
        }
        .onAppear { state.refreshFree() }
    }
}

// MARK: Installing and stopping

struct InstallingView: View {
    @EnvironmentObject var state: AppState
    let rollback: Bool

    var body: some View {
        let m = state.model
        Heading(title: rollback ? "Stopping and cleaning up" : "Installing \(m.game.title)",
                lead: rollback ? "Removing everything this installer wrote. Your disc image is not touched."
                               : "You can keep using your Mac. Stop at any time; nothing is left behind.")
        HStack { Text(rollback ? "Rolling back" : "Overall"); Spacer(); Text("\(Int(m.overall * 100))%") }.font(.callout)
        ProgressView(value: rollback ? nil : m.overall)
        TimelineView(.periodic(from: Date(), by: 1)) { context in
            VStack(alignment: .leading, spacing: 6) {
                ForEach(m.steps) { s in
                    HStack(spacing: 8) {
                        icon(s.state).frame(width: 18)
                        Text(s.title).fontWeight(s.state == .running && !rollback ? .semibold : .regular)
                        Spacer()
                        Text(time(s, m, context.date)).font(.callout).monospacedDigit().foregroundStyle(.secondary)
                    }
                }
            }.padding(.vertical, 12)
        }
        if !rollback, let p = m.stepPercent {
            HStack { Text(m.stepText ?? "Working"); Spacer(); Text("\(p)%").monospacedDigit() }.font(.callout).foregroundStyle(.secondary)
            ProgressView(value: Double(p) / 100)
        } else if let t = m.stepText, !rollback { Text(t).font(.callout).foregroundStyle(.secondary) }
        DetailsToggle(lines: m.log, minHeight: 110)
        Spacer()
        Footer {
            if !rollback { Button("Stop…") { state.model.askStop() }.disabled(!m.canStop)
                .help(m.canStop ? "" : "The last step puts the new app in place; it cannot be stopped.") }
        }
    }

    @ViewBuilder func icon(_ s: InstallerModel.StepState) -> some View {
        switch (s, rollback) {
        case (.done, true): Image(systemName: "arrow.uturn.backward").foregroundStyle(.orange)
        case (.done, false): Image(systemName: "checkmark.circle.fill").foregroundStyle(.green)
        case (.failed, _): Image(systemName: "xmark.circle.fill").foregroundStyle(.red)
        case (.running, true): Image(systemName: "arrow.uturn.backward").foregroundStyle(.orange)
        case (.running, false): ProgressView().controlSize(.small)
        case (.waiting, _): Image(systemName: "circle").foregroundStyle(.tertiary)
        }
    }

    func time(_ s: InstallerModel.StepStatus, _ m: InstallerModel, _ now: Date) -> String {
        if rollback { return s.state == .done || s.state == .running ? "removing…" : "" }
        switch s.state {
        case .done: return InstallerModel.clock(s.seconds ?? 0)
        case .running: return m.stepElapsed(now: now).map(InstallerModel.clock) ?? "working…"
        case .failed: return "failed"
        case .waiting: return ""
        }
    }
}

/// "Show details": the log lines the script printed (LOG lines, step starts and ends, errors), live while the install
/// runs and after Done or Failed. The open/closed state lives in AppState, not in the view: SwiftUI's @State macro is
/// not available with the Command Line Tools, and the view is rebuilt for every line.
struct DetailsToggle: View {
    @EnvironmentObject var state: AppState
    let lines: [String]
    var minHeight: CGFloat = 110

    var body: some View {
        Button {
            state.showDetails.toggle()
        } label: {
            Label(state.showDetails ? "Hide details" : "Show details", systemImage: state.showDetails ? "chevron.down" : "chevron.right")
        }
        .buttonStyle(.plain).font(.callout).padding(.top, 6)
        if state.showDetails {
            ScrollViewReader { proxy in
                ScrollView {
                    VStack(alignment: .leading, spacing: 1) {
                        if lines.isEmpty { Text("Nothing has been reported yet.").foregroundStyle(.secondary) }
                        ForEach(Array(lines.enumerated()), id: \.offset) { _, l in
                            Text(l).lineLimit(3).truncationMode(.middle)
                        }
                        Color.clear.frame(height: 1).id("end")
                    }
                    .font(.system(.caption, design: .monospaced))
                    .frame(maxWidth: .infinity, alignment: .leading).textSelection(.enabled)
                }
                .frame(minHeight: minHeight, maxHeight: .infinity)
                .padding(6)
                .background(Color.secondary.opacity(0.08), in: RoundedRectangle(cornerRadius: 6))
                .onChange(of: lines.count) { _, _ in proxy.scrollTo("end") }
            }
        }
    }
}

// MARK: Done, failed, stopped

struct DoneView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        let m = state.model
        CenterMessage(symbol: "checkmark.circle.fill", color: .green, title: "\(m.game.title) is ready",
                      text: "Installed in \(duration(m.doneSeconds)). Your saves and logs are in the player folder. "
                          + "Play it from Applications: this installer is not needed for that and is safe to delete. "
                          + "To update or remove the game later, open the installer from its disk image again.")
        DetailsToggle(lines: m.log, minHeight: 110)
        Footer {
            Button("Show in Finder") { state.reveal(m.targets.app) }
            Button("Close") { NSApp.terminate(nil) }
            Button("Play") { state.play() }.keyboardShortcut(.defaultAction)
        }
    }
}

struct FailedView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        let m = state.model
        Heading(title: m.failure?.stepTitle.map { "The install stopped at “\($0)”" } ?? "The install stopped",
                lead: m.failure?.message)
        VerdictBox(good: false) {
            Text("What you can do").bold()
            Text("Press Try again. If it fails again, press Copy details and send the details when you ask for help. The install log has more.")
        }
        VStack(alignment: .leading, spacing: 6) {
            ForEach(m.steps) { s in
                HStack(spacing: 8) {
                    Image(systemName: s.state == .done ? "checkmark.circle.fill" : s.state == .failed ? "xmark.circle.fill" : "circle")
                        .foregroundStyle(s.state == .done ? .green : s.state == .failed ? .red : .secondary.opacity(0.5))
                    Text(s.title); Spacer()
                    if s.state == .failed { Text("failed").foregroundStyle(.secondary).font(.callout) }
                }
            }
        }.padding(.vertical, 12)
        Text(m.filesKept ? "The game itself is in place; only its record is missing. Try again writes it."
                         : "We removed the files this attempt wrote. Nothing else on your Mac changed.").font(.callout).foregroundStyle(.secondary)
        DetailsToggle(lines: m.log, minHeight: 90)
        Spacer()
        Footer(note: state.notice) {
            Button("Show log") { state.showLog() }
            Button("Copy details") { state.copyDetails() }
            Button("Close") { NSApp.terminate(nil) }
            Button("Try again") { state.install() }.keyboardShortcut(.defaultAction)
        }
    }
}

struct StoppedView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        CenterMessage(symbol: "arrow.uturn.backward.circle.fill", color: .orange, title: "Stopped",
                      text: "Everything the installer wrote was removed. Nothing was left on your Mac.")
        Footer {
            Button("Close") { NSApp.terminate(nil) }
            Button("Start again") { state.startAgain() }.keyboardShortcut(.defaultAction)
        }
    }
}

// MARK: Already installed

struct AlreadyInstalledView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        let m = state.model, c = m.config
        let inst = m.existing
        let changes = Changelog.newer(than: m.isLegacy ? "0.0.0" : (inst?.portVersion ?? c.version), in: state.changelog)
        Heading(title: "\(m.game.title) is already installed", lead: state.notice ?? "What would you like to do?")
        if let why = m.removeRefusal {
            Label("Nothing was removed. \(why)", systemImage: "exclamationmark.triangle.fill")
                .fixedSize(horizontal: false, vertical: true).padding(.bottom, 10)
        }
        HStack(spacing: 12) {
            card("Installed", inst?.portVersion ?? "", inst.map { prettyDate($0.installedAt) } ?? "", highlight: false)
            card("This installer", c.version + (m.installerIsNewer ? "  (newer)" : ""), "", highlight: m.installerIsNewer)
        }
        if !changes.isEmpty {
            // A legacy install lists every section of the changelog: it scrolls, so the buttons below stay on screen.
            GroupBox {
                ScrollView {
                    VStack(alignment: .leading, spacing: 4) {
                        ForEach(changes, id: \.version) { e in
                            Text("What changed in \(e.version)").bold().font(.callout)
                                .padding(.top, e.version == changes.first?.version ? 0 : 10)
                            // the changelog's **bold** and `code` are shown as such, not as asterisks
                            ForEach(e.rows) { row in
                                Text(LocalizedStringKey((row.kind == .item ? "• " : "") + row.text))
                                    .font(row.kind == .heading ? .callout.weight(.semibold) : .callout)
                                    .foregroundStyle(row.kind == .heading ? .secondary : .primary)
                                    .fixedSize(horizontal: false, vertical: true)
                                    .padding(.top, row.kind == .heading ? 6 : 0)
                            }
                        }
                    }.frame(maxWidth: .infinity, alignment: .leading)
                }.frame(maxHeight: 220)
            }.padding(.top, 10)
        }
        HStack {
            Button(m.rebuildLabel) { state.install() }.keyboardShortcut(.defaultAction)
            Button(m.showInfo ? "Hide info" : "Show info") { state.model.showInfo.toggle() }
            Button("Remove…") { state.askRemove() }
            if c.isMultiGame { Button("Back") { state.startAgain() } }
            Button("Close, change nothing") { NSApp.terminate(nil) }
        }.padding(.top, 12)
        if m.showInfo, let i = inst {
            Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 4) {
                info("Installed port", m.isLegacy ? i.portVersion : "\(i.portVersion), on \(prettyDate(i.installedAt))")
                info("Built by installer", i.installerVersion)
                info("This installer", c.version)
                info("Disc", i.source.region)
                info("Disc SHA", i.source.hash)
                info("App", shortPath(i.targets.app))
                info("Game data", shortPath(i.targets.data))
                info("Saves", shortPath(i.targets.saves))
                info("Logs", shortPath(i.targets.logs))
            }.font(.callout).padding(.top, 10)
        }
        Spacer()
        Text("Rebuild keeps your saves and settings and does not ask for the disc again.").font(.callout).foregroundStyle(.secondary)
    }

    func card(_ a: String, _ b: String, _ c: String, highlight: Bool) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(a).font(.caption).foregroundStyle(.secondary)
            Text(b).font(.title3.bold())
            Text(c).font(.caption).foregroundStyle(.secondary)
        }
        .padding(10).frame(maxWidth: .infinity, alignment: .leading)
        .background((highlight ? Color.accentColor : Color.secondary).opacity(0.12), in: RoundedRectangle(cornerRadius: 8))
    }

    @ViewBuilder func info(_ k: String, _ v: String) -> some View {
        if !v.isEmpty {
            GridRow { Text(k).foregroundStyle(.secondary).gridColumnAlignment(.trailing); Text(v).textSelection(.enabled).lineLimit(1).truncationMode(.middle) }
        }
    }
}

struct CannotManageView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        CenterMessage(symbol: "exclamationmark.triangle.fill", color: .orange, title: state.model.game.title, text: state.model.unusableText)
        Footer {
            if state.config.isMultiGame { Button("Back") { state.startAgain() } }
            Button("Close") { NSApp.terminate(nil) }.keyboardShortcut(.defaultAction) }
    }
}

struct RemovedView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        let m = state.model
        CenterMessage(symbol: "checkmark.circle.fill", color: .green, title: "\(m.game.title) was removed",
                      text: (m.removedSaves ? "The app, game data, saves and settings are gone."
                                            : "The app and game data are gone. Your saves and settings are kept for a later install.")
                        + (m.leftovers.isEmpty ? "" : "\nKept: " + m.leftovers.map(shortPath).joined(separator: ", ")))
        Footer {
            if m.config.isMultiGame { Button("Back") { state.startAgain() } }
            Button("Close") { NSApp.terminate(nil) }.keyboardShortcut(.defaultAction)
        }
    }
}

struct RemoveSheet: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        let m = state.model
        VStack(alignment: .leading, spacing: 10) {
            Text("Remove \(m.game.title)?").font(.headline)
            Text(m.isLegacy ? "This removes only the app and the game data. The old installer kept no list of other files, so nothing else is touched:" : "This removes:")
            ForEach(state.removeSizes.filter { (m.removeSaves || $0.label != "Saves and settings") && !(m.isLegacy && $0.label == "Logs") }, id: \.label) { s in
                Text("• \(s.label) (\(DiskInfo.format(s.bytes)))")
            }
            Toggle("Also delete my saves and settings", isOn: Binding(get: { state.model.removeSaves }, set: { state.model.removeSaves = $0 }))
            HStack {
                Spacer()
                Button("Cancel") { state.model.dismissAsk() }
                Button("Remove", role: .destructive) { state.confirmRemove() }
            }
        }.padding(20).frame(width: 420)
    }
}

// MARK: Installed games (several games)

/// The installed games, each with its own Rebuild, Remove and Info. Each acts on that game's folders only.
struct GamesView: View {
    @EnvironmentObject var state: AppState
    var body: some View {
        Heading(title: "Installed games", lead: "Each game has its own app, game data and saves.")
        VStack(alignment: .leading, spacing: 10) {
            ForEach(state.installs, id: \.game.id) { item in
                HStack(spacing: 10) {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(item.game.title).font(.headline)
                        Text(summary(item.existing)).font(.callout).foregroundStyle(.secondary)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Spacer()
                    if case .unusable = item.existing {} else {
                        Button("Info") { state.manage(item.game, then: "info") }
                        Button("Remove…") { state.manage(item.game, then: "remove") }
                        Button("Rebuild") { state.manage(item.game, then: "rebuild") }
                    }
                }
                .padding(10)
                .background(Color.secondary.opacity(0.08), in: RoundedRectangle(cornerRadius: 8))
            }
        }
        Spacer()
        Footer(note: "Rebuild keeps your saves and settings and does not ask for the disc again.") {
            Button("Close") { NSApp.terminate(nil) }
            Button("Install another game…") { state.installAnother() }.keyboardShortcut(.defaultAction)
        }
    }

    func summary(_ e: ExistingInstall) -> String {
        switch e {
        case .manifest(let m): return "Version \(m.portVersion), installed \(prettyDate(m.installedAt)) · \(shortPath(m.targets.app))"
        case .legacy(let m): return "Installed by an earlier installer · \(shortPath(m.targets.app))"
        case .unusable(let why): return why
        case .none: return ""
        }
    }
}
