"""Safe file writing on Windows.

Windows won't replace a file that another program has open. The error is
WinError 5 "Access is denied" or WinError 32 "being used by another process".
Common culprits are a PDF reader, File Explorer's preview pane, OneDrive or
Dropbox syncing, and antivirus scanning a freshly written file. Most of those
locks only last a moment, so we retry briefly before giving up, and we never
leave the temporary file behind.
"""

from __future__ import annotations

import os
import tempfile
import time
from typing import Callable

# total wait is about 2.5 seconds: long enough for antivirus/sync to let go,
# short enough not to feel stuck
RETRY_DELAYS = (0.05, 0.1, 0.2, 0.3, 0.5, 0.6, 0.75)


class FileInUseError(PermissionError):
    """The destination is locked by another program (or we may not write there)."""

    def __init__(self, path: str, hint: str | None = None):
        self.path = path
        super().__init__(
            f"Couldn't save over {os.path.basename(path)} because another program is using it. "
            + (hint or "Close it anywhere it's open (including File Explorer's preview pane), "
                       "or wait for OneDrive to finish syncing, then try again.")
        )


class FolderNotWritableError(PermissionError):
    """Windows won't let PaperLite create files in this folder."""

    def __init__(self, folder: str):
        self.folder = folder
        super().__init__(
            f"PaperLite isn't allowed to save files in {folder}. If Windows Security's "
            "\"Controlled folder access\" (ransomware protection) is on, allow PaperLite through it, "
            "or save to a different folder."
        )


def make_temp(folder: str, suffix: str = ".tmp") -> str:
    """Create an empty temp file in ``folder`` and return its path."""
    try:
        fd, tmp = tempfile.mkstemp(prefix="~paperlite-", suffix=suffix, dir=folder)
    except PermissionError as e:
        raise FolderNotWritableError(folder) from e
    os.close(fd)
    return tmp


def _is_lock_error(e: OSError) -> bool:
    # winerror 5 = access denied, 32 = sharing violation, 33 = lock violation
    return isinstance(e, PermissionError) or getattr(e, "winerror", None) in (5, 32, 33)


def replace_file(src: str, dst: str, delays: tuple[float, ...] = RETRY_DELAYS, keep_src: bool = False) -> None:
    """Move ``src`` over ``dst``, retrying while ``dst`` is briefly locked.

    On failure :class:`FileInUseError` is raised and ``src`` is deleted,
    unless ``keep_src`` is set (so the caller can try somewhere else).
    """
    for delay in (*delays, None):
        try:
            os.replace(src, dst)
            return
        except OSError as e:
            if not _is_lock_error(e) or delay is None:
                if not keep_src:
                    remove_quietly(src)
                if _is_lock_error(e):
                    raise FileInUseError(dst) from e
                raise
            time.sleep(delay)


def remove_quietly(path: str) -> None:
    try:
        os.remove(path)
    except OSError:
        pass


def write_via_temp(output_path: str, write: Callable[[str], None]) -> None:
    """Write ``output_path`` through a temp file in the same folder, then swap
    it in. A failed write never leaves half a file or a stray temp file, and
    never touches an existing ``output_path``."""
    out_dir = os.path.dirname(os.path.abspath(output_path)) or "."
    tmp = make_temp(out_dir, os.path.splitext(output_path)[1] or ".tmp")
    try:
        write(tmp)
    except BaseException:
        remove_quietly(tmp)
        raise
    replace_file(tmp, output_path)
