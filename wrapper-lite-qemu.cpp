#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <utility>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#include <direct.h>
#define getpid _getpid
#else
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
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
/* QEMU otherwise sizes its TCG code cache from host RAM (often 1 GiB).
   This service needs a much smaller cache; keep guest RAM independent. */
static std::string g_tbSize = "64";
static std::string g_forcedAccel;
static std::string g_qemuBin;
static bool g_splitLayout = false;
/* The ARM64 guest keeps its own assets and QEMU binary name. The original
   x86_64 guest remains the default everywhere except Windows on Arm. */
static bool g_arm64Guest = false;
static const char kSplitInitrd[] = "/split/initramfs.cpio.gz";
static const char kSystemDisk[] = "/split/system.qcow2";

static std::string getEnv(const char* name, const std::string& def) {
    const char* v = std::getenv(name);
    return v && *v ? v : def;
}

static bool hostIsArm64() {
#ifdef _WIN32
    /* GetNativeSystemInfo reports the native machine even from an x64 process
       running under Windows on Arm emulation. */
    SYSTEM_INFO info;
    GetNativeSystemInfo(&info);
#ifdef PROCESSOR_ARCHITECTURE_ARM64
    return info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
#else
    return info.wProcessorArchitecture == 12;
#endif
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
    return true;
#else
    return false;
#endif
}

static std::string defaultGuestArch() {
#ifdef _WIN32
    return hostIsArm64() ? "aarch64" : "x86_64";
#else
    return "x86_64";
#endif
}

static bool fileExists(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return f.good();
}

static bool nonemptyFile(const std::string& path) {
#ifdef _WIN32
    struct _stat64 st;
    return _stat64(path.c_str(), &st) == 0 &&
           (st.st_mode & _S_IFMT) == _S_IFREG && st.st_size > 0;
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
#endif
}

// Inside a comma-separated QEMU option, a literal comma is doubled.
static std::string optionPath(const std::string& path) {
    std::string out;
    for (char c : path) {
        if (c == ',') out += ',';
        out += c;
    }
    return out;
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
    std::string name = g_arm64Guest ? "qemu-system-aarch64" : "qemu-system-x86_64";
#ifdef _WIN32
    name += ".exe";
#endif
    return name;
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

#ifdef __linux__
static bool canUseKvm() {
    return access("/dev/kvm", R_OK | W_OK) == 0;
}
#endif

static std::string autoAccel() {
    if (g_arm64Guest) {
#ifdef _WIN32
        /* WHPX can run a native ARM64 guest on Windows 11 Arm64 (24H2+).
           Older releases simply fail over to TCG like the x86_64 path. */
        return hostIsArm64() ? "whpx" : "tcg";
#elif defined(__APPLE__)
        return hostIsArm64() ? "hvf" : "tcg";
#elif defined(__linux__)
        return hostIsArm64() && canUseKvm() ? "kvm" : "tcg";
#else
        return "tcg";
#endif
    }
#ifdef __APPLE__
    /* HVF on Apple Silicon cannot accelerate x86_64 guests; use TCG. */
    return "tcg";
#elif defined(_WIN32)
    /* WHPX accelerates guests of the host architecture only. An x86_64 guest
       on Windows on Arm therefore starts under TCG. */
    return hostIsArm64() ? "tcg" : "whpx";
#elif defined(__linux__)
    /* KVM on an ARM64 Linux host cannot accelerate an x86_64 guest. */
    return !hostIsArm64() && canUseKvm() ? "kvm" : "tcg";
#else
    return "tcg";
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
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

static bool writeArgsFile(std::string& path, const std::vector<std::string>& liteArgs) {
    // fw_cfg reads the file when QEMU starts. Keep concurrent launches apart.
#ifdef _WIN32
    path += "." + std::to_string(getpid());
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
#else
    path += ".XXXXXX";
    int fd = mkstemp(&path[0]);  // exclusive, owner-only
    if (fd < 0) return false;
    std::FILE* f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        std::remove(path.c_str());
        return false;
    }
#endif
    for (const auto& a : liteArgs) {
        if (std::fwrite(a.data(), 1, a.size(), f) != a.size() || std::fputc('\n', f) == EOF) {
            std::fclose(f);
            std::remove(path.c_str());
            return false;
        }
    }
    if (std::fclose(f) == 0) return true;
    std::remove(path.c_str());
    return false;
}


static std::string base64Encode(const std::string& data) {
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < data.size(); i += 3) {
        unsigned n = ((unsigned char)data[i] << 16) | ((unsigned char)data[i+1] << 8) | (unsigned char)data[i+2];
        out += table[(n >> 18) & 63];
        out += table[(n >> 12) & 63];
        out += table[(n >> 6) & 63];
        out += table[n & 63];
    }
    if (i < data.size()) {
        unsigned n = (unsigned char)data[i] << 16;
        if (i + 1 < data.size()) n |= (unsigned char)data[i+1] << 8;
        out += table[(n >> 18) & 63];
        out += table[(n >> 12) & 63];
        out += (i + 1 < data.size()) ? table[(n >> 6) & 63] : '=';
        out += (i + 1 < data.size()) ? table[n & 63] : '=';
    }
    return out;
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
        /* QEMU accel/device modules (accel-tcg-*.so, ...) are looked up via
           the QEMU_MODULE_DIR env var; point it at the bundled modules. */
        if (fileExists(dir + "/bin/accel-tcg-x86_64.so") ||
            fileExists(dir + "/bin/accel-tcg-aarch64.so") ||
            fileExists(dir + "/bin/accel-tcg-i386.so")) {
            setenv("QEMU_MODULE_DIR", (dir + "/bin").c_str(), 1);
        }
    }
#endif
    args.push_back("-accel");
    if (accel == "whpx") {
        /* The x86_64 launcher disables the guest irqchip; the Arm64 WHPX
           path uses the accelerator defaults documented for -M virt. */
        args.push_back(g_arm64Guest ? "whpx" : "whpx,kernel-irqchip=off");
    } else if (accel == "tcg") {
        args.push_back("tcg,tb-size=" + g_tbSize);
    } else {
        args.push_back(accel);
    }
    if (g_arm64Guest) {
        args.push_back("-machine");
        args.push_back("virt");
    }
    if (g_arm64Guest) {
        if (accel == "kvm" || accel == "hvf" || accel == "whpx") {
            args.push_back("-cpu");
            args.push_back("host");
        } else {
            args.push_back("-cpu");
            args.push_back("max");
        }
    } else if (accel == "kvm") {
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
    args.push_back(dir + (g_splitLayout ? kSplitInitrd : "/lite-initramfs.cpio.gz"));
    std::string appendStr = g_arm64Guest
        ? "console=ttyAMA0 quiet net.ifnames=0"
        : "console=ttyS0 quiet net.ifnames=0 biosdevname=0";
    // Only old guests may need the kernel command-line fallback. Split images
    // always include fw_cfg, so keep guest arguments off QEMU's command line.
    if (!g_splitLayout) {
        std::ifstream af(argsFile, std::ios::binary);
        std::ostringstream oss;
        oss << af.rdbuf();
        std::string content = oss.str();
        if (!content.empty()) {
            appendStr += " lite_args_b64=" + base64Encode(content);
        }
    }
    args.push_back("-append");
    args.push_back(appendStr);
    args.push_back("-display");
    args.push_back("none");
    args.push_back("-serial");
    args.push_back("stdio");
    args.push_back("-no-reboot");
    /* ARM64 uses the virt machine's MMIO transports (the path verified by the
       ARM64 guest harness). x86_64 keeps its original PCI/E1000 selection. */
    if (g_arm64Guest) {
        args.push_back("-netdev");
        args.push_back("user,id=lite-net,hostfwd=tcp:" + g_host + ":" + g_hostPort + "-:" + g_guestPort);
        args.push_back("-device");
        args.push_back("virtio-net-device,netdev=lite-net");
    } else {
        args.push_back("-nic");
        const std::string model = g_splitLayout ? "virtio-net-pci" : "e1000";
        args.push_back("user,model=" + model + ",hostfwd=tcp:" + g_host + ":" + g_hostPort + "-:" + g_guestPort);
    }
    const std::string data = "file=" + optionPath(dir) + "/data.img,format=raw,if=";
    if (g_arm64Guest) {
        args.push_back("-drive");
        args.push_back(data + "none,id=lite_data");
        args.push_back("-device");
        if (g_splitLayout) {
            args.push_back("virtio-blk-device,drive=lite_data,serial=lite-data");
            args.push_back("-drive");
            args.push_back("file=" + optionPath(dir) + kSystemDisk +
                           ",format=qcow2,if=none,id=lite_system,readonly=on");
            args.push_back("-device");
            args.push_back("virtio-blk-device,drive=lite_system,serial=lite-system");
        } else {
            args.push_back("virtio-blk-device,drive=lite_data");
        }
    } else if (g_splitLayout) {
        // The guest identifies the two volumes by serial, independent of probe order.
        args.push_back("-drive");
        args.push_back(data + "none,id=lite_data");
        args.push_back("-device");
        args.push_back("virtio-blk-pci,drive=lite_data,serial=lite-data");
        args.push_back("-drive");
        args.push_back("file=" + optionPath(dir) + kSystemDisk +
                       ",format=qcow2,if=none,id=lite_system,readonly=on");
        args.push_back("-device");
        args.push_back("virtio-blk-pci,drive=lite_system,serial=lite-system");
    } else {
        args.push_back("-drive");
        args.push_back(data + "virtio");
    }
    args.push_back("-fw_cfg");
    const std::string name = g_splitLayout ? "opt/lite_args" : "lite_args";
    args.push_back("name=" + name + ",file=" + optionPath(argsFile));
    return args;
}

static int runQemu(const std::string& qemuBin, const std::string& accel,
                   const std::string& dir, const std::string& argsFile) {
    std::vector<std::string> qargs = buildQemuArgs(qemuBin, accel, dir, argsFile);
    std::fprintf(stderr, "[run] accel=%s qemu=%s\n", accel.c_str(), qemuBin.c_str());
    if (accel == "tcg")
        std::fprintf(stderr, "[run] TCG translation cache limit=%s MiB\n", g_tbSize.c_str());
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
    g_tbSize = getEnv("LITE_QEMU_TB_SIZE", "64");
    g_forcedAccel = getEnv("LITE_QEMU_ACCEL", "");
    g_qemuBin = getEnv("QEMU_BIN", "");
    std::string layout = getEnv("LITE_QEMU_LAYOUT", "auto");

    std::string guestArch = defaultGuestArch();
    std::vector<std::string> liteArgs;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        bool wantsValue = (a == "--host" || a == "--host-port" || a == "--guest-port" ||
                           a == "--guest-host" || a == "--memory" || a == "--smp" ||
                           a == "--accel" || a == "--qemu-bin" || a == "--tb-size" ||
                           a == "--layout" || a == "--guest-arch");
        if (wantsValue && i + 1 == argc) {
            std::fprintf(stderr, "[run] %s requires a value\n", a.c_str());
            return 1;
        }
        if (wantsValue && i + 1 < argc) {
            std::string v = argv[++i];
            if (a == "--host") g_host = v;
            else if (a == "--host-port") g_hostPort = v;
            else if (a == "--guest-port") g_guestPort = v;
            else if (a == "--guest-host") g_guestHost = v;
            else if (a == "--memory") g_memory = v;
            else if (a == "--smp") g_smp = v;
            else if (a == "--tb-size") g_tbSize = v;
            else if (a == "--accel") g_forcedAccel = v;
            else if (a == "--qemu-bin") g_qemuBin = v;
            else if (a == "--layout") layout = v;
            else if (a == "--guest-arch") guestArch = v;
        } else {
            liteArgs.push_back(a);
        }
    }
    if (guestArch != "x86_64" && guestArch != "aarch64" && guestArch != "arm64") {
        std::fprintf(stderr, "[run] --guest-arch must be x86_64, aarch64, or arm64\n");
        return 1;
    }
    g_arm64Guest = guestArch != "x86_64";

    // Host environment is not inherited by the guest. Forward configuration
    // through its existing argument transport; explicit guest flags win.
    for (const auto& config : {std::make_pair("LITE_DNS", "--dns"),
                               std::make_pair("LITE_CA_BUNDLE", "--ca-bundle")}) {
        const char* value = std::getenv(config.first);
        if (!value || !*value) continue;
        if (std::find(liteArgs.begin(), liteArgs.end(), config.second) == liteArgs.end()) {
            liteArgs.push_back(config.second);
            liteArgs.push_back(value);
        }
    }

    /* Accept only a positive decimal size, also excluding accidental QEMU
       property injection through the comma-separated -accel argument. */
    if (g_tbSize.find_first_not_of("0123456789") != std::string::npos ||
        g_tbSize.empty() || g_tbSize.size() > 4 ||
        std::strtoul(g_tbSize.c_str(), nullptr, 10) < 1 ||
        std::strtoul(g_tbSize.c_str(), nullptr, 10) > 4096) {
        std::fprintf(stderr, "[run] --tb-size / LITE_QEMU_TB_SIZE must be 1..4096 MiB\n");
        return 1;
    }

    std::string dir = executableDir();
    if (dir.empty()) dir = ".";
    std::string assetDir = dir + (g_arm64Guest ? "/qemu-arm64" : "/qemu");

    // Resolve once, before writing guest arguments or starting any QEMU process.
    // An accelerator retry must use the same layout, even if assets change.
    if (layout != "auto" && layout != "legacy" && layout != "split") {
        std::fprintf(stderr, "[run] --layout / LITE_QEMU_LAYOUT must be auto, legacy or split\n");
        return 1;
    }
    g_splitLayout = layout != "legacy" && nonemptyFile(assetDir + kSplitInitrd) &&
                    nonemptyFile(assetDir + kSystemDisk);
    if (layout == "split" && !g_splitLayout) {
        std::fprintf(stderr, "[run] split requires both qemu%s and qemu%s\n", kSplitInitrd, kSystemDisk);
        return 1;
    }
    std::fprintf(stderr, "[run] %s guest, layout=%s\n",
                 g_arm64Guest ? "aarch64" : "x86_64", g_splitLayout ? "split" : "legacy");

    std::string accel = g_forcedAccel.empty() ? autoAccel() : g_forcedAccel;
    if (g_arm64Guest && accel != "whpx" && accel != "hvf" && accel != "kvm" && accel != "tcg") {
        std::fprintf(stderr, "[run] the ARM64 guest supports --accel whpx, hvf, kvm, or tcg\n");
        return 1;
    }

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
            "        * or run a system QEMU instead:  --qemu-bin /usr/bin/%s\n",
            qemuBin.c_str(), assetDir.c_str(), assetDir.c_str(), assetDir.c_str(),
            assetDir.c_str(), assetDir.c_str(), assetDir.c_str(), assetDir.c_str(), qemuName().c_str());
        return 1;
    }

    std::string argsFile = assetDir + "/.lite-qemu-args";
    /* The guest lite must listen on 0.0.0.0 (or --guest-host) for QEMU's
       user-mode hostfwd to reach it; append the launcher-managed settings so
       they win over any user-supplied lite arguments. */
    {
        std::vector<std::string> guestArgs = liteArgs;
        guestArgs.push_back("--base-dir"); guestArgs.push_back("/data");
        guestArgs.push_back("--host");     guestArgs.push_back(g_guestHost);
        guestArgs.push_back("--port");     guestArgs.push_back(g_guestPort);
        if (!writeArgsFile(argsFile, guestArgs)) {
            std::fprintf(stderr, "[run] cannot write guest arguments\n");
            return 1;
        }
    }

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
