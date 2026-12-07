import runpy
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

M = runpy.run_path(str(Path(__file__).resolve().parents[2] / "admin/prepare-transifex-upload.py"))
read, delta, values = M["read"], M["delta"], M["values"]


def root(messages):
    return ET.fromstring("<TS><context><name>Test</name>" + messages + "</context></TS>")


def msg(source, text, attrs="", status=""):
    return f'<message {attrs}><source>{source}</source><translation {status}>{text}</translation></message>'


def plural(*forms):
    return "".join(f"<numerusform>{v}</numerusform>" for v in forms)


class UploadTest(unittest.TestCase):
    def test_only_new_finished_safe_strings(self):
        local = root(msg("A %1", "B %1") + msg("C", "D") + msg("E", "F")
                     + msg("G %1", "H") + msg("I", "J", status='type="unfinished"')
                     + msg("K", "L", status='type="vanished"') + msg("M", "N"))
        remote = root(msg("A %1", "") + msg("C", "Old") + msg("E", "F") + msg("G %1", ""))
        out, report = delta(local, read(remote), read(remote), "de")
        self.assertEqual([k[1] for k in read(out)], ["A %1"])
        self.assertEqual({d["reason"] for d in report},
                         {"conflict", "missing-source", "incomplete-or-placeholder-mismatch"})

    def test_plural_default_and_experimental(self):
        local = root(msg("%n item", plural("%n Ding", "%n Dinge"), 'numerus="yes"'))
        remote = root(msg("%n item", plural("", ""), 'numerus="yes"'))
        out, report = delta(local, read(remote), read(remote), "de")
        self.assertFalse(read(out))
        self.assertEqual(report[0]["reason"], "plural-deferred")
        out, report = delta(local, read(remote), read(remote), "de", True)
        self.assertEqual(len(read(out)), 1)
        self.assertFalse(report)

    def test_cldr_extra_form_not_lost_or_guessed(self):
        t = ET.fromstring("<translation>" + plural("%n a", "%n b", "%n c") + "</translation>")
        r = ET.fromstring("<translation>" + plural("%n a", "%n b", "%n c", "%n d") + "</translation>")
        self.assertEqual(values(M["plural_for_upload"]("ru", t, r)), values(r))
        r[-1].text = ""
        self.assertIsNone(M["plural_for_upload"]("pl", t, r))

    def test_verify(self):
        a, b, c, d = ("a",), ("b",), ("c",), ("d",)
        self.assertEqual(M["verify_values"]({a: 1, b: 2, c: 3}, {b: 4, d: 5}, {b: 4, c: 6}),
                         {"lost": [a], "unexpected": [c], "unconfirmed": [d]})


if __name__ == "__main__":
    unittest.main()
