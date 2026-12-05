#pragma once

// A CRI CPK archive served from a folder of loose files.
//
// The setup unpacks TT1_PSP.CPK and the decrypted TT1MEM.DNS (with the chapter CPKs inside it) into folders of the same
// name, so the game's files can be replaced, resized, added or removed. The game still reads its archives through CRI
// File System: it opens the archive, reads the CPK header and TOC and then reads each file at its offset. When the game
// opens such a folder, the host builds a CPK image of it here: the header, TOC and ETOC tables are generated from the
// files present, every file gets a 2048-aligned region, and a read of a region is a plain read of the loose file. A
// folder named *.cpk inside the folder (a chapter CPK) is served as a nested image the same way.
//
// The folder's _cpk.tsv (written by the setup, launcher/TtRecomp.Setup/CpkFolder.cs) keeps what the files cannot
// tell: the packer's version string, the header's UpdateDateTime, whether the archive has an ETOC, and one row per TOC
// row (file ID, path) in the archive's content order. Rows of one path share one region, as in the original archives.
// Files on disk that the manifest does not list get new IDs and go after the listed ones. Without a manifest the
// folder is served with the values of TT1_PSP.CPK. Layout facts: vault entities/formats/cri-cpk.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace tt {

inline constexpr const char *kCpkFolderManifest = "_cpk.tsv";

// A folder served as a CPK: it holds a _cpk.tsv, or its name ends in .cpk or .dns (case-insensitive).
bool is_cpk_folder(const std::filesystem::path &path);

class CpkFolder {
public:
    struct LooseFile {
        std::string path;                  // archive path, e.g. psp/mov/avant_title.pmf
        std::filesystem::path native;      // the file on disk
        std::uint64_t size{};
    };

    // Scans the folder and lays out the image. Throws std::runtime_error when the folder cannot be read.
    static std::shared_ptr<CpkFolder> build(const std::filesystem::path &folder);
    ~CpkFolder();
    CpkFolder(const CpkFolder &) = delete;
    CpkFolder &operator=(const CpkFolder &) = delete;

    const std::filesystem::path &folder() const noexcept { return folder_; }
    std::uint64_t size() const noexcept { return size_; }
    std::size_t toc_rows() const noexcept { return toc_rows_; }

    // Copies image bytes [offset, offset + output.size()) and returns how many there were (less at the end).
    std::size_t read(std::uint64_t offset, std::span<std::uint8_t> output);

    // Every loose file, those of nested CPK folders included.
    void for_each_file(const std::function<void(const LooseFile &)> &visit) const;

private:
    CpkFolder() = default;

    struct Region {
        std::uint64_t offset{};
        std::uint64_t size{};
        std::size_t file{};                 // index into files_ (unused for a nested folder)
        std::shared_ptr<CpkFolder> nested;  // a chapter CPK folder
    };

    std::size_t read_file(std::size_t index, std::uint64_t offset, std::span<std::uint8_t> output);

    std::filesystem::path folder_;
    std::vector<std::uint8_t> head_;   // [0, ContentOffset): header chunk, "(c)CRI", TOC chunk
    std::vector<std::uint8_t> tail_;   // the ETOC chunk at etoc_offset_, if any
    std::uint64_t etoc_offset_{};
    std::uint64_t size_{};
    std::size_t toc_rows_{};
    std::vector<LooseFile> files_;
    std::vector<Region> regions_;      // ascending offset, not overlapping
};

} // namespace tt
