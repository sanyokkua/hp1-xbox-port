// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The porting kit authors

import Testing
@testable import InstallerCore

struct ChangelogTests {
    let text = """
    # Changelog

    ## 0.4.0 (2026-12-14)
    - Fixed flickering shadows
    - Added a CRT effect

    ## 0.3.1 (2026-11-20)
    * Faster install

    ## 0.3.0 (2026-11-02)
    - First release

    ## Unreleased
    - nothing
    """

    @Test func parsesSections() {
        let e = Changelog.parse(text)
        #expect(e.map(\.version) == ["0.4.0", "0.3.1", "0.3.0"])
        #expect(e[0].date == "2026-12-14")
        #expect(e[0].items == ["Fixed flickering shadows", "Added a CRT effect"])
        #expect(e[1].items == ["Faster install"])
    }

    @Test func returnsOnlyNewerSections() {
        #expect(Changelog.newer(than: "0.3.0", in: text).map(\.version) == ["0.4.0", "0.3.1"])
        #expect(Changelog.newer(than: "0.4.0", in: text).isEmpty)
        #expect(Changelog.newer(than: "0.0.1", in: text).count == 3)
    }

    @Test func versionsCompareNumerically() {
        #expect(SemVer("0.10.0")! > SemVer("0.9.0")!)
        #expect(SemVer("1.0.0")! > SemVer("1.0.0-beta.1")!)
        #expect(SemVer("1.0")! == SemVer("1.0.0")!)
        #expect(SemVer("v2.1.3")! > SemVer("2.1.2")!)
        #expect(SemVer("abc") == nil)
    }

    @Test func joinsAnItemWrappedOverSeveralLines() {
        let wrapped = """
        ## 0.2.0 (2026-12-16)

        - Settings: the menu now says that 120 fps needs
          a Resolution Scale of 2x or less.
        - Installed an earlier version? Choose **Rebuild**:
          it does not ask for the disc again,
          and your saves stay.

        Text after a blank line is not part of an item.
        - Last
        """
        #expect(Changelog.parse(wrapped)[0].items == [
            "Settings: the menu now says that 120 fps needs a Resolution Scale of 2x or less.",
            "Installed an earlier version? Choose **Rebuild**: it does not ask for the disc again, and your saves stay.",
            "Last",
        ])
    }

    // MARK: the rows the window shows

    /// A row as "summary: ...", "heading: ..." or "item: ...".
    func shown(_ text: String) -> [String] {
        Changelog.parse(text).first?.rows.map { "\($0.kind): \($0.text)" } ?? []
    }

    let severalGames = """
    ## 0.2.0 (2026-12-27)

    Both games have a new renderer. Saves of 0.1.0
    stay.

    ### All games

    - **Settings.** New: **Warmth**.

    ### Game One

    - **Performance.** Improved: the game draws faster
      at 4x.

    ### Game Two

    - **Performance.** Improved: the game draws faster at 4x.
    """

    @Test func keepsTheHeadingAboveItsLines() {
        #expect(shown(severalGames).filter { !$0.hasPrefix("summary") } == [
            "heading: All games", "item: **Settings.** New: **Warmth**.",
            "heading: Game One", "item: **Performance.** Improved: the game draws faster at 4x.",
            "heading: Game Two", "item: **Performance.** Improved: the game draws faster at 4x.",
        ])
    }

    @Test func equalLinesUnderTwoGamesHaveTheirOwnIds() {
        let rows = Changelog.parse(severalGames)[0].rows
        #expect(rows.count > 1)
        #expect(Set(rows.map(\.id)).count == rows.count)
    }

    @Test func showsTheSummaryOfASectionWithHeadings() {
        #expect(shown(severalGames).first == "summary: Both games have a new renderer. Saves of 0.1.0 stay.")
    }

    @Test func aHeadingWithoutLinesIsLeftOut() {
        #expect(shown("## 0.2.0\n### Game\n\nText.\n\n### Sound\n- Fixed: a crackle.\n### Saves") ==
                ["heading: Sound", "item: Fixed: a crackle."])
    }

    @Test func aHeadingDoesNotReachIntoTheNextVersion() {
        let e = Changelog.parse("## 0.2.0\n### Sound\n- One\n### Saves\n## 0.1.0\n- Two")
        #expect(e.map { $0.rows.map(\.text) } == [["Sound", "One"], ["Two"]])
    }

    @Test func olderFormsShowOnlyTheirLines() {
        #expect(shown("## 0.2.0 (2026-12-26)\n\nFixes:\n\n- One\n\nTechnical changes:\n- Two") == ["item: One", "item: Two"])
        #expect(shown("## 0.1.0 (2026-11-27)\n\nFirst release: built on your Mac.\n\n- One\n\nThe end.") == ["item: One"])
    }

    @Test func emptyOrOddTextGivesNothing() {
        #expect(Changelog.parse("").isEmpty)
        #expect(Changelog.newer(than: "not-a-version", in: text).isEmpty)
    }
}
