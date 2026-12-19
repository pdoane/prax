"""Tests of the corrections that the Arlington generator applies to the pinned model."""

import unittest

from tools.gen import gen_pdf


def model(value):
    """The rows of one type, whose one key has `value` in its Required field."""
    row = {column: "" for column in gen_pdf.COLUMNS}
    row.update(Key="DA", Required=value)
    return {"Field": [row]}


CORRECTION = gen_pdf.Correction("Field", "DA", "Required", "TRUE", "FALSE", "a clause")


class CorrectionTests(unittest.TestCase):
    def test_a_correction_replaces_the_field_that_it_records(self):
        rows = model("TRUE")
        gen_pdf.correct(rows, [CORRECTION])
        self.assertEqual(rows["Field"][0]["Required"], "FALSE")

    def test_a_correction_fails_once_the_model_says_the_corrected_value(self):
        with self.assertRaisesRegex(SystemExit, "already gives"):
            gen_pdf.correct(model("FALSE"), [CORRECTION])

    def test_a_correction_fails_once_the_model_says_another_value(self):
        with self.assertRaisesRegex(SystemExit, "not 'TRUE'"):
            gen_pdf.correct(model("fn:IsRequired(@FT==Tx)"), [CORRECTION])

    def test_a_correction_fails_once_its_row_is_gone(self):
        with self.assertRaisesRegex(SystemExit, "matches 0 rows"):
            gen_pdf.correct({"Field": []}, [CORRECTION])
        with self.assertRaisesRegex(SystemExit, "matches 0 rows"):
            gen_pdf.correct({}, [CORRECTION])

    def test_a_correction_may_not_be_given_twice(self):
        with self.assertRaisesRegex(SystemExit, "given twice"):
            gen_pdf.correct(model("TRUE"), [CORRECTION, CORRECTION])


if __name__ == "__main__":
    unittest.main()
