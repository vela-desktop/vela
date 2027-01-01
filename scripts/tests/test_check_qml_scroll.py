# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import contextlib
import importlib.util
import io
import tempfile
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location("scroll", Path(__file__).parents[1] / "check-qml-scroll.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


def reports(qml: str) -> list[tuple[int, str]]:
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "Test.qml"
        path.write_text(qml)
        return [(r.line, r.rule.split()[0].rstrip(":,")) for r in m.check_file(path, "Test.qml")]


class Views(unittest.TestCase):
    def test_a_view_with_one_passes(self):
        self.assertEqual(reports("""
Flickable {
    function f(a) { return { b: a } }
    WheelScroll {}
}
"""), [])

    def test_a_view_without_one_is_reported(self):
        self.assertEqual(reports("""
Item {
    ListView {
        delegate: Item {}
    }
    contentItem: GridView { clip: true }
}
"""), [(3, "ListView"), (6, "GridView")])

    def test_another_views_does_not_count(self):
        self.assertEqual(reports("""
Flickable {
    Flickable {
        WheelScroll {}
    }
}
"""), [(2, "Flickable")])

    def test_words_and_enumerations_are_not_views(self):
        self.assertEqual(reports("""
// A Flickable { without
Item {
    property string text: "ListView {"
    /* GridView { */
    property int bounds: Flickable.StopAtBounds
}
"""), [])

    def test_a_view_nothing_covers(self):
        self.assertEqual(reports("""
C.ScrollView {
}
"""), [(2, "ScrollView")])


class Pixels(unittest.TestCase):
    def test_reading_them_is_reported(self):
        self.assertEqual(reports("""
WheelHandler {
    onWheel: event => view.move(event.pixelDelta.y)
}
"""), [(3, "pixelDelta")])


class Exceptions(unittest.TestCase):
    def test_a_reason_passes(self):
        self.assertEqual(reports("""
// scroll: the wheel is the volume's
Flickable {
    property real y: wheel.pixelDelta.y // scroll: only the ratio
}
"""), [])

    def test_without_a_reason_it_does_not(self):
        self.assertEqual(reports("""
// scroll:
Flickable {
}
"""), [(3, "Flickable")])


class Repository(unittest.TestCase):
    def test_developer_views_require_their_own_handler(self):
        for folder in ("toolkit/gallery", "toolkit/example"):
            for kind in ("TableView", "TreeView"):
                with self.subTest(folder=folder, view=kind), tempfile.TemporaryDirectory() as directory:
                    root = Path(directory)
                    path = root / folder / "Page.qml"
                    path.parent.mkdir(parents=True)
                    path.write_text(f"{kind} {{ delegate: Item {{ WheelScroll {{}} }} }}")
                    self.assertEqual([r.rule for r in m.check(root)], [f"{kind} without a WheelScroll"])
                    path.write_text(f"{kind} {{ WheelScroll {{}} }}")
                    self.assertEqual(m.check(root), [])

    def test_nothing_to_report(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            status = m.main()
        self.assertEqual(status, 0, out.getvalue())


if __name__ == "__main__":
    unittest.main()
