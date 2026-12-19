// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

public enum Verdict: String, Codable, CaseIterable {
    case ok
    case wrongEdition = "wrong_edition"
    case wrongGame = "wrong_game"
    case notPlatform = "not_platform"
    case incomplete
    case unreadable
    /// A game this installer knows, whose port is not finished yet: the message says so.
    case notReady = "not_ready"
}

/// What the port's probe printed (docs/release-and-installer.md section 2.3).
public struct ProbeResult: Codable, Equatable {
    public struct Hash: Codable, Equatable {
        public var file: String
        public var algo: String
        public var value: String
    }

    public var verdict: Verdict
    /// Which of the installer's games this is (`games[].id`); empty when the probe names none (schema 1 ports).
    public var gameId: String
    public var game: String
    public var platform: String
    public var region: String
    public var edition: String
    public var kind: String
    public var sizeBytes: Int64?
    public var hash: Hash?
    public var message: String
    public var expected: [String]
    public var missing: [String]

    public init(verdict: Verdict, gameId: String = "", game: String = "", platform: String = "", region: String = "", edition: String = "",
                kind: String = "", sizeBytes: Int64? = nil, hash: Hash? = nil, message: String = "",
                expected: [String] = [], missing: [String] = []) {
        self.verdict = verdict; self.gameId = gameId; self.game = game; self.platform = platform; self.region = region
        self.edition = edition; self.kind = kind; self.sizeBytes = sizeBytes; self.hash = hash
        self.message = message; self.expected = expected; self.missing = missing
    }

    enum CodingKeys: String, CodingKey {
        case verdict, game, platform, region, edition, kind, hash, message, expected, missing
        case sizeBytes = "size_bytes", gameId = "game_id"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        // an unknown verdict is treated as "cannot use it": the safe answer
        let raw = try c.decode(String.self, forKey: .verdict)
        verdict = Verdict(rawValue: raw) ?? .unreadable
        gameId = try c.decodeIfPresent(String.self, forKey: .gameId) ?? ""
        game = try c.decodeIfPresent(String.self, forKey: .game) ?? ""
        platform = try c.decodeIfPresent(String.self, forKey: .platform) ?? ""
        region = try c.decodeIfPresent(String.self, forKey: .region) ?? ""
        edition = try c.decodeIfPresent(String.self, forKey: .edition) ?? ""
        kind = try c.decodeIfPresent(String.self, forKey: .kind) ?? ""
        sizeBytes = try c.decodeIfPresent(Int64.self, forKey: .sizeBytes)
        hash = try c.decodeIfPresent(Hash.self, forKey: .hash)
        message = try c.decodeIfPresent(String.self, forKey: .message) ?? ""
        expected = try c.decodeIfPresent([String].self, forKey: .expected) ?? []
        missing = try c.decodeIfPresent([String].self, forKey: .missing) ?? []
    }

    public static func decode(_ data: Data) throws -> ProbeResult {
        try JSONDecoder().decode(ProbeResult.self, from: data)
    }

    public static func unreadable(_ message: String) -> ProbeResult { ProbeResult(verdict: .unreadable, message: message) }

    /// Only the supported disc may continue.
    public var canContinue: Bool { verdict == .ok }

    /// Expected files that are present (for a folder).
    public var found: [String] { expected.filter { !missing.contains($0) } }
}
