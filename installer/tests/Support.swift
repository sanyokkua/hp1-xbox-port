// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
@testable import InstallerCore

/// A throw-away folder; the real ~/Library and /Applications are never used.
final class TempDir {
    let url: URL
    var path: String { url.path }
    init() {
        let base = FileManager.default.temporaryDirectory.resolvingSymlinksInPath()
        url = base.appendingPathComponent("installer-tests-" + UUID().uuidString)
        try! FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
    }
    deinit { try? FileManager.default.removeItem(at: url) }
    func sub(_ name: String) -> String { url.appendingPathComponent(name).path }
    func write(_ name: String, _ text: String = "x") -> String {
        let p = sub(name)
        try! FileManager.default.createDirectory(atPath: (p as NSString).deletingLastPathComponent, withIntermediateDirectories: true)
        try! text.write(toFile: p, atomically: true, encoding: .utf8)
        return p
    }
    func exists(_ p: String) -> Bool { (try? FileManager.default.attributesOfItem(atPath: p)) != nil }
}

enum Fixtures {
    static let dir = URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("fixtures")
    static func config() throws -> PortConfig {
        try PortConfig.decode(Data(contentsOf: dir.appendingPathComponent("installer.json")))
    }
}
