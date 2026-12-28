#include "cluster.hpp"

#include <cstdlib>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include "test_certificate.hpp"

#ifdef _WIN32
#include <windows.h>
// After windows.h, which it relies on.
#include <psapi.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace cdn::test {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using namespace std::chrono_literals;

const std::vector<std::string> kNodes{"origin", "edge1", "edge2", "router"};

std::size_t countOf(std::string_view text, std::string_view word) {
    std::size_t count = 0;
    for (auto at = text.find(word); at != std::string_view::npos; at = text.find(word, at + 1)) {
        ++count;
    }
    return count;
}

/// A port nobody uses, outside the range from which systems choose the ports of
/// outgoing connections: one of those could otherwise take it in the meantime.
std::uint16_t freePort() {
    static std::mt19937 random{std::random_device{}()};
    std::uniform_int_distribution<int> ports(20'000, 32'000);
    boost::asio::io_context io;
    while (true) {
        const auto port = static_cast<std::uint16_t>(ports(random));
        boost::asio::ip::tcp::acceptor acceptor(io, boost::asio::ip::tcp::v4());
        boost::system::error_code error;
        acceptor.bind({boost::asio::ip::address_v4::loopback(), port}, error);
        if (!error) {
            return port;
        }
    }
}

}  // namespace

std::string readFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream content;
    content << file.rdbuf();
    return content.str();
}

#ifdef _WIN32

namespace {

[[noreturn]] void failWith(const char* action) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), action);
}

/// Windows ends all processes in a job when its last handle is closed, which
/// happens at the latest when this program ends.
HANDLE sharedJob() {
    static const HANDLE job = [] {
        const HANDLE created = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(created, JobObjectExtendedLimitInformation, &limits,
                                sizeof(limits));
        return created;
    }();
    return job;
}

HANDLE openInheritable(const wchar_t* path, DWORD access, DWORD creation) {
    SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    const HANDLE file =
        CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    &inheritable, creation, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        failWith("opening a file for a node");
    }
    return file;
}

}  // namespace

struct NodeProcess::Handle {
    HANDLE process = nullptr;
    DWORD id = 0;
};

NodeProcess::NodeProcess(const std::vector<std::string>& arguments, const fs::path& output)
    : handle_(std::make_unique<Handle>()) {
    std::wstring command = L"\"" + fs::path(CDN_NODE_PROGRAM).wstring() + L"\"";
    for (const auto& argument : arguments) {
        command += L" \"" + fs::path(argument).wstring() + L"\"";
    }

    // Only these two handles are passed on. Otherwise the node would also inherit
    // the test's sockets, and closing them in the test would have no effect.
    HANDLE handles[]{openInheritable(L"NUL", GENERIC_READ, OPEN_EXISTING),
                     openInheritable(output.c_str(), GENERIC_WRITE, CREATE_ALWAYS)};
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<std::byte> storage(size);
    const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    InitializeProcThreadAttributeList(attributes, 1, 0, &size);
    UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                              sizeof(handles), nullptr, nullptr);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = handles[0];
    startup.StartupInfo.hStdOutput = handles[1];
    startup.StartupInfo.hStdError = handles[1];
    startup.lpAttributeList = attributes;

    // A process group of its own, so that Ctrl+Break reaches this node alone.
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NEW_PROCESS_GROUP | EXTENDED_STARTUPINFO_PRESENT,
                                        nullptr, nullptr, &startup.StartupInfo, &process);
    const DWORD error = GetLastError();
    DeleteProcThreadAttributeList(attributes);
    CloseHandle(handles[0]);
    CloseHandle(handles[1]);
    if (!started) {
        SetLastError(error);
        failWith("starting " CDN_NODE_PROGRAM);
    }
    AssignProcessToJobObject(sharedJob(), process.hProcess);
    CloseHandle(process.hThread);
    handle_->process = process.hProcess;
    handle_->id = process.dwProcessId;
}

NodeProcess::~NodeProcess() {
    kill();
    CloseHandle(handle_->process);
}

void NodeProcess::requestStop() {
    if (!GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, handle_->id)) {
        failWith("sending Ctrl+Break (the tests need a console)");
    }
}

void NodeProcess::kill() {
    TerminateProcess(handle_->process, 99);
    WaitForSingleObject(handle_->process, INFINITE);
}

std::optional<int> NodeProcess::waitForExit(std::chrono::milliseconds timeout) {
    DWORD code = 0;
    if (WaitForSingleObject(handle_->process, static_cast<DWORD>(timeout.count())) !=
            WAIT_OBJECT_0 ||
        !GetExitCodeProcess(handle_->process, &code)) {
        return std::nullopt;
    }
    return static_cast<int>(code);
}

std::size_t NodeProcess::peakMemoryBytes() const {
    PROCESS_MEMORY_COUNTERS counters{};
    K32GetProcessMemoryInfo(handle_->process, &counters, sizeof(counters));
    return counters.PeakWorkingSetSize;
}

#else

struct NodeProcess::Handle {
    pid_t id = 0;
    std::optional<int> exitCode;
};

NodeProcess::NodeProcess(const std::vector<std::string>& arguments, const fs::path& output)
    : handle_(std::make_unique<Handle>()) {
    std::string program = CDN_NODE_PROGRAM;
    std::vector<std::string> words = arguments;
    std::vector<char*> argv{program.data()};
    for (auto& word : words) {
        argv.push_back(word.data());
    }
    argv.push_back(nullptr);
    // Opened before the fork: once this returns, the output of a previous process
    // is gone and cannot be mistaken for that of the new one.
    const int file = open(output.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (file < 0) {
        throw std::system_error(errno, std::generic_category(), "opening " + output.string());
    }

    handle_->id = fork();
    if (handle_->id != 0) {
        close(file);
    }
    if (handle_->id < 0) {
        throw std::system_error(errno, std::generic_category(), "fork");
    }
    if (handle_->id == 0) {
        // Only async-signal-safe calls are allowed here: other threads may have
        // held locks at the moment of the fork.
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        dup2(file, STDOUT_FILENO);
        dup2(file, STDERR_FILENO);
        for (int descriptor = 3; descriptor < 4096; ++descriptor) {
            close(descriptor);  // Above all the test's sockets.
        }
        execv(program.c_str(), argv.data());
        _exit(127);
    }
}

NodeProcess::~NodeProcess() { kill(); }

void NodeProcess::requestStop() { ::kill(handle_->id, SIGTERM); }

void NodeProcess::kill() {
    if (!handle_->exitCode) {
        ::kill(handle_->id, SIGKILL);
        static_cast<void>(waitForExit(10s));
    }
}

std::optional<int> NodeProcess::waitForExit(std::chrono::milliseconds timeout) {
    static_cast<void>(waitUntil(
        [&] {
            int status = 0;
            if (!handle_->exitCode && waitpid(handle_->id, &status, WNOHANG) == handle_->id) {
                handle_->exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
            }
            return handle_->exitCode.has_value();
        },
        timeout));
    return handle_->exitCode;
}

std::size_t NodeProcess::peakMemoryBytes() const {
    const auto status = readFile("/proc/" + std::to_string(handle_->id) + "/status");
    const auto at = status.find("VmHWM:");
    return at == std::string::npos ? 0 : std::stoull(status.substr(at + 6)) * 1024;
}

#endif

Cluster::Cluster()
    : directory_(fs::temp_directory_path() /
                 ("cdn-cluster-" + std::to_string(std::random_device{}()))) {
    fs::create_directories(directory_ / "site");
    setToken(kToken);

    for (const auto& node : kNodes) {
        auto config = json::parse(readFile(fs::path(CDN_CONFIG_DIR) / (node + ".json")));
        config["logging"]["file"] = (directory_ / (node + ".log")).generic_string();
        config["state_file"] = (directory_ / (node + "-state.json")).generic_string();
        if (config.contains("cache")) {
            config["cache"]["directory"] = (directory_ / ("cache-" + node)).generic_string();
        }
        configs_[node] = std::move(config);
    }
    configs_["origin"]["origin"]["root"] = (directory_ / "site").generic_string();
    const auto certificate = makeCertificate(directory_, "server");
    auto& router = configs_["router"];
    router["server"]["tls"]["certificate"] = certificate.certificate;
    router["server"]["tls"]["private_key"] = certificate.privateKey;
    router["router"]["health_check"]["interval_ms"] = 50;
    router["router"]["rate_limit"]["requests_per_second"] = 0;
    router["server"]["max_connections_per_client"] = 0;
    choosePorts();
}

void Cluster::setToken(const char* token) {
    // The nodes inherit the environment of this program.
#ifdef _WIN32
    _putenv_s("CDN_ADMIN_TOKEN", token);
#else
    setenv("CDN_ADMIN_TOKEN", token, 1);
#endif
}

Cluster::~Cluster() {
    processes_.clear();
    std::error_code ignored;
    fs::remove_all(directory_, ignored);
}

void Cluster::choosePorts() {
    std::set<std::uint16_t> ports;
    while (ports.size() < 5) {
        ports.insert(freePort());
    }
    auto next = ports.begin();
    configs_["origin"]["server"]["port"] = *next++;
    for (const auto* edge : {"edge1", "edge2"}) {
        configs_[edge]["server"]["port"] = *next;
        configs_[edge]["upstream"]["port"] = configs_["origin"]["server"]["port"];
        configs_["router"]["router"]["edges"][edge[4] - '1']["port"] = *next++;
    }
    configs_["router"]["server"]["port"] = *next++;
    configs_["router"]["server"]["tls"]["port"] = *next;
}

void Cluster::publish(const fs::path& relative, std::string_view content) const {
    const auto path = directory_ / "site" / relative;
    fs::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary);
    file << content;
    file.close();
    if (!file) {
        throw std::runtime_error("cannot write " + path.string());
    }
}

void Cluster::start(const std::string& node) {
    const auto& config = configs_.at(node);
    const auto path = directory_ / (node + ".json");
    std::ofstream(path) << config.dump(2);
    processes_.erase(node);  // Ends a previous process before its files are reused.
    auto process = std::make_unique<NodeProcess>(std::vector<std::string>{"--config", path.string()},
                                                 directory_ / (node + ".out"));
    // Watching the output rather than trying to connect: on Windows an attempt
    // that comes too early takes two seconds to fail.
    const std::size_t servers = config["server"].contains("tls") ? 2 : 1;
    std::optional<int> exitCode;
    const bool ready = waitUntil([&] {
        exitCode = process->waitForExit(0ms);
        return exitCode || countOf(output(node), "listening on ") == servers;
    });
    if (!ready || exitCode) {
        throw std::runtime_error(node + " did not start: " + output(node));
    }
    processes_[node] = std::move(process);
}

void Cluster::startAll() {
    for (int attempt = 1;; ++attempt) {
        try {
            for (const auto& node : kNodes) {
                start(node);
            }
            break;
        } catch (const std::runtime_error&) {
            // Another program may have taken a port since it was chosen.
            if (attempt == 3 || configs_.empty()) {
                throw;
            }
            processes_.clear();
            choosePorts();
        }
    }
    if (!waitUntil([&] { return countOf(output("router"), "is healthy") == 2; })) {
        throw std::runtime_error("the router does not find its edges: " + output("router"));
    }
}

std::uint16_t Cluster::port(const std::string& node) const {
    return configs_.at(node)["server"]["port"].get<std::uint16_t>();
}

std::uint16_t Cluster::httpsPort() const {
    return configs_.at("router")["server"]["tls"]["port"].get<std::uint16_t>();
}

std::string Cluster::output(const std::string& node) const {
    return readFile(directory_ / (node + ".out"));
}

}  // namespace cdn::test
