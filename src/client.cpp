#include "Opt.h"
#include "lp.hpp"
#include <charconv>
#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <sstream>

namespace lp {
Result dispatch(const Config &config, uint64_t id, const string &payload) {
    require(!config.peers.empty(), "no peers supplied");
    string failures;
    auto size = uint32_t(config.peers.size());
    for (uint32_t i = 0; i < size; i++) {
        auto &peer = config.peers[linked_Peer(id, i, size)];
        try {
            return {peer, request(peer, config.key, payload, config.timeout)};
        } catch (const JobError &e) {
            throw JobError("job " + std::to_string(id) + ": " + e.what());
        } catch (const Error &e) {
            failures += " " + peer + " " + e.what();
        }
    }
    throw Error("job " + std::to_string(id) + " failed:" + failures);
}
namespace {
int64_t integer(const string &text) {
    auto begin = text.find_first_not_of(" \r\n\t");
    auto end = text.find_last_not_of(" \r\n\t");
    require(begin != string::npos, "empty integer output");
    int64_t value = 0;
    auto last = text.data() + end + 1;
    auto result = std::from_chars(text.data() + begin, last, value);
    require(result.ec == std::errc{} && result.ptr == last,
            "expected one signed 64-bit integer per job");
    return value;
}
} // namespace
template <typename Consumer>
static void eachResult(const Config &config, const string &code, std::istream &input, Consumer consume) {
    require(config.parallel >= 1 && config.parallel <= 64, "parallelism must be between 1 and 64");
    std::deque<std::future<Result>> pending;
    uint64_t submitted = 0, printed = 0, lineNumber = 0;
    auto emit = [&]() {
        auto result = pending.front().get();
        pending.pop_front();
        consume(printed++, result);
    };
    for (string line; std::getline(input, line);) {
        ++lineNumber;
        if (lineNumber == 1 && line.compare(0, 3, "\xef\xbb\xbf") == 0)
            line.erase(0, 3);
        if (line.find_first_not_of(" \r\t") == string::npos)
            continue;
        Args args;
        try {
            args = parseArgs(line);
        } catch (const Error &e) {
            throw Error("line " + std::to_string(lineNumber) + ": " + e.what());
        }
        const auto id = submitted++;
        pending.emplace_back(std::async(std::launch::async, [&, id, args = std::move(args)] {
            return dispatch(config, id, job(code, args));
        }));
        if (pending.size() >= config.parallel)
            emit();
    }
    require(input.eof(), "job file read failed");
    while (!pending.empty())
        emit();
}
static void printRow(std::ostream &out, uint64_t id, const Result &result) {
    out << "{\"id\":" << id << ",\"peer\":" << quote(result.peer)
        << ",\"output\":" << quote(result.output) << "}\n";
    out.flush();
}
void batch(const Config &config, const string &code, std::istream &input, std::ostream &out,
           bool sum) {
    int64_t total = 0;
    eachResult(config, code, input, [&](uint64_t id, const Result &result) {
        if (!sum)
            return printRow(out, id, result);
        int64_t n = integer(result.output);
        if ((n > 0 && total > INT64_MAX - n) || (n < 0 && total < INT64_MIN - n))
            throw Error("sum overflow");
        total += n;
    });
    if (sum)
        out << total << "\n";
}
void demo(const fs::path &self, const fs::path &vm) {
    auto examples = self.parent_path() / "examples";
    auto code = compileFile(vm, examples / "square.linked");
    Config config;
    config.key = keygen();
    setKey(config.key);
    Args args{"serve", "--bind", "127.0.0.1:0", "--interpreter", vm.u8string()};
    Process a(self, args), b(self, args);
    setKey("");
    config.peers = {a.ready(), b.ready()};
    require(config.peers[0] != config.peers[1], "expected two distinct nodes");
    std::ifstream rows(examples / "jobs.jsonl");
    int64_t count = 0, total = 0;
    eachResult(config, code, rows, [&](uint64_t id, const Result &r) {
        ++count;
        auto n = integer(r.output);
        require(count <= 8 && n == count * count && r.peer == config.peers[id % 2],
                "unexpected job order, output or node assignment");
        total += n;
        printRow(std::cout, id, r);
    });
    require(count == 8 && total == 204, "incorrect square sum");
    std::ifstream ranges(examples / "ranges.jsonl");
    std::ostringstream totals;
    batch(config, compileFile(vm, examples / "range.linked"), ranges, totals, true);
    require(totals.str() == "50005000\n", "incorrect range sum");
    std::cout << "PASS: 2 nodes, " << count << " jobs, sum = " << total
              << "\nPASS: 4 ranges, sum = " << totals.str();
}
} // namespace lp
