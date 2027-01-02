"""scripts/helpers.py extract's tar filter (inside_filter, what Python before 3.12 uses): a relative link is resolved
from its own folder, so llvm-mingw's `<arch>/include -> ../generic-w64-mingw32/include` unpacks (Python 3.10's backported
"data" filter refused it: the pull requests' builders' first CI run), and nothing lands or links outside the folder.

    python -I -B tests/test_helpers_extract.py
"""
import io
from pathlib import Path
import sys
import tarfile
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.append(str(ROOT / "scripts"))
import helpers  # noqa: E402


def tar(path, members):
    with tarfile.open(path, "w") as t:
        for name, link in members:
            info = tarfile.TarInfo(name)
            if link is None:
                info.size = 1
                t.addfile(info, io.BytesIO(b"x"))
            else:
                info.type, info.linkname = tarfile.SYMTYPE, link
                t.addfile(info)


class InsideFilter(unittest.TestCase):
    def need_symlinks(self, folder):
        try:
            (Path(folder) / "link-probe").symlink_to("target")
        except OSError:
            self.skipTest("links need a privilege on this Windows")
        (Path(folder) / "link-probe").unlink()

    def unpack(self, members):
        with tempfile.TemporaryDirectory() as d:
            tar(Path(d, "a.tar"), members)
            out = Path(d, "out")
            with tarfile.open(Path(d, "a.tar")) as t:
                t.extractall(out, filter=helpers.inside_filter)
            return sorted(p.relative_to(out).as_posix() for p in out.rglob("*"))

    def test_a_relative_link_in_a_subfolder_is_kept(self):
        with tempfile.TemporaryDirectory() as d:
            self.need_symlinks(d)
        got = self.unpack([("m/generic/include/h.h", None), ("m/arch/include", "../generic/include")])
        self.assertIn("m/arch/include", got)

    def test_nothing_outside(self):
        for members in ([("m/a", "../../x")], [("m/a", "/etc/passwd")], [("../x", None)], [("/abs", None)]):
            with self.subTest(members=members), self.assertRaises(tarfile.FilterError):
                self.unpack(members)

    def test_no_name_as_windows_reads_it_leads_outside(self):
        for name in (r"m\..\..\x", r"\abs", "C:x", r"C:\x", "m/C:x", "m/a:stream"):
            with self.subTest(name=name), self.assertRaises(tarfile.FilterError):
                helpers.inside_filter(tarfile.TarInfo(name), str(ROOT / "out"))
            link = tarfile.TarInfo("m/l")
            link.type, link.linkname = tarfile.SYMTYPE, name
            with self.subTest(link=name), self.assertRaises(tarfile.FilterError):
                helpers.inside_filter(link, str(ROOT / "out"))

    def test_a_link_s_target_is_from_where_the_link_lands(self):
        # (m/l/l2 lands beside m/l, the folder m/l leads to: ../../x is outside from there)
        with tempfile.TemporaryDirectory() as d:
            out = Path(d, "out")
            (out / "m").mkdir(parents=True)
            try:
                (out / "m/l").symlink_to(".", target_is_directory=True)
            except OSError:
                self.skipTest("links need a privilege on this Windows")
            link = tarfile.TarInfo("m/l/l2")
            link.type, link.linkname = tarfile.SYMTYPE, "../../x"
            with self.assertRaises(tarfile.FilterError):
                helpers.inside_filter(link, str(out))

    def test_nothing_is_written_through_a_link_at_the_member_s_own_place(self):
        # (a link that was there before: a file opened there, or a folder made, would be the one it leads to. A hard link too:
        # tarfile writes its data there when it can't link)
        with tempfile.TemporaryDirectory() as d:
            out = Path(d, "out")
            out.mkdir()
            Path(d, "outside").mkdir()
            Path(d, "kept").write_bytes(b"kept")
            Path(out, "inside").write_bytes(b"x")
            try:
                (out / "file").symlink_to("../kept")
                (out / "new").symlink_to("../made")   # (to nothing yet: a write would make it)
                (out / "folder").symlink_to("../outside", target_is_directory=True)
            except OSError:
                self.skipTest("links need a privilege on this Windows")
            for name, kind in (("file", tarfile.REGTYPE), ("new", tarfile.REGTYPE), ("folder", tarfile.DIRTYPE),
                               ("file", tarfile.LNKTYPE)):
                member = tarfile.TarInfo(name)
                member.type, member.linkname = kind, "inside" if kind == tarfile.LNKTYPE else ""
                with self.subTest(name=name, kind=kind), self.assertRaises(tarfile.FilterError):
                    helpers.inside_filter(member, str(out))
            # (through tarfile itself)
            tar(Path(d, "a.tar"), [("file", None)])
            with tarfile.open(Path(d, "a.tar")) as t, self.assertRaises(tarfile.FilterError):
                t.extractall(out, filter=helpers.inside_filter)
            self.assertEqual(Path(d, "kept").read_bytes(), b"kept")
            self.assertFalse(Path(d, "made").exists())
            # (a link member replaces the link that is there: tarfile removes it first)
            link = tarfile.TarInfo("file")
            link.type, link.linkname = tarfile.SYMTYPE, "inside"
            self.assertEqual(helpers.inside_filter(link, str(out)).linkname, "inside")

    def test_extract_unpacks_it(self):
        with tempfile.TemporaryDirectory() as d:
            self.need_symlinks(d)
            tar(Path(d, "a.tar"), [("m/generic/include/h.h", None), ("m/arch/include", "../generic/include")])
            helpers.extract(str(Path(d, "a.tar")), str(Path(d, "out")))
            self.assertEqual(Path(d, "out/m/arch/include/h.h").read_bytes(), b"x")


if __name__ == "__main__":
    unittest.main()
