#include "nexa/hypervisor.hpp"

#if defined(__linux__)
#include <cerrno>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <filesystem>
#include <thread>
#include <chrono>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <fstream>
#include <sys/stat.h>

namespace nexa::hypervisor {
namespace {
std::string findQemu() {
    if (const char* configured = std::getenv("NEXA_QEMU_SYSTEM"); configured && *configured && ::access(configured, X_OK) == 0) return configured;
    for (const char* candidate : {"/usr/bin/qemu-system-x86_64", "/usr/local/bin/qemu-system-x86_64"}) {
        if (::access(candidate, X_OK) == 0) return candidate;
    }
    const char* path = std::getenv("PATH");
    if (!path) return {};
    std::string paths(path);
    std::size_t pos = 0;
    while (pos <= paths.size()) {
        const auto end = paths.find(':', pos);
        const auto dir = paths.substr(pos, end == std::string::npos ? std::string::npos : end-pos);
        const auto candidate = (std::filesystem::path(dir.empty()?".":dir) / "qemu-system-x86_64").string();
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return {};
}
OperationResult monitorCommand(const std::string& path, const char* command) {
    if (path.empty()) return OperationResult::failure("QEMU monitor socket is not configured");
    if (path.size() >= sizeof(sockaddr_un::sun_path))
        return OperationResult::failure("QEMU monitor socket path is too long");
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return OperationResult::failure(std::string("monitor socket: ") + std::strerror(errno));
    timeval timeout{2, 0};
    (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        const std::string message = std::string("QEMU monitor connect failed: ") + std::strerror(errno);
        ::close(fd);
        return OperationResult::failure(message);
    }
    char greeting[512]{};
    const auto greetingBytes = ::recv(fd, greeting, sizeof(greeting) - 1, 0);
    if (greetingBytes <= 0) {
        const std::string message = std::string("QEMU monitor greeting failed: ") +
            (greetingBytes == 0 ? "connection closed" : std::strerror(errno));
        ::close(fd);
        return OperationResult::failure(message);
    }
    std::string request(command);
    request.push_back('\n');
    const auto sent = ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
    if (sent != static_cast<ssize_t>(request.size())) {
        const std::string message = std::string("QEMU monitor command failed: ") + std::strerror(errno);
        ::close(fd);
        return OperationResult::failure(message);
    }
    char response[512]{};
    const auto received = ::recv(fd, response, sizeof(response) - 1, 0);
    ::close(fd);
    if (received <= 0) {
        const std::string detail = received == 0 ? "connection closed without a reply" : std::strerror(errno);
        return OperationResult::failure("QEMU monitor response failed: " + detail);
    }
    return OperationResult::ok(std::string(response, static_cast<std::size_t>(received)));
}
bool validConfig(const VmConfig& c, std::string& reason) {
    if (c.name.empty()) { reason="VM name must not be empty"; return false; }
    if (!std::all_of(c.name.begin(), c.name.end(), [](unsigned char ch) { return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.'; })) { reason="VM name may contain only letters, digits, dot, underscore, and hyphen"; return false; }
    if (c.vcpuCount == 0 || c.vcpuCount > 256) { reason="vCPU count must be between 1 and 256"; return false; }
    constexpr std::uint64_t minRam=128ULL*1024*1024, maxRam=1024ULL*1024*1024*1024;
    if (c.memoryBytes < minRam || c.memoryBytes > maxRam) { reason="RAM must be between 128 MiB and 1 TiB"; return false; }
    if (c.memoryBytes % (1024ULL * 1024ULL) != 0) { reason="RAM size must be a whole number of MiB"; return false; }
    if (c.monitorSocketPath.size() >= sizeof(sockaddr_un::sun_path)) { reason="QEMU monitor socket path is too long"; return false; }
    if (c.monitorSocketPath.find_first_of("\r\n") != std::string::npos ||
        c.serialLogPath.find_first_of("\r\n") != std::string::npos ||
        c.serialPtyPathFile.find_first_of("\r\n") != std::string::npos ||
        c.qemuLogPath.find_first_of("\r\n") != std::string::npos) {
        reason="Monitor and serial paths cannot contain line breaks"; return false;
    }
    if (!c.serialPtyPathFile.empty() && c.qemuLogPath.empty()) {
        reason="A QEMU log path is required when requesting a serial PTY"; return false;
    }
    if (c.sshHostForwardPort != 0 && c.diskImagePath.empty()) {
        reason="SSH host forwarding requires a bootable guest disk image"; return false;
    }
    if (!c.cloudInitSeedPath.empty() && c.diskImagePath.empty()) {
        reason="A cloud-init seed requires a bootable guest disk image"; return false;
    }
    if (c.bootImagePath.empty() && c.diskImagePath.empty()) { reason="Specify a boot ISO or virtual disk image"; return false; }
    // Use error_code overloads: malformed paths and permission failures must
    // become ordinary validation errors, never filesystem exceptions.
    std::error_code ec;
    if (!c.bootImagePath.empty()) {
        const bool regular = std::filesystem::is_regular_file(c.bootImagePath, ec);
        if (ec || !regular) { reason="Boot image does not exist, is inaccessible, or is not a regular file"; return false; }
    }
    if (!c.diskImagePath.empty()) {
        if (c.diskImageFormat != "qcow2" && c.diskImageFormat != "raw") { reason="Disk image format must be qcow2 or raw"; return false; }
        if (c.diskImagePath.find(',') != std::string::npos) { reason="Disk image path cannot contain commas with the current QEMU drive syntax"; return false; }
        ec.clear();
        const bool regular = std::filesystem::is_regular_file(c.diskImagePath, ec);
        if (ec || !regular) { reason="Disk image does not exist, is inaccessible, or is not a regular file"; return false; }
    }
    if (!c.cloudInitSeedPath.empty()) {
        if (c.cloudInitSeedPath.find(',') != std::string::npos) { reason="Cloud-init seed path cannot contain commas with the current QEMU drive syntax"; return false; }
        ec.clear();
        const bool regular = std::filesystem::is_regular_file(c.cloudInitSeedPath, ec);
        if (ec || !regular) { reason="Cloud-init seed image does not exist or is not a regular file"; return false; }
    }
    return true;
}
}

class LinuxKvmBackend final : public Backend {
public:
    ~LinuxKvmBackend() override { stop(); }
    BackendCapabilities capabilities() const override {
        const auto qemu=findQemu();
        const bool kvm=::access("/dev/kvm", R_OK|W_OK)==0;
        return {BackendKind::LinuxKvm, "QEMU/KVM (x86_64)", kvm && !qemu.empty(),
                !qemu.empty(), false, !qemu.empty(),
                qemu.empty() ? "qemu-system-x86_64 is not installed" :
                (kvm ? "QEMU found; /dev/kvm is accessible" : "QEMU found, but /dev/kvm access is unavailable")};
    }
    RuntimeState state() const noexcept override {
        if (pid_ <= 0) return state_;
        int status=0;
        const auto result=::waitpid(pid_, &status, WNOHANG);
        if (result == pid_) {
            pid_=-1;
            state_ = (WIFEXITED(status) && WEXITSTATUS(status)==0) ? RuntimeState::Stopped : RuntimeState::Failed;
        } else if (result < 0 && errno == ECHILD) {
            pid_=-1;
            state_=RuntimeState::Failed;
        }
        return state_;
    }
    OperationResult start(const VmConfig& c) override {
        if (state()!=RuntimeState::Stopped || pid_>0) return OperationResult::failure("VM is not stopped");
        std::string error;
        if (!validConfig(c,error)) return OperationResult::failure(error);
        const auto qemu=findQemu();
        if (qemu.empty()) return OperationResult::failure("QEMU is missing; install qemu-system-x86");
#if !defined(NEXA_HYPERVISOR_TESTING)
        if (::access("/dev/kvm", R_OK|W_OK)!=0) return OperationResult::failure("KVM unavailable or permission denied (/dev/kvm); refusing software-emulation fallback");
#endif
        std::vector<std::string> args{qemu,"-enable-kvm","-machine","q35,accel=kvm","-cpu","host",
            "-smp",std::to_string(c.vcpuCount),"-m",std::to_string(c.memoryBytes/(1024*1024))+"M",
            "-name",c.name,"-display","none"};
        if (!c.monitorSocketPath.empty()) {
            if (c.monitorSocketPath.size() >= sizeof(sockaddr_un::sun_path)) return OperationResult::failure("QEMU monitor socket path is too long");
            args.insert(args.end(), {"-monitor", "unix:" + c.monitorSocketPath + ",server=on,wait=off"});
        } else { args.insert(args.end(), {"-monitor", "none"}); }
        if (!c.serialPtyPathFile.empty()) args.insert(args.end(), {"-serial", "pty"});
        else if (!c.serialLogPath.empty()) args.insert(args.end(), {"-serial", "file:" + c.serialLogPath});
        else args.insert(args.end(), {"-serial", "none"});
        if (!c.bootImagePath.empty()) { args.insert(args.end(),{"-boot","order=d","-cdrom",c.bootImagePath}); }
        else if (!c.diskImagePath.empty()) { args.insert(args.end(), {"-boot", "order=c"}); }
        if (!c.diskImagePath.empty()) { args.insert(args.end(),{"-drive","file="+c.diskImagePath+",format="+c.diskImageFormat+",if=virtio"}); }
        if (!c.cloudInitSeedPath.empty()) {
            args.insert(args.end(), {"-drive", "file=" + c.cloudInitSeedPath + ",format=raw,if=virtio,readonly=on"});
        }
        std::string network = "user,model=virtio-net-pci";
        if (c.sshHostForwardPort != 0) {
            network += ",hostfwd=tcp:127.0.0.1:" +
                std::to_string(static_cast<unsigned>(c.sshHostForwardPort)) + "-:22";
        }
        args.insert(args.end(), {"-nic", network});
        std::vector<char*> argv; argv.reserve(args.size()+1);
        for (auto& a:args) argv.push_back(a.data());
        argv.push_back(nullptr);
        int pipefd[2];
        if (::pipe(pipefd)!=0) return OperationResult::failure(std::string("pipe failed: ")+std::strerror(errno));
        ::fcntl(pipefd[1],F_SETFD,FD_CLOEXEC);
        const pid_t child=::fork();
        if (child<0) { ::close(pipefd[0]);::close(pipefd[1]);return OperationResult::failure(std::string("fork failed: ")+std::strerror(errno)); }
        if (child==0) {
            ::close(pipefd[0]);
            if (!c.qemuLogPath.empty()) {
                const int logfd = ::open(c.qemuLogPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                if (logfd < 0 || ::dup2(logfd, STDERR_FILENO) < 0) {
                    const int e = errno;
                    (void)::write(pipefd[1], &e, sizeof(e));
                    _exit(127);
                }
                if (logfd > STDERR_FILENO) ::close(logfd);
            }
            ::execv(qemu.c_str(),argv.data());
            const int e=errno;
            (void)::write(pipefd[1],&e,sizeof(e));
            _exit(127);
        }
        ::close(pipefd[1]);
        int execErr=0;
        const ssize_t n=::read(pipefd[0],&execErr,sizeof(execErr));
        ::close(pipefd[0]);
        if (n>0) { ::waitpid(child,nullptr,0);return OperationResult::failure(std::string("QEMU exec failed: ")+std::strerror(execErr)); }
        pid_=child; monitorPath_=c.monitorSocketPath; state_=RuntimeState::Running;
        if (!c.serialPtyPathFile.empty()) {
            std::string ptyPath;
            for (int attempt = 0; attempt < 80; ++attempt) {
                std::ifstream log(c.qemuLogPath);
                std::string contents((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
                const std::string marker = "char device redirected to ";
                const auto markerPos = contents.find(marker);
                if (markerPos != std::string::npos) {
                    const auto begin = markerPos + marker.size();
                    const auto end = contents.find_first_of(" \r\n", begin);
                    if (end != std::string::npos) ptyPath = contents.substr(begin, end - begin);
                    else ptyPath = contents.substr(begin);
                    break;
                }
                int status = 0;
                if (::waitpid(pid_, &status, WNOHANG) == pid_) {
                    pid_ = -1;
                    state_ = RuntimeState::Failed;
                    return OperationResult::failure("QEMU exited before exposing its serial PTY");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            struct stat ptyStat{};
            if (ptyPath.rfind("/dev/pts/", 0) != 0 || ::stat(ptyPath.c_str(), &ptyStat) != 0 || !S_ISCHR(ptyStat.st_mode)) {
                (void)stop();
                return OperationResult::failure("QEMU did not expose a valid /dev/pts serial device");
            }
            const std::string temporary = c.serialPtyPathFile + ".tmp";
            {
                std::ofstream out(temporary, std::ios::trunc);
                if (!out) {
                    (void)stop();
                    return OperationResult::failure("Could not persist the QEMU serial PTY path");
                }
                out << ptyPath << '\n';
                if (!out) {
                    (void)stop();
                    return OperationResult::failure("Could not write the QEMU serial PTY path");
                }
            }
            std::error_code renameError;
            std::filesystem::rename(temporary, c.serialPtyPathFile, renameError);
            if (renameError) {
                std::filesystem::remove(temporary);
                (void)stop();
                return OperationResult::failure("Could not publish the QEMU serial PTY path: " + renameError.message());
            }
        }
        // Catch immediate QEMU startup failures (bad device arguments, missing
        // runtime libraries, etc.) instead of reporting a false running state.
        for (int attempt=0; attempt<4; ++attempt) {
            int status=0;
            const auto observed=::waitpid(pid_, &status, WNOHANG);
            if (observed == pid_) {
                pid_=-1;
                state_=(WIFEXITED(status) && WEXITSTATUS(status)==0)
                    ? RuntimeState::Stopped : RuntimeState::Failed;
                return OperationResult::failure("QEMU exited immediately after launch");
            }
            if (observed < 0 && errno == ECHILD) {
                pid_=-1;
                state_=RuntimeState::Failed;
                return OperationResult::failure("QEMU child process could not be observed");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return OperationResult::ok("QEMU/KVM process launched; guest boot is asynchronous");
    }
    OperationResult pause() override { if(state()!=RuntimeState::Running||pid_<=0)return OperationResult::failure("VM is not running"); if(!monitorPath_.empty()){auto r=monitorCommand(monitorPath_,"stop");if(!r.success)return r;}else if(::kill(pid_,SIGSTOP)!=0)return OperationResult::failure(std::strerror(errno));state_=RuntimeState::Paused;return OperationResult::ok("VM paused"); }
    OperationResult resume() override { if(state()!=RuntimeState::Paused||pid_<=0)return OperationResult::failure("VM is not paused");if(!monitorPath_.empty()){auto r=monitorCommand(monitorPath_,"cont");if(!r.success)return r;}else if(::kill(pid_,SIGCONT)!=0)return OperationResult::failure(std::strerror(errno));state_=RuntimeState::Running;return OperationResult::ok("VM resumed");}
    OperationResult requestShutdown() override { if(pid_<=0||state()==RuntimeState::Stopped)return OperationResult::failure("VM is not running");if(!monitorPath_.empty()){auto r=monitorCommand(monitorPath_,"system_powerdown");if(!r.success)return r;state_=RuntimeState::Stopping;return OperationResult::ok("Guest ACPI powerdown requested through QEMU monitor");}if(state()==RuntimeState::Paused)(void)::kill(pid_,SIGCONT);if(::kill(pid_,SIGTERM)!=0)return OperationResult::failure(std::strerror(errno));state_=RuntimeState::Stopping;return OperationResult::ok("QEMU termination requested; this is not guest ACPI shutdown");}
    OperationResult stop() override {
        if (pid_ <= 0) {
            state_ = RuntimeState::Stopped;
            return OperationResult::ok("VM already stopped");
        }
        const pid_t child = pid_;
        if (state_ == RuntimeState::Paused && ::kill(child, SIGCONT) != 0 && errno != ESRCH)
            return OperationResult::failure(std::string("Could not resume paused QEMU process: ") + std::strerror(errno));

        // Never signal a PID after waitpid reports ECHILD: it may have been
        // reaped elsewhere and the numeric PID may already belong to another process.
        if (::kill(child, SIGTERM) != 0 && errno != ESRCH)
            return OperationResult::failure(std::string("Could not terminate QEMU process: ") + std::strerror(errno));

        for (int i = 0; i < 30; ++i) {
            int status = 0;
            const pid_t result = ::waitpid(child, &status, WNOHANG);
            if (result == child) {
                pid_ = -1;
                state_ = RuntimeState::Stopped;
                return OperationResult::ok("QEMU stopped");
            }
            if (result < 0) {
                if (errno == EINTR) continue;
                if (errno == ECHILD) {
                    pid_ = -1;
                    state_ = RuntimeState::Failed;
                    return OperationResult::failure("QEMU child was already reaped; refusing to signal a potentially reused PID");
                }
                return OperationResult::failure(std::string("waitpid failed: ") + std::strerror(errno));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        // The child is still ours because waitpid has not reported ECHILD.
        if (::kill(child, SIGKILL) != 0 && errno != ESRCH)
            return OperationResult::failure(std::string("Could not force-stop QEMU: ") + std::strerror(errno));
        int status = 0;
        pid_t result;
        do { result = ::waitpid(child, &status, 0); } while (result < 0 && errno == EINTR);
        pid_ = -1;
        if (result < 0 && errno != ECHILD) {
            state_ = RuntimeState::Failed;
            return OperationResult::failure(std::string("Could not reap QEMU process: ") + std::strerror(errno));
        }
        state_ = RuntimeState::Stopped;
        return OperationResult::ok("QEMU force-stopped after timeout");
    }
private:
    std::string monitorPath_;
    mutable pid_t pid_{-1};
    mutable RuntimeState state_{RuntimeState::Stopped};
};
namespace {
struct QemuImgExecution {
    bool success{false};
    std::string output;
    std::string error;
};

bool supportedDiskFormat(const std::string& format) {
    return format == "raw" || format == "qcow2";
}

bool extractVirtualSize(const std::string& json, std::uint64_t& size) {
    const auto key = json.find("\"virtual-size\"");
    if (key == std::string::npos) return false;
    const auto colon = json.find(':', key);
    if (colon == std::string::npos) return false;
    auto begin = colon + 1;
    while (begin < json.size() && (json[begin] == ' ' || json[begin] == '\t' ||
           json[begin] == '\r' || json[begin] == '\n')) ++begin;
    auto end = begin;
    while (end < json.size() && json[end] >= '0' && json[end] <= '9') ++end;
    if (end == begin) return false;
    const auto parsed = std::from_chars(json.data() + begin, json.data() + end, size);
    return parsed.ec == std::errc{} && parsed.ptr == json.data() + end && size > 0;
}

bool resolveDiskPath(const std::string& path, bool mustExist,
                     std::string& absolutePath, std::string& error) {
    if (path.empty()) { error = "Disk image path must not be empty"; return false; }
    if (path.find(',') != std::string::npos) {
        error = "Disk image paths cannot contain commas with Nexa's QEMU drive syntax";
        return false;
    }
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(path, ec);
    if (ec) { error = "Cannot resolve disk image path: " + ec.message(); return false; }
    absolutePath = absolute.lexically_normal().string();
    struct stat st{};
    if (::lstat(absolutePath.c_str(), &st) == 0) {
        if (!S_ISREG(st.st_mode)) {
            error = "Disk image path must be a regular file, not a symlink or special file";
            return false;
        }
        if (!mustExist) {
            error = "Refusing to overwrite an existing disk image path";
            return false;
        }
        return true;
    }
    if (errno != ENOENT) {
        error = "Cannot inspect disk image path: " + std::string(std::strerror(errno));
        return false;
    }
    if (mustExist) { error = "Disk image does not exist"; return false; }
    return true;
}

QemuImgExecution runQemuImg(const std::vector<std::string>& arguments, bool captureOutput) {
    const char* configured = std::getenv("NEXA_QEMU_IMG");
    const std::string tool = configured && *configured ? configured : "qemu-img";
    int pipefd[2]{-1, -1};
    if (captureOutput && ::pipe(pipefd) != 0)
        return {false, {}, std::string("Cannot create qemu-img output pipe: ") + std::strerror(errno)};
    const pid_t child = ::fork();
    if (child < 0) {
        if (captureOutput) { ::close(pipefd[0]); ::close(pipefd[1]); }
        return {false, {}, std::string("Cannot start qemu-img: ") + std::strerror(errno)};
    }
    if (child == 0) {
        if (captureOutput) {
            ::close(pipefd[0]);
            if (::dup2(pipefd[1], STDOUT_FILENO) < 0) _exit(126);
            ::close(pipefd[1]);
        }
        std::vector<std::string> args;
        args.reserve(arguments.size() + 1);
        args.push_back(tool);
        args.insert(args.end(), arguments.begin(), arguments.end());
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (auto& arg : args) argv.push_back(arg.data());
        argv.push_back(nullptr);
        ::execvp(tool.c_str(), argv.data());
        _exit(127);
    }

    std::string output;
    if (captureOutput) {
        ::close(pipefd[1]);
        char buffer[4096];
        for (;;) {
            const auto count = ::read(pipefd[0], buffer, sizeof(buffer));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            if (output.size() < 1024 * 1024) {
                const auto room = 1024 * 1024 - output.size();
                output.append(buffer, std::min<std::size_t>(room, static_cast<std::size_t>(count)));
            }
        }
        ::close(pipefd[0]);
    }
    int status = 0;
    pid_t waited;
    do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
    if (waited < 0)
        return {false, std::move(output), std::string("Cannot collect qemu-img result: ") + std::strerror(errno)};
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return {false, std::move(output), "qemu-img exited unsuccessfully (status " +
            std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status)) + ")"};
    return {true, std::move(output), {}};
}

OperationResult qemuImgFailure(const char* operation, const QemuImgExecution& execution) {
    return OperationResult::failure(std::string(operation) + ": " + execution.error);
}
}

OperationResult createVirtualDiskImage(const std::string& path, std::uint64_t sizeBytes, const std::string& format) {
    if (sizeBytes == 0) return OperationResult::failure("Disk image size must be greater than zero");
    if (!supportedDiskFormat(format)) return OperationResult::failure("Disk format must be raw or qcow2");
    std::string absolute, error;
    if (!resolveDiskPath(path, false, absolute, error)) return OperationResult::failure(error);
    const auto execution = runQemuImg({"create", "-f", format, absolute, std::to_string(sizeBytes) + "B"}, false);
    if (!execution.success) return qemuImgFailure("Virtual disk creation failed (inspect any partial output before retrying)", execution);
    return OperationResult::ok("Virtual disk image created");
}

OperationResult resizeVirtualDiskImage(const std::string& path, std::uint64_t newSizeBytes,
                                       const std::string& format) {
    if (newSizeBytes == 0) return OperationResult::failure("New virtual disk size must be greater than zero");
    if (!supportedDiskFormat(format)) return OperationResult::failure("Disk format must be raw or qcow2");
    std::string absolute, error;
    if (!resolveDiskPath(path, true, absolute, error)) return OperationResult::failure(error);
    const auto currentInfo = runQemuImg({"info", "--output=json", absolute}, true);
    if (!currentInfo.success) return qemuImgFailure("Cannot inspect disk before resize", currentInfo);
    std::uint64_t currentSize = 0;
    if (!extractVirtualSize(currentInfo.output, currentSize))
        return OperationResult::failure("qemu-img info did not report a valid current virtual-size");
    if (newSizeBytes <= currentSize)
        return OperationResult::failure("Disk resize is grow-only; requested size must exceed current virtual-size");
    // qemu-img also requires its explicit --shrink option to reduce capacity;
    // Nexa never supplies that option.
    const auto execution = runQemuImg({"resize", "-f", format, absolute,
                                       std::to_string(newSizeBytes) + "B"}, false);
    if (!execution.success) return qemuImgFailure("Virtual disk resize failed (shrinking is unsupported)", execution);
    return OperationResult::ok("Virtual disk expanded; guest partition/filesystem expansion may still be required");
}

OperationResult createVirtualDiskOverlay(const std::string& backingPath, const std::string& backingFormat,
                                         const std::string& overlayPath) {
    if (!supportedDiskFormat(backingFormat))
        return OperationResult::failure("Backing disk format must be raw or qcow2");
    std::string backing, output, error;
    if (!resolveDiskPath(backingPath, true, backing, error)) return OperationResult::failure("Invalid backing image: " + error);
    if (!resolveDiskPath(overlayPath, false, output, error)) return OperationResult::failure("Invalid overlay path: " + error);
    if (backing == output) return OperationResult::failure("Overlay and backing image paths must differ");
    const auto execution = runQemuImg({"create", "-f", "qcow2", "-F", backingFormat,
                                       "-b", backing, output}, false);
    if (!execution.success) return qemuImgFailure("QCOW2 overlay creation failed (inspect any partial output before retrying)", execution);
    return OperationResult::ok("Writable QCOW2 overlay created with an immutable backing relationship");
}

OperationResult flattenVirtualDiskImage(const std::string& sourcePath, const std::string& sourceFormat,
                                        const std::string& destinationPath) {
    if (!supportedDiskFormat(sourceFormat))
        return OperationResult::failure("Source disk format must be raw or qcow2");
    std::string source, destination, error;
    if (!resolveDiskPath(sourcePath, true, source, error)) return OperationResult::failure("Invalid source image: " + error);
    if (!resolveDiskPath(destinationPath, false, destination, error)) return OperationResult::failure("Invalid destination path: " + error);
    if (source == destination) return OperationResult::failure("Flatten source and destination paths must differ");
    const auto execution = runQemuImg({"convert", "-f", sourceFormat, "-O", "qcow2", source, destination}, false);
    if (!execution.success) return qemuImgFailure("Disk flatten/convert failed (inspect any partial output before retrying)", execution);
    return OperationResult::ok("Standalone QCOW2 image created; source backing chain was not modified");
}

OperationResult inspectVirtualDiskImage(const std::string& path) {
    std::string absolute, error;
    if (!resolveDiskPath(path, true, absolute, error)) return OperationResult::failure(error);
    const auto execution = runQemuImg({"info", "--backing-chain", "--output=json", absolute}, true);
    if (!execution.success) return qemuImgFailure("Disk image inspection failed", execution);
    return OperationResult::ok(std::move(execution.output));
}
std::unique_ptr<Backend> createLinuxKvmBackend(){return std::make_unique<LinuxKvmBackend>();}
} // namespace nexa::hypervisor
#else
namespace nexa::hypervisor {
std::unique_ptr<Backend> createLinuxKvmBackend(){return nullptr;}
OperationResult createVirtualDiskImage(const std::string&, std::uint64_t, const std::string&) {
    return OperationResult::failure("Virtual disk creation through qemu-img is currently supported on Linux only");
}
OperationResult resizeVirtualDiskImage(const std::string&, std::uint64_t, const std::string&) {
    return OperationResult::failure("Virtual disk resize through qemu-img is currently supported on Linux only");
}
OperationResult createVirtualDiskOverlay(const std::string&, const std::string&, const std::string&) {
    return OperationResult::failure("Virtual disk overlays through qemu-img are currently supported on Linux only");
}
OperationResult flattenVirtualDiskImage(const std::string&, const std::string&, const std::string&) {
    return OperationResult::failure("Virtual disk flattening through qemu-img is currently supported on Linux only");
}
OperationResult inspectVirtualDiskImage(const std::string&) {
    return OperationResult::failure("Virtual disk inspection through qemu-img is currently supported on Linux only");
}
}
#endif
