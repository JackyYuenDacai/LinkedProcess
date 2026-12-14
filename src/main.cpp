#include "lp.hpp"
#include <cmath>
#include <fstream>
#include <iostream>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace lp {
namespace {
void help() {
    std::cout
        << "LinkedProcess\n"
           "  lp keygen\n"
           "  lp demo [--interpreter PATH]\n"
           "  lp serve [--bind HOST:PORT] [--interpreter PATH] [--slots N] [--timeout SECONDS]\n"
           "  lp ping --peer HOST:PORT [--peer ...]\n"
           "  lp run --peer HOST:PORT [--timeout SECONDS] CODE [ARGS...]\n"
           "  lp map --peer HOST:PORT [--peer ...] [--parallel N] [--sum] CODE JOBS.jsonl\n"
           "Set LP_KEY to the same generated value for clients and workers.\n";
}
fs::path selfPath(const string &fallback) {
#ifdef _WIN32
    std::wstring path(32768, 0);
    DWORD n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
    if (n && n < path.size())
        return path.substr(0, n);
#else
    std::error_code ec;
    auto self = fs::read_symlink("/proc/self/exe", ec);
    if (!ec)
        return self;
#endif
    return fs::absolute(fs::u8path(fallback));
}
int run(const Args &args) {
    if (args.size() < 2 || args[1] == "--help" || args[1] == "-h") {
        help();
        return args.size() < 2 ? 2 : 0;
    }
    auto cmd = args[1];
    if (cmd == "keygen") {
        require(args.size() == 2, "keygen takes no arguments");
        std::cout << keygen() << "\n";
        return 0;
    }
    require(cmd == "serve" || cmd == "ping" || cmd == "run" || cmd == "map" || cmd == "demo",
            "unknown command, see lp --help");
    auto self = selfPath(args[0]);
    Config config;
    auto path = environment("LP_INTERPRETER");
    if (path.empty())
        config.interpreter = self.parent_path() / ("interpreter" + self.extension().string());
    else
        config.interpreter = fs::u8path(path);
    if (cmd == "serve")
        config.timeout = Ms(10000);
    string address = "127.0.0.1:9410";
    bool sum = false, raw = false;
    Args positional;
    for (size_t i = 2; i < args.size(); ++i) {
        const auto &flag = args[i];
        auto value = [&]() -> const string & {
            require(++i < args.size(), "missing value for " + flag);
            return args[i];
        };
        if (raw) {
            positional.push_back(flag);
            continue;
        }
        if (flag == "--") {
            raw = true;
            continue;
        }
        if (flag == "--help") {
            help();
            return 0;
        }
        if (flag == "--interpreter" && (cmd == "demo" || cmd == "serve"))
            config.interpreter = fs::u8path(value());
        else if (flag == "--bind" && cmd == "serve")
            address = value();
        else if (flag == "--peer" && (cmd == "map" || cmd == "ping" || cmd == "run")) {
            auto peer = value();
            checkAddress(peer);
            config.peers.push_back(peer);
        } else if (flag == "--timeout" && cmd != "demo") {
            size_t used = 0;
            auto s = value();
            double seconds = std::stod(s, &used);
            require(used == s.size() && seconds > 0 && seconds <= 3600, "invalid timeout");
            config.timeout = Ms(int64_t(std::ceil(seconds * 1000)));
        } else if ((flag == "--slots" && cmd == "serve") ||
                   (flag == "--parallel" && cmd == "map")) {
            size_t used = 0;
            auto s = value();
            int n = std::stoi(s, &used);
            require(used == s.size() && n >= 1 && n <= 64, "parallel count must be 1 to 64");
            config.parallel = unsigned(n);
        } else if (flag == "--sum" && cmd == "map")
            sum = true;
        else if (flag.rfind("--", 0) == 0)
            throw Error("unknown option " + flag);
        else
            positional.push_back(flag);
    }
    if (cmd == "demo" || cmd == "serve") {
        require(positional.empty(), "unexpected arguments");
        config.interpreter = fs::absolute(config.interpreter);
        require(fs::is_regular_file(config.interpreter), "provide --interpreter PATH");
    }
    if (cmd == "demo") {
        demo(self, config.interpreter);
        return 0;
    }
    config.key = environment("LP_KEY");
    require(config.key.size() >= 32, "set LP_KEY with lp keygen");
    setKey("");
    if (cmd == "serve") {
        serve(config, address);
        return 0;
    }
    require(!config.peers.empty(), "provide --peer HOST:PORT");
    if (cmd == "ping") {
        require(positional.empty(), "unexpected arguments");
        for (auto &peer : config.peers)
            std::cout << peer << " " << request(peer, config.key, "P", config.timeout) << "\n";
        return 0;
    }
    require(!positional.empty(), "bytecode file required");
    auto code = readFile(fs::u8path(positional[0]));
    if (cmd == "run") {
        auto result =
            dispatch(config, 0, job(code, Args(positional.begin() + 1, positional.end())));
        std::cout << result.output;
    } else {
        require(positional.size() == 2, "provide CODE JOBS.jsonl");
        std::ifstream input(fs::u8path(positional[1]));
        require(bool(input), "cannot open job file");
        batch(config, code, input, std::cout, sum);
    }
    return 0;
}
} // namespace
} // namespace lp
#ifdef _MSC_VER
int wmain(int argc, wchar_t **argv) {
#else
int main(int argc, char **argv) {
#endif
    try {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        lp::Args args;
        for (int i = 0; i < argc; i++)
            args.push_back(lp::fs::path(argv[i]).u8string());
        return lp::run(args);
    } catch (const std::exception &e) {
        std::cerr << "LinkedProcess: " << e.what() << "\n";
        return 1;
    }
}
