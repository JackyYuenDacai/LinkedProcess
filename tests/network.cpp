#include "lp.hpp"
#include <fstream>
#include <iostream>
#include <sstream>
using namespace lp;
namespace {
unsigned count = 0;
void check(bool ok, const string &label) {
    require(ok, "test failed: " + label);
    ++count;
}
template <class F> void rejects(F run, const string &expected) {
    try {
        run();
    } catch (const Error &e) {
        check(string(e.what()).find(expected) != string::npos, e.what());
        return;
    }
    throw Error("expected failure: " + expected);
}
void protocol() {
    check(keygen().size() == 64, "key length");
    // RFC 4231, test case 1
    const auto tag = mac(string(20, '\x0b'), "Hi There");
    check(tag == string("\xb0\x34\x4c\x61\xd8\xdb\x38\x53\x5c\xa8\xaf\xce\xaf\x0b\xf1\x2b"
                 "\x88\x1d\xc2\x00\xc9\x83\x3d\xa7\x26\xe9\x37\x6c\x2e\x32\xcf\xf7",32),
          "HMAC-SHA256");
    rejects([&] { verify(tag, mac(string(20, '\x0b'), "Hi There!")); }, "authentication");
    Args args{"", "one", "中文 🌏", "line\n", "quoted \"word\"", "a\\", "\t"};
    const string code("LNK\1\0\0", 6);
    auto data = decode(job(code, args));
    check(data.args == args && data.code == code, "job round trip");
    check(parseArgs(R"(["\u8ba1\u7b97\ud83c\udf0f"])") == Args{"计算🌏"}, "Unicode escapes");
    for (const auto &bad : {"null", "[1]", "[\"x\",]", "[\"\\u0000\"]", "[\"\\ud800\"]",
                            "[\"\\udfff\"]", "[]junk", "[\"\xc0\x80\"]"})
        rejects([&] { parseArgs(bad); }, "");
    rejects([&] { job(code, Args(129, "a")); }, "too many");
    rejects([&] { job(code, {string(8193, 'z')}); }, "exceed");
    rejects([&] { job("text", {}); }, "bytecode");
    rejects([&] { decode("J\xff\xff\xff\xffxyz123"); }, "argument size");
    rejects([&] { checkAddress("localhost:0"); }, "port");
}
void integration(fs::path lpExe, fs::path vm, fs::path examples) {
    TempDir tmp;
    Config config;
    config.key = keygen();
    setKey(config.key);
    Args server{"serve", "--bind", "127.0.0.1:0", "--interpreter", vm.u8string()};
    Process a(lpExe, server), b(lpExe, server);
    config.peers = {a.ready(), b.ready()};
    auto &addr = config.peers[0];
    auto send = [&](const string &payload) { return request(addr, config.key, payload, Ms(5000)); };
    check(send("P") == "pong", "ping");
    rejects([&] { request(addr, keygen(), "P", Ms(5000)); }, "authentication");
    rejects([&] { send("Jbad"); }, "invalid job");
    rejects([&] { send(job("LNK\1", {})); }, "");
    auto compile = [&](const string &text) {
        Process p(vm, {"compile", "-", (tmp.path / "program.lbc").u8string()}, text);
        check(p.wait(Ms(5000)) == 0, "compile");
        return readFile(tmp.path / "program.lbc");
    };
    auto code = compile("print(1/0);");
    rejects([&] { send(job(code, {})); }, "division by zero");
    check(send("P") == "pong", "alive after bad jobs");
    code = compile("print(arg(0),arg(1),arg(2),arg(3));");
    check(send(job(code, {"计算节点 🌏", "\"hi\"", "a b\\", ""})) == "计算节点 🌏 \"hi\" a b\\ \n",
          "native argv");
    auto square = compileFile(vm, examples / "square.linked");
    auto codefile = tmp.path / "program.lbc";
    writeFile(codefile, square);
    Process run(lpExe, {"run", "--peer", addr, codefile.u8string(), "-7"});
    check(!run.wait(Ms(5000)) && run.output() == "49\n", "CLI single job");
    Process sum(lpExe, {"map", "--peer", addr, "--peer", config.peers[1], "--sum",
                        codefile.u8string(), (examples / "jobs.jsonl").u8string()});
    check(!sum.wait(Ms(10000)) && sum.output() == "204\n", "CLI reduction");
    string offline;
    {
        Process other(lpExe, server);
        offline = other.ready();
    }
    Config retry = config;
    retry.peers = {offline, addr};
    retry.timeout = Ms(3000);
    auto result = dispatch(retry, 0, job(square, {"9"}));
    check(result.peer == addr && result.output == "81\n", "offline peer failover");
    server.insert(server.end(), {"--timeout", "0.001"});
    Process fast(lpExe, server);
    auto fastaddr = fast.ready();
    auto loop = compile("while(true){}");
    rejects([&] { request(fastaddr, config.key, job(loop, {}), Ms(5000)); }, "timed out");
    check(request(fastaddr, config.key, "P", Ms(5000)) == "pong", "alive after timeout");
}
} // namespace
#ifdef _MSC_VER
int wmain(int argc, wchar_t **argv) {
#else
int main(int argc, char **argv) {
#endif
    try {
        protocol();
        if (argc == 4)
            integration(argv[1], argv[2], argv[3]);
        std::cout << count << " checks passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
