# SPDX-License-Identifier: MIT
# Copyright (c) 2026 sanyokkua and contributors
"""A made-up file name for a game.json "data_files" pattern, for the tests of the publish check and the DMG scan."""
import fnmatch
import re
import warnings


def sample(pattern, path_ok=True):
    """A path that matches the pattern; None, with a warning, when none can be built here ("[!..]"), or when the
    pattern has a "/" and the caller's check looks at base names only (path_ok=False)."""
    name = re.sub(r"\[([^]!])[^]]*\]", r"\1", pattern).replace("*", "level").replace("?", "x")
    if fnmatch.fnmatchcase(name, pattern) and (path_ok or "/" not in name):
        return name
    warnings.warn("data_files pattern %r: no sample name for this check, not tested" % pattern)
    return None
