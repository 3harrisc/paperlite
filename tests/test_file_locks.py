"""Windows file locking: replacing a file another program has open fails with
WinError 5/32. These tests simulate that by making os.replace refuse a path."""

import os

import pymupdf
import pytest

from paperlite.core import compress, fileutil
from test_core import make_scanned_pdf


class Locked:
    """Make os.replace fail for one destination, like Windows does for an open file.

    ``times`` = how many attempts fail before the lock is released (None = forever).
    """

    def __init__(self, monkeypatch, dst, times=None):
        self.dst, self.times, self.calls = os.path.abspath(dst), times, 0
        self.real = os.replace
        monkeypatch.setattr(fileutil.os, "replace", self)
        monkeypatch.setattr(fileutil.time, "sleep", lambda s: None)

    def __call__(self, src, dst):
        if os.path.abspath(dst) == self.dst and (self.times is None or self.calls < self.times):
            self.calls += 1
            err = PermissionError(13, "Access is denied")
            err.winerror = 5
            raise err
        return self.real(src, dst)


def leftovers(folder):
    return [f for f in os.listdir(folder) if f.startswith(("~paperlite-", "tmp"))]


@pytest.fixture
def scan(tmp_path):
    path = str(tmp_path / "scan.pdf")
    make_scanned_pdf(path, pages=1)
    return path


def test_brief_lock_is_retried(monkeypatch, scan, tmp_path):
    lock = Locked(monkeypatch, scan, times=3)  # e.g. antivirus scanning for a moment
    before = os.path.getsize(scan)
    r = compress.compress_pdf(scan, scan, "small")
    assert lock.calls == 3
    assert r.output_path == scan and not r.kept_original
    assert os.path.getsize(scan) < before
    assert leftovers(tmp_path) == []


def test_original_open_elsewhere_saves_a_copy_instead(monkeypatch, scan, tmp_path):
    Locked(monkeypatch, scan)  # e.g. open in another PDF reader
    before = os.path.getsize(scan)
    r = compress.compress_pdf(scan, scan, "small")
    assert r.output_path == compress.compressed_name(scan)
    assert os.path.exists(r.output_path) and os.path.getsize(r.output_path) < before
    assert os.path.getsize(scan) == before  # original untouched
    assert any("open in another program" in n for n in r.notes)
    assert leftovers(tmp_path) == []  # no stray temp file


def test_locked_separate_output_raises_friendly_error(monkeypatch, scan, tmp_path):
    out = str(tmp_path / "out.pdf")
    open(out, "wb").close()
    Locked(monkeypatch, out)
    with pytest.raises(fileutil.FileInUseError) as e:
        compress.compress_pdf(scan, out, "small")
    assert "another program is using it" in str(e.value)
    assert "WinError" not in str(e.value)
    assert leftovers(tmp_path) == []


def test_folder_not_writable(monkeypatch, scan, tmp_path):
    def deny(*a, **k):
        raise PermissionError(13, "Access is denied")

    monkeypatch.setattr(fileutil.tempfile, "mkstemp", deny)
    with pytest.raises(fileutil.FolderNotWritableError) as e:
        compress.compress_pdf(scan, scan, "small")
    assert "Controlled folder access" in str(e.value)


def test_failed_write_leaves_no_temp_and_keeps_existing(tmp_path):
    out = tmp_path / "a.docx"
    out.write_bytes(b"previous")

    def boom(tmp):
        open(tmp, "wb").write(b"half")
        raise RuntimeError("converter crashed")

    with pytest.raises(RuntimeError):
        fileutil.write_via_temp(str(out), boom)
    assert out.read_bytes() == b"previous"
    assert leftovers(tmp_path) == []


def test_convert_output_open_in_word(monkeypatch, tmp_path):
    from paperlite.core import convert

    src = str(tmp_path / "in.pdf")
    d = pymupdf.open()
    d.new_page().insert_text((72, 72), "Hello")
    d.save(src)
    out = str(tmp_path / "in.xlsx")
    open(out, "wb").close()
    Locked(monkeypatch, out)
    with pytest.raises(fileutil.FileInUseError) as e:
        convert.pdf_to_excel(src, out)
    assert "Word or Excel" in str(e.value)
    assert leftovers(tmp_path) == []


def test_app_does_not_hold_the_file_open(tmp_path, scan):
    """The window opens PDFs from memory, so the file stays free to be replaced
    (on Windows an open file can't be). Compress in place while it's open."""
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    os.environ["PAPERLITE_NO_UPDATE_CHECK"] = "1"
    from PySide6.QtWidgets import QApplication

    QApplication.instance() or QApplication([])
    from paperlite.ui.main_window import MainWindow

    win = MainWindow()
    assert win.open_file(scan)
    assert not win.doc.name and win.doc.stream is not None  # loaded from memory, not tied to the file
    before = os.path.getsize(scan)
    r = compress.compress_pdf(scan, scan, "small")
    assert r.output_path == scan and os.path.getsize(scan) < before
    win.doc.load_page(0).get_pixmap(dpi=20)  # the open document still works
    win.dirty = False
    win.close()
