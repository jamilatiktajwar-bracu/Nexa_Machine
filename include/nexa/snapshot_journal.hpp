#pragma once
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <set>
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
        std::filesystem::path(journalPath.string() + ".tmp"),
        std::filesystem::path(journalPath.string() + ".links"),
        std::filesystem::path(journalPath.string() + ".links.tmp")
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
    const auto linksFile = std::filesystem::path(normalizeJournalPath(coordinator).string() + ".links");
    if (!std::filesystem::exists(linksFile)) return {};
    std::set<std::filesystem::path> expected;
    for (const auto& entry : entries) expected.insert(journalSidecar(entry.target));
    if (expected.size() != entries.size())
        throw std::runtime_error("Snapshot journal has ambiguous sidecar targets");
    std::set<std::filesystem::path> actual;
    std::ifstream links(linksFile);
    if (!links) throw std::runtime_error("Cannot read coordinated snapshot journal links");
    std::string raw;
    while (links >> std::quoted(raw)) {
        if (raw.empty()) throw std::runtime_error("Snapshot journal contains an empty sidecar path");
        if (!actual.insert(normalizeJournalPath(raw)).second)
            throw std::runtime_error("Snapshot journal contains a duplicate sidecar path");
    }
    if (!links.eof()) throw std::runtime_error("Malformed coordinated snapshot journal links");
    if (actual != expected)
        throw std::runtime_error("Snapshot journal sidecars do not match transaction targets");
    const auto coordinatorPath = normalizeJournalPath(coordinator);
    const std::set<std::filesystem::path> controlPaths{
        coordinatorPath,
        std::filesystem::path(coordinatorPath.string() + ".tmp"),
        linksFile,
        std::filesystem::path(linksFile.string() + ".tmp")
    };
    for (const auto& sidecar : actual) {
        if (controlPaths.contains(sidecar) ||
            controlPaths.contains(std::filesystem::path(sidecar.string() + ".tmp")))
            throw std::runtime_error("Snapshot sidecar overlaps a journal control file");
        for (const auto& entry : entries)
            if (sidecar == entry.target || sidecar == entry.backup ||
                std::filesystem::path(sidecar.string() + ".tmp") == entry.target ||
                std::filesystem::path(sidecar.string() + ".tmp") == entry.backup)
                throw std::runtime_error("Snapshot sidecar overlaps a transaction file");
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
    const int fd = _wopen(path.c_str(), _O_RDWR | _O_BINARY);
    if (fd < 0) throw std::runtime_error("Cannot open file for durable flush: " + path.string());
    const int result = _commit(fd); _close(fd);
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) throw std::runtime_error("Cannot open file for durable flush: " + path.string());
    const int result = ::fsync(fd); ::close(fd);
#endif
    if (result != 0) throw std::runtime_error("Durable file flush failed: " + path.string());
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
inline void writeJournal(const std::filesystem::path& journal, JournalPhase phase,
                         const std::vector<JournalEntry>& entries) {
    auto normalizedEntries = entries;
    validateJournalEntries(normalizedEntries);
    const auto journalPath = normalizeJournalPath(journal);
    validateJournalControlPaths(journalPath, normalizedEntries);
    const auto temp = std::filesystem::path(journalPath.string() + ".tmp");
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
#ifdef _WIN32
    if (!MoveFileExW(temp.c_str(), journalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot atomically publish snapshot transaction journal");
#else
    std::error_code ec;
    std::filesystem::rename(temp, journalPath, ec);
    if (ec) throw std::runtime_error("Cannot publish snapshot transaction journal: " + ec.message());
    syncDirectory(journalPath.parent_path());
#endif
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
    // Validate the complete sidecar set before touching any target or backup.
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
        // If cleanup itself is interrupted, the next recovery must finish
        // cleanup rather than requiring backups already removed by this pass.
        writeJournal(journalPath, JournalPhase::Committed, entries);
    }
    for (const auto& sidecar : sidecars) {
        std::filesystem::remove(sidecar);
        syncDirectory(sidecar.parent_path());
    }
    for (const auto& e : entries) {
        std::filesystem::remove(e.backup);
        syncDirectory(e.backup.parent_path());
    }
    const auto linksFile = std::filesystem::path(journalPath.string() + ".links");
    std::filesystem::remove(journalPath);
    std::filesystem::remove(linksFile);
    syncDirectory(journalPath.parent_path());
}
inline void writeJournalLink(const std::filesystem::path& sidecar,
                             const std::filesystem::path& coordinator) {
    const auto sidecarPath = normalizeJournalPath(sidecar);
    const auto coordinatorPath = normalizeJournalPath(coordinator);
    const auto temp = std::filesystem::path(sidecarPath.string() + ".tmp");
    {
        std::ofstream out(temp, std::ios::trunc);
        if (!out) throw std::runtime_error("Cannot create snapshot journal link");
        out << "NEXA_SNAPSHOT_LINK 1\n" << std::quoted(coordinatorPath.string()) << '\n';
        out.flush();
        if (!out) throw std::runtime_error("Failed writing snapshot journal link");
    }
    syncFile(temp);
#ifdef _WIN32
    if (!MoveFileExW(temp.c_str(), sidecarPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("Cannot publish snapshot journal link");
#else
    std::error_code ec;
    std::filesystem::rename(temp, sidecarPath, ec);
    if (ec) throw std::runtime_error("Cannot publish snapshot journal link: " + ec.message());
    syncDirectory(sidecarPath.parent_path());
#endif
}
inline void recover(const std::filesystem::path& journal) {
    const auto journalPath = normalizeJournalPath(journal);
    if (!std::filesystem::exists(journalPath)) return;
    std::ifstream in(journalPath);
    std::string magic;
    in >> magic;
    if (magic == "NEXA_SNAPSHOT_LINK") {
        unsigned version = 0;
        std::string coordinator;
        in >> version >> std::quoted(coordinator);
        std::string extra;
        if (!in || version != 1 || coordinator.empty() || (in >> extra))
            throw std::runtime_error("Invalid snapshot journal link");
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
    const auto linksFile = std::filesystem::path(coordinatorPath.string() + ".links");
    std::vector<JournalEntry> entries;
    std::vector<std::filesystem::path> sidecars;
    entries.reserve(files.size());
    sidecars.reserve(files.size());

    // Complete path/alias validation before creating or overwriting rollback files.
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
    if (coordinatorPath == linksFile ||
        coordinatorPath == std::filesystem::path(linksFile.string() + ".tmp"))
        throw std::runtime_error("Snapshot coordinator path collides with its link list");
    validateJournalControlPaths(coordinatorPath, entries);
    std::set<std::filesystem::path> sidecarTemps;
    for (const auto& sidecar : sidecars) {
        const auto temp = normalizeJournalPath(std::filesystem::path(sidecar.string() + ".tmp"));
        if (!sidecarTemps.insert(temp).second || uniqueSidecars.contains(temp))
            throw std::runtime_error("Snapshot transaction contains colliding journal sidecar temp files");
        if (sidecar == coordinatorPath || sidecar == linksFile ||
            sidecar == std::filesystem::path(coordinatorPath.string() + ".tmp") ||
            sidecar == std::filesystem::path(linksFile.string() + ".tmp") ||
            temp == coordinatorPath || temp == linksFile ||
            temp == std::filesystem::path(coordinatorPath.string() + ".tmp") ||
            temp == std::filesystem::path(linksFile.string() + ".tmp"))
            throw std::runtime_error("Snapshot journal sidecar overlaps a journal control file");
    }
    if (std::filesystem::exists(coordinatorPath) || std::filesystem::exists(linksFile))
        throw std::runtime_error("An earlier snapshot transaction still requires recovery");
    for (const auto& sidecar : sidecars) {
        if (std::filesystem::exists(sidecar) ||
            std::filesystem::exists(std::filesystem::path(sidecar.string() + ".tmp")))
            throw std::runtime_error("An earlier disk journal link still requires recovery: " + sidecar.string());
    }
    for (const auto& entry : entries) {
        if (uniqueSidecars.contains(entry.target) || uniqueSidecars.contains(entry.backup) ||
            sidecarTemps.contains(entry.target) || sidecarTemps.contains(entry.backup))
            throw std::runtime_error("Snapshot journal sidecar overlaps a transaction file");
        if (!std::filesystem::exists(entry.target))
            throw std::runtime_error("Snapshot transaction target is missing: " + entry.target.string());
        if (std::filesystem::exists(entry.backup))
            throw std::runtime_error("Snapshot rollback backup already exists: " + entry.backup.string());
    }

    try {
        for (auto& entry : entries) {
            std::filesystem::copy_file(entry.target, entry.backup,
                std::filesystem::copy_options::overwrite_existing);
            syncFile(entry.backup);
            syncDirectory(entry.backup.parent_path());
            entry.size = std::filesystem::file_size(entry.backup);
            entry.checksum = checksum(entry.backup);
        }

        {
            std::ofstream links(linksFile, std::ios::trunc);
            if (!links) throw std::runtime_error("Cannot create coordinated journal link list");
            for (const auto& sidecar : sidecars) links << std::quoted(sidecar.string()) << '\n';
            links.flush();
            if (!links) throw std::runtime_error("Failed writing coordinated journal link list");
        }
        syncFile(linksFile);
        syncDirectory(linksFile.parent_path());
        writeJournal(coordinatorPath, JournalPhase::Prepared, entries);
        for (const auto& sidecar : sidecars) writeJournalLink(sidecar, coordinatorPath);
    } catch (...) {
        // Before the coordinator is durable, no recovery record exists. Remove
        // only this transaction's staging files; after publication, retain all
        // rollback material for the next process to recover.
        if (!std::filesystem::exists(coordinatorPath)) {
            for (const auto& entry : entries) {
                std::error_code ignored;
                std::filesystem::remove(entry.backup, ignored);
            }
            std::error_code ignored;
            std::filesystem::remove(linksFile, ignored);
            std::filesystem::remove(std::filesystem::path(linksFile.string() + ".tmp"), ignored);
            for (const auto& sidecar : sidecars)
                std::filesystem::remove(std::filesystem::path(sidecar.string() + ".tmp"), ignored);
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
    // Keep the durable COMMITTED coordinator until the caller has also
    // published its VM commit marker and removed the rollback directory.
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
    validateJournalControlPaths(journal, entries);
    if (std::filesystem::exists(normalizeJournalPath(journal)))
        throw std::runtime_error("An earlier snapshot transaction still requires recovery");
    for (auto& entry : entries) {
        if (!std::filesystem::exists(entry.target))
            throw std::runtime_error("Snapshot transaction target is missing: " + entry.target.string());
        if (std::filesystem::exists(entry.backup))
            throw std::runtime_error("Snapshot rollback backup already exists: " + entry.backup.string());
        std::filesystem::copy_file(entry.target, entry.backup,
            std::filesystem::copy_options::overwrite_existing);
        syncFile(entry.backup);
        syncDirectory(entry.backup.parent_path());
        entry.size = std::filesystem::file_size(entry.backup);
        entry.checksum = checksum(entry.backup);
    }
    writeJournal(journal, JournalPhase::Prepared, entries);
    return entries;
}
inline void commit(const std::filesystem::path& journal,
                   const std::vector<JournalEntry>& entries) {
    auto normalizedEntries = entries;
    validateJournalEntries(normalizedEntries);
    writeJournal(journal, JournalPhase::Committed, normalizedEntries);
    for (const auto& e : normalizedEntries) {
        std::filesystem::remove(e.backup);
        syncDirectory(e.backup.parent_path());
    }
    const auto journalPath = normalizeJournalPath(journal);
    std::filesystem::remove(journalPath);
    syncDirectory(journalPath.parent_path());
}
} // namespace nexa::snapshot
