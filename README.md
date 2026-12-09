# Cloud Label Allocation

Route exported cloud invoice line items to cost centers using the labels and ownership policy in force on the billing date. Review disputed or untagged spend without dropping it from reconciliation. It runs offline, works with synthetic or locally normalized data, and never connects to a billing account.

## Build and try the demo

Requires a C++17 compiler. There are no runtime package dependencies.

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic allocate.cpp -o cloud-label-allocation
./cloud-label-allocation examples/rules.tsv examples/invoice.tsv
python3 test/test_cli.py ./cloud-label-allocation
```

The demo moves the Relay service from Platform to Delivery on April 1 and credits Delivery for a later refund. Of 9,500 USD minor units, 6,800 are allocated, 1,800 are ambiguous between two teams, and 900 are unmatched. EUR is reconciled separately. The detail rows identify the rules that tied.

## Input and precedence

Export two plain TSV files with the exact headers in the examples:

- **Rules:** `id from to priority center tags`. Start dates are inclusive; end dates are exclusive and may be empty. Leave tags empty only for an intentional catch-all. Give such rules a low priority if tagged rules should win.
- **Invoice lines:** `id date currency minor tags`. Keep credits negative and use the currency's minor unit (for example, 3750 for USD 37.50). Dates are Gregorian `YYYY-MM-DD`. Currency codes are uppercase three-letter identifiers; no FX conversion is performed.
- Tags are case-sensitive and use `key=value;other=value`. Empty tags are allowed; duplicate keys and TSV quoting are not supported. IDs are unique within each file.

The tool selects matching active rules by higher integer priority, then by more required tags. A tie across centers stays ambiguous; equally ranked rules for the same center can jointly justify one allocation. The input line order is preserved and subtotals are sorted by currency and center. All principal and credit amounts remain intact. Integer overflow fails explicitly rather than rounding or wrapping.

## Output and automation

The report contains three TSV tables separated by blank lines: line-by-line attribution, currency reconciliation (`input = allocated + unmatched + ambiguous`), and allocated amounts by center. It never edits the inputs. For CI, append `--strict`: exit 2 means the report exists but there are unresolved rows, even when their amounts net to zero. Exit 1 means malformed input, overflow, or an I/O error.

This is an attribution and review tool. It does not allocate shared costs proportionally, convert currencies, or validate that charges are correct.

MIT licensed.
