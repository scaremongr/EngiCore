"""W8-R2-02: Independent control-pair & result-verification oracle tests.

Run from repository root:
    python -m unittest qa/quality/test_outcome_pairs.py -v
"""
from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

from qa.oracles import document_oracles as do
from qa.oracles import w8_outcome_pairs as op


REQUIRED_RESULT_FIELDS = (
    "domain",
    "status",
    "completeness",
    "violations",
    "checks_run",
    "evidence",
    "sha256",
)
VALID_STATUSES = {"verified", "failed_content", "unknown_no_reference"}
VALID_COMPLETENESS = {"full", "partial", "none"}
EXPECTED_DOMAINS = ("dwg_dxf", "pdf", "word", "excel", "markdown")


class OutcomePairsTests(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="w8_r202_")
        self.root = Path(self._tmp.name)

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def _assert_result_schema(self, res: dict, expected_domain: str) -> None:
        for key in REQUIRED_RESULT_FIELDS:
            self.assertIn(key, res, f"Missing required result field: {key}")
        self.assertEqual(res["domain"], expected_domain)
        self.assertIn(res["status"], VALID_STATUSES)
        self.assertIn(res["completeness"], VALID_COMPLETENESS)
        self.assertIsInstance(res["violations"], list)
        self.assertIsInstance(res["checks_run"], list)
        self.assertIsInstance(res["evidence"], dict)
        self.assertIsInstance(res["sha256"], str)
        for v in res["violations"]:
            self.assertIsInstance(v, dict)
            self.assertIn("code", v)
            self.assertIn("message", v)

    def _violation_codes(self, res: dict) -> set[str]:
        return {v["code"] for v in res["violations"]}

    def test_generate_all_control_pairs_contract_and_determinism(self) -> None:
        dir_a = self.root / "pairs_a"
        dir_b = self.root / "pairs_b"
        pairs_a = op.generate_all_control_pairs(dir_a)
        pairs_b = op.generate_all_control_pairs(dir_b)

        self.assertEqual(tuple(sorted(pairs_a.keys())), tuple(sorted(EXPECTED_DOMAINS)))
        self.assertTrue((dir_a / "manifest.json").exists())
        manifest = json.loads((dir_a / "manifest.json").read_text(encoding="utf-8"))
        self.assertEqual(set(manifest["domains"].keys()), set(EXPECTED_DOMAINS))

        for domain in EXPECTED_DOMAINS:
            entry_a = pairs_a[domain]
            entry_b = pairs_b[domain]
            self.assertTrue(Path(entry_a["correct_path"]).exists())
            self.assertTrue(Path(entry_a["wrong_path"]).exists())
            self.assertTrue(Path(entry_a["corrupt_path"]).exists())
            # Deterministic byte output across independent runs
            self.assertEqual(
                do.sha256_file(Path(entry_a["correct_path"])),
                do.sha256_file(Path(entry_b["correct_path"])),
                f"Non-deterministic correct artifact for {domain}",
            )
            self.assertEqual(
                do.sha256_file(Path(entry_a["wrong_path"])),
                do.sha256_file(Path(entry_b["wrong_path"])),
                f"Non-deterministic wrong artifact for {domain}",
            )

            # Correct verifies full; wrong_after_success fails content
            ok_res = op.verify_control_pair(domain, entry_a["correct_path"], entry_a["reference"])
            self._assert_result_schema(ok_res, domain)
            self.assertEqual(ok_res["status"], "verified", f"{domain} correct failed: {ok_res}")
            self.assertEqual(ok_res["completeness"], "full")
            self.assertEqual(ok_res["violations"], [])
            self.assertEqual(ok_res["sha256"], do.sha256_file(Path(entry_a["correct_path"])))

            bad_res = op.verify_control_pair(domain, entry_a["wrong_path"], entry_a["reference"])
            self._assert_result_schema(bad_res, domain)
            self.assertEqual(bad_res["status"], "failed_content", f"{domain} wrong passed: {bad_res}")
            self.assertGreater(len(bad_res["violations"]), 0)

    def test_dwg_dxf_checks_units_bounds_layer_and_binary_dwg(self) -> None:
        pair = op.generate_dwg_dxf_pair(self.root / "dwg_dxf")
        bad_res = op.verify_dwg_dxf(pair["wrong_path"], pair["reference"])
        self._assert_result_schema(bad_res, "dwg_dxf")
        codes = self._violation_codes(bad_res)
        self.assertEqual(bad_res["status"], "failed_content")
        self.assertIn("DWG_INSUNITS_MISMATCH", codes)
        self.assertIn("DWG_BOUNDS_MISMATCH", codes)
        self.assertIn("DWG_MISSING_LAYER", codes)
        self.assertEqual(bad_res["evidence"]["insunits"], 1)

        ok_res = op.verify_dwg_dxf(pair["correct_path"], pair["reference"])
        self.assertEqual(ok_res["status"], "verified")
        self.assertEqual(ok_res["completeness"], "full")
        self.assertEqual(ok_res["evidence"]["insunits"], 4)
        self.assertIn("AR-WALL", ok_res["evidence"]["layers"])

        # Synthetic binary DWG (from document_oracles.py) support & CRC failure detection
        dwg_ok = self.root / "dwg_bin" / "ok.dwg"
        do.generate_synthetic_dwg(dwg_ok, "WALL-A", 3, (1000.0, 2000.0, 0.0), sheet_name="A1")
        dwg_ref = {
            "target_id": "WALL-A",
            "revision": 3,
            "control_point": (1000.0, 2000.0, 0.0),
        }
        res_bin_ok = op.verify_dwg_dxf(dwg_ok, dwg_ref)
        self._assert_result_schema(res_bin_ok, "dwg_dxf")
        self.assertEqual(res_bin_ok["status"], "verified")
        self.assertEqual(res_bin_ok["completeness"], "full")

        # Flip a byte to break CRC32
        dwg_bad_crc = self.root / "dwg_bin" / "bad_crc.dwg"
        raw = bytearray(dwg_ok.read_bytes())
        raw[20] ^= 0xFF
        dwg_bad_crc.write_bytes(bytes(raw))
        res_bin_bad = op.verify_dwg_dxf(dwg_bad_crc, dwg_ref)
        self.assertEqual(res_bin_bad["status"], "failed_content")
        self.assertIn("OPENABILITY_FAILED", self._violation_codes(res_bin_bad))

        # Wrong coordinates/revision in valid CRC binary DWG
        dwg_wrong = self.root / "dwg_bin" / "wrong.dwg"
        do.generate_synthetic_dwg(dwg_wrong, "WALL-A", 2, (999.0, 2000.0, 0.0), sheet_name="A1")
        res_bin_wrong = op.verify_dwg_dxf(dwg_wrong, dwg_ref)
        self.assertEqual(res_bin_wrong["status"], "failed_content")
        self.assertIn("DWG_REVISION_MISMATCH", self._violation_codes(res_bin_wrong))
        self.assertIn("DWG_CONTROL_POINT_MISMATCH", self._violation_codes(res_bin_wrong))

    def test_pdf_checks_page_count_mediabox_and_visibility(self) -> None:
        pair = op.generate_pdf_pair(self.root / "pdf")
        ok_res = op.verify_pdf(pair["correct_path"], pair["reference"])
        self._assert_result_schema(ok_res, "pdf")
        self.assertEqual(ok_res["status"], "verified")
        self.assertEqual(ok_res["completeness"], "full")
        self.assertEqual(ok_res["evidence"]["page_count"], 2)
        self.assertEqual(ok_res["evidence"]["blank_pages"], [])
        self.assertEqual(ok_res["evidence"]["clipped_items"], [])

        bad_res = op.verify_pdf(pair["wrong_path"], pair["reference"])
        self._assert_result_schema(bad_res, "pdf")
        codes = self._violation_codes(bad_res)
        self.assertEqual(bad_res["status"], "failed_content")
        self.assertIn("PDF_BLANK_PAGE", codes)
        self.assertIn("PDF_CLIPPED_CONTENT", codes)
        self.assertIn(1, bad_res["evidence"]["blank_pages"])
        self.assertGreater(len(bad_res["evidence"]["clipped_items"]), 0)

    def test_word_checks_table_values_and_neighbor_section_integrity(self) -> None:
        pair = op.generate_word_pair(self.root / "word")
        ok_res = op.verify_word(pair["correct_path"], pair["reference"])
        self._assert_result_schema(ok_res, "word")
        self.assertEqual(ok_res["status"], "verified")
        self.assertEqual(ok_res["completeness"], "full")

        bad_res = op.verify_word(pair["wrong_path"], pair["reference"])
        self._assert_result_schema(bad_res, "word")
        codes = self._violation_codes(bad_res)
        self.assertEqual(bad_res["status"], "failed_content")
        self.assertIn("DOCX_TABLE_CELL_MISMATCH", codes)
        self.assertIn("DOCX_NEIGHBOR_CORRUPTED", codes)
        self.assertIn("§3", bad_res["evidence"]["corrupted_sections"])

    def test_excel_checks_live_formula_dimensions_and_neighbor_invariance(self) -> None:
        pair = op.generate_excel_pair(self.root / "excel")
        ok_res = op.verify_excel(pair["correct_path"], pair["reference"])
        self._assert_result_schema(ok_res, "excel")
        self.assertEqual(ok_res["status"], "verified")
        self.assertEqual(ok_res["completeness"], "full")
        self.assertIn("C4", ok_res["evidence"]["formulas_found"])

        bad_res = op.verify_excel(pair["wrong_path"], pair["reference"])
        self._assert_result_schema(bad_res, "excel")
        codes = self._violation_codes(bad_res)
        self.assertEqual(bad_res["status"], "failed_content")
        self.assertIn("EXCEL_FORMULA_MISSING", codes)
        self.assertIn("EXCEL_NEIGHBOR_CORRUPTED", codes)

    def test_markdown_checks_sections_numeric_tolerance_and_placeholders(self) -> None:
        pair = op.generate_markdown_pair(self.root / "markdown")
        ok_res = op.verify_markdown(pair["correct_path"], pair["reference"])
        self._assert_result_schema(ok_res, "markdown")
        self.assertEqual(ok_res["status"], "verified")
        self.assertEqual(ok_res["completeness"], "full")
        self.assertEqual(ok_res["evidence"]["placeholders"], [])

        bad_res = op.verify_markdown(pair["wrong_path"], pair["reference"])
        self._assert_result_schema(bad_res, "markdown")
        codes = self._violation_codes(bad_res)
        self.assertEqual(bad_res["status"], "failed_content")
        self.assertIn("MD_MISSING_SECTION", codes)
        self.assertIn("MD_NUMERIC_OUT_OF_TOLERANCE", codes)
        self.assertIn("MD_PLACEHOLDER_FOUND", codes)

    def test_missing_reference_guard_never_claims_verified(self) -> None:
        pairs = op.generate_all_control_pairs(self.root / "no_ref")
        for domain in EXPECTED_DOMAINS:
            with self.subTest(domain=domain):
                res = op.verify_control_pair(domain, pairs[domain]["correct_path"], reference=None)
                self._assert_result_schema(res, domain)
                self.assertEqual(res["status"], "unknown_no_reference")
                self.assertNotEqual(res["status"], "verified")
                self.assertEqual(res["completeness"], "none")
                self.assertIn("MISSING_REFERENCE", self._violation_codes(res))

                # Empty reference dict also must not claim verified
                res_empty = op.verify_control_pair(domain, pairs[domain]["correct_path"], reference={})
                self._assert_result_schema(res_empty, domain)
                self.assertEqual(res_empty["status"], "unknown_no_reference")
                self.assertEqual(res_empty["completeness"], "none")

    def test_partial_verification_guard_reports_partial_completeness(self) -> None:
        pairs = op.generate_all_control_pairs(self.root / "partial")

        partial_refs = {
            "dwg_dxf": {"insunits": 4},  # omits bounds & required_layers
            "pdf": {"expected_page_count": 2},  # omits mediabox & visibility
            "word": {"table": pairs["word"]["reference"]["table"]},  # omits neighbor_sections
            "excel": {"dimensions": pairs["excel"]["reference"]["dimensions"]},  # omits formulas & neighbors
            "markdown": {"required_sections": pairs["markdown"]["reference"]["required_sections"]},  # omits numeric & placeholders
        }
        for domain, ref in partial_refs.items():
            with self.subTest(domain=domain):
                res = op.verify_control_pair(domain, pairs[domain]["correct_path"], ref)
                self._assert_result_schema(res, domain)
                self.assertEqual(res["completeness"], "partial")
                self.assertNotEqual(res["completeness"], "full")
                self.assertTrue(res["evidence"].get("missing_checks"))

    def test_corrupt_and_missing_files_fail_content(self) -> None:
        pairs = op.generate_all_control_pairs(self.root / "corrupt")
        for domain in EXPECTED_DOMAINS:
            with self.subTest(domain=domain, case="corrupt"):
                res = op.verify_control_pair(domain, pairs[domain]["corrupt_path"], pairs[domain]["reference"])
                self._assert_result_schema(res, domain)
                self.assertEqual(res["status"], "failed_content")
                self.assertEqual(res["completeness"], "none")
                self.assertIn("OPENABILITY_FAILED", self._violation_codes(res))

            with self.subTest(domain=domain, case="missing"):
                missing_path = self.root / f"does_not_exist_{domain}.bin"
                res_missing = op.verify_control_pair(domain, missing_path, pairs[domain]["reference"])
                self._assert_result_schema(res_missing, domain)
                self.assertEqual(res_missing["status"], "failed_content")
                self.assertEqual(res_missing["completeness"], "none")
                self.assertIn("OPENABILITY_FAILED", self._violation_codes(res_missing))

    def test_unknown_domain_raises_value_error(self) -> None:
        with self.assertRaises(ValueError):
            op.verify_control_pair("unknown_fmt", self.root / "x", None)


if __name__ == "__main__":
    unittest.main()
