// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

public enum ManifestError: Error, Equatable {
    case newerSchema(Int)
    case unreadable
}

/// `install.json` in the player folder (docs/release-and-installer.md section 2.5).
public struct Manifest: Codable, Equatable {
    public static let currentSchema = 1

    public struct Source: Codable, Equatable {
        public var path: String
        public var hash: String
        public var region: String
        public init(path: String, hash: String, region: String) { self.path = path; self.hash = hash; self.region = region }
    }

    public var schema: Int
    public var title: String
    public var portVersion: String
    public var installerVersion: String
    public var installedAt: String
    public var source: Source
    public var targets: ResolvedTargets
    public var created: [String]
    /// The player folder this record was written in. nil in records of earlier releases; optional, so the schema stays
    /// 1 and every installer reads either kind.
    public var playerFolder: String?

    enum CodingKeys: String, CodingKey {
        case schema, title, source, targets, created
        case portVersion = "port_version", installerVersion = "installer_version", installedAt = "installed_at"
        case playerFolder = "player_folder"
    }

    public init(title: String, portVersion: String, installerVersion: String, installedAt: String,
                source: Source, targets: ResolvedTargets, created: [String]) {
        schema = Manifest.currentSchema
        self.title = title; self.portVersion = portVersion; self.installerVersion = installerVersion
        self.installedAt = installedAt; self.source = source; self.targets = targets; self.created = created
    }

    public mutating func addCreated(_ path: String) {
        if !created.contains(path) { created.append(path) }
    }

    public static func read(from url: URL) throws -> Manifest {
        guard let data = try? Data(contentsOf: url) else { throw ManifestError.unreadable }
        struct Head: Decodable { var schema: Int }
        guard let head = try? JSONDecoder().decode(Head.self, from: data) else { throw ManifestError.unreadable }
        if head.schema > currentSchema { throw ManifestError.newerSchema(head.schema) }
        guard let m = try? JSONDecoder().decode(Manifest.self, from: data) else { throw ManifestError.unreadable }
        return m
    }

    /// Temporary file in the same folder, then rename: a reader never sees half a file.
    public func write(to url: URL) throws {
        let enc = JSONEncoder()
        enc.outputFormatting = [.prettyPrinted, .sortedKeys, .withoutEscapingSlashes]
        try Manifest.atomicWrite(try enc.encode(self), to: url)
    }

    /// The file the game and the overlay read (docs/settings-overlay.md).
    public func pathsIni() -> String {
        """
        game=\(targets.data)
        saves=\(targets.saves)
        logs=\(targets.logs)
        port_version=\(portVersion)
        installer_version=\(installerVersion)
        installed=\(installedAt)

        """
    }

    public static func atomicWrite(_ data: Data, to url: URL) throws {
        let fm = FileManager.default
        try fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let tmp = url.deletingLastPathComponent().appendingPathComponent(".\(url.lastPathComponent).tmp")
        try data.write(to: tmp)
        if rename(tmp.path, url.path) != 0 {
            try? fm.removeItem(at: tmp)
            throw CocoaError(.fileWriteUnknown)
        }
    }
}
