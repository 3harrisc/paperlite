"""Decide whether a push to main should publish a new release.

Usage: python installer/release_needed.py <version> < existing-tags.txt
Prints "true" when no existing release tag means the same version
(v0.4, v0.4.0 and 0.4.0 are the same, see updater.same_version), else "false".
"""

import os
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from paperlite.core.updater import same_version  # noqa: E402


def release_needed(version: str, tags: list[str]) -> bool:
    return not any(same_version(t, version) for t in tags if t.strip())


if __name__ == "__main__":
    tags = [line.strip() for line in sys.stdin]
    print("true" if release_needed(sys.argv[1], tags) else "false")
