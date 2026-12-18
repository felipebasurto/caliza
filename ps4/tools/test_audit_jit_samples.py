# SPDX-License-Identifier: GPL-3.0-or-later
import unittest
from audit_jit_samples import summarize


class JitSampleTests(unittest.TestCase):
    def test_partial_overwrite_and_sample_bounds(self):
        info = dict(code_base=0x1000, code_size=0x1000)
        samples = {0:0x1000, 1:0x1100, 2:0x1100, 3:0x1101, 4:0x1200, 5:0x2000, 6:0x1000}
        entries = [(0x1100, 1, 2, 2, "EE", ""), (0x10ff, 65, 1, 1, "EE", "")]
        areas, blocks, lengths = summarize(info, samples, entries, 1, 6)
        self.assertEqual(areas, {"outside JIT":1, "EE":3, "unregistered":1})
        self.assertEqual(blocks, {1:2, 2:1})
        self.assertEqual(lengths, {"<=64":1, "65-128":2})
