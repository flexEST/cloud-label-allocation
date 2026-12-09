"""Integration tests against a compiled C++ CLI passed as argv[1]."""
import csv
import pathlib
import random
import subprocess
import sys
import tempfile
import unittest

BINARY = pathlib.Path(sys.argv.pop(1)).resolve()
EXAMPLES = pathlib.Path(__file__).resolve().parent.parent / "examples"
RULE_HEADER = "id\tfrom\tto\tpriority\tcenter\ttags\n"
LINE_HEADER = "id\tdate\tcurrency\tminor\ttags\n"


def run(rules, lines, strict=False):
    with tempfile.TemporaryDirectory() as directory:
        base = pathlib.Path(directory)
        rp, lp = base / "rules.tsv", base / "lines.tsv"
        rp.write_text(RULE_HEADER + rules, encoding="utf-8")
        lp.write_text(LINE_HEADER + lines, encoding="utf-8")
        return check(rp, lp, strict)


def check(rp, lp, strict=False):
    return subprocess.run(
        [BINARY, rp, lp] + (["--strict"] if strict else []),
        text=True, capture_output=True, check=False, timeout=5
    )


def sections(result):
    return [
        list(csv.DictReader(part.splitlines(), delimiter="\t"))
        for part in result.stdout.strip("\n").split("\n\n")
    ]


class AllocationTests(unittest.TestCase):
    def test_demo_cutover_credits_ambiguity_and_currency(self):
        result = check(EXAMPLES / "rules.tsv", EXAMPLES / "invoice.tsv", strict=True)
        self.assertEqual(result.returncode, 2, result.stderr)
        rows, totals, center = sections(result)
        self.assertEqual([x["status"] for x in rows],
                         ["allocated", "allocated", "allocated", "ambiguous", "unmatched", "allocated"])
        self.assertEqual((rows[0]["center"], rows[1]["center"]), ("platform", "delivery"))
        self.assertEqual(rows[3]["winning_rules"], "analytics-prod;research-prod")
        self.assertEqual(rows[3]["candidate_centers"], "analytics;research")
        self.assertEqual(totals[1], dict(currency="USD", input="9500", allocated="6800",
                                         unmatched="900", ambiguous="1800"))
        self.assertEqual(center[1]["allocated"], "3750")

    def test_priority_then_specificity(self):
        result = run("any\t2024-01-01\t\t0\tfallback\t\n"
                     "team\t2024-01-01\t\t0\tteam\tx=y\n"
                     "priority\t2024-01-01\t\t2\tspecial\tz=1\n",
                     "p\t2024-02-29\tUSD\t1\tx=y;z=1\n"
                     "s\t2024-02-29\tUSD\t2\tx=y\n"
                     "f\t2024-02-29\tUSD\t3\tx=Y\n", strict=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual([r["center"] for r in sections(result)[0]], ["special", "team", "fallback"])

    def test_equal_rank_same_center_is_not_ambiguous(self):
        result = run("z\t2024-01-01\t\t0\tteam\tx=y\n"
                     "a\t2024-01-01\t\t0\tteam\tx=y\n",
                     "l\t2024-02-29\tUSD\t1\tx=y\n", True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(sections(result)[0][0]["winning_rules"], "a;z")

    def test_unmatched_negative_and_zero_still_flagged(self):
        result = run("", "a\t2026-02-28\tUSD\t-7\t\nb\t2026-02-28\tUSD\t0\t\n", True)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertEqual(sections(result)[1][0]["unmatched"], "-7")

    def test_bad_fields_fail_before_any_stdout(self):
        samples = [
            "l\t2025-02-29\tUSD\t1\t",
            "l\t2024-02-29\tusd\t1\t",
            "l\t2024-02-29\tUSD\t01\t",
            "l\t2024-02-29\tUSD\t+1\t",
            "l\t2024-02-29\tUSD\t1\tx=y;x=z",
            "l\t2024-02-29\tUSD\t1\tx=",
            "l\t2024-02-29\tUSD\t1",
            "l\t2024-02-29\tUSD\t1\t\nl\t2024-02-29\tUSD\t1\t",
        ]
        for lines in samples:
            with self.subTest(lines=lines):
                result = run("", lines + "\n")
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, "")
                self.assertIn("lines.tsv:", result.stderr)

    def test_invalid_rule_window_and_duplicate_ids(self):
        rule = "r\t2024-01-01\t\t0\tteam\t\n"
        for rules in (rule + rule, rule.replace("2024-01-01\t\t", "2024-01-01\t2024-01-01\t")):
            with self.subTest(rules=rules):
                result = run(rules, "")
                self.assertEqual(result.returncode, 1)
                self.assertEqual(result.stdout, "")
                self.assertIn("rules.tsv:", result.stderr)

    def test_integer_limits_and_overflow(self):
        for amount, change in ((2**63 - 1, 1), (-(2**63), -1)):
            with self.subTest(amount=amount):
                line = f"a\t2026-02-28\tUSD\t{amount}\t\n"
                single = run("", line)
                self.assertEqual(single.returncode, 0, single.stderr)
                self.assertEqual(sections(single)[1][0]["input"], str(amount))
                both = run("", line + f"b\t2026-02-28\tUSD\t{change}\t\n")
                self.assertEqual(both.returncode, 1)
                self.assertEqual(both.stdout, "")
                self.assertIn("overflow", both.stderr)

    def test_seeded_totals_partition_exactly(self):
        rng = random.Random(824)
        rule = "a\t2024-01-01\t\t0\ta\tx=y\nb\t2024-01-01\t\t0\tb\tz=1\n"
        amounts = [(rng.choice(("USD", "EUR", "AZN")), rng.randint(-10_000, 10_000),
                    rng.choice(("", "x=y", "z=1", "x=y;z=1"))) for _ in range(200)]
        result = run(rule, "".join(
            f"{i}\t2026-02-28\t{currency}\t{amount}\t{label}\n"
            for i, (currency, amount, label) in enumerate(amounts)
        ))
        self.assertEqual(result.returncode, 0, result.stderr)
        rows, totals, centers = sections(result)
        self.assertEqual(len(rows), len(amounts))
        for total in totals:
            currency = total["currency"]
            expected = {k: 0 for k in ("input", "allocated", "unmatched", "ambiguous")}
            for c, amount, tags in amounts:
                if c != currency:
                    continue
                expected["input"] += amount
                key = "ambiguous" if ";" in tags else "allocated" if tags else "unmatched"
                expected[key] += amount
            self.assertEqual({k: int(total[k]) for k in expected}, expected)
            self.assertEqual(sum(int(c["allocated"]) for c in centers if c["currency"] == currency),
                             expected["allocated"])


if __name__ == "__main__":
    unittest.main()
