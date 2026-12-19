// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import AppKit
import InstallerCore
import SwiftUI

struct InstallerApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) var delegate
    @StateObject private var state = AppState.shared

    var body: some Scene {
        WindowGroup("\(state.config.title) Installer") {
            ContentView()
                .environmentObject(state)
                .frame(width: 640, height: 560)
                .background(WindowCloseGuard(state: state))
        }
        .windowResizability(.contentSize)
        .commands { CommandGroup(replacing: .newItem) {} }
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { true }

    /// Cmd+Q during an install asks the Stop question instead of quitting.
    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        AppState.shared.mayQuit() ? .terminateNow : .terminateCancel
    }
}

/// Makes the window's close button ask the Stop question during an install.
struct WindowCloseGuard: NSViewRepresentable {
    let state: AppState

    final class Coordinator: NSObject, NSWindowDelegate {
        let state: AppState
        init(_ s: AppState) { state = s }
        func windowShouldClose(_ sender: NSWindow) -> Bool { state.mayQuit() }
    }

    func makeCoordinator() -> Coordinator { Coordinator(state) }
    func makeNSView(context: Context) -> NSView {
        let v = NSView()
        DispatchQueue.main.async { v.window?.delegate = context.coordinator }
        return v
    }
    func updateNSView(_ nsView: NSView, context: Context) {}
}
