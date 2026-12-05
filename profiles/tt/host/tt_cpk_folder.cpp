#include "tt_cpk_folder.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tt {
namespace {

constexpr std::uint64_t kAlign = 2048u;
constexpr std::size_t kNoFile = static_cast<std::size_t>(-1);
constexpr std::size_t kMaxOpenStreams = 16u;

// Loose files kept open between reads, for all folders together (the C runtime limits open files: 512 FILE streams on
// Windows, and the install archive alone has 37 folders). Most recently used first.
struct OpenStream {
    const void *owner{};
    std::size_t file{};
    std::ifstream stream;
    std::uint64_t position{};
};
std::mutex open_streams_mutex;
std::list<OpenStream> open_streams;

std::uint64_t align_up(std::uint64_t value) { return (value + kAlign - 1u) / kAlign * kAlign; }

std::string upper(std::string text) {
    for (char &ch : text)
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    return text;
}

bool ends_with_icase(const std::string &text, const char *suffix) {
    const std::size_t length = std::strlen(suffix);
    return text.size() >= length && upper(text.substr(text.size() - length)) == upper(suffix);
}

std::string utf8(const std::filesystem::path &path) {
    const auto text = path.generic_u8string();
    return std::string(reinterpret_cast<const char *>(text.data()), text.size());
}


// ---- @UTF tables (big-endian; vault entities/formats/cri-cpk) ------------------------------------------------------

struct UtfValue {
    std::uint8_t type{};   // 2 u16, 4 u32, 6 u64, 10 string
    std::uint64_t number{};
    std::string text;
};

UtfValue u16(std::uint64_t value) { return {2u, value, {}}; }
UtfValue u32(std::uint64_t value) { return {4u, value, {}}; }
UtfValue u64(std::uint64_t value) { return {6u, value, {}}; }
UtfValue str(std::string value) { return {10u, 0u, std::move(value)}; }

struct UtfColumn {
    std::uint8_t flags{};               // storage (0x10 none, 0x30 constant, 0x50 per row) | type
    std::string name;
    std::optional<UtfValue> constant;
};

std::size_t type_size(std::uint8_t type) {
    switch (type) {
    case 2: return 2u;
    case 4: case 10: return 4u;
    case 6: return 8u;
    default: throw std::runtime_error("unsupported @UTF column type");
    }
}

void put_be(std::vector<std::uint8_t> &out, std::uint64_t value, std::size_t bytes) {
    for (std::size_t i = bytes; i-- > 0u;) out.push_back(static_cast<std::uint8_t>(value >> (i * 8u)));
}

void set_be32(std::vector<std::uint8_t> &out, std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < 4u; ++i) out[at + i] = static_cast<std::uint8_t>(value >> ((3u - i) * 8u));
}

// Writes an @UTF table the way CRI's packers lay it out: header, schema, rows, then the string pool ("<NULL>", the table
// name, the column names, the string values in row order, each once), zero-padded so the table is a multiple of 8.
std::vector<std::uint8_t> write_utf(const std::string &table, const std::vector<UtfColumn> &columns,
                                    const std::vector<std::vector<UtfValue>> &rows) {
    std::vector<std::uint8_t> pool;
    std::unordered_map<std::string, std::uint32_t> pooled;
    const auto intern = [&](const std::string &text) {
        if (const auto found = pooled.find(text); found != pooled.end()) return found->second;
        const auto offset = static_cast<std::uint32_t>(pool.size());
        pool.insert(pool.end(), text.begin(), text.end());
        pool.push_back(0u);
        pooled.emplace(text, offset);
        return offset;
    };
    intern("<NULL>");
    const std::uint32_t name = intern(table);
    for (const auto &column : columns) intern(column.name);

    std::vector<std::uint8_t> schema;
    std::size_t row_width = 0u;
    for (const auto &column : columns) {
        schema.push_back(column.flags);
        put_be(schema, pooled.at(column.name), 4u);
        const std::uint8_t storage = column.flags & 0xF0u;
        if (storage == 0x30u) {
            const UtfValue &value = *column.constant;
            if (value.type == 10u) put_be(schema, intern(value.text), 4u);
            else put_be(schema, value.number, type_size(value.type));
        } else if (storage == 0x50u) {
            row_width += type_size(column.flags & 0x0Fu);
        }
    }
    std::vector<std::uint8_t> row_bytes;
    for (const auto &row : rows) {
        std::size_t index = 0u;
        for (const auto &column : columns) {
            if ((column.flags & 0xF0u) != 0x50u) continue;
            const UtfValue &value = row.at(index++);
            if (value.type == 10u) put_be(row_bytes, intern(value.text), 4u);
            else put_be(row_bytes, value.number, type_size(value.type));
        }
    }
    const std::size_t rows_offset = 0x18u + schema.size();
    const std::size_t strings_offset = rows_offset + row_bytes.size();
    while ((strings_offset + pool.size()) % 8u != 0u) pool.push_back(0u);
    const std::size_t table_size = strings_offset + pool.size();
    if (rows_offset > 0xFFFFu || row_width > 0xFFFFu || columns.size() > 0xFFFFu || table_size > 0xFFFFFFFFu)
        throw std::runtime_error("@UTF table too large");

    std::vector<std::uint8_t> out{'@', 'U', 'T', 'F'};
    put_be(out, table_size, 4u);
    put_be(out, 0u, 2u);                       // version
    put_be(out, rows_offset, 2u);
    put_be(out, strings_offset, 4u);
    put_be(out, table_size, 4u);               // data pool: empty, at the end
    put_be(out, name, 4u);
    put_be(out, columns.size(), 2u);
    put_be(out, row_width, 2u);
    put_be(out, rows.size(), 4u);
    out.insert(out.end(), schema.begin(), schema.end());
    out.insert(out.end(), row_bytes.begin(), row_bytes.end());
    out.insert(out.end(), pool.begin(), pool.end());
    return out;
}

// A chunk: magic, u32 0xFF, u64 little-endian packet size, the packet.
void append_chunk(std::vector<std::uint8_t> &out, const char magic[4], const std::vector<std::uint8_t> &packet) {
    out.insert(out.end(), magic, magic + 4);
    const std::uint64_t words[2]{0xFFu, packet.size()};
    for (std::size_t i = 0; i < 4u; ++i) out.push_back(static_cast<std::uint8_t>(words[0] >> (i * 8u)));
    for (std::size_t i = 0; i < 8u; ++i) out.push_back(static_cast<std::uint8_t>(words[1] >> (i * 8u)));
    out.insert(out.end(), packet.begin(), packet.end());
}

// ---- the folder --------------------------------------------------------------------------------------------------

struct Manifest {
    std::string tvers{"CPKFBSTD1.30.07, DLL3.00.07"};
    std::uint64_t update_date_time{1u};
    bool etoc{};
    struct Row {
        std::uint32_t id{};
        std::string path;
    };
    std::vector<Row> rows;
};

Manifest read_manifest(const std::filesystem::path &folder) {
    Manifest manifest;
    std::ifstream input(folder / kCpkFolderManifest, std::ios::binary);
    if (!input) return manifest;
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.front() == '#') continue;
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::string key = line.substr(0u, tab);
        const std::string value = line.substr(tab + 1u);
        if (key == "tvers") manifest.tvers = value;
        else if (key == "update-date-time") manifest.update_date_time = std::stoull(value);
        else if (key == "etoc") manifest.etoc = value == "1";
        else if (!key.empty() && std::all_of(key.begin(), key.end(), [](char c) { return c >= '0' && c <= '9'; }))
            manifest.rows.push_back({static_cast<std::uint32_t>(std::stoul(key)), value});
    }
    return manifest;
}

struct DiskEntry {
    std::filesystem::path native;
    std::uint64_t size{};
    bool nested{};
};

std::map<std::string, DiskEntry> scan(const std::filesystem::path &folder) {
    std::map<std::string, DiskEntry> found;
    std::error_code error;
    std::filesystem::recursive_directory_iterator it(folder, error), end;
    if (error) throw std::runtime_error("cannot list " + utf8(folder) + ": " + error.message());
    for (; it != end; it.increment(error)) {
        if (error) throw std::runtime_error("cannot list " + utf8(folder) + ": " + error.message());
        const auto &entry = *it;
        const std::string relative = utf8(std::filesystem::relative(entry.path(), folder));
        if (entry.is_directory()) {
            if (ends_with_icase(relative, ".cpk")) {
                it.disable_recursion_pending();
                found[relative] = {entry.path(), 0u, true};
            }
            continue;
        }
        if (!entry.is_regular_file() || relative == kCpkFolderManifest) continue;
        found[relative] = {entry.path(), entry.file_size(), false};
    }
    return found;
}

} // namespace

bool is_cpk_folder(const std::filesystem::path &path) {
    std::error_code error;
    if (!std::filesystem::is_directory(path, error)) return false;
    if (std::filesystem::is_regular_file(path / kCpkFolderManifest, error)) return true;
    const std::string name = utf8(path.filename());
    return ends_with_icase(name, ".cpk") || ends_with_icase(name, ".dns");
}

std::shared_ptr<CpkFolder> CpkFolder::build(const std::filesystem::path &folder) {
    auto image = std::shared_ptr<CpkFolder>(new CpkFolder());
    image->folder_ = folder;
    const Manifest manifest = read_manifest(folder);
    std::map<std::string, DiskEntry> disk = scan(folder);

    // TOC rows in content order: the manifest's rows whose file is still there, then new files (path order).
    struct Row {
        std::uint32_t id{};
        std::string path;
    };
    std::vector<Row> rows;
    std::unordered_set<std::string> listed;
    std::uint32_t next_id = 0u;
    for (const auto &row : manifest.rows) {
        next_id = std::max(next_id, row.id + 1u);
        if (!disk.contains(row.path)) continue;
        rows.push_back({row.id, row.path});
        listed.insert(row.path);
    }
    for (const auto &[path, entry] : disk)
        if (!listed.contains(path)) rows.push_back({next_id++, path});

    // One region per path, in the order of its first row.
    std::unordered_map<std::string, std::size_t> region_of_path;
    for (const auto &row : rows) {
        if (region_of_path.contains(row.path)) continue;
        const DiskEntry &entry = disk.at(row.path);
        Region region;
        if (entry.nested) {
            region.file = kNoFile;
            region.nested = build(entry.native);
            region.size = region.nested->size();
        } else {
            region.file = image->files_.size();
            image->files_.push_back({row.path, entry.native, entry.size});
            region.size = entry.size;
        }
        region_of_path.emplace(row.path, image->regions_.size());
        image->regions_.push_back(std::move(region));
    }

    // TOC order: upper-cased path, byte order (the packer's Sorted = 1); repeated rows keep their order.
    std::vector<std::size_t> toc(rows.size());
    for (std::size_t i = 0; i < toc.size(); ++i) toc[i] = i;
    std::vector<std::string> keys(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) keys[i] = upper(rows[i].path);
    std::stable_sort(toc.begin(), toc.end(), [&](std::size_t a, std::size_t b) { return keys[a] < keys[b]; });

    std::uint64_t total_size = 0u;
    for (const auto &row : rows) total_size += image->regions_[region_of_path.at(row.path)].size;

    const auto make_toc = [&](std::uint64_t toc_offset) {
        std::vector<std::vector<UtfValue>> table;
        table.reserve(rows.size());
        for (const std::size_t index : toc) {
            const Row &row = rows[index];
            const Region &region = image->regions_[region_of_path.at(row.path)];
            const auto slash = row.path.rfind('/');
            const std::string directory = slash == std::string::npos ? std::string() : row.path.substr(0u, slash);
            const std::string name = slash == std::string::npos ? row.path : row.path.substr(slash + 1u);
            if (region.size > 0xFFFFFFFFu) throw std::runtime_error(row.path + " is larger than 4 GiB");
            table.push_back({str(directory), str(name), u32(region.size), u32(region.size),
                             u64(region.offset - toc_offset), u32(row.id)});
        }
        return write_utf("CpkTocInfo",
                         {{0x5Au, "DirName", {}}, {0x5Au, "FileName", {}}, {0x54u, "FileSize", {}},
                          {0x54u, "ExtractSize", {}}, {0x56u, "FileOffset", {}}, {0x54u, "ID", {}},
                          {0x3Au, "UserString", str("<NULL>")}},
                         table);
    };

    const auto make_header = [&](std::uint64_t content_offset, std::uint64_t content_size, std::uint64_t toc_offset,
                                 std::uint64_t toc_size, std::uint64_t etoc_offset, std::uint64_t etoc_size) {
        const std::uint8_t etoc_flags = manifest.etoc ? 0x56u : 0x16u;
        std::vector<UtfColumn> columns{
            {0x56u, "UpdateDateTime", {}}, {0x16u, "FileSize", {}}, {0x56u, "ContentOffset", {}},
            {0x56u, "ContentSize", {}}, {0x56u, "TocOffset", {}}, {0x56u, "TocSize", {}}, {0x14u, "TocCrc", {}},
            {etoc_flags, "EtocOffset", {}}, {etoc_flags, "EtocSize", {}}, {0x16u, "ItocOffset", {}},
            {0x16u, "ItocSize", {}}, {0x14u, "ItocCrc", {}}, {0x16u, "GtocOffset", {}}, {0x16u, "GtocSize", {}},
            {0x14u, "GtocCrc", {}}, {0x56u, "EnabledPackedSize", {}}, {0x56u, "EnabledDataSize", {}},
            {0x16u, "TotalDataSize", {}}, {0x14u, "Tocs", {}}, {0x54u, "Files", {}}, {0x54u, "Groups", {}},
            {0x54u, "Attrs", {}}, {0x14u, "TotalFiles", {}}, {0x14u, "Directories", {}}, {0x14u, "Updates", {}},
            {0x52u, "Version", {}}, {0x52u, "Revision", {}}, {0x52u, "Align", {}}, {0x52u, "Sorted", {}},
            {0x12u, "EID", {}}, {0x54u, "CpkMode", {}}, {0x5Au, "Tvers", {}}, {0x1Au, "Comment", {}},
            {0x54u, "Codec", {}}, {0x54u, "DpkItoc", {}}};
        std::vector<UtfValue> row{u64(manifest.update_date_time), u64(content_offset), u64(content_size),
                                  u64(toc_offset), u64(toc_size)};
        if (manifest.etoc) {
            row.push_back(u64(etoc_offset));
            row.push_back(u64(etoc_size));
        }
        // Stored and extracted sizes are equal for every loose file: both sums are twice the data (cri-cpk).
        row.insert(row.end(), {u64(2u * total_size), u64(2u * total_size), u32(rows.size()), u32(0u), u32(0u),
                               u16(7u), u16(1u), u16(kAlign), u16(1u), u32(1u), str(manifest.tvers), u32(0u),
                               u32(0u)});
        return write_utf("CpkHeader", columns, {row});
    };

    // Sizes first (no table's size depends on the offsets it holds), then the real tables.
    const std::size_t header_packet = make_header(0u, 0u, 0u, 0u, 0u, 0u).size();
    const std::uint64_t toc_offset = align_up(0x10u + header_packet + 4u + 6u);
    const std::size_t toc_packet = make_toc(toc_offset).size();
    const std::uint64_t toc_size = 0x10u + toc_packet;
    const std::uint64_t content_offset = align_up(toc_offset + toc_size);

    std::uint64_t cursor = content_offset;
    for (auto &region : image->regions_) {
        cursor = align_up(cursor);
        region.offset = cursor;
        cursor += region.size;
    }
    const std::uint64_t end = cursor;

    std::uint64_t etoc_offset = 0u, etoc_size = 0u;
    if (manifest.etoc) {
        std::vector<std::vector<UtfValue>> table;
        for (const std::size_t index : toc) {
            const auto slash = rows[index].path.rfind('/');
            table.push_back({str(slash == std::string::npos ? std::string() : rows[index].path.substr(0u, slash))});
        }
        table.push_back({str(std::string())});
        std::vector<std::uint8_t> packet =
            write_utf("CpkEtocInfo", {{0x36u, "UpdateDateTime", u64(0u)}, {0x5Au, "LocalDir", {}}}, table);
        etoc_offset = align_up(end);
        append_chunk(image->tail_, "ETOC", packet);
        etoc_size = image->tail_.size();
        image->etoc_offset_ = etoc_offset;
        image->size_ = etoc_offset + etoc_size;
    } else {
        image->size_ = end;
    }
    const std::uint64_t content_size = (manifest.etoc ? etoc_offset : align_up(end)) - content_offset;

    image->head_.reserve(static_cast<std::size_t>(content_offset));
    append_chunk(image->head_, "CPK ",
                 make_header(content_offset, content_size, toc_offset, toc_size, etoc_offset, etoc_size));
    image->head_.resize(static_cast<std::size_t>(toc_offset), 0u);
    std::memcpy(image->head_.data() + toc_offset - 6u, "(c)CRI", 6u);
    append_chunk(image->head_, "TOC ", make_toc(toc_offset));
    image->head_.resize(static_cast<std::size_t>(content_offset), 0u);
    image->toc_rows_ = rows.size();
    return image;
}

std::size_t CpkFolder::read(std::uint64_t offset, std::span<std::uint8_t> output) {
    if (offset >= size_ || output.empty()) return 0u;
    const std::size_t total = static_cast<std::size_t>(std::min<std::uint64_t>(output.size(), size_ - offset));
    std::size_t done = 0u;
    while (done < total) {
        const std::uint64_t at = offset + done;
        std::span<std::uint8_t> rest = output.subspan(done, total - done);
        if (at < head_.size()) {
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), head_.size() - at));
            std::memcpy(rest.data(), head_.data() + at, n);
            done += n;
            continue;
        }
        if (!tail_.empty() && at >= etoc_offset_) {
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), size_ - at));
            std::memcpy(rest.data(), tail_.data() + (at - etoc_offset_), n);
            done += n;
            continue;
        }
        // The region holding `at`, or the gap before the next one (zero-filled, as in the archives).
        auto next = std::upper_bound(regions_.begin(), regions_.end(), at,
                                     [](std::uint64_t value, const Region &region) { return value < region.offset; });
        if (next != regions_.begin()) {
            const Region &region = *std::prev(next);
            if (at < region.offset + region.size) {
                const std::uint64_t inside = at - region.offset;
                auto part = rest.first(static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), region.size - inside)));
                const std::size_t got = region.nested ? region.nested->read(inside, part)
                                                      : read_file(region.file, inside, part);
                // A file that shrank since the image was built reads as zeros past its end.
                if (got < part.size()) std::fill(part.begin() + static_cast<std::ptrdiff_t>(got), part.end(), 0u);
                done += part.size();
                continue;
            }
        }
        std::uint64_t gap_end = tail_.empty() ? size_ : etoc_offset_;
        if (next != regions_.end()) gap_end = std::min(gap_end, next->offset);
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(rest.size(), gap_end - at));
        std::fill(rest.begin(), rest.begin() + static_cast<std::ptrdiff_t>(std::max<std::size_t>(n, 1u)), 0u);
        done += std::max<std::size_t>(n, 1u);
    }
    return total;
}

CpkFolder::~CpkFolder() {
    std::lock_guard lock(open_streams_mutex);
    open_streams.remove_if([this](const OpenStream &open) { return open.owner == this; });
}

std::size_t CpkFolder::read_file(std::size_t index, std::uint64_t offset, std::span<std::uint8_t> output) {
    std::lock_guard lock(open_streams_mutex);
    auto it = std::find_if(open_streams.begin(), open_streams.end(),
                           [&](const OpenStream &open) { return open.owner == this && open.file == index; });
    if (it == open_streams.end()) {
        if (open_streams.size() >= kMaxOpenStreams) open_streams.pop_back();
        OpenStream opened;
        opened.owner = this;
        opened.file = index;
        opened.stream.open(files_[index].native, std::ios::binary);
        if (!opened.stream) return 0u;
        open_streams.push_front(std::move(opened));
        it = open_streams.begin();
    } else if (it != open_streams.begin()) {
        open_streams.splice(open_streams.begin(), open_streams, it);
        it = open_streams.begin();
    }
    std::ifstream &stream = it->stream;
    if (it->position != offset || !stream) {
        stream.clear();
        stream.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!stream) return 0u;
    }
    stream.read(reinterpret_cast<char *>(output.data()), static_cast<std::streamsize>(output.size()));
    const auto got = static_cast<std::size_t>(stream.gcount());
    if (got < output.size()) stream.clear();
    it->position = offset + got;
    return got;
}

void CpkFolder::for_each_file(const std::function<void(const LooseFile &)> &visit) const {
    for (const auto &file : files_) visit(file);
    for (const auto &region : regions_)
        if (region.nested) region.nested->for_each_file(visit);
}

} // namespace tt
