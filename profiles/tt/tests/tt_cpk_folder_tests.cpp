// Tests for host/tt_cpk_folder.cpp: a folder served as a CRI CPK image.
//
//   tt_cpk_folder_tests                       synthetic folders: layout, TOC order, repeated rows, nested CPK, reads
//   tt_cpk_folder_tests --dump <folder> <out> writes the image built for <folder> to <out> (to compare it with the
//                                             archive the folder was unpacked from)

#include "tt_cpk_folder.hpp"

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string &message) {
    if (!condition) throw std::runtime_error(message);
}

std::uint64_t be(const std::vector<std::uint8_t> &bytes, std::size_t at, std::size_t size) {
    std::uint64_t value = 0u;
    for (std::size_t i = 0; i < size; ++i) value = (value << 8u) | bytes.at(at + i);
    return value;
}

std::uint64_t le64(const std::vector<std::uint8_t> &bytes, std::size_t at) {
    std::uint64_t value = 0u;
    for (std::size_t i = 8; i-- > 0u;) value = (value << 8u) | bytes.at(at + i);
    return value;
}

// A minimal @UTF reader for the checks (the table's own fields, not the writer's).
struct Table {
    std::string name;
    std::vector<std::map<std::string, std::string>> rows;   // numbers as decimal text
};

Table parse_utf(const std::vector<std::uint8_t> &bytes, std::size_t base) {
    require(std::memcmp(bytes.data() + base, "@UTF", 4u) == 0, "no @UTF table");
    const std::size_t b = base + 8u;
    const auto rows_offset = be(bytes, base + 0x0Au, 2u);
    const auto strings_offset = be(bytes, base + 0x0Cu, 4u);
    const auto name_offset = be(bytes, base + 0x14u, 4u);
    const auto columns = be(bytes, base + 0x18u, 2u);
    const auto row_width = be(bytes, base + 0x1Au, 2u);
    const auto row_count = be(bytes, base + 0x1Cu, 4u);
    const auto text = [&](std::uint64_t offset) {
        return std::string(reinterpret_cast<const char *>(bytes.data() + b + strings_offset + offset));
    };
    struct Column {
        std::string name;
        unsigned flags;
        std::string constant;
    };
    std::vector<Column> schema;
    std::size_t p = base + 0x20u;
    const auto size_of = [](unsigned type) { return type == 2u ? 2u : (type == 6u ? 8u : 4u); };
    for (std::uint64_t i = 0; i < columns; ++i) {
        Column column{text(be(bytes, p + 1u, 4u)), bytes.at(p), {}};
        p += 5u;
        if ((column.flags & 0xF0u) == 0x30u) {
            const unsigned type = column.flags & 0x0Fu;
            const auto value = be(bytes, p, size_of(type));
            column.constant = type == 10u ? text(value) : std::to_string(value);
            p += size_of(type);
        }
        schema.push_back(column);
    }
    Table table{text(name_offset), {}};
    for (std::uint64_t r = 0; r < row_count; ++r) {
        std::size_t q = b + rows_offset + r * row_width;
        std::map<std::string, std::string> row;
        for (const auto &column : schema) {
            const unsigned type = column.flags & 0x0Fu;
            if ((column.flags & 0xF0u) == 0x50u) {
                const auto value = be(bytes, q, size_of(type));
                row[column.name] = type == 10u ? text(value) : std::to_string(value);
                q += size_of(type);
            } else if ((column.flags & 0xF0u) == 0x30u) {
                row[column.name] = column.constant;
            }
        }
        table.rows.push_back(row);
    }
    return table;
}

std::vector<std::uint8_t> read_all(tt::CpkFolder &image) {
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(image.size()));
    require(image.read(0u, bytes) == bytes.size(), "short image read");
    return bytes;
}

void write_file(const std::filesystem::path &path, const std::string &content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::uint64_t number(const std::map<std::string, std::string> &row, const char *name) {
    return std::stoull(row.at(name));
}

void synthetic(const std::filesystem::path &temp) {
    const std::filesystem::path root = temp / "TEST.DNS";
    const std::string big(5000u, 'B');
    write_file(root / "psp/b/big.bin", big);
    write_file(root / "psp/a_x.txt", "underscore");
    write_file(root / "psp/aZ.txt", "upper-z");
    write_file(root / "psp/new.txt", "added by a mod");   // not in the manifest
    // The manifest lists big.bin twice (repeated rows share one region) and a file that is gone.
    write_file(root / tt::kCpkFolderManifest,
               "# test\nformat\t1\ntvers\tCPKFBSTD1.30.07, DLL3.00.07\nupdate-date-time\t1\netoc\t0\n"
               "7\tpsp/b/big.bin\n3\tpsp/aZ.txt\n9\tpsp/b/big.bin\n4\tpsp/gone.txt\n5\tpsp/a_x.txt\n"
               "20\tpsp/cpk/n.cpk\n");
    const std::filesystem::path nested = root / "psp/cpk/n.cpk";
    write_file(nested / "psp/x.bin", "nested file");
    write_file(nested / tt::kCpkFolderManifest,
               "tvers\tCPKMC2.30.07, DLL3.00.07\nupdate-date-time\t0\netoc\t1\n0\tpsp/x.bin\n1\tpsp/x.bin\n");

    require(tt::is_cpk_folder(root) && tt::is_cpk_folder(nested), "folders not recognised");
    require(!tt::is_cpk_folder(root / "psp"), "plain folder taken for a CPK");

    auto image = tt::CpkFolder::build(root);
    const std::vector<std::uint8_t> bytes = read_all(*image);
    require(std::memcmp(bytes.data(), "CPK ", 4u) == 0, "no CPK chunk");
    const Table header = parse_utf(bytes, 0x10u);
    require(header.name == "CpkHeader" && header.rows.size() == 1u, "bad header table");
    const auto &h = header.rows[0];
    const std::uint64_t toc_offset = number(h, "TocOffset");
    require(toc_offset == 2048u, "TocOffset");
    require(number(h, "Files") == 6u, "Files counts TOC rows");
    require(number(h, "Align") == 2048u && number(h, "Sorted") == 1u, "Align / Sorted");
    require(h.at("Tvers") == "CPKFBSTD1.30.07, DLL3.00.07", "Tvers");
    require(!h.contains("EtocOffset"), "no ETOC expected");
    require(std::memcmp(bytes.data() + toc_offset - 6u, "(c)CRI", 6u) == 0, "(c)CRI marker");
    require(std::memcmp(bytes.data() + toc_offset, "TOC ", 4u) == 0, "no TOC chunk");
    require(number(h, "TocSize") == 0x10u + le64(bytes, toc_offset + 8u), "TocSize");
    require(number(h, "ContentOffset") == (toc_offset + number(h, "TocSize") + 2047u) / 2048u * 2048u, "ContentOffset");

    const Table toc = parse_utf(bytes, static_cast<std::size_t>(toc_offset) + 0x10u);
    std::vector<std::string> order;
    std::map<std::string, std::uint64_t> offset_of;
    for (const auto &row : toc.rows) {
        const std::string path = row.at("DirName") + "/" + row.at("FileName");
        order.push_back(path + "#" + row.at("ID"));
        const std::uint64_t at = toc_offset + number(row, "FileOffset");
        require(at % 2048u == 0u, "file not aligned: " + path);
        require(row.at("FileSize") == row.at("ExtractSize"), "sizes differ: " + path);
        if (offset_of.contains(path)) require(offset_of[path] == at, "repeated rows do not share data: " + path);
        offset_of[path] = at;
    }
    // Upper-cased byte order: "_" (0x5F) sorts after "Z"; repeated rows keep the manifest's order; the new file gets
    // the next ID after the manifest's largest.
    const std::vector<std::string> expected{"psp/aZ.txt#3", "psp/a_x.txt#5", "psp/b/big.bin#7", "psp/b/big.bin#9",
                                            "psp/cpk/n.cpk#20", "psp/new.txt#21"};
    require(order == expected, "TOC order");
    // Content order: the manifest's (big.bin first), new files last.
    require(offset_of["psp/b/big.bin"] == number(h, "ContentOffset"), "content order");
    require(offset_of["psp/new.txt"] > offset_of["psp/cpk/n.cpk"], "new file placed last");
    require(std::string(bytes.begin() + static_cast<std::ptrdiff_t>(offset_of["psp/b/big.bin"]),
                        bytes.begin() + static_cast<std::ptrdiff_t>(offset_of["psp/b/big.bin"] + big.size())) == big,
            "big.bin bytes");
    require(std::string(bytes.begin() + static_cast<std::ptrdiff_t>(offset_of["psp/new.txt"]), bytes.end()) ==
                "added by a mod",
            "the image ends with the last file");

    // The nested CPK is a full image inside its region, with its ETOC.
    const std::size_t n = static_cast<std::size_t>(offset_of["psp/cpk/n.cpk"]);
    require(std::memcmp(bytes.data() + n, "CPK ", 4u) == 0, "nested CPK chunk");
    const auto nh = parse_utf(bytes, n + 0x10u).rows.at(0);
    require(nh.at("Tvers") == "CPKMC2.30.07, DLL3.00.07" && number(nh, "UpdateDateTime") == 0u, "nested header");
    const std::uint64_t etoc = number(nh, "EtocOffset");
    require(etoc % 2048u == 0u && std::memcmp(bytes.data() + n + etoc, "ETOC", 4u) == 0, "nested ETOC");
    const Table etoc_table = parse_utf(bytes, n + static_cast<std::size_t>(etoc) + 0x10u);
    require(etoc_table.name == "CpkEtocInfo" && etoc_table.rows.size() == 3u, "ETOC rows = files + 1");
    require(etoc_table.rows[0].at("LocalDir") == "psp" && etoc_table.rows[2].at("LocalDir").empty(), "ETOC LocalDir");
    require(number(nh, "ContentSize") == etoc - number(nh, "ContentOffset"), "nested ContentSize");
    const Table nested_toc = parse_utf(bytes, n + static_cast<std::size_t>(number(nh, "TocOffset")) + 0x10u);
    require(nested_toc.rows.size() == 2u && nested_toc.rows[0].at("FileOffset") == nested_toc.rows[1].at("FileOffset"),
            "nested repeated rows");
    const std::size_t x = n + static_cast<std::size_t>(number(nh, "TocOffset") + number(nested_toc.rows[0], "FileOffset"));
    require(std::string(bytes.begin() + static_cast<std::ptrdiff_t>(x), bytes.begin() + static_cast<std::ptrdiff_t>(x + 11u)) ==
                "nested file",
            "nested file bytes");

    // Reads that start inside a file and cross into padding, and a read past the end.
    std::vector<std::uint8_t> window(4000u, 0xEEu);
    const std::uint64_t start = offset_of["psp/b/big.bin"] + 4000u;
    require(image->read(start, window) == window.size(), "window read");
    require(window[0] == 'B' && window[999] == 'B' && window[1000] == 0u, "file then padding");
    std::vector<std::uint8_t> past(16u);
    require(image->read(image->size(), past) == 0u, "read past the end");

    // A modded file with a new size moves the files after it.
    write_file(root / "psp/b/big.bin", std::string(9000u, 'C'));
    auto modded = tt::CpkFolder::build(root);
    const std::vector<std::uint8_t> modded_bytes = read_all(*modded);
    const Table modded_toc = parse_utf(modded_bytes, 2048u + 0x10u);
    for (const auto &row : modded_toc.rows) {
        if (row.at("FileName") != "big.bin") continue;
        require(number(row, "FileSize") == 9000u, "modded size in the TOC");
        require(modded_bytes.at(2048u + number(row, "FileOffset") + 8999u) == 'C', "modded bytes");
    }
    std::size_t files = 0u;
    modded->for_each_file([&](const tt::CpkFolder::LooseFile &) { ++files; });
    require(files == 5u, "for_each_file covers nested files");
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--dump") {
            const auto start = std::chrono::steady_clock::now();
            auto image = tt::CpkFolder::build(argv[2]);
            const auto built = std::chrono::steady_clock::now();
            std::ofstream output(argv[3], std::ios::binary);
            std::vector<std::uint8_t> buffer(8u << 20u);
            for (std::uint64_t at = 0u; at < image->size();) {
                const std::size_t got = image->read(at, buffer);
                output.write(reinterpret_cast<const char *>(buffer.data()), static_cast<std::streamsize>(got));
                at += got;
            }
            std::cout << "rows=" << image->toc_rows() << " size=" << image->size() << " build_ms="
                      << std::chrono::duration_cast<std::chrono::milliseconds>(built - start).count() << "\n";
            return 0;
        }
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path temp = std::filesystem::temp_directory_path() / ("tt_cpk_folder_" + std::to_string(nonce));
        try {
            synthetic(temp);
        } catch (...) {
            std::error_code ignored;
            std::filesystem::remove_all(temp, ignored);
            throw;
        }
        std::filesystem::remove_all(temp);
        std::cout << "tt_cpk_folder_tests passed\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "tt_cpk_folder_tests failed: " << error.what() << "\n";
        return 1;
    }
}
