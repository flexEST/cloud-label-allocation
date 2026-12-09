#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

using Money = std::int64_t;
using Tags = std::map<std::string, std::string>;
using Fields = std::vector<std::string>;

[[noreturn]] void fail(const std::string &reason) { throw std::runtime_error(reason); }

Fields split(const std::string &input, char delimiter) {
    Fields result;
    std::size_t start = 0;
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (input[i] == delimiter) {
            result.push_back(input.substr(start, i - start));
            start = i + 1;
        }
    }
    result.push_back(input.substr(start));
    return result;
}

bool clean(const std::string &s) {
    return !s.empty() && s.front() != ' ' && s.back() != ' ' &&
        std::all_of(s.begin(), s.end(), [](unsigned char c) { return c >= 32 && c != 127; });
}

Money integer(const std::string &s, const std::string &label) {
    Money n = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || std::to_string(n) != s) {
        fail(label + " must be a canonical signed 64-bit integer");
    }
    return n;
}

void add(Money &total, Money n) {
    if ((n > 0 && total > std::numeric_limits<Money>::max() - n) ||
        (n < 0 && total < std::numeric_limits<Money>::min() - n)) {
        fail("signed 64-bit subtotal overflow");
    }
    total += n;
}

bool date(const std::string &s) {
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (i != 4 && i != 7 && (s[i] < '0' || s[i] > '9')) return false;
    }
    const int y = std::stoi(s.substr(0, 4)), m = std::stoi(s.substr(5, 2)), d = std::stoi(s.substr(8, 2));
    const int days[] = {31, 28 + (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)), 31,
                        30, 31, 30, 31, 31, 30, 31, 30, 31};
    return y > 0 && m >= 1 && m <= 12 && d >= 1 && d <= days[m - 1];
}

Tags tags(const std::string &s) {
    Tags out;
    if (s.empty()) return out;
    for (const auto &item : split(s, ';')) {
        const auto parts = split(item, '=');
        if (parts.size() != 2 || !clean(parts[0]) || !clean(parts[1]) ||
            !out.emplace(parts[0], parts[1]).second) {
            fail("expected distinct, nonempty key=value tags separated by semicolons");
        }
    }
    return out;
}

template<class Callback>
void read_tsv(const std::string &path, const std::string &header, Callback parse) {
    std::ifstream in(path);
    if (!in) fail("cannot read " + path);
    std::string row;
    std::size_t number = 0;
    while (std::getline(in, row)) {
        ++number;
        if (!row.empty() && row.back() == '\r') row.pop_back();
        try {
            if (number == 1) {
                if (row != header) fail("unexpected TSV header; expected " + header);
            } else if (!row.empty()) {
                auto fields = split(row, '\t');
                if (fields.size() != split(header, '\t').size()) fail("unexpected field count");
                parse(fields);
            }
        } catch (const std::exception &err) {
            fail(path + ":" + std::to_string(number) + ": " + err.what());
        }
    }
    if (in.bad()) fail("read error in " + path);
    if (!number) fail("missing TSV header in " + path);
}

struct Rule {
    std::string id, from, to, center;
    Money priority;
    Tags required;
};

struct Ledger {
    Money input = 0, allocated = 0, ambiguous = 0, unmatched = 0;
    std::map<std::string, Money> centers;
};

struct Row {
    std::string id, date, currency, status, center;
    Money minor;
    Fields rules;
    std::set<std::string> candidates;
};

template<class Container>
std::string join(const Container &items) {
    std::string out;
    for (const auto &item : items) {
        if (!out.empty()) out += ';';
        out += item;
    }
    return out;
}

std::vector<Rule> read_rules(const std::string &path) {
    std::vector<Rule> rules;
    std::set<std::string> ids;
    read_tsv(path, "id\tfrom\tto\tpriority\tcenter\ttags", [&](const Fields &f) {
        if (!clean(f[0]) || f[0].find(';') != std::string::npos || !ids.insert(f[0]).second)
            fail("invalid or duplicate rule id");
        if (!date(f[1]) || (!f[2].empty() && (!date(f[2]) || f[1] >= f[2])))
            fail("invalid rule dates; to must be later than from");
        if (!clean(f[4]) || f[4].find(';') != std::string::npos) fail("invalid cost center");
        rules.push_back({f[0], f[1], f[2], f[4], integer(f[3], "priority"), tags(f[5])});
    });
    std::sort(rules.begin(), rules.end(), [](const Rule &a, const Rule &b) {
        if (a.priority != b.priority) return a.priority > b.priority;
        if (a.required.size() != b.required.size()) return a.required.size() > b.required.size();
        return a.id < b.id;
    });
    return rules;
}

int run(const std::string &rule_path, const std::string &invoice_path, bool strict) {
    const auto rules = read_rules(rule_path);
    std::set<std::string> ids;
    std::map<std::string, Ledger> ledgers;
    std::vector<Row> out;
    bool unresolved = false;
    read_tsv(invoice_path, "id\tdate\tcurrency\tminor\ttags", [&](const Fields &f) {
        if (!clean(f[0]) || !ids.insert(f[0]).second) fail("invalid or duplicate line id");
        if (!date(f[1])) fail("invalid invoice date");
        if (f[2].size() != 3 || !std::all_of(f[2].begin(), f[2].end(),
            [](char c) { return c >= 'A' && c <= 'Z'; })) fail("invalid currency code");
        Row row{f[0], f[1], f[2], "", "", integer(f[3], "minor"), {}, {}};
        const auto present = tags(f[4]);
        const Rule *best = nullptr;
        for (const auto &r : rules) {
            if (best && (r.priority != best->priority || r.required.size() != best->required.size())) break;
            if (row.date < r.from || (!r.to.empty() && row.date >= r.to)) continue;
            if (!std::all_of(r.required.begin(), r.required.end(), [&](const auto &kv) {
                const auto it = present.find(kv.first);
                return it != present.end() && it->second == kv.second;
            })) continue;
            best = &r;
            row.rules.push_back(r.id);
            row.candidates.insert(r.center);
        }
        auto &t = ledgers[row.currency];
        add(t.input, row.minor);
        if (row.candidates.empty()) {
            row.status = "unmatched";
            add(t.unmatched, row.minor);
            unresolved = true;
        } else if (row.candidates.size() > 1) {
            row.status = "ambiguous";
            add(t.ambiguous, row.minor);
            unresolved = true;
        } else {
            row.status = "allocated";
            row.center = *row.candidates.begin();
            add(t.allocated, row.minor);
            add(t.centers[row.center], row.minor);
        }
        out.push_back(std::move(row));
    });

    std::cout << "id\tdate\tcurrency\tminor\tstatus\tcenter\twinning_rules\tcandidate_centers\n";
    for (const auto &row : out) {
        std::cout << row.id << '\t' << row.date << '\t' << row.currency << '\t' << row.minor << '\t'
                  << row.status << '\t' << row.center << '\t' << join(row.rules) << '\t'
                  << (row.status == "ambiguous" ? join(row.candidates) : "") << '\n';
    }
    std::cout << "\n"
              << "currency\tinput\tallocated\tunmatched\tambiguous\n";
    for (const auto &[currency, t] : ledgers) {
        std::cout << currency << '\t' << t.input << '\t' << t.allocated << '\t' << t.unmatched
                  << '\t' << t.ambiguous << '\n';
    }
    std::cout << "\n"
              << "currency\tcenter\tallocated\n";
    for (const auto &[currency, t] : ledgers) {
        for (const auto &[center, amount] : t.centers)
            std::cout << currency << '\t' << center << '\t' << amount << '\n';
    }
    return strict && unresolved ? 2 : 0;
}

int main(int argc, char **argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--help") {
            std::cout << "Usage: cloud-label-allocation RULES.tsv LINES.tsv [--strict]\n";
            return 0;
        }
        if (argc != 3 && (argc != 4 || std::string(argv[3]) != "--strict"))
            fail("usage: cloud-label-allocation RULES.tsv LINES.tsv [--strict]");
        return run(argv[1], argv[2], argc == 4);
    } catch (const std::exception &err) {
        std::cerr << "cloud-label-allocation: " << err.what() << '\n';
        return 1;
    }
}
