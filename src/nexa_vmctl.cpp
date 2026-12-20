#include "nexa/hypervisor.hpp"

#include <charconv>
#include <cstdlib>
#include <cstdio>
#include <stdexcept>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <chrono>
#include <thread>
#include <sstream>
#if defined(__linux__)
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <termios.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using nexa::hypervisor::VmConfig;

namespace {
fs::path configRoot() {
    if (const char* value = std::getenv("NEXA_VM_HOME"); value && *value)
        return fs::path(value) / "machines";
    if (const char* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".nexa" / "machines";
#ifdef _WIN32
    if (const char* profile = std::getenv("USERPROFILE"); profile && *profile)
        return fs::path(profile) / ".nexa" / "machines";
#endif
    return fs::current_path() / ".nexa-machines";
}

bool validName(std::string_view name) {
    if (name.empty() || name.size() > 48 || name == "." || name == "..") return false;
    for (unsigned char c : name)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) return false;
    return true;
}

bool parseUnsigned(std::string_view text, std::uint64_t& value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

bool ownedRegularFile(const fs::path& path) {
#if defined(__linux__)
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == ::getuid();
#else
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    return !ec && fs::is_regular_file(status);
#endif
}

bool readConfig(const fs::path& path, VmConfig& config) {
    if (!ownedRegularFile(path)) return false;
    std::ifstream input(path);
    if (!input) return false;
    std::string line;
    unsigned version = 0;
    while (std::getline(input, line)) {
        const auto split = line.find('=');
        if (split == std::string::npos) return false;
        const auto key = line.substr(0, split);
        const auto value = line.substr(split + 1);
        if (key == "version") {
            std::uint64_t parsed{};
            if (!parseUnsigned(value, parsed) || parsed != 1) return false;
            version = static_cast<unsigned>(parsed);
        } else if (key == "name") config.name = value;
        else if (key == "vcpu") {
            std::uint64_t parsed{};
            if (!parseUnsigned(value, parsed) || parsed == 0 ||
                parsed > std::numeric_limits<std::uint32_t>::max()) return false;
            config.vcpuCount = static_cast<std::uint32_t>(parsed);
        } else if (key == "memory_bytes") {
            if (!parseUnsigned(value, config.memoryBytes)) return false;
        } else if (key == "boot_iso") config.bootImagePath = value;
        else if (key == "disk_image") config.diskImagePath = value;
        else if (key == "disk_format") {
            if (value != "qcow2" && value != "raw") return false;
            config.diskImageFormat = value;
        } else if (key == "disk_bytes") {
            if (!parseUnsigned(value, config.diskBytes)) return false;
        } else return false;
    }
    return input.eof() && version == 1 && validName(config.name) &&
           config.memoryBytes >= 128ULL * 1024ULL * 1024ULL &&
           config.vcpuCount > 0;
}

bool writeConfig(const fs::path& path, const VmConfig& config) {
    const auto safe = [](const std::string& value) {
        return value.find_first_of("\r\n") == std::string::npos;
    };
    if (!safe(config.bootImagePath) || !safe(config.diskImagePath) ||
        (config.diskImageFormat != "qcow2" && config.diskImageFormat != "raw")) return false;
    std::ostringstream serialized;
    serialized << "version=1\nname=" << config.name
               << "\nvcpu=" << config.vcpuCount
               << "\nmemory_bytes=" << config.memoryBytes
               << "\nboot_iso=" << config.bootImagePath
               << "\ndisk_image=" << config.diskImagePath
               << "\ndisk_format=" << config.diskImageFormat
               << "\ndisk_bytes=" << config.diskBytes << '\n';
    const std::string contents = serialized.str();
#if defined(__linux__)
    struct stat existing{};
    if (::lstat(path.c_str(), &existing) == 0) {
        if (!S_ISREG(existing.st_mode) || existing.st_uid != ::getuid()) return false;
    } else if (errno != ENOENT) {
        return false;
    }
    const auto temporary = path.string() + ".tmp." + std::to_string(::getpid());
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    struct stat temporaryStat{};
    bool okay = ::fstat(fd, &temporaryStat) == 0 && S_ISREG(temporaryStat.st_mode) &&
                temporaryStat.st_uid == ::getuid();
    std::size_t offset = 0;
    while (okay && offset < contents.size()) {
        const auto written = ::write(fd, contents.data() + offset, contents.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { okay = false; break; }
        offset += static_cast<std::size_t>(written);
    }
    if (okay) okay = ::fsync(fd) == 0;
    const int closeResult = ::close(fd);
    if (closeResult != 0) okay = false;
    if (!okay) { (void)::unlink(temporary.c_str()); return false; }
    if (::rename(temporary.c_str(), path.c_str()) != 0) { (void)::unlink(temporary.c_str()); return false; }
    const int directoryFd = ::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directoryFd >= 0) { (void)::fsync(directoryFd); ::close(directoryFd); }
    return true;
#else
    const fs::path temporary = path.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::out | std::ios::trunc);
        if (!out) return false;
        out << contents;
        out.flush();
        if (!out) { out.close(); std::error_code ignored; fs::remove(temporary, ignored); return false; }
    }
    std::error_code ec;
    fs::rename(temporary, path, ec);
    if (ec) { fs::remove(temporary, ec); return false; }
    return true;
#endif
}
#if defined(__linux__)
std::string monitorPath(const fs::path& root, const std::string& name) { return (root / (name + ".monitor")).string(); }
std::string serialPath(const fs::path& root, const std::string& name) { return (root / (name + ".serial.log")).string(); }
std::string serialPtyPathFile(const fs::path& root, const std::string& name) { return (root / (name + ".serial.pty")).string(); }
std::string qemuLogPath(const fs::path& root, const std::string& name) { return (root / (name + ".qemu.log")).string(); }
std::string serviceIdentityPath(const fs::path& root, const std::string& name) { return (root / (name + ".service")).string(); }
std::string serviceLockPath(const fs::path& root, const std::string& name) { return (root / (name + ".service.lock")).string(); }

bool readProcessStartTicks(pid_t pid, std::uint64_t& ticks) {
    std::ifstream input("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(input, line)) return false;
    const auto close = line.rfind(')');
    if (close == std::string::npos || close + 2 >= line.size()) return false;
    std::istringstream fields(line.substr(close + 2));
    std::string token;
    for (int field = 3; field <= 22; ++field) {
        if (!(fields >> token)) return false;
        if (field == 22) {
            const auto parsed = std::from_chars(token.data(), token.data() + token.size(), ticks);
            return parsed.ec == std::errc{} && parsed.ptr == token.data() + token.size();
        }
    }
    return false;
}

bool processHasUid(pid_t pid, uid_t expected) {
    std::ifstream input("/proc/" + std::to_string(pid) + "/status");
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind("Uid:", 0) == 0) {
            std::istringstream values(line.substr(4));
            unsigned long realUid = 0;
            return static_cast<bool>(values >> realUid) && realUid == static_cast<unsigned long>(expected);
        }
    }
    return false;
}

bool processHasServiceArguments(pid_t pid, const std::string& name) {
    std::ifstream input("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    if (!input) return false;
    std::string raw((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    std::vector<std::string> args;
    std::size_t begin = 0;
    while (begin < raw.size()) {
        const auto end = raw.find('\0', begin);
        args.push_back(raw.substr(begin, end == std::string::npos ? std::string::npos : end - begin));
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    for (std::size_t i = 0; i + 1 < args.size(); ++i)
        if (args[i] == "start" && args[i + 1] == name) return true;
    return false;
}

bool serviceIdentityMatches(const fs::path& root, const std::string& name) {
    struct stat identityStat{};
    const auto identityPath = serviceIdentityPath(root, name);
    if (::lstat(identityPath.c_str(), &identityStat) != 0 ||
        !S_ISREG(identityStat.st_mode) || identityStat.st_uid != ::getuid()) return false;
    std::ifstream input(identityPath);
    if (!input) return false;
    std::uint64_t pidValue = 0, expectedTicks = 0, uidValue = 0;
    unsigned version = 0;
    std::string line, storedName;
    while (std::getline(input, line)) {
        const auto split = line.find('=');
        if (split == std::string::npos) return false;
        const auto key = line.substr(0, split);
        const auto value = line.substr(split + 1);
        if (key == "version") {
            std::uint64_t parsed{}; if (!parseUnsigned(value, parsed)) return false; version = static_cast<unsigned>(parsed);
        } else if (key == "pid") { if (!parseUnsigned(value, pidValue)) return false; }
        else if (key == "start_ticks") { if (!parseUnsigned(value, expectedTicks)) return false; }
        else if (key == "uid") { if (!parseUnsigned(value, uidValue)) return false; }
        else if (key == "name") storedName = value;
        else return false;
    }
    if (version != 1 || pidValue <= 1 || pidValue > static_cast<std::uint64_t>(std::numeric_limits<pid_t>::max()) ||
        uidValue != static_cast<std::uint64_t>(::getuid()) || storedName != name) return false;
    const auto pid = static_cast<pid_t>(pidValue);
    std::uint64_t actualTicks = 0;
    return readProcessStartTicks(pid, actualTicks) && actualTicks == expectedTicks &&
           processHasUid(pid, static_cast<uid_t>(uidValue)) && processHasServiceArguments(pid, name);
}

bool writeServiceIdentity(const fs::path& root, const std::string& name) {
    std::uint64_t ticks = 0;
    if (!readProcessStartTicks(::getpid(), ticks)) return false;
    const auto path = serviceIdentityPath(root, name);
    const auto temporary = path + ".tmp";
    const int fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    const std::string record = "version=1\npid=" + std::to_string(::getpid()) +
        "\nstart_ticks=" + std::to_string(ticks) + "\nuid=" + std::to_string(::getuid()) +
        "\nname=" + name + "\n";
    struct stat temporaryStat{};
    bool okay = ::fstat(fd, &temporaryStat) == 0 && S_ISREG(temporaryStat.st_mode) &&
                temporaryStat.st_uid == ::getuid();
    std::size_t offset = 0;
    while (okay && offset < record.size()) {
        const auto written = ::write(fd, record.data() + offset, record.size() - offset);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { okay = false; break; }
        offset += static_cast<std::size_t>(written);
    }
    if (okay) okay = ::fsync(fd) == 0;
    ::close(fd);
    if (!okay) { (void)::unlink(temporary.c_str()); return false; }
    if (::rename(temporary.c_str(), path.c_str()) != 0) { (void)::unlink(temporary.c_str()); return false; }
    const int directoryFd = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directoryFd >= 0) { (void)::fsync(directoryFd); ::close(directoryFd); }
    return true;
}

class VmStorageLock {
public:
    explicit VmStorageLock(int fd) : fd_(fd) {}
    VmStorageLock(const VmStorageLock&) = delete;
    VmStorageLock& operator=(const VmStorageLock&) = delete;
    VmStorageLock(VmStorageLock&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    ~VmStorageLock() { if (fd_ >= 0) ::close(fd_); }
    void retainForQemuChild() {
        if (fd_ < 0) throw std::runtime_error("VM storage lock is not held");
        const int flags = ::fcntl(fd_, F_GETFD);
        if (flags < 0 || ::fcntl(fd_, F_SETFD, flags & ~FD_CLOEXEC) != 0)
            throw std::runtime_error(std::string("Cannot retain VM storage lock across QEMU exec: ") + std::strerror(errno));
    }
private:
    int fd_{-1};
};

VmStorageLock acquireVmStorageLock(const fs::path& root, const std::string& name) {
    const auto path = serviceLockPath(root, name);
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw std::runtime_error(std::string("Cannot open VM storage lock: ") + std::strerror(errno));
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::getuid()) {
        ::close(fd);
        throw std::runtime_error("VM storage lock must be a regular file owned by the current user");
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) != 0) {
        const std::string error = std::strerror(errno);
        ::close(fd);
        throw std::runtime_error("VM is running or another storage operation holds its lock: " + error);
    }
    return VmStorageLock(fd);
}

void ensurePrivateDirectory(const fs::path& path) {
    std::error_code ec;
    fs::create_directories(path, ec);
    if (ec) throw std::runtime_error("Cannot create storage directory: " + ec.message());
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid())
        throw std::runtime_error("Storage directory must be a real directory owned by the current user");
    if (::chmod(path.c_str(), 0700) != 0)
        throw std::runtime_error(std::string("Cannot secure storage directory permissions: ") + std::strerror(errno));
}

fs::path uniqueManagedDiskPath(const fs::path& directory, const std::string& prefix) {
    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    for (unsigned attempt = 0; attempt < 1000; ++attempt) {
        const auto suffix = std::to_string(stamp) + "-" + std::to_string(::getpid()) + "-" + std::to_string(attempt);
        const auto candidate = directory / (prefix + "-" + suffix + ".qcow2");
        struct stat st{};
        if (::lstat(candidate.c_str(), &st) == 0) continue;
        if (errno == ENOENT) return candidate;
        break;
    }
    throw std::runtime_error("Cannot allocate a unique managed disk image path");
}

bool parseVirtualSize(const std::string& infoJson, std::uint64_t& size) {
    const auto key = infoJson.find("\"virtual-size\"");
    if (key == std::string::npos) return false;
    const auto colon = infoJson.find(':', key);
    if (colon == std::string::npos) return false;
    auto begin = colon + 1;
    while (begin < infoJson.size() && (infoJson[begin] == ' ' || infoJson[begin] == '\t' ||
           infoJson[begin] == '\r' || infoJson[begin] == '\n')) ++begin;
    auto end = begin;
    while (end < infoJson.size() && infoJson[end] >= '0' && infoJson[end] <= '9') ++end;
    if (end == begin) return false;
    const auto parsed = std::from_chars(infoJson.data() + begin, infoJson.data() + end, size);
    return parsed.ec == std::errc{} && parsed.ptr == infoJson.data() + end;
}

std::uint64_t getDiskVirtualSize(const std::string& path) {
    const auto info = nexa::hypervisor::inspectVirtualDiskImage(path);
    if (!info.success) throw std::runtime_error(info.message);
    std::uint64_t size = 0;
    if (!parseVirtualSize(info.message, size) || size == 0)
        throw std::runtime_error("qemu-img info did not report a valid virtual-size");
    return size;
}

void createFlatSnapshot(const VmConfig& config, const fs::path& snapshotPath) {
    const auto flattened = nexa::hypervisor::flattenVirtualDiskImage(
        config.diskImagePath, config.diskImageFormat, snapshotPath.string());
    if (!flattened.success) throw std::runtime_error(flattened.message);
    if (::chmod(snapshotPath.c_str(), 0400) != 0) {
        const std::string error = std::strerror(errno);
        std::error_code ignored;
        fs::remove(snapshotPath, ignored);
        throw std::runtime_error("Cannot mark snapshot base read-only: " + error);
    }
}

fs::path snapshotsDirectory(const fs::path& root, const std::string& name) {
    const auto path = root / (name + ".snapshots");
    ensurePrivateDirectory(path);
    return path;
}

fs::path managedDisksDirectory(const fs::path& root, const std::string& name) {
    const auto path = root / (name + ".disks");
    ensurePrivateDirectory(path);
    return path;
}

void requireStoppedStorageOperation(const fs::path& root, const std::string& name) {
    if (serviceIdentityMatches(root, name))
        throw std::runtime_error("VM is running; disk mutation is allowed only while the VM is stopped");
}

bool recoverStaleMonitorSocket(const std::string& path) {
    struct stat before{};
    if (::lstat(path.c_str(), &before) != 0) return errno == ENOENT;
    if (!S_ISSOCK(before.st_mode) || before.st_uid != ::getuid())
        throw std::runtime_error("Refusing to remove a non-socket or foreign-owned monitor path");
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) throw std::runtime_error(std::string("Cannot inspect monitor socket: ") + std::strerror(errno));
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) { ::close(fd); throw std::runtime_error("Monitor socket path is too long"); }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const int connected = ::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    const int connectError = errno;
    ::close(fd);
    if (connected == 0) throw std::runtime_error("VM monitor is active; refusing to replace its socket");
    if (connectError != ECONNREFUSED && connectError != ENOENT)
        throw std::runtime_error(std::string("Cannot safely classify existing monitor socket: ") + std::strerror(connectError));
    struct stat after{};
    if (::lstat(path.c_str(), &after) != 0) return errno == ENOENT;
    if (after.st_dev != before.st_dev || after.st_ino != before.st_ino || !S_ISSOCK(after.st_mode) || after.st_uid != ::getuid())
        throw std::runtime_error("Monitor socket changed during stale-path recovery; refusing to unlink it");
    if (::unlink(path.c_str()) != 0) throw std::runtime_error(std::string("Cannot remove stale monitor socket: ") + std::strerror(errno));
    return true;
}

int runSerialConsole(const fs::path& root, const std::string& name) {
    std::ifstream metadata(serialPtyPathFile(root, name));
    std::string path;
    if (!std::getline(metadata, path) || path.rfind("/dev/pts/", 0) != 0)
        throw std::runtime_error("Serial PTY is unavailable; start the VM first");
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISCHR(st.st_mode))
        throw std::runtime_error("The stored serial PTY is no longer a valid character device");
    const int serial = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (serial < 0) throw std::runtime_error(std::string("Cannot open serial PTY: ") + std::strerror(errno));
    termios saved{};
    const bool hasTerminal = ::isatty(STDIN_FILENO) && ::tcgetattr(STDIN_FILENO, &saved) == 0;
    if (hasTerminal) {
        termios raw = saved;
        raw.c_iflag &= static_cast<tcflag_t>(~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON));
        raw.c_oflag &= static_cast<tcflag_t>(~OPOST);
        raw.c_lflag &= static_cast<tcflag_t>(~(ECHO | ECHONL | ICANON | ISIG | IEXTEN));
        raw.c_cflag &= static_cast<tcflag_t>(~(CSIZE | PARENB));
        raw.c_cflag |= CS8;
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        (void)::tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    }
    std::cout << "Connected to " << path << ". Press Ctrl+] to disconnect.\n";
    pollfd descriptors[2]{{STDIN_FILENO, POLLIN, 0}, {serial, POLLIN, 0}};
    bool done = false;
    while (!done) {
        const int ready = ::poll(descriptors, 2, 250);
        if (ready < 0) { if (errno == EINTR) continue; break; }
        if (ready == 0) continue;
        if (descriptors[0].revents & POLLIN) {
            char buffer[512];
            const auto count = ::read(STDIN_FILENO, buffer, sizeof(buffer));
            if (count <= 0) break;
            std::string outgoing(buffer, static_cast<std::size_t>(count));
            const auto escape = outgoing.find(static_cast<char>(0x1d));
            if (escape != std::string::npos) { outgoing.resize(escape); done = true; }
            std::size_t offset = 0;
            while (offset < outgoing.size()) {
                const auto sent = ::write(serial, outgoing.data() + offset, outgoing.size() - offset);
                if (sent < 0) { if (errno == EINTR) continue; done = true; break; }
                offset += static_cast<std::size_t>(sent);
            }
        }
        if (descriptors[1].revents & POLLIN) {
            char buffer[1024];
            const auto count = ::read(serial, buffer, sizeof(buffer));
            if (count <= 0) { done = true; }
            else (void)::write(STDOUT_FILENO, buffer, static_cast<std::size_t>(count));
        }
        if (descriptors[0].revents & (POLLHUP | POLLERR | POLLNVAL)) done = true;
        if (descriptors[1].revents & (POLLHUP | POLLERR | POLLNVAL)) done = true;
    }
    if (hasTerminal) (void)::tcsetattr(STDIN_FILENO, TCSANOW, &saved);
    ::close(serial);
    std::cout << "\nDisconnected from serial console.\n";
    return 0;
}
std::string sendMonitorCommand(const std::string& path, const std::string& command) {
    if (path.size() >= sizeof(sockaddr_un::sun_path)) throw std::runtime_error("Monitor socket path is too long");
    struct stat socketBefore{};
    if (::lstat(path.c_str(), &socketBefore) != 0 || !S_ISSOCK(socketBefore.st_mode) ||
        socketBefore.st_uid != ::getuid())
        throw std::runtime_error("VM monitor path is not an owned Unix socket");
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) throw std::runtime_error(std::string("Cannot create monitor socket: ") + std::strerror(errno));
    timeval timeout{2, 0}; (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
        const std::string error = std::strerror(errno); ::close(fd); throw std::runtime_error("VM monitor is unavailable: " + error);
    }
    struct stat socketAfter{};
    struct { pid_t pid; uid_t uid; gid_t gid; } peer{};
    socklen_t peerLength = sizeof(peer);
    if (::lstat(path.c_str(), &socketAfter) != 0 || socketAfter.st_dev != socketBefore.st_dev ||
        socketAfter.st_ino != socketBefore.st_ino || !S_ISSOCK(socketAfter.st_mode) ||
        ::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &peerLength) != 0 ||
        peer.uid != ::getuid()) {
        ::close(fd);
        throw std::runtime_error("VM monitor peer or socket identity changed during connection");
    }
    char greeting[512]{};
    const auto greetingBytes = ::recv(fd, greeting, sizeof(greeting) - 1, 0);
    if (greetingBytes <= 0) {
        const std::string error = greetingBytes == 0 ? "connection closed without an HMP greeting" : std::strerror(errno);
        ::close(fd);
        throw std::runtime_error("VM monitor greeting failed: " + error);
    }
    const std::string request = command + "\n";
    if (::send(fd, request.data(), request.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(request.size())) {
        const std::string error = std::strerror(errno); ::close(fd); throw std::runtime_error("Cannot send monitor command: " + error);
    }
    char buffer[1024]{}; const auto count = ::recv(fd, buffer, sizeof(buffer) - 1, 0); ::close(fd);
    if (count <= 0 && command != "quit") {
        const std::string error = count == 0 ? "connection closed without a reply" : std::strerror(errno);
        throw std::runtime_error("Monitor response failed: " + error);
    }
    return count > 0 ? std::string(buffer, static_cast<std::size_t>(count)) : "VM stop requested";
}
#endif
void usage() {
    std::cout <<
        "Nexa real VM manager (Linux KVM/QEMU backend)\n"
        "  nexa-vm create NAME MEMORY_MB VCPUS ISO_PATH DISK_PATH DISK_SIZE_GB\n"
        "  nexa-vm list\n"
        "  nexa-vm show NAME\n"
        "  nexa-vm delete NAME\n"
        "  nexa-vm start NAME\n"
        "  nexa-vm status NAME | pause NAME | resume NAME | shutdown NAME | stop NAME\n"
        "  nexa-vm run NAME   (foreground interactive monitor session)\n"
        "  nexa-vm console NAME   (interactive PTY serial terminal; Ctrl+] exits)\n"
        "  nexa-vm resize NAME SIZE_GB   (grow-only; creates a pre-resize safety snapshot)\n"
        "  nexa-vm disk-info NAME   (JSON backing-chain inspection)\n"
        "  nexa-vm flatten NAME   (flatten backing chain into a standalone QCOW2 disk)\n"
        "  nexa-vm snapshot NAME SNAPSHOT_NAME | snapshots NAME | restore NAME SNAPSHOT_NAME\n"
        "Storage operations require the VM to be stopped.\n"
        "Environment: NEXA_VM_HOME overrides the VM data directory.\n";
}
}

#ifndef NEXA_VMCTL_NO_MAIN
int main(int argc, char** argv) {
    try {
        if (argc < 2) { usage(); return 2; }
        const std::string command = argv[1];
        const fs::path root = configRoot();
        std::error_code ec;

        if (command == "create") {
            if (argc != 8 || !validName(argv[2])) { usage(); return 2; }
            std::uint64_t memoryMb{}, vcpus{}, diskSizeGb{};
            if (!parseUnsigned(argv[3], memoryMb) || memoryMb < 128 ||
                memoryMb > (std::numeric_limits<std::uint64_t>::max() / (1024ULL * 1024ULL)) ||
                !parseUnsigned(argv[4], vcpus) || vcpus == 0 ||
                vcpus > std::numeric_limits<std::uint32_t>::max() ||
                !parseUnsigned(argv[7], diskSizeGb) || diskSizeGb == 0 ||
                diskSizeGb > std::numeric_limits<std::uint64_t>::max() / (1024ULL * 1024ULL * 1024ULL)) {
                std::cerr << "Invalid memory, vCPU count, or disk size (minimum memory: 128 MiB; disk size must be positive GiB).\n";
                return 2;
            }
            VmConfig config;
            config.name = argv[2];
            config.memoryBytes = memoryMb * 1024ULL * 1024ULL;
            config.vcpuCount = static_cast<std::uint32_t>(vcpus);
            config.bootImagePath = argv[5];
            config.diskImagePath = argv[6];
            config.diskBytes = diskSizeGb * 1024ULL * 1024ULL * 1024ULL;
            if (config.bootImagePath.empty() || config.diskImagePath.empty()) {
                std::cerr << "ISO and disk paths are required.\n";
                return 2;
            }
            fs::create_directories(root, ec);
            if (ec) throw std::runtime_error("Cannot create VM directory: " + ec.message());
            const auto file = root / (config.name + ".nvm");
            if (fs::exists(file, ec) || ec) {
                std::cerr << "VM already exists or its config cannot be inspected.\n";
                return 1;
            }
            const auto disk = nexa::hypervisor::createVirtualDiskImage(config.diskImagePath, config.diskBytes, "qcow2");
            if (!disk.success) throw std::runtime_error("Virtual disk creation failed: " + disk.message);
            if (!writeConfig(file, config)) {
                std::error_code cleanupError;
                fs::remove(config.diskImagePath, cleanupError);
                throw std::runtime_error("Could not persist VM configuration; newly created disk cleanup " +
                    std::string(cleanupError ? "also failed: " + cleanupError.message() : "completed"));
            }
            std::cout << "Created VM " << config.name << " at " << file
                      << "\nDisk: " << config.diskImagePath << " (" << diskSizeGb << " GiB, qcow2)\n";
            return 0;
        }

#if defined(__linux__)
        const bool storageCommand =
            (command == "resize" && argc == 4) ||
            (command == "disk-info" && argc == 3) ||
            (command == "flatten" && argc == 3) ||
            (command == "snapshot" && argc == 4) ||
            (command == "snapshots" && argc == 3) ||
            (command == "restore" && argc == 4);
        if (storageCommand) {
            const std::string name = argv[2];
            if (!validName(name)) throw std::runtime_error("Invalid VM name");
            [[maybe_unused]] auto storageLock = acquireVmStorageLock(root, name);
            VmConfig config;
            if (!readConfig(root / (name + ".nvm"), config))
                throw std::runtime_error("VM config missing, invalid, or unsupported");
            requireStoppedStorageOperation(root, name);
            if (config.diskImagePath.empty())
                throw std::runtime_error("VM has no configured virtual disk");

            if (command == "disk-info") {
                const auto info = nexa::hypervisor::inspectVirtualDiskImage(config.diskImagePath);
                if (!info.success) throw std::runtime_error(info.message);
                std::cout << info.message << '\n';
                return 0;
            }

            const auto snapshotsDir = snapshotsDirectory(root, name);
            if (command == "snapshots") {
                bool any = false;
                for (fs::directory_iterator it(snapshotsDir, ec), end; !ec && it != end; it.increment(ec)) {
                    struct stat st{};
                    if (::lstat(it->path().c_str(), &st) != 0 || !S_ISREG(st.st_mode) ||
                        st.st_uid != ::getuid() || it->path().extension() != ".qcow2") continue;
                    std::cout << it->path().stem().string() << '\n';
                    any = true;
                }
                if (ec) throw std::runtime_error("Cannot enumerate snapshots: " + ec.message());
                if (!any) std::cout << "No disk snapshots exist for " << name << ".\n";
                return 0;
            }

            if (command == "resize") {
                std::uint64_t sizeGiB = 0;
                constexpr std::uint64_t gib = 1024ULL * 1024ULL * 1024ULL;
                if (!parseUnsigned(argv[3], sizeGiB) || sizeGiB == 0 ||
                    sizeGiB > std::numeric_limits<std::uint64_t>::max() / gib)
                    throw std::runtime_error("Target size must be a positive GiB value within uint64 range");
                const std::uint64_t targetBytes = sizeGiB * gib;
                const std::uint64_t currentBytes = getDiskVirtualSize(config.diskImagePath);
                if (targetBytes <= currentBytes)
                    throw std::runtime_error("Resize is grow-only; target size must exceed current virtual size");
                const auto backupPath = uniqueManagedDiskPath(snapshotsDir, "pre-resize");
                createFlatSnapshot(config, backupPath);
                VmConfig updated = config;
                updated.diskBytes = targetBytes;
                if (!writeConfig(root / (name + ".nvm"), updated)) {
                    std::error_code ignored; fs::remove(backupPath, ignored);
                    throw std::runtime_error("Could not persist target disk size; disk was not resized");
                }
                const auto resized = nexa::hypervisor::resizeVirtualDiskImage(
                    config.diskImagePath, targetBytes, config.diskImageFormat);
                if (!resized.success) {
                    if (!writeConfig(root / (name + ".nvm"), config))
                        throw std::runtime_error(resized.message + "; WARNING: could not roll back the VM config. Pre-resize recovery snapshot: " + backupPath.string());
                    throw std::runtime_error(resized.message + "; pre-resize recovery snapshot retained at " + backupPath.string());
                }
                std::cout << resized.message << "\nPre-resize recovery snapshot: " << backupPath << '\n'
                          << "Expand the guest partition/filesystem inside the operating system if required.\n";
                return 0;
            }

            if (command == "flatten") {
                const auto diskDirectory = managedDisksDirectory(root, name);
                const auto destination = uniqueManagedDiskPath(diskDirectory, "flattened");
                const auto flattened = nexa::hypervisor::flattenVirtualDiskImage(
                    config.diskImagePath, config.diskImageFormat, destination.string());
                if (!flattened.success) throw std::runtime_error(flattened.message);
                VmConfig updated = config;
                updated.diskImagePath = destination.string();
                updated.diskImageFormat = "qcow2";
                if (!writeConfig(root / (name + ".nvm"), updated)) {
                    std::error_code ignored; fs::remove(destination, ignored);
                    throw std::runtime_error("Could not persist flattened disk config; original disk chain was retained");
                }
                std::cout << flattened.message << "\nNew active disk: " << destination
                          << "\nPrevious disk chain retained unchanged.\n";
                return 0;
            }

            const std::string snapshotName = argv[3];
            if (!validName(snapshotName))
                throw std::runtime_error("Snapshot name may contain only letters, digits, dot, underscore, and hyphen");
            const auto snapshotPath = snapshotsDir / (snapshotName + ".qcow2");

            if (command == "snapshot") {
                struct stat existing{};
                if (::lstat(snapshotPath.c_str(), &existing) == 0 || errno != ENOENT)
                    throw std::runtime_error("Snapshot already exists or its path cannot be safely inspected");
                const std::uint64_t currentBytes = getDiskVirtualSize(config.diskImagePath);
                createFlatSnapshot(config, snapshotPath);
                const auto diskDirectory = managedDisksDirectory(root, name);
                const auto activeOverlay = uniqueManagedDiskPath(diskDirectory, "active");
                const auto overlay = nexa::hypervisor::createVirtualDiskOverlay(
                    snapshotPath.string(), "qcow2", activeOverlay.string());
                if (!overlay.success) {
                    std::error_code ignored; fs::remove(snapshotPath, ignored);
                    throw std::runtime_error(overlay.message);
                }
                VmConfig updated = config;
                updated.diskImagePath = activeOverlay.string();
                updated.diskImageFormat = "qcow2";
                updated.diskBytes = currentBytes;
                if (!writeConfig(root / (name + ".nvm"), updated)) {
                    std::error_code ignored; fs::remove(activeOverlay, ignored); fs::remove(snapshotPath, ignored);
                    throw std::runtime_error("Could not persist snapshot overlay; original active disk remains unchanged");
                }
                std::cout << "Disk snapshot created: " << snapshotPath
                          << "\nActive writable overlay: " << activeOverlay
                          << "\nSnapshot base is read-only; VM must remain stopped during storage operations.\n";
                return 0;
            }

            if (command == "restore") {
                if (!ownedRegularFile(snapshotPath))
                    throw std::runtime_error("Snapshot does not exist or is not a regular file owned by this user");
                const std::uint64_t restoredBytes = getDiskVirtualSize(snapshotPath.string());
                const auto rollbackPath = uniqueManagedDiskPath(snapshotsDir, "pre-restore");
                createFlatSnapshot(config, rollbackPath);
                const auto diskDirectory = managedDisksDirectory(root, name);
                const auto restoredOverlay = uniqueManagedDiskPath(diskDirectory, "restored");
                const auto overlay = nexa::hypervisor::createVirtualDiskOverlay(
                    snapshotPath.string(), "qcow2", restoredOverlay.string());
                if (!overlay.success) {
                    std::error_code ignored; fs::remove(rollbackPath, ignored);
                    throw std::runtime_error(overlay.message);
                }
                VmConfig updated = config;
                updated.diskImagePath = restoredOverlay.string();
                updated.diskImageFormat = "qcow2";
                updated.diskBytes = restoredBytes;
                if (!writeConfig(root / (name + ".nvm"), updated)) {
                    std::error_code ignored; fs::remove(restoredOverlay, ignored); fs::remove(rollbackPath, ignored);
                    throw std::runtime_error("Could not persist restored disk; previous active disk remains unchanged");
                }
                std::cout << "Restored disk from snapshot: " << snapshotPath
                          << "\nNew active overlay: " << restoredOverlay
                          << "\nAutomatic pre-restore recovery snapshot: " << rollbackPath << '\n';
                return 0;
            }
        }

        if ((command == "start" || command == "status" || command == "pause" ||
             command == "resume" || command == "shutdown" || command == "stop" || command == "console") &&
            argc == 3 && validName(argv[2])) {
            const std::string name = argv[2];
            VmConfig config;
            if (!readConfig(root / (name + ".nvm"), config)) throw std::runtime_error("VM config missing, invalid, or unsupported");
            const auto monitor = monitorPath(root, name);
            if (command == "console") {
                if (!serviceIdentityMatches(root, name))
                    throw std::runtime_error("VM service identity is absent or does not match a live supervisor process");
                return runSerialConsole(root, name);
            }
            if (command == "start") {
                if (serviceIdentityMatches(root, name))
                    throw std::runtime_error("VM service is already running (verified by PID and process start time)");
                const auto identity = serviceIdentityPath(root, name);
                struct stat identityStat{};
                if (::lstat(identity.c_str(), &identityStat) == 0) {
                    if (!S_ISREG(identityStat.st_mode) || identityStat.st_uid != ::getuid())
                        throw std::runtime_error("Refusing to remove an unsafe or foreign-owned service identity file");
                    if (::unlink(identity.c_str()) != 0)
                        throw std::runtime_error(std::string("Cannot remove stale service identity: ") + std::strerror(errno));
                } else if (errno != ENOENT) {
                    throw std::runtime_error(std::string("Cannot inspect service identity: ") + std::strerror(errno));
                }
                if (!recoverStaleMonitorSocket(monitor))
                    throw std::runtime_error("Cannot safely recover the monitor socket path");
                const auto lockPath = serviceLockPath(root, name);
                const int lockFd = ::open(lockPath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
                if (lockFd < 0) throw std::runtime_error(std::string("Cannot open VM service lock: ") + std::strerror(errno));
                struct stat lockStat{};
                if (::fstat(lockFd, &lockStat) != 0 || !S_ISREG(lockStat.st_mode) ||
                    lockStat.st_uid != ::getuid()) {
                    ::close(lockFd);
                    throw std::runtime_error("VM service lock must be a regular file owned by the current user");
                }
                if (::flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
                    const std::string error = std::strerror(errno); ::close(lockFd);
                    throw std::runtime_error("VM service lock is held by another process: " + error);
                }
                int ready[2];
                if (::pipe(ready) != 0) {
                    const std::string error = std::strerror(errno); ::close(lockFd); (void)::unlink(lockPath.c_str());
                    throw std::runtime_error("Cannot create service pipe: " + error);
                }
                const pid_t service = ::fork();
                if (service < 0) {
                    const std::string error = std::strerror(errno);
                    ::close(ready[0]); ::close(ready[1]); ::close(lockFd); (void)::unlink(lockPath.c_str());
                    throw std::runtime_error("Cannot start VM service: " + error);
                }
                if (service == 0) {
                    ::close(ready[0]);
                    (void)::umask(0077);
                    if (::setsid() < 0) {
                        const char msg[] = "Cannot detach VM service";
                        (void)::write(ready[1], "0", 1); (void)::write(ready[1], msg, sizeof(msg) - 1);
                        ::close(lockFd); (void)::unlink(lockPath.c_str()); _exit(1);
                    }
                    // Keep the advisory lock descriptor alive in QEMU too. If the
                    // supervisor unexpectedly exits, the guest process still
                    // excludes offline disk mutation until QEMU itself exits.
                    const int lockFlags = ::fcntl(lockFd, F_GETFD);
                    if (lockFlags < 0 || ::fcntl(lockFd, F_SETFD, lockFlags & ~FD_CLOEXEC) != 0) {
                        const char msg[] = "Cannot pass VM storage lock to QEMU";
                        (void)::write(ready[1], "0", 1);
                        (void)::write(ready[1], msg, sizeof(msg) - 1);
                        ::close(lockFd); (void)::unlink(lockPath.c_str()); _exit(1);
                    }
                    config.monitorSocketPath = monitor;
                    config.serialLogPath.clear();
                    config.serialPtyPathFile = serialPtyPathFile(root, name);
                    config.qemuLogPath = qemuLogPath(root, name);
                    const int nullfd = ::open("/dev/null", O_RDWR);
                    if (nullfd >= 0) {
                        (void)::dup2(nullfd, STDIN_FILENO);
                        (void)::dup2(nullfd, STDOUT_FILENO);
                        (void)::dup2(nullfd, STDERR_FILENO);
                        if (nullfd > STDERR_FILENO) ::close(nullfd);
                    }
                    auto backend = nexa::hypervisor::createLinuxKvmBackend();
                    auto started = backend ? backend->start(config) : nexa::hypervisor::OperationResult::failure("Linux KVM backend unavailable");
                    if (started.success) {
                        bool monitorReady = false;
                        for (int attempt = 0; attempt < 40; ++attempt) {
                            struct stat socketStat{};
                            if (::lstat(monitor.c_str(), &socketStat) == 0 && S_ISSOCK(socketStat.st_mode) &&
                                socketStat.st_uid == ::getuid()) { monitorReady = true; break; }
                            if (backend->state() != nexa::hypervisor::RuntimeState::Running) break;
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        }
                        if (!monitorReady) {
                            (void)backend->stop();
                            started = nexa::hypervisor::OperationResult::failure("QEMU monitor socket did not become ready");
                        } else if (!writeServiceIdentity(root, name)) {
                            (void)backend->stop();
                            started = nexa::hypervisor::OperationResult::failure("Could not persist verified VM service identity");
                        }
                    }
                    if (!started.success) {
                        (void)::write(ready[1], "0", 1);
                        (void)::write(ready[1], started.message.data(), started.message.size());
                        (void)::unlink(identity.c_str());
                        ::close(ready[1]); ::close(lockFd); (void)::unlink(lockPath.c_str()); _exit(1);
                    }
                    (void)::write(ready[1], "1", 1); ::close(ready[1]);
                    while (backend->state() == nexa::hypervisor::RuntimeState::Running ||
                           backend->state() == nexa::hypervisor::RuntimeState::Paused ||
                           backend->state() == nexa::hypervisor::RuntimeState::Stopping)
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    (void)backend->stop();
                    if (serviceIdentityMatches(root, name)) (void)::unlink(identity.c_str());
                    (void)::unlink(serialPtyPathFile(root, name).c_str());
                    ::close(lockFd); (void)::unlink(lockPath.c_str());
                    _exit(0);
                }
                ::close(ready[1]);
                char result = '0';
                const auto got = ::read(ready[0], &result, 1);
                char message[512]{};
                const auto count = result == '0' ? ::read(ready[0], message, sizeof(message) - 1) : 0;
                ::close(ready[0]);
                ::close(lockFd);
                if (got != 1 || result != '1') {
                    (void)::unlink(lockPath.c_str());
                    throw std::runtime_error(count > 0 ? std::string(message, static_cast<std::size_t>(count)) : "VM service failed to start");
                }
                std::cout << "VM service started. Attach with: nexa-vm console " << name
                          << "\nQEMU log: " << qemuLogPath(root, name) << '\n';
                return 0;
            }
            if (!serviceIdentityMatches(root, name))
                throw std::runtime_error("VM service identity is absent or stale; refusing to control an unverified process");
            const std::string monitorCommand = command == "status" ? "info status" :
                command == "pause" ? "stop" : command == "resume" ? "cont" :
                command == "shutdown" ? "system_powerdown" : "quit";
            std::cout << sendMonitorCommand(monitor, monitorCommand) << '\n';
            return 0;
        }
#else
        if (command == "resize" || command == "disk-info" || command == "flatten" ||
            command == "snapshot" || command == "snapshots" || command == "restore")
            throw std::runtime_error("Real disk storage management is currently supported on Linux only");
        if ((command == "start" || command == "status" || command == "pause" ||
             command == "resume" || command == "shutdown" || command == "stop" || command == "console") && argc == 3)
            throw std::runtime_error("Background VM service and monitor controls are currently supported on Linux only");
#endif

        if (command == "list") {
            if (!fs::exists(root, ec)) { std::cout << "No VMs configured.\n"; return 0; }
            if (ec) throw std::runtime_error("Cannot inspect VM directory: " + ec.message());
            for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
                if (!it->is_regular_file(ec) || it->path().extension() != ".nvm") continue;
                VmConfig config;
                if (readConfig(it->path(), config)) std::cout << config.name << '\n';
                else std::cerr << "Skipping invalid config: " << it->path() << '\n';
            }
            if (ec) throw std::runtime_error("Cannot enumerate VM directory: " + ec.message());
            return 0;
        }

        if ((command == "show" || command == "delete" || command == "run") &&
            argc == 3 && validName(argv[2])) {
            const auto file = root / (std::string(argv[2]) + ".nvm");
            if (command == "delete") {
#if defined(__linux__)
                [[maybe_unused]] auto deleteLock = acquireVmStorageLock(root, argv[2]);
                requireStoppedStorageOperation(root, argv[2]);
#endif
                if (!fs::remove(file, ec) || ec) throw std::runtime_error("VM not found or cannot be deleted");
                std::cout << "Deleted VM definition; disk image was retained.\n";
                return 0;
            }
            VmConfig config;
            if (!readConfig(file, config)) throw std::runtime_error("VM config missing, invalid, or unsupported");
            if (command == "show") {
                std::cout << "Name: " << config.name << "\nvCPU: " << config.vcpuCount
                          << "\nMemory: " << config.memoryBytes << " bytes\nISO: "
                          << config.bootImagePath << "\nDisk: " << config.diskImagePath
                          << " (" << config.diskImageFormat << ")\n";
                return 0;
            }
#if defined(__linux__)
            [[maybe_unused]] auto foregroundStorageLock = acquireVmStorageLock(root, config.name);
            requireStoppedStorageOperation(root, config.name);
#endif
            foregroundStorageLock.retainForQemuChild();
            auto backend = nexa::hypervisor::createLinuxKvmBackend();
            if (!backend) throw std::runtime_error("Linux KVM backend is unavailable on this platform");
            config.monitorSocketPath = (root / (config.name + ".monitor")).string();
            config.serialLogPath.clear();
            config.serialPtyPathFile = serialPtyPathFile(root, config.name);
            config.qemuLogPath = qemuLogPath(root, config.name);
            const auto started = backend->start(config);
            if (!started.success) throw std::runtime_error(started.message);
            std::cout << "QEMU started. Commands: status, pause, resume, shutdown, console, stop\n";
            std::string line;
            while (std::cout << "nexa-vm> " && std::getline(std::cin, line)) {
                if (line == "status") {
                    std::cout << "State: " << static_cast<int>(backend->state()) << '\n';
                } else if (line == "pause") {
                    const auto result = backend->pause(); std::cout << result.message << '\n';
                } else if (line == "resume") {
                    const auto result = backend->resume(); std::cout << result.message << '\n';
                } else if (line == "shutdown") {
                    const auto result = backend->requestShutdown(); std::cout << result.message << '\n';
                } else if (line == "console") {
                    (void)runSerialConsole(root, config.name);
                } else if (line == "stop" || line == "quit") {
                    break;
                } else if (!line.empty()) {
                    std::cout << "Unknown command. Use status, pause, resume, shutdown, console, or stop.\n";
                }
            }
            const auto stopped = backend->stop();
            if (!stopped.success) throw std::runtime_error(stopped.message);
            std::cout << stopped.message << '\n';
            return 0;
        }
        usage();
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "nexa-vm: " << error.what() << '\n';
        return 1;
    }
}

#endif // NEXA_VMCTL_NO_MAIN
