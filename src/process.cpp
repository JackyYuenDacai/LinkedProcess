#include "lp.hpp"
#include <cstdlib>
#include <fstream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace lp {
string readFile(const fs::path &path, size_t limit) {
    std::ifstream input(path, std::ios::binary);
    require(bool(input), "cannot open " + path.u8string());
    string data;
    char buffer[8192];
    while (input.read(buffer, sizeof buffer) || input.gcount()) {
        data.append(buffer, size_t(input.gcount()));
        require(data.size() <= limit, "file too large: " + path.u8string());
    }
    require(input.eof(), "read failed");
    return data;
}
void writeFile(const fs::path &path, const string &data) {
    std::ofstream out(path, std::ios::binary);
    out.write(data.data(), data.size());
    out.close();
    require(bool(out), "cannot write " + path.u8string());
}
TempDir::TempDir() : path(fs::temp_directory_path() / ("linked-" + keygen().substr(0, 32))) {
#ifdef _WIN32
    require(fs::create_directory(path), "cannot create temporary directory");
#else
    require(::mkdir(path.c_str(), 0700) == 0, "cannot create temporary directory");
#endif
}
TempDir::~TempDir() {
    std::error_code ec;
    // Only remove the streams and compiled sample created in this private directory.
    for (auto name : {"stdin", "stdout", "stderr", "program.lbc"})
        fs::remove(path / name, ec);
    fs::remove(path, ec);
}
#ifdef _WIN32
string environment(const char *name) {
    auto key = fs::u8path(name).wstring();
    DWORD size = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
    if (!size)
        return {};
    std::wstring value(size, 0);
    value.resize(GetEnvironmentVariableW(key.c_str(), value.data(), size));
    return fs::path(value).u8string();
}
void setKey(const string &key) {
    require(SetEnvironmentVariableW(L"LP_KEY", key.empty() ? nullptr : fs::u8path(key).c_str()) !=
                0,
            "environment update failed");
}
namespace {
std::wstring quotedArg(const std::wstring &arg) {
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (auto c : arg) {
        if (c == '\\') {
            ++slashes;
            continue;
        }
        out.append(c == '"' ? 2 * slashes + 1 : slashes, L'\\');
        out += c;
        slashes = 0;
    }
    out.append(2 * slashes, L'\\');
    return out + L'"';
}
struct Handle {
    HANDLE h = nullptr;
    ~Handle() {
        if (h && h != INVALID_HANDLE_VALUE)
            CloseHandle(h);
    }
};
struct Attributes {
    LPPROC_THREAD_ATTRIBUTE_LIST ptr = nullptr;
    ~Attributes() {
        if (ptr)
            DeleteProcThreadAttributeList(ptr);
    }
};
} // namespace
#else
string environment(const char *name) {
    auto value = std::getenv(name);
    return value ? value : "";
}
void setKey(const string &key) {
    require((key.empty() ? unsetenv("LP_KEY") : setenv("LP_KEY", key.c_str(), 1)) == 0,
            "environment update failed");
}
#endif

struct Process::Impl {
    TempDir dir;
    bool running = false;
    int status = -1;
#ifdef _WIN32
    Handle process, group;
    void start(const fs::path &exe, const Args &args) {
        std::wstring cmd = quotedArg(exe.wstring());
        for (auto &s : args)
            cmd += L" " + quotedArg(fs::u8path(s).wstring());
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        Handle streams[3];
        HANDLE handles[3];
        const char *files[] = {"stdin", "stdout", "stderr"};
        for (int i = 0; i < 3; ++i) {
            handles[i] = streams[i].h =
                CreateFileW((dir.path / files[i]).c_str(), i ? GENERIC_WRITE : GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                            i ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_TEMPORARY, nullptr);
            require(handles[i] != INVALID_HANDLE_VALUE, "cannot create child streams");
        }
        // Concurrent launches may only inherit their own three standard handles.
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<unsigned char> storage(size);
        auto *list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        require(InitializeProcThreadAttributeList(list, 1, 0, &size) != 0,
                "cannot initialize child handle list");
        Attributes guard{list};
        require(UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                          sizeof(handles), nullptr, nullptr) != 0,
                "cannot isolate child streams");
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = handles[0];
        si.StartupInfo.hStdOutput = handles[1];
        si.StartupInfo.hStdError = handles[2];
        si.lpAttributeList = list;
        PROCESS_INFORMATION pi{};
        group.h = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        require(group.h && SetInformationJobObject(group.h, JobObjectExtendedLimitInformation,
                                                   &limits, sizeof(limits)),
                "cannot initialize process group");
        require(CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                               CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT,
                               nullptr, nullptr, &si.StartupInfo, &pi) != 0,
                "cannot launch " + exe.u8string());
        process.h = pi.hProcess;
        Handle thread{pi.hThread};
        if (!AssignProcessToJobObject(group.h, process.h) || ResumeThread(thread.h) == DWORD(-1)) {
            TerminateProcess(process.h, 1);
            WaitForSingleObject(process.h, INFINITE);
            throw Error("cannot initialize child process");
        }
        running = true;
    }
    bool poll(Ms timeout) {
        if (!running)
            return true;
        DWORD result = WaitForSingleObject(process.h, DWORD(timeout.count()));
        if (result == WAIT_TIMEOUT)
            return false;
        DWORD code = 0;
        require(result == WAIT_OBJECT_0 && GetExitCodeProcess(process.h, &code),
                "process wait failed");
        running = false;
        status = int(code);
        return true;
    }
    ~Impl() {
        if (running) {
            TerminateJobObject(group.h, 1);
            WaitForSingleObject(process.h, INFINITE);
        }
    }
#else
    pid_t pid = -1;
    void start(const fs::path &exe, const Args &args) {
        Args storage{exe.string()};
        storage.insert(storage.end(), args.begin(), args.end());
        std::vector<char *> argv;
        for (auto &arg : storage)
            argv.push_back(arg.data());
        argv.push_back(nullptr);
        posix_spawn_file_actions_t actions;
        require(!posix_spawn_file_actions_init(&actions), "cannot initialize spawn");
        const char *files[] = {"stdin", "stdout", "stderr"};
        int rc = 0;
        for (int i = 0; i < 3 && !rc; ++i)
            rc =
                posix_spawn_file_actions_addopen(&actions, i, (dir.path / files[i]).c_str(),
                                                 i ? O_CREAT | O_TRUNC | O_WRONLY : O_RDONLY, 0600);
        if (!rc)
            rc = posix_spawn(&pid, exe.c_str(), &actions, nullptr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        require(!rc, "cannot launch " + exe.string());
        running = true;
    }
    bool poll(Ms timeout) {
        if (!running)
            return true;
        auto deadline = Clock::now() + timeout;
        for (;;) {
            int code = 0;
            auto done = waitpid(pid, &code, WNOHANG);
            if (done == pid) {
                running = false;
                status = WIFEXITED(code) ? WEXITSTATUS(code) : 1;
                return true;
            }
            if (done < 0 && errno != EINTR)
                throw Error("process wait failed");
            if (Clock::now() >= deadline)
                return false;
            std::this_thread::sleep_for(Ms(2));
        }
    }
    ~Impl() {
        if (running) {
            kill(pid, SIGKILL);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }
#endif
};
Process::Process(const fs::path &exe, const Args &args, const string &input)
    : impl(std::make_unique<Impl>()) {
    writeFile(impl->dir.path / "stdin", input);
    impl->start(fs::absolute(exe), args);
}
Process::~Process() = default;
int Process::wait(Ms timeout) {
    if (!impl->poll(timeout))
        throw JobError("execution timed out");
    return impl->status;
}
string Process::output() const {
    return readFile(impl->dir.path / "stdout", 1048576);
}
string Process::error() const {
    return readFile(impl->dir.path / "stderr").substr(0, 4096);
}
string Process::ready() {
    auto deadline = Clock::now() + Ms(10000);
    while (Clock::now() < deadline) {
        if (impl->poll(Ms(10)))
            throw Error("node failed to start: " + error());
        auto data = output();
        if (data.find('\n') != string::npos) {
            require(data.rfind("listening on ", 0) == 0, "unexpected node startup");
            return data.substr(13, data.find_first_of("\r\n") - 13);
        }
    }
    throw Error("node startup timed out");
}
string compileFile(const fs::path &vm, const fs::path &source) {
    TempDir dir;
    auto out = dir.path / "program.lbc";
    Process compiler(vm, {"compile", source.u8string(), out.u8string()});
    if (compiler.wait(Ms(10000)))
        throw Error("compilation failed: " + compiler.error());
    return readFile(out);
}
} // namespace lp
