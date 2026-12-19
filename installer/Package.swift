// swift-tools-version:6.0
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors
import PackageDescription

let package = Package(
    name: "Installer",
    platforms: [.macOS(.v15)],
    products: [.executable(name: "InstallerApp", targets: ["InstallerApp"])],
    targets: [
        .target(name: "InstallerCore"),
        .executableTarget(name: "InstallerApp", dependencies: ["InstallerCore"]),
        .testTarget(name: "InstallerCoreTests", dependencies: ["InstallerCore"],
                    path: "tests", exclude: ["fixtures"]),
    ],
    swiftLanguageModes: [.v5]
)
