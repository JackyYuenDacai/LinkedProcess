#pragma once
#include <chrono>
#include <filesystem>
#include <iosfwd>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace lp {
namespace fs = std::filesystem;
using std::string;
using Args = std::vector<string>;
using Ms = std::chrono::milliseconds;
using Clock = std::chrono::steady_clock;

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct JobError : Error {
    using Error::Error;
};
inline void require(bool ok, const string &what) {
    if (!ok)
        throw Error(what);
}

string randomBytes(size_t count);
string keygen();
string mac(const string &key, const string &data);
void verify(const string &expected, const string &actual);
string quote(const string &);
Args parseArgs(const string &);
string job(const string &code, const Args &);
struct Job {
    Args args;
    string code;
};
Job decode(const string &);
string readFile(const fs::path &, size_t limit = 4194304);
void writeFile(const fs::path &, const string &);
void setKey(const string &);
string environment(const char *name);

class TempDir {
  public:
    const fs::path path;
    TempDir();
    TempDir(const TempDir &) = delete;
    ~TempDir();
};

// Each invocation has private streams. Only the node launcher needs LP_KEY.
class Process {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    Process(const fs::path &exe, const Args &args, const string &input = {});
    ~Process();
    int wait(Ms timeout);
    string output() const;
    string error() const;
    string ready();
};
struct Config {
    string key;
    fs::path interpreter;
    Ms timeout{20000};
    unsigned parallel = 4;
    Args peers;
};

void checkAddress(const string &, bool allowZero = false);
void serve(const Config &, const string &address);
string request(const string &addr, const string &key, const string &payload, Ms timeout);
struct Result {
    string peer, output;
};
Result dispatch(const Config &, uint64_t id, const string &payload);
void batch(const Config &, const string &code, std::istream &input, std::ostream &out, bool sum);
string compileFile(const fs::path &vm, const fs::path &source);
void demo(const fs::path &self, const fs::path &vm);
} // namespace lp
