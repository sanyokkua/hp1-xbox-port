// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Foundation

/// The port's `installer.json` (docs/release-and-installer.md section 2.2).
public struct PortConfig: Decodable, Equatable {
    public struct Accepts: Codable, Equatable {
        public var extensions: [String]
        public var folders: Bool
        public init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: Keys.self)
            let raw = try c.decodeIfPresent([String].self, forKey: .extensions) ?? []
            extensions = raw.map { ($0.hasPrefix(".") ? String($0.dropFirst()) : $0).lowercased() }
            folders = try c.decodeIfPresent(Bool.self, forKey: .folders) ?? true
        }
        enum Keys: String, CodingKey { case extensions, folders }
    }

    public struct Step: Codable, Equatable, Identifiable {
        public var id: String
        public var title: String
        public var weight: Int
        public init(id: String, title: String, weight: Int) { self.id = id; self.title = title; self.weight = weight }
    }

    public struct Target: Codable, Equatable {
        public var defaultPath: String
        public var changeable: Bool
        public var why: String?
        enum CodingKeys: String, CodingKey { case defaultPath = "default", changeable, why }
        public init(defaultPath: String, changeable: Bool = true, why: String? = nil) {
            self.defaultPath = defaultPath; self.changeable = changeable; self.why = why
        }
        public init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: CodingKeys.self)
            defaultPath = try c.decode(String.self, forKey: .defaultPath)
            changeable = try c.decodeIfPresent(Bool.self, forKey: .changeable) ?? true
            why = try c.decodeIfPresent(String.self, forKey: .why)
        }
    }

    public struct Targets: Codable, Equatable {
        public var app: Target
        public var data: Target
        public var saves: Target
        public var logs: Target

        /// The kit's defaults: the app in /Applications, everything else in the game's own player folder.
        public static let standard = Targets(
            app: Target(defaultPath: "/Applications/{title}.app"),
            data: Target(defaultPath: "~/Library/Application Support/{title}/game"),
            saves: Target(defaultPath: "~/Library/Application Support/{title}/saves"),
            logs: Target(defaultPath: "~/Library/Application Support/{title}/logs"))
    }

    /// How to recognise a game the port's old installer built (no install.json): a file it left, and optionally its SHA-1.
    public struct LegacyInstall: Codable, Equatable {
        public var marker: String
        public var sha1: String?
        /// Paths inside the data folder that hold the game's own saves (for example `UDATA`, `TDATA` on Xbox).
        /// Remove and rollback never delete them unless the player ticks "delete saves".
        public var keep: [String]?
    }

    /// One game the installer can install (schema 2 `games[]`; schema 1 has exactly one, made from the top level).
    /// Everything that belongs to one install comes from here: its app, its player folder, its legacy marker.
    public struct Game: Codable, Equatable, Identifiable {
        /// The probe's `game_id` for this game; empty for a schema 1 config (its probe prints none).
        public var id: String
        public var title: String
        public var prefix: String
        public var bundleId: String
        public var targets: Targets
        public var spaceNeededMB: Int
        public var legacyInstall: LegacyInstall?

        enum CodingKeys: String, CodingKey {
            case id, title, prefix, targets
            case bundleId = "bundle_id", spaceNeededMB = "space_needed_mb", legacyInstall = "legacy_install"
        }

        public init(id: String, title: String, prefix: String, bundleId: String, targets: Targets,
                    spaceNeededMB: Int, legacyInstall: LegacyInstall?) {
            self.id = id; self.title = title; self.prefix = prefix; self.bundleId = bundleId; self.targets = targets
            self.spaceNeededMB = spaceNeededMB; self.legacyInstall = legacyInstall
        }

        public init(from decoder: Decoder) throws {
            let c = try decoder.container(keyedBy: CodingKeys.self)
            id = try c.decode(String.self, forKey: .id)
            title = try c.decode(String.self, forKey: .title)
            guard !id.isEmpty, !title.isEmpty, !title.contains("/") else {
                throw DecodingError.dataCorruptedError(forKey: .title, in: c, debugDescription: "a game needs an id and a title without a slash")
            }
            prefix = try c.decodeIfPresent(String.self, forKey: .prefix) ?? ""
            bundleId = try c.decodeIfPresent(String.self, forKey: .bundleId) ?? ""
            targets = try c.decodeIfPresent(Targets.self, forKey: .targets) ?? .standard
            spaceNeededMB = try c.decodeIfPresent(Int.self, forKey: .spaceNeededMB) ?? 0
            legacyInstall = try c.decodeIfPresent(LegacyInstall.self, forKey: .legacyInstall)
        }

        /// `~/Library/Application Support/<title>/`: where install.json and paths.ini live.
        public func playerFolder(home: URL) -> URL {
            home.appendingPathComponent("Library/Application Support").appendingPathComponent(title)
        }

        /// Expands `{title}` and a leading `~`.
        public func expand(_ path: String, home: URL) -> String {
            var p = path.replacingOccurrences(of: "{title}", with: title)
            if p == "~" { p = home.path } else if p.hasPrefix("~/") { p = home.path + String(p.dropFirst(1)) }
            return p
        }

        /// The `legacy_install.keep` paths as absolute paths inside `data`. A path that is empty, absolute or has `..` is dropped,
        /// so the list can never point outside the data folder.
        public func keepPaths(data: String) -> [String] {
            (legacyInstall?.keep ?? []).compactMap { rel in
                let parts = rel.split(separator: "/", omittingEmptySubsequences: true)
                guard !rel.hasPrefix("/"), !parts.isEmpty, !parts.contains("..") else { return nil }
                return PathGuard.normalize(data + "/" + parts.joined(separator: "/"))
            }
        }

        /// The default targets. If /Applications cannot be written, the app goes to ~/Applications.
        public func resolvedTargets(home: URL, applicationsWritable: Bool) -> ResolvedTargets {
            var app = expand(targets.app.defaultPath, home: home)
            if !applicationsWritable, app.hasPrefix("/Applications/") {
                app = home.path + app
            }
            return ResolvedTargets(app: app, data: expand(targets.data.defaultPath, home: home),
                                   saves: expand(targets.saves.defaultPath, home: home),
                                   logs: expand(targets.logs.defaultPath, home: home))
        }
    }

    public static let supportedSchema = 2

    public var schema: Int
    /// Installer-wide: the installer app is "<title> Installer"; `prefix` names its environment variables (`<PREFIX>_NO_UI`).
    public var title: String
    public var prefix: String
    public var platform: String
    public var version: String
    public var bundleId: String
    public var accepts: Accepts
    public var probe: String
    public var install: String
    public var steps: [Step]
    /// Never empty.
    public var games: [Game]

    enum CodingKeys: String, CodingKey {
        case schema, title, prefix, platform, version, accepts, probe, install, steps, targets, games
        case bundleId = "bundle_id", spaceNeededMB = "space_needed_mb", legacyInstall = "legacy_install"
    }

    public init(from decoder: Decoder) throws {
        let c = try decoder.container(keyedBy: CodingKeys.self)
        schema = try c.decode(Int.self, forKey: .schema)
        guard schema <= PortConfig.supportedSchema else {
            throw DecodingError.dataCorruptedError(forKey: .schema, in: c, debugDescription: "installer.json is from a newer kit")
        }
        title = try c.decode(String.self, forKey: .title)
        prefix = try c.decode(String.self, forKey: .prefix)
        platform = try c.decodeIfPresent(String.self, forKey: .platform) ?? ""
        version = try c.decode(String.self, forKey: .version)
        bundleId = try c.decodeIfPresent(String.self, forKey: .bundleId) ?? ""
        accepts = try c.decode(Accepts.self, forKey: .accepts)
        probe = try c.decode(String.self, forKey: .probe)
        install = try c.decode(String.self, forKey: .install)
        steps = try c.decode([Step].self, forKey: .steps)
        if schema < 2 {
            // schema 1: one game, described by the top level
            games = [Game(id: "", title: title, prefix: prefix, bundleId: "",
                          targets: try c.decode(Targets.self, forKey: .targets),
                          spaceNeededMB: try c.decodeIfPresent(Int.self, forKey: .spaceNeededMB) ?? 0,
                          legacyInstall: try c.decodeIfPresent(LegacyInstall.self, forKey: .legacyInstall))]
        } else {
            games = try c.decode([Game].self, forKey: .games)
            let ids = games.map(\.id), titles = games.map(\.title)
            guard !games.isEmpty, Set(ids).count == ids.count, Set(titles).count == titles.count else {
                throw DecodingError.dataCorruptedError(forKey: .games, in: c, debugDescription: "games must be a list of games with different ids and titles")
            }
        }
    }

    public static func decode(_ data: Data) throws -> PortConfig {
        try JSONDecoder().decode(PortConfig.self, from: data)
    }

    public static func load(from url: URL) throws -> PortConfig { try decode(Data(contentsOf: url)) }

    /// More than one game: the installer lists them and lets the probe pick one.
    public var isMultiGame: Bool { games.count > 1 }

    /// The game with this id. A config with one game also answers to no id (a schema 1 probe prints none).
    public func game(_ id: String?) -> Game? {
        if let g = games.first(where: { $0.id == id }) { return g }
        if games.count == 1, id == nil || id == "" { return games[0] }
        return nil
    }

    /// The game a probe answer is about; nil when the probe names a game this config does not list.
    public func game(for probe: ProbeResult) -> Game? { game(probe.gameId) }
}

/// The four absolute paths of one install.
public struct ResolvedTargets: Codable, Equatable {
    public var app: String
    public var data: String
    public var saves: String
    public var logs: String
    public init(app: String, data: String, saves: String, logs: String) {
        self.app = app; self.data = data; self.saves = saves; self.logs = logs
    }
    /// The work folder the install script may fill and rollback may empty.
    public var work: String { data + "/work" }
    public var roots: [String] { [app, data, saves, logs, work] }

    /// A plain message when one target is the same as, or inside, another; nil when they are apart.
    public func overlap() -> String? {
        let named = [("app", app), ("game data", data), ("saves", saves), ("logs", logs)]
        for (i, a) in named.enumerated() {
            for (j, b) in named.enumerated() where i != j {
                let x = PathGuard.normalize(a.1), y = PathGuard.normalize(b.1)
                if x == y && i < j { return "The \(a.0) folder and the \(b.0) folder are the same place. Choose a different place for one of them." }
                if x.hasPrefix(y + "/") { return "The \(a.0) folder cannot be inside the \(b.0) folder. Choose a different place." }
            }
        }
        return nil
    }
}
