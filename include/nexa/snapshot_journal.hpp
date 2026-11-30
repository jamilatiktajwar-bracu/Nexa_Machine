#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <utility>
#include <thread>
#include <chrono>
#include <vector>
#include <set>
#include <sstream>
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace nexa::snapshot {
struct JournalEntry {
    std::filesystem::path target;
    std::filesystem::path backup;
    std::uintmax_t size{};
    std::uint64_t checksum{};
};
enum class JournalPhase { Prepared, Committed };

// Construct temporary files as siblings of the destination. Building the name
// separately from the parent path avoids accidentally treating a filename as
// a directory on Windows.
inline std::filesystem::path siblingPathWithSuffix(
    const std::filesystem::path& destination, const std::string& suffix) {
    auto filename = destination.filename();
    filename += suffix;
    return destination.parent_path() / filename;
}

inline std::filesystem::path normalizeJournalPath(const std::filesystem::path& input) {
    if (input.empty()) throw std::runtime_error("Snapshot journal path is empty");
    std::error_code ec;
    auto normalized = std::filesystem::weakly_canonical(input, ec);
    if (ec) {
        ec.clear();
        normalized = std::filesystem::absolute(input, ec);
        if (ec) throw std::runtime_error("Cannot normalize snapshot journal path: " + input.string());
    }
    return normalized.lexically_normal();
}
inline void validateJournalEntries(std::vector<JournalEntry>& entries) {
    if (entries.size() > 1024) throw std::runtime_error("Snapshot journal contains too many entries");
    std::set<std::filesystem::path> targets;
    std::set<std::filesystem::path> backups;
    for (auto& entry : entries) {
        entry.target = normalizeJournalPath(entry.target);
        entry.backup = normalizeJournalPath(entry.backup);
        if (entry.target == entry.backup)
            throw std::runtime_error("Snapshot journal target and backup must be different files");
        if (!targets.insert(entry.target).second)
            throw std::runtime_error("Snapshot journal contains a duplicate target path");
        if (!backups.insert(entry.backup).second)
            throw std::runtime_error("Snapshot journal contains a duplicate backup path");
    }
    for (const auto& target : targets)
        if (backups.contains(target))
            throw std::runtime_error("Snapshot journal target overlaps another rollback backup");
}
inline void validateJournalControlPaths(
    const std::filesystem::path& journal, const std::vector<JournalEntry>& entries) {
    const auto journalPath = normalizeJournalPath(journal);
    const std::set<std::filesystem::path> controlPaths{
        journalPath,
        siblingPathWithSuffix(journalPath, ".tmp"),
        siblingPathWithSuffix(journalPath, ".links"),
        siblingPathWithSuffix(journalPath, ".links.tmp")
    };
    for (const auto& entry : entries) {
        if (controlPaths.contains(entry.target) || controlPaths.contains(entry.backup))
            throw std::runtime_error("Snapshot journal control file overlaps a transaction file");
    }
}
inline std::filesystem::path journalSidecar(const std::filesystem::path& target) {
    return normalizeJournalPath(std::filesystem::path(target.string() + ".nexa-journal"));
}
inline std::vector<std::filesystem::path> readJournalLinks(
    const std::filesystem::path& coordinator, const std::vector<JournalEntry>& entries) {
    const auto coordinatorPath = normalizeJournalPath(coordinator);
    const auto linksFile = siblingPathWithSuffix(coordinatorPath, ".links");
    if (!std::filesystem::exists(linksFile)) return {};

    std::set<std::filesystem::path> expected;
    for (const auto& entry : entries) expected.insert(journalSidecar(entry.target));
    if (expected.size() != entries.size())
        throw std::runtime_error("Snapshot journal has ambiguous sidecar targets");

    std::set<std::filesystem::path> actual;
    std::ifstream links(linksFile);
    if (!links) throw std::runtime_error("Cannot read coordinated snapshot journal links");
    std::string raw;
    while (std::getline(links, raw)) {
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (raw.empty()) continue;
        std::string pathText = raw;
        if (raw.front() == '"') {
            std::istringstream line(raw);
            if (!(line >> std::quoted(pathText))) 
                throw std::runtime_error("Malformed coordinated snapshot sidecar path");
            std::string extra;
            if (line >> extra) throw std::runtime_error("Unexpected data in coordinated sidecar path");
        }
        if (!actual.insert(normalizeJournalPath(pathText)).second)
            throw std::runtime_error("Snapshot journal contains a duplicate sidecar path");
    }
    if (!links.eof()) throw std::runtime_error("Malformed coordinated snapshot journal links");
    if (actual != expected)
        throw std::runtime_error("Snapshot journal sidecars do not match transaction targets");

    const auto linksTemp = siblingPathWithSuffix(linksFile, ".tmp");
    const auto coordinatorTemp = siblingPathWithSuffix(coordinatorPath, ".tmp");
    const std::set<std::filesystem::path> controlPaths{
        coordinatorPath, linksFile, coordinatorTemp, linksTemp
    };
    std::set<std::filesystem::path> sidecarTemps;
    for (const auto& sidecar : actual) {
        const auto temp = siblingPathWithSuffix(sidecar, ".tmp");
        if (!sidecarTemps.insert(temp).second || controlPaths.contains(sidecar) ||
            controlPaths.contains(temp))
            throw std::runtime_error("Snapshot sidecar overlaps a journal control file");
        for (const auto& entry : entries) {
            if (sidecar == entry.target || sidecar == entry.backup ||
                temp == entry.target || temp == entry.backup)
                throw std::runtime_error("Snapshot sidecar overlaps a transaction file");
        }
    }
    return {actual.begin(), actual.end()};
}

inline std::uint64_t checksum(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot read snapshot journal file: " + path.string());
    std::uint64_t hash = 14695981039346656037ull;
    char buffer[8192];
    while (in) {
        in.read(buffer, sizeof(buffer));
        for (std::streamsize i = 0; i < in.gcount(); ++i) {
            hash ^= static_cast<unsigned char>(buffer[i]);
            hash *= 1099511628211ull;
        }
    }
    if (!in.eof()) throw std::runtime_error("Failed reading snapshot journal file");
    return hash;
}
inline void syncFile(const std::filesystem::path& path) {
#ifdef _WIN32
    // Use a native wide-path handle with explicit sharing semantics.
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        throw std::runtime_error("Cannot open file for durable flush: " +
            path.string() + " (CreateFileW error " + std::to_string(error) + ")");
    }
    const BOOL flushed = FlushFileBuffers(file);
    const DWORD flushError = flushed ? ERROR_SUCCESS : GetLastError();
    CloseHandle(file);
    if (!flushed)
        throw std::runtime_error("Durable file flush failed: " +
            path.string() + " (FlushFileBuffers error " +
            std::to_string(flushError) + ")");
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) throw std::runtime_error("Cannot open file for durable flush: " + path.string());
    const int result = ::fsync(fd); ::close(fd);
    if (result != 0) throw std::runtime_error("Durable file flush failed: " + path.string());
#endif
}
inline void syncDirectory(const std::filesystem::path& directory) {
#ifndef _WIN32
    const auto dir = directory.empty() ? std::filesystem::path(".") : directory;
    const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0) throw std::runtime_error("Cannot open journal directory for durable flush");
    const int result = ::fsync(fd); ::close(fd);
    if (result != 0) throw std::runtime_error("Journal directory flush failed");
#else
    (void)directory; // MoveFileExW(..., MOVEFILE_WRITE_THROUGH) flushes publication.
#endif
}
inline void publishFileAtomically(const std::filesystem::path& temp,
                                 const std::filesystem::path& destination) {
#ifdef _WIN32
    DWORD replaceError = ERROR_SUCCESS;
    DWORD moveError = ERROR_SUCCESS;
    // ReplaceFileW normally tries to merge the destination ACL into the
    // replacement. Hosted runners may grant write permission without WRITE_DAC;
    // in that case ACL merging itself fails with ERROR_ACCESS_DENIED. The
    // temporary file is created beside the destination, so it already inherits
    // the directory ACL. Ignore only the ACL-merge failure, not file I/O errors.
    constexpr DWORD IgnoreAclMergeErrors = 0x00000004; // REPLACEFILE_IGNORE_ACL_ERRORS
    // Antivirus/indexing filters can briefly hold files. Retry both native
    // atomic publication primitives before reporting a durable-save failure.
    constexpr int MaxAttempts = 120;
    for (int attempt = 0; attempt < MaxAttempts; ++attempt) {
        const DWORD attributes = GetFileAttributesW(destination.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            if (ReplaceFileW(destination.c_str(), temp.c_str(), nullptr,
                             IgnoreAclMergeErrors, nullptr, nullptr))
                return;
            replaceError = GetLastError();
        } else {
            replaceError = ERROR_FILE_NOT_FOUND;
        }
        if (MoveFileExW(temp.c_str(), destination.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return;
        moveError = GetLastError();
        if (attempt + 1 < MaxAttempts)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    throw std::runtime_error("Cannot atomically publish snapshot file: " +
        destination.string() + " (ReplaceFileW error " +
        std::to_string(replaceError) + ", MoveFileExW error " +
        std::to_string(moveError) + ")");
#else
    std::error_code ec;
    std::filesystem::rename(temp, destination, ec);
    if (ec)
        throw std::runtime_error("Cannot atomically publish snapshot file: " +
                                 destination.string() + ": " + ec.message());
    syncDirectory(destination.parent_path());
#endif
}
inline void writeJournal(const std::filesystem::path& journal, JournalPhase phase,
                         const std::vector<JournalEntry>& entries) {
    auto normalizedEntries = entries;
    validateJournalEntries(normalizedEntries);
    const auto journalPath = normalizeJournalPath(journal);
    validateJournalControlPaths(journalPath, normalizedEntries);
    const auto temp = siblingPathWithSuffix(journalPath, ".tmp");
    {
        std::ofstream out(temp, std::ios::trunc);
        if (!out) throw std::runtime_error("Cannot create snapshot transaction journal");
        out << "NEXA_SNAPSHOT_JOURNAL 1\n"
            << (phase == JournalPhase::Prepared ? "PREPARED" : "COMMITTED") << '\n'
            << normalizedEntries.size() << '\n';
        for (const auto& e : normalizedEntries)
            out << std::quoted(e.target.string()) << ' '
                << std::quoted(e.backup.string()) << ' ' << e.size << ' ' << e.checksum << '\n';
        out.flush();
        if (!out) throw std::runtime_error("Failed writing snapshot transaction journal");
    }
    syncFile(temp);
    // Preserve the Windows ReplaceFileW/MoveFileExW retry and ACL semantics.
    publishFileAtomically(temp, journalPath);
}
inline std::vector<JournalEntry> readJournal(const std::filesystem::path& journal,
                                             JournalPhase& phase) {
    const auto journalPath = normalizeJournalPath(journal);
    std::ifstream in(journalPath);
    std::string magic, state;
    unsigned version = 0;
    std::size_t count = 0;
    in >> magic >> version >> state >> count;
    if (!in || magic != "NEXA_SNAPSHOT_JOURNAL" || version != 1 ||
        (state != "PREPARED" && state != "COMMITTED") || count > 1024)
        throw std::runtime_error("Invalid snapshot transaction journal");
    std::vector<JournalEntry> entries;
    entries.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        std::string target, backup;
        JournalEntry e;
        in >> std::quoted(target) >> std::quoted(backup) >> e.size >> e.checksum;
        if (!in || target.empty() || backup.empty())
            throw std::runtime_error("Invalid snapshot transaction journal entry");
        e.target = target;
        e.backup = backup;
        entries.push_back(std::move(e));
    }
    std::string extra;
    if (in >> extra) throw std::runtime_error("Unexpected trailing snapshot journal data");
    validateJournalEntries(entries);
    validateJournalControlPaths(journalPath, entries);
    phase = state == "PREPARED" ? JournalPhase::Prepared : JournalPhase::Committed;
    return entries;
}
inline void recoverCoordinator(const std::filesystem::path& journal) {
    const auto journalPath = normalizeJournalPath(journal);
    if (!std::filesystem::exists(journalPath)) return;
    JournalPhase phase{};
    const auto entries = readJournal(journalPath, phase);
    // Validate the entire coordinated sidecar set before any file is changed.
    const auto sidecars = readJournalLinks(journalPath, entries);
    if (phase == JournalPhase::Prepared) {
        for (const auto& e : entries) {
            std::error_code sizeError;
            const auto backupSize = std::filesystem::file_size(e.backup, sizeError);
            if (sizeError || backupSize != e.size || checksum(e.backup) != e.checksum)
                throw std::runtime_error("Snapshot rollback backup is missing or corrupt: " + e.backup.string());
        }
        for (const auto& e : entries) {
            std::filesystem::copy_file(e.backup, e.target,
                std::filesystem::copy_options::overwrite_existing);
            syncFile(e.target);
            syncDirectory(e.target.parent_path());
        }
        // Persist the completed rollback decision before deleting any backup.
        writeJournal(journalPath, JournalPhase::Committed, entries);
    }
    for (const auto& sidecar : sidecars) {
        std::filesystem::remove(siblingPathWithSuffix(sidecar, ".tmp"));
        std::filesystem::remove(sidecar);
        syncDirectory(sidecar.parent_path());
    }
    std::filesystem::remove(siblingPathWithSuffix(journalPath, ".tmp"));
    for (const auto& e : entries) {
        std::filesystem::remove(e.backup);
        syncDirectory(e.backup.parent_path());
    }
    const auto linksFile = siblingPathWithSuffix(journalPath, ".links");
    std::filesystem::remove(journalPath);
    std::filesystem::remove(linksFile);
    syncDirectory(journalPath.parent_path());
}
inline void writeJournalLink(const std::filesystem::path& sidecar,
                             const std::filesystem::path& coordinator) {
    const auto sidecarPath = normalizeJournalPath(sidecar);
    const auto coordinatorPath = normalizeJournalPath(coordinator);
    const auto temp = siblingPathWithSuffix(sidecarPath, ".tmp");
    {
        std::ofstream out(temp, std::ios::trunc);
        if (!out) throw std::runtime_error("Cannot create snapshot journal link");
        out << "NEXA_SNAPSHOT_LINK 1\n" << std::quoted(coordinatorPath.string()) << '\n';
        out.flush();
        if (!out) throw std::runtime_error("Failed writing snapshot journal link");
    }
    syncFile(temp);
    publishFileAtomically(temp, sidecarPath);
}
inline void recover(const std::filesystem::path& journal) {
    const auto journalPath = normalizeJournalPath(journal);
    if (!std::filesystem::exists(journalPath)) return;
    bool isLink = false;
    std::string coordinator;
    {
        std::ifstream in(journalPath);
        std::string magic;
        in >> magic;
        if (!in) throw std::runtime_error("Cannot read snapshot journal header");
        isLink = magic == "NEXA_SNAPSHOT_LINK";
        if (isLink) {
            unsigned version = 0;
            in >> version >> std::quoted(coordinator);
            std::string extra;
            if (!in || version != 1 || coordinator.empty() || (in >> extra))
                throw std::runtime_error("Invalid snapshot journal link");
        }
    } // Close the journal/sidecar before recovery can atomically replace or remove it.
    if (isLink) {
        recoverCoordinator(normalizeJournalPath(coordinator));
        return;
    }
    recoverCoordinator(journalPath);
}
inline std::vector<JournalEntry> prepareGroup(
    const std::filesystem::path& coordinator,
    const std::vector<std::pair<std::filesystem::path,
                                std::pair<std::filesystem::path, std::filesystem::path>>>& files) {
    const auto coordinatorPath = normalizeJournalPath(coordinator);
    const auto linksFile = siblingPathWithSuffix(coordinatorPath, ".links");
    std::vector<JournalEntry> entries;
    std::vector<std::filesystem::path> sidecars;
    entries.reserve(files.size());
    sidecars.reserve(files.size());

    // Validate every relationship before creating or overwriting a rollback file.
    for (const auto& item : files) {
        JournalEntry entry;
        entry.target = normalizeJournalPath(item.second.first);
        entry.backup = normalizeJournalPath(item.second.second);
        const auto sidecar = normalizeJournalPath(item.first);
        if (sidecar != journalSidecar(entry.target))
            throw std::runtime_error("Snapshot journal sidecar does not match its disk target");
        entries.push_back(std::move(entry));
        sidecars.push_back(sidecar);
    }
    validateJournalEntries(entries);
    std::set<std::filesystem::path> uniqueSidecars(sidecars.begin(), sidecars.end());
    if (uniqueSidecars.size() != sidecars.size())
        throw std::runtime_error("Snapshot transaction contains duplicate journal sidecars");
    validateJournalControlPaths(coordinatorPath, entries);

    const auto coordinatorTemp = siblingPathWithSuffix(coordinatorPath, ".tmp");
    const auto linksTemp = siblingPathWithSuffix(linksFile, ".tmp");
    if (std::filesystem::exists(coordinatorTemp) || std::filesystem::exists(linksTemp))
        throw std::runtime_error("Stale snapshot journal staging files require recovery or inspection");
    if (coordinatorPath == linksFile || coordinatorPath == linksTemp ||
        coordinatorTemp == linksFile || coordinatorTemp == linksTemp)
        throw std::runtime_error("Snapshot coordinator path collides with its link list");

    std::set<std::filesystem::path> sidecarTemps;
    for (const auto& sidecar : sidecars) {
        const auto temp = siblingPathWithSuffix(sidecar, ".tmp");
        if (!sidecarTemps.insert(temp).second || uniqueSidecars.contains(temp))
            throw std::runtime_error("Snapshot transaction contains colliding sidecar temp files");
        if (sidecar == coordinatorPath || sidecar == linksFile ||
            sidecar == coordinatorTemp || sidecar == linksTemp ||
            temp == coordinatorPath || temp == linksFile ||
            temp == coordinatorTemp || temp == linksTemp)
            throw std::runtime_error("Snapshot sidecar overlaps a journal control file");
    }
    for (const auto& entry : entries) {
        if (uniqueSidecars.contains(entry.target) || uniqueSidecars.contains(entry.backup) ||
            sidecarTemps.contains(entry.target) || sidecarTemps.contains(entry.backup))
            throw std::runtime_error("Snapshot sidecar overlaps a transaction file");
    }

    if (std::filesystem::exists(coordinatorPath) || std::filesystem::exists(linksFile))
        throw std::runtime_error("An earlier snapshot transaction still requires recovery");
    for (const auto& sidecar : sidecars) {
        if (std::filesystem::exists(sidecar) ||
            std::filesystem::exists(siblingPathWithSuffix(sidecar, ".tmp")))
            throw std::runtime_error("An earlier disk journal link still requires recovery: " + sidecar.string());
    }
    for (const auto& entry : entries) {
        if (!std::filesystem::exists(entry.target))
            throw std::runtime_error("Snapshot transaction target is missing: " + entry.target.string());
        if (std::filesystem::exists(entry.backup))
            throw std::runtime_error("Snapshot rollback backup already exists: " + entry.backup.string());
    }

    try {
        for (auto& entry : entries) {
            std::filesystem::copy_file(entry.target, entry.backup);
            syncFile(entry.backup);
            syncDirectory(entry.backup.parent_path());
            entry.size = std::filesystem::file_size(entry.backup);
            entry.checksum = checksum(entry.backup);
        }
        {
            std::ofstream links(linksFile, std::ios::trunc);
            if (!links) throw std::runtime_error("Cannot create coordinated journal link list");
            for (const auto& sidecar : sidecars)
                links << std::quoted(sidecar.string()) << '\n';
            links.flush();
            if (!links) throw std::runtime_error("Failed writing coordinated journal link list");
        }
        syncFile(linksFile);
        syncDirectory(linksFile.parent_path());
        writeJournal(coordinatorPath, JournalPhase::Prepared, entries);
        for (const auto& sidecar : sidecars) writeJournalLink(sidecar, coordinatorPath);
    } catch (...) {
        // Before durable coordinator publication, clean only staged files owned
        // by this attempt. After publication, preserve all rollback material.
        if (!std::filesystem::exists(coordinatorPath)) {
            for (const auto& entry : entries) {
                std::error_code ignored;
                std::filesystem::remove(entry.backup, ignored);
            }
            std::error_code ignored;
            std::filesystem::remove(linksFile, ignored);
            std::filesystem::remove(linksTemp, ignored);
            std::filesystem::remove(coordinatorTemp, ignored);
            for (const auto& sidecar : sidecars)
                std::filesystem::remove(siblingPathWithSuffix(sidecar, ".tmp"), ignored);
        }
        throw;
    }
    return entries;
}
inline void commitGroup(const std::filesystem::path& coordinator) {
    const auto coordinatorPath = normalizeJournalPath(coordinator);
    if (!std::filesystem::exists(coordinatorPath)) return;
    JournalPhase phase{};
    const auto entries = readJournal(coordinatorPath, phase);
    const auto sidecars = readJournalLinks(coordinatorPath, entries);
    writeJournal(coordinatorPath, JournalPhase::Committed, entries);
    for (const auto& e : entries) {
        std::filesystem::remove(e.backup);
        syncDirectory(e.backup.parent_path());
    }
    for (const auto& sidecar : sidecars) {
        std::filesystem::remove(sidecar);
        syncDirectory(sidecar.parent_path());
    }
    // Keep the durable COMMITTED coordinator until the caller also publishes
    // its VM commit marker and removes the rollback directory.
    syncDirectory(coordinatorPath.parent_path());
}
inline std::vector<JournalEntry> prepare(const std::filesystem::path& journal,
    const std::vector<std::pair<std::filesystem::path, std::filesystem::path>>& files) {
    std::vector<JournalEntry> entries;
    entries.reserve(files.size());
    for (const auto& [target, backup] : files) {
        JournalEntry entry;
        entry.target = normalizeJournalPath(target);
        entry.backup = normalizeJournalPath(backup);
        entries.push_back(std::move(entry));
    }
    validateJournalEntries(entries);
    const auto journalPath = normalizeJournalPath(journal);
    validateJournalControlPaths(journalPath, entries);
    if (std::filesystem::exists(journalPath))
        throw std::runtime_error("An earlier snapshot transaction still requires recovery");
    if (std::filesystem::exists(siblingPathWithSuffix(journalPath, ".tmp")))
        throw std::runtime_error("A stale snapshot journal temp file requires inspection");
    for (const auto& entry : entries) {
        if (!std::filesystem::exists(entry.target))
            throw std::runtime_error("Snapshot transaction target is missing: " + entry.target.string());
        if (std::filesystem::exists(entry.backup))
            throw std::runtime_error("Snapshot rollback backup already exists: " + entry.backup.string());
    }
    try {
        for (auto& entry : entries) {
            std::filesystem::copy_file(entry.target, entry.backup);
            syncFile(entry.backup);
            syncDirectory(entry.backup.parent_path());
            entry.size = std::filesystem::file_size(entry.backup);
            entry.checksum = checksum(entry.backup);
        }
        writeJournal(journalPath, JournalPhase::Prepared, entries);
    } catch (...) {
        if (!std::filesystem::exists(journalPath)) {
            for (const auto& entry : entries) {
                std::error_code ignored;
                std::filesystem::remove(entry.backup, ignored);
            }
            std::error_code ignored;
            std::filesystem::remove(siblingPathWithSuffix(journalPath, ".tmp"), ignored);
        }
        throw;
    }
    return entries;
}
inline void commit(const std::filesystem::path& journal,
                   const std::vector<JournalEntry>& entries) {
    auto normalizedEntries = entries;
    validateJournalEntries(normalizedEntries);
    const auto journalPath = normalizeJournalPath(journal);
    validateJournalControlPaths(journalPath, normalizedEntries);
    writeJournal(journalPath, JournalPhase::Committed, normalizedEntries);
    for (const auto& e : normalizedEntries) {
        std::filesystem::remove(e.backup);
        syncDirectory(e.backup.parent_path());
    }
    std::filesystem::remove(journalPath);
    syncDirectory(journalPath.parent_path());
}
} // namespace nexa::snapshot
