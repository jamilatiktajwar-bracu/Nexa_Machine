#define NEXA_VMCTL_NO_MAIN
#include "../src/nexa_vmctl.cpp"

#if defined(__linux__)
#include <cassert>
#include <csignal>
#include <sys/wait.h>

namespace {
bool createBoundUnixSocket(const std::string& path, int& fd, bool listenSocket) {
    fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) return false;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) return false;
    return !listenSocket || ::listen(fd, 4) == 0;
}
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "start") {
        const char* root = std::getenv("NEXA_TEST_IDENTITY_ROOT");
        if (!root || !writeServiceIdentity(root, argv[2])) _exit(2);
        for (;;) ::pause();
    }

    const auto root = fs::temp_directory_path() / "nexa-vm-service-tests";
    fs::remove_all(root);
    fs::create_directories(root);

    // A bound-but-not-listening Unix socket is stale and may be removed.
    const auto stalePath = (root / "stale.monitor").string();
    int staleFd = -1;
    assert(createBoundUnixSocket(stalePath, staleFd, false));
    ::close(staleFd);
    assert(recoverStaleMonitorSocket(stalePath));
    assert(!fs::exists(stalePath));

    // A live listener must never be unlinked by stale-socket recovery.
    const auto activePath = (root / "active.monitor").string();
    int activeFd = -1;
    assert(createBoundUnixSocket(activePath, activeFd, true));
    bool activeRejected = false;
    try { (void)recoverStaleMonitorSocket(activePath); }
    catch (const std::runtime_error&) { activeRejected = true; }
    assert(activeRejected && fs::exists(activePath));
    ::close(activeFd);
    (void)::unlink(activePath.c_str());

    // A symlink or regular file at the monitor path is never treated as stale.
    const auto target = root / "target.txt";
    { std::ofstream out(target); out << "keep"; }
    const auto linkPath = (root / "not-a-socket").string();
    assert(::symlink(target.c_str(), linkPath.c_str()) == 0);
    bool unsafeRejected = false;
    try { (void)recoverStaleMonitorSocket(linkPath); }
    catch (const std::runtime_error&) { unsafeRejected = true; }
    assert(unsafeRejected && fs::is_symlink(linkPath));

    // PID plus /proc start-time, UID, and argv matching rejects dead/reused PIDs.
    const auto self = fs::canonical(argv[0]);
    const std::string identityName = "identity-test";
    ::setenv("NEXA_TEST_IDENTITY_ROOT", root.c_str(), 1);
    const pid_t child = ::fork();
    assert(child >= 0);
    if (child == 0) {
        ::execl(self.c_str(), "nexa-vm", "start", identityName.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    bool identityReady = false;
    for (int attempt = 0; attempt < 100; ++attempt) {
        if (serviceIdentityMatches(root, identityName)) { identityReady = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    assert(identityReady);
    assert(::kill(child, SIGTERM) == 0);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
    assert(!serviceIdentityMatches(root, identityName));
    ::unsetenv("NEXA_TEST_IDENTITY_ROOT");

    fs::remove_all(root);
    std::cout << "VM service identity and stale-socket tests passed\n";
    return 0;
}
#else
int main() { return 0; }
#endif
