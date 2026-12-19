// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation
import InstallerCore

// Where installer.json lives: the app's Resources, or <PREFIX>_RESOURCES when run unbundled (swift run).
func locateResources() -> URL {
    if let r = Bundle.main.resourceURL, FileManager.default.fileExists(atPath: r.appendingPathComponent("installer.json").path) { return r }
    let env = ProcessInfo.processInfo.environment
    for (k, v) in env where k.hasSuffix("_RESOURCES") && FileManager.default.fileExists(atPath: v + "/installer.json") {
        return URL(fileURLWithPath: v)
    }
    return Bundle.main.resourceURL ?? URL(fileURLWithPath: ".")
}

let resources = locateResources()
let config: PortConfig
do { config = try PortConfig.load(from: resources.appendingPathComponent("installer.json")) }
catch {
    FileHandle.standardError.write(Data("This installer is damaged: installer.json could not be read (\(error)).\n".utf8))
    exit(1)
}
let env = ProcessInfo.processInfo.environment
let home = URL(fileURLWithPath: env["HOME"] ?? NSHomeDirectory())

if HeadlessRunner.isRequested(config: config, env: env) {
    setvbuf(stdout, nil, _IOLBF, 0)
    exit(HeadlessRunner.run(config: config, resources: resources, env: env, home: home) { print($0) })
}

AppState.shared = AppState(config: config, resources: resources, home: home)
InstallerApp.main()
