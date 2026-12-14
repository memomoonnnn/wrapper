#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#include <direct.h>
#define getpid _getpid
#else
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <limits.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

static std::string g_host = "127.0.0.1";
static std::string g_hostPort = "12340";
static std::string g_guestPort = "12340";
static std::string g_guestHost = "0.0.0.0";
static std::string g_memory = "512";
static std::string g_smp = "2";
static std::string g_forcedAccel;
static std::string g_qemuBin;

static std::string getEnv(const char* name, const std::string& def) {
    const char* v = std::getenv(name);
    return v && *v ? v : def;
}

static bool fileExists(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return f.good();
}

static std::string executableDir() {
#ifdef _WIN32
    char buf[MAX_PATH];
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n == MAX_PATH) return "";
    std::string path(buf, n);
    size_t pos = path.find_last_of("\\/");
    return pos == std::string::npos ? "" : path.substr(0, pos);
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return "";
    std::string path(buf);
    size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? "" : path.substr(0, pos);
#else
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return "";
    buf[n] = '\0';
    std::string path(buf);
    size_t pos = path.find_last_of('/');
    return pos == std::string::npos ? "" : path.substr(0, pos);
#endif
}

static std::string qemuName() {
#ifdef _WIN32
    return "qemu-system-x86_64.exe";
#else
    return "qemu-system-x86_64";
#endif
}

static bool findOnPath(const std::string& name, std::string& out) {
    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv) return false;
    std::string path(pathEnv);
#ifdef _WIN32
    const char sep = ';';
#else
    const char sep = ':';
#endif
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find(sep, start);
        if (end == std::string::npos) end = path.size();
        std::string dir = path.substr(start, end - start);
        if (!dir.empty()) {
            std::string candidate = dir + "/" + name;
            if (fileExists(candidate)) { out = candidate; return true; }
        }
        start = end + 1;
    }
    return false;
}

static bool hasBundledGlibc(const std::string& dir) {
    return fileExists(dir + "/libc.so.6") || fileExists(dir + "/libm.so.6");
}

#ifndef _WIN32
static bool sameFile(const std::string& a, const std::string& b) {
    char ra[PATH_MAX];
    char rb[PATH_MAX];
    if (!realpath(a.c_str(), ra) || !realpath(b.c_str(), rb)) return false;
    return std::strcmp(ra, rb) == 0;
}
#endif

static bool isBundledQemu(const std::string& qemuBin, const std::string& dir) {
    if (qemuBin.empty() || dir.empty()) return false;
    std::string bundled = dir + "/bin/" + qemuName();
#ifdef _WIN32
    return qemuBin == bundled;
#else
    return sameFile(qemuBin, bundled);
#endif
}

static bool bundledQemuUsable(const std::string& dir) {
    if (dir.empty()) return false;
    if (!fileExists(dir + "/bin/" + qemuName())) return false;
    if (hasBundledGlibc(dir + "/bin") && !fileExists(dir + "/lib")) return false;
    return true;
}

static std::string locateQemu(const std::string& dir) {
    if (!g_qemuBin.empty()) return g_qemuBin;
    std::string q = qemuName();
    if (bundledQemuUsable(dir)) return dir + "/bin/" + q;
    std::string out;
    if (findOnPath(q, out)) return out;
    if (!dir.empty()) {
        std::string candidate = dir + "/bin/" + q;
        if (fileExists(candidate)) return candidate;
    }
    return qemuName();
}

static bool canUseKvm() {
#ifdef __linux__
    return access("/dev/kvm", R_OK | W_OK) == 0;
#else
    return false;
#endif
}

static std::string autoAccel() {
#ifdef __APPLE__
    /* HVF on Apple Silicon cannot accelerate x86_64 guests; use TCG. */
    return "tcg";
#elif defined(_WIN32)
    return "whpx";
#else
    return canUseKvm() ? "kvm" : "tcg";
#endif
}

static int spawnAndWait(const std::vector<std::string>& args) {
#ifdef _WIN32
    std::ostringstream cmd;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i) cmd << " ";
        std::string a = args[i];
        bool needQuote = a.empty() || a.find_first_of(" \\\"") != std::string::npos;
        if (needQuote) {
            cmd << "\"";
            for (char c : a) {
                if (c == '\"') cmd << "\\\"";
                else cmd << c;
            }
            cmd << "\"";
        } else {
            cmd << a;
        }
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    std::string cmdline = cmd.str();
    if (!CreateProcessA(nullptr, &cmdline[0], nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "[run] failed to start qemu\n");
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
#else
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    pid_t pid = fork();
    if (pid < 0) {
        std::perror("fork");
        return 1;
    }
    if (pid == 0) {
        execvp(argv[0], argv.data());
        std::perror("execvp");
        _exit(127);
    }
    int status = 0;
    pid_t waited;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited == -1 && errno == EINTR);
    if (waited != pid) return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

static bool validPort(const std::string& port) {
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos)
        return false;
    const int n = std::atoi(port.c_str());
    return n > 0 && n <= 65535;
}

static bool writeArgsFile(const std::string& path, const std::vector<std::string>& liteArgs) {
    for (const auto& arg : liteArgs) {
        if (arg.empty() || arg.find_first_of("\r\n") != std::string::npos ||
            arg.find('@') != std::string::npos || arg == "--code-from-file" ||
            arg == "--login" || arg.compare(0, 8, "--login=") == 0 ||
            arg.find_first_of(" \t") == 0 || arg.find_last_of(" \t") == arg.size() - 1) return false;
    }
    FILE* f = std::fopen(path.c_str(), "wbx");
    if (!f) return false;
    for (const auto& a : liteArgs) std::fprintf(f, "%s\n", a.c_str());
    const bool written = std::ferror(f) == 0;
    if (std::fclose(f) == 0 && written) return true;
    std::remove(path.c_str());
    return false;
}

static std::vector<std::string> buildQemuArgs(const std::string& qemuBin,
                                              const std::string& accel,
                                              const std::string& dir,
                                              const std::string& argsFile) {
    std::vector<std::string> args;
    args.push_back(qemuBin);
    const bool bundled = isBundledQemu(qemuBin, dir);
    /* Point the bundled QEMU at the firmware (SeaBIOS bios-256k.bin, vgabios,
       option ROMs, ...) shipped in qemu/bin for every platform, including
       Android (bundled from the Termux qemu packages). A system QEMU keeps
       using its own firmware tree. */
    if (bundled) {
        args.push_back("-L");
        args.push_back(dir + "/bin");
    }
#ifndef _WIN32
    /* Only the bundled QEMU needs help finding its libraries; a system QEMU
       must keep the environment it was built for. */
    if (bundled) {
        /* Library directories we ship: qemu/lib holds the support libraries,
           qemu/bin holds them too on Android (Termux packages) where there is
           no glibc to worry about. A directory carrying a build-machine glibc
           is skipped, so the host's loader and libc stay a matched pair. */
        std::string libPath;
        const char* candidates[] = { "/lib", "/bin" };
        for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
            std::string d = dir + candidates[i];
            if (!fileExists(d) || hasBundledGlibc(d)) continue;
            if (!libPath.empty()) libPath += ":";
            libPath += d;
        }
        if (!libPath.empty()) {
            const char* existing = std::getenv("LD_LIBRARY_PATH");
            if (existing && *existing) libPath = libPath + ":" + existing;
            setenv("LD_LIBRARY_PATH", libPath.c_str(), 1);
        }
        /* QEMU accel/device modules are platform-specific (.so/.dylib) and
           looked up through QEMU_MODULE_DIR. Packages keep them in bin. */
        setenv("QEMU_MODULE_DIR", (dir + "/bin").c_str(), 1);
    }
#endif
    args.push_back("-accel");
    if (accel == "whpx") {
        args.push_back("whpx,kernel-irqchip=off");
    } else {
        args.push_back(accel);
    }
    if (accel == "kvm") {
        args.push_back("-cpu");
        args.push_back("host");
    } else if (accel == "whpx") {
        args.push_back("-cpu");
        args.push_back("qemu64-v1");
    } else {
        args.push_back("-cpu");
        args.push_back("max");
    }
    args.push_back("-m");
    args.push_back(g_memory);
    args.push_back("-smp");
    args.push_back(g_smp);
    args.push_back("-kernel");
    args.push_back(dir + "/vmlinuz-lite-qemu");
    args.push_back("-initrd");
    args.push_back(dir + "/lite-initramfs.cpio.gz");
    args.push_back("-append");
    args.push_back("console=ttyS0 quiet net.ifnames=0 biosdevname=0");
    args.push_back("-display");
    args.push_back("none");
    args.push_back("-serial");
    args.push_back("stdio");
    args.push_back("-no-reboot");
    args.push_back("-nic");
    args.push_back("user,model=e1000,hostfwd=tcp:" + g_host + ":" + g_hostPort + "-:" + g_guestPort);
    args.push_back("-drive");
    args.push_back("file=" + dir + "/data.img,format=raw,if=virtio");
    std::ifstream af(argsFile);
    if (af.peek() != std::ifstream::traits_type::eof()) {
        args.push_back("-fw_cfg");
        args.push_back("name=opt/lite_args,file=" + argsFile);
    }
    return args;
}

static int runQemu(const std::string& qemuBin, const std::string& accel,
                   const std::string& dir, const std::string& argsFile) {
    std::vector<std::string> qargs = buildQemuArgs(qemuBin, accel, dir, argsFile);
    std::fprintf(stderr, "[run] accel=%s qemu=%s\n", accel.c_str(), qemuBin.c_str());
    return spawnAndWait(qargs);
}

int main(int argc, char** argv) {
    /* Environment variables remain as fallbacks; command-line flags win. */
    g_host = getEnv("LITE_QEMU_HOST", "127.0.0.1");
    g_hostPort = getEnv("HOST_PORT", "12340");
    g_guestPort = getEnv("GUEST_PORT", "12340");
    g_guestHost = getEnv("LITE_GUEST_HOST", "0.0.0.0");
    g_memory = getEnv("MEMORY", "512");
    g_smp = getEnv("SMP", "2");
    g_forcedAccel = getEnv("LITE_QEMU_ACCEL", "");
    g_qemuBin = getEnv("QEMU_BIN", "");

    std::vector<std::string> liteArgs;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--login" || a.compare(0, 8, "--login=") == 0) {
            std::fprintf(stderr, "[run] --login exposes credentials; use --login-stdin instead\n");
            return 1;
        }
        bool wantsValue = (a == "--host" || a == "--host-port" || a == "--guest-port" ||
                           a == "--guest-host" || a == "--memory" || a == "--smp" ||
                           a == "--accel" || a == "--qemu-bin");
        if (wantsValue && i + 1 >= argc) return 1;
        if (wantsValue) {
            std::string v = argv[++i];
            if (a == "--host") g_host = v;
            else if (a == "--host-port") g_hostPort = v;
            else if (a == "--guest-port") g_guestPort = v;
            else if (a == "--guest-host") g_guestHost = v;
            else if (a == "--memory") g_memory = v;
            else if (a == "--smp") g_smp = v;
            else if (a == "--accel") g_forcedAccel = v;
            else if (a == "--qemu-bin") g_qemuBin = v;
        } else {
            liteArgs.push_back(a);
        }
    }

    /* The guest only receives arguments (an args file plus the kernel cmdline),
       so a host-side LITE_DNS has to be forwarded as --dns. */
    const char* dnsEnv = std::getenv("LITE_DNS");
    if (dnsEnv && *dnsEnv) {
        bool hasDns = false;
        for (size_t i = 0; i < liteArgs.size(); ++i) {
            if (liteArgs[i] == "--dns") { hasDns = true; break; }
        }
        if (!hasDns) {
            liteArgs.push_back("--dns");
            liteArgs.push_back(dnsEnv);
        }
    }

    if (g_host != "127.0.0.1" || !validPort(g_hostPort) || !validPort(g_guestPort)) {
        std::fprintf(stderr, "[run] use 127.0.0.1 and valid TCP ports\n");
        return 1;
    }
    std::string dir = executableDir();
    if (dir.empty()) dir = ".";
    std::string assetDir = dir + "/qemu";

    std::string qemuBin = locateQemu(assetDir);

    /* Never start a bundle that would die inside the dynamic loader: say why
       and what to do instead of printing loader errors. */
    if (isBundledQemu(qemuBin, assetDir) && !bundledQemuUsable(assetDir)) {
        std::fprintf(stderr,
            "[run] refusing to start the bundled QEMU (%s):\n"
            "      it ships the build machine's glibc (libc.so.6/libm.so.6 in qemu/bin) and this\n"
            "      host has a different one, so QEMU would crash before starting.\n"
            "      Fix any of these ways:\n"
            "        * use a package whose support libraries live in qemu/lib (current builds)\n"
            "        * or move them yourself:\n"
            "            mkdir -p %s/lib %s/lib-glibc-bak\n"
            "            mv %s/bin/lib*.so* %s/lib/\n"
            "            mv %s/lib/libc.so.6 %s/lib/libm.so.6 %s/lib-glibc-bak/ 2>/dev/null\n"
            "        * or run a system QEMU instead:  --qemu-bin /usr/bin/qemu-system-x86_64\n",
            qemuBin.c_str(), assetDir.c_str(), assetDir.c_str(), assetDir.c_str(),
            assetDir.c_str(), assetDir.c_str(), assetDir.c_str(), assetDir.c_str());
        return 1;
    }

    std::string argsFile = assetDir + "/.lite-qemu-args-" + std::to_string(getpid());
    /* The guest lite must listen on 0.0.0.0 (or --guest-host) for QEMU's
       user-mode hostfwd to reach it; append the launcher-managed settings so
       they win over any user-supplied lite arguments. */
    {
        std::vector<std::string> guestArgs = liteArgs;
        guestArgs.push_back("--base-dir"); guestArgs.push_back("/data");
        guestArgs.push_back("--host");     guestArgs.push_back(g_guestHost);
        guestArgs.push_back("--port");     guestArgs.push_back(g_guestPort);
        if (!writeArgsFile(argsFile, guestArgs)) {
            std::fprintf(stderr, "[run] invalid guest arguments or unwritable argument file\n");
            return 1;
        }
    }

    std::string accel = g_forcedAccel.empty() ? autoAccel() : g_forcedAccel;
    bool forced = !g_forcedAccel.empty();

    std::fprintf(stderr, "[run] starting wrapper-lite guest (host %s, port %s -> %s, mem %sMB)\n",
                 g_host.c_str(), g_hostPort.c_str(), g_guestPort.c_str(), g_memory.c_str());
    if (!liteArgs.empty()) std::fprintf(stderr, "[run] forwarding %zu argument(s) to wrapper-lite\n", liteArgs.size());

    int rc = runQemu(qemuBin, accel, assetDir, argsFile);
    /* 127 = the loader could not start QEMU at all, 139 = QEMU crashed while
       starting up. Neither has anything to do with acceleration, so retrying
       on TCG would only repeat the same failure and double the log noise. */
    const bool startupFailure = (rc == 127 || rc == 139);
    if (rc != 0 && !forced && accel != "tcg" && !startupFailure) {
        std::fprintf(stderr, "[run] %s acceleration unavailable, falling back to tcg\n", accel.c_str());
        rc = runQemu(qemuBin, "tcg", assetDir, argsFile);
    }

    std::remove(argsFile.c_str());
    return rc;
}
