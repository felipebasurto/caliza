# SPDX-License-Identifier: GPL-3.0-or-later
import hashlib
import unittest

import shad_ee as ee


class GuestTests(unittest.TestCase):
    def setUp(self):
        self.log = b"[caliza-ee] begin\n[caliza-ee] ELF entry=00010000 words=45058 crc=7ef7047d\n" + b"".join(
            f"[caliza-ee] sample={i} instructions=1441856 us={us}\n".encode()
            for i, us in enumerate([99, 2, 1, 3, 5, 4])) + b"[caliza-ee] complete\n"

    def test_exact_frame_and_warmup(self):
        self.assertEqual(hashlib.sha256(ee.program()).hexdigest(),
                         "9906587b71c361bf03e093cd495c0d3e595cac22daa89fdd207f49d987a4c42f")
        result = ee.validate(self.log, ee.EXPECTED, 0)
        self.assertEqual(result["median_us"], 3)
        self.assertEqual(result["rgba_sha256"], "c56326175a2f292ab3515cc08eb059450c61b34b18dbcfc2763b91e9e2caec5a")

    def test_partial_or_misleading_results(self):
        for log in (self.log.replace(b"complete", b""), self.log + b"<Critical>", self.log.replace(b"ELF", b""),
                    self.log.replace(b"1441856", b"1441855"), self.log.replace(b"sample=2", b"sample=3"),
                    self.log.replace(b"us=1", b"us=0"), self.log + self.log):
            with self.assertRaises(ValueError):
                ee.validate(log, ee.EXPECTED, 0)
        for frame in (b"", ee.EXPECTED[:-1], ee.EXPECTED[:-1] + b"1"):
            with self.assertRaises(ValueError):
                ee.validate(self.log, frame, 0)
        with self.assertRaises(ValueError):
            ee.validate(self.log, ee.EXPECTED, -5)


if __name__ == "__main__":
    unittest.main()
