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

    @Test func emptyOrOddTextGivesNothing() {
        #expect(Changelog.parse("").isEmpty)
        #expect(Changelog.newer(than: "not-a-version", in: text).isEmpty)
    }
}
