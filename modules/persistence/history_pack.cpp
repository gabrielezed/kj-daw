#include "history_pack.hpp"
#include "storage_files.hpp"

#include <kj/asset_media.hpp>
#include <kj/project_file.hpp>

#include <zstd.h>

#include <algorithm>
#include <bit>
#include <fstream>
#include <memory>
#include <optional>

namespace kj {
namespace fs = std::filesystem;
namespace {

constexpr std::string_view signature = "KJ-PACK 1\n";
constexpr std::string_view mark = "KJF1";
// mark, kind, method, depth, ID, base ID, content size, stored size, check of the stored bytes, check of the header.
constexpr std::size_t id_bytes = 32, check_bytes = 8;
constexpr std::size_t header_bytes = 4 + 1 + 1 + 2 + 2 * id_bytes + 2 * 8 + 2 * check_bytes;
constexpr unsigned longest_series = 49; // The 50th document in a row is complete again.
constexpr int level = 6;
constexpr std::size_t long_distance = 1u << 20; // Above it, plain matching would miss repeats that lie far apart.

enum class Method : std::uint8_t { compressed = 1, patch = 2 };

struct Header {
    HistoryPack::Entry entry;
    Method method{};
    std::string check;
};

std::string digest(std::string_view bytes) {
    return sha256({reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
}
std::string raw_id(std::string_view hex) {
    const auto digit = [](char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); };
    std::string out;
    for (std::size_t i = 0; i < hex.size(); i += 2) out += static_cast<char>(digit(hex[i]) << 4 | digit(hex[i + 1]));
    return out;
}
std::string hex_id(std::string_view raw) {
    constexpr std::string_view digits = "0123456789abcdef";
    std::string out;
    for (const auto c : raw) {
        const auto byte = static_cast<unsigned char>(c);
        out += digits[byte >> 4];
        out += digits[byte & 15];
    }
    return out;
}
// The first bytes of a SHA-256 notice accidental damage.
std::string short_check(std::string_view bytes) { return raw_id(digest(bytes).substr(0, 2 * check_bytes)); }

void put(std::string& out, std::uint64_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out += static_cast<char>(value >> (8 * i) & 0xff);
}
std::uint64_t number(std::string_view& from, int bytes) {
    std::uint64_t value{};
    for (int i = 0; i < bytes; ++i) value |= std::uint64_t{static_cast<unsigned char>(from[static_cast<std::size_t>(i)])} << (8 * i);
    from.remove_prefix(static_cast<std::size_t>(bytes));
    return value;
}

std::string write_header(const HistoryPack::Entry& entry, Method method, std::string_view stored) {
    std::string out(mark);
    put(out, static_cast<std::uint8_t>(entry.kind), 1);
    put(out, static_cast<std::uint8_t>(method), 1);
    put(out, entry.depth, 2);
    out += raw_id(entry.id);
    out += entry.base.empty() ? std::string(id_bytes, '\0') : raw_id(entry.base);
    put(out, entry.size, 8);
    put(out, entry.stored, 8);
    out += short_check(stored);
    return out + short_check(out);
}

// Nothing when these bytes are not a whole and undamaged header.
std::optional<Header> read_header(std::string_view bytes) {
    if (bytes.size() < header_bytes || !bytes.starts_with(mark)) return {};
    bytes = bytes.substr(0, header_bytes);
    if (short_check(bytes.substr(0, header_bytes - check_bytes)) != bytes.substr(header_bytes - check_bytes)) return {};
    bytes.remove_prefix(mark.size());
    Header result;
    const auto kind = number(bytes, 1), method = number(bytes, 1);
    result.entry.depth = static_cast<unsigned>(number(bytes, 2));
    result.entry.id = hex_id(bytes.substr(0, id_bytes));
    const auto base = bytes.substr(id_bytes, id_bytes);
    if (method == static_cast<std::uint8_t>(Method::patch)) result.entry.base = hex_id(base);
    bytes.remove_prefix(2 * id_bytes);
    result.entry.size = number(bytes, 8);
    result.entry.stored = number(bytes, 8);
    result.check = bytes.substr(0, check_bytes);
    // A later KJ may add kinds and methods under a new signature, never under this one.
    if ((kind != 1 && kind != 2) || (method != 1 && method != 2) || result.entry.depth > longest_series ||
        (method == 1) != (result.entry.depth == 0) || result.entry.size > max_project_bytes ||
        result.entry.stored > ZSTD_compressBound(static_cast<std::size_t>(result.entry.size)))
        return {};
    result.entry.kind = static_cast<HistoryPack::Kind>(kind);
    result.method = static_cast<Method>(method);
    return result;
}

void ready(std::size_t code) {
    if (ZSTD_isError(code)) throw Error(ErrorCode::limit, std::string("Cannot compress the history: ") + ZSTD_getErrorName(code));
}

std::string compress(std::string_view content, std::string_view base) {
    const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), &ZSTD_freeCCtx);
    if (!context) throw Error(ErrorCode::limit, "Not enough memory to compress the history");
    ready(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, level));
    ready(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 0)); // The SHA-256 covers the content.
    if (!base.empty()) {
        // The window has to reach back over the content to the start of the base.
        const auto bounds = ZSTD_cParam_getBounds(ZSTD_c_windowLog);
        const auto window = static_cast<int>(std::bit_width(base.size() + content.size()));
        ready(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_windowLog, std::clamp(window, bounds.lowerBound, bounds.upperBound)));
        if (base.size() + content.size() > long_distance)
            ready(ZSTD_CCtx_setParameter(context.get(), ZSTD_c_enableLongDistanceMatching, 1));
        ready(ZSTD_CCtx_refPrefix(context.get(), base.data(), base.size()));
    }
    std::string out(ZSTD_compressBound(content.size()), '\0');
    const auto size = ZSTD_compress2(context.get(), out.data(), out.size(), content.data(), content.size());
    ready(size);
    out.resize(size);
    return out;
}

// Nothing when the bytes do not give exactly this size.
std::optional<std::string> expand(std::string_view stored, std::string_view base, std::uint64_t size) {
    if (ZSTD_getFrameContentSize(stored.data(), stored.size()) != size) return {};
    const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context(ZSTD_createDCtx(), &ZSTD_freeDCtx);
    if (!context) throw Error(ErrorCode::limit, "Not enough memory to read the history");
    if (!base.empty() && ZSTD_isError(ZSTD_DCtx_refPrefix(context.get(), base.data(), base.size()))) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    if (ZSTD_decompressDCtx(context.get(), out.data(), out.size(), stored.data(), stored.size()) != size) return {};
    return out;
}

[[noreturn]] void cannot_open(std::string_view id) {
    throw Error(ErrorCode::format, "A part of the version history is damaged and cannot be opened: " + std::string(id.substr(0, 8)));
}

std::string read_range(std::ifstream& input, std::uint64_t offset, std::uint64_t size) {
    std::string bytes(static_cast<std::size_t>(size), '\0');
    input.clear();
    input.seekg(static_cast<std::streamoff>(offset));
    input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (input.bad()) throw Error(ErrorCode::io, "Cannot read the version history");
    bytes.resize(static_cast<std::size_t>(input.gcount()));
    return bytes;
}

} // namespace

HistoryPack::HistoryPack(fs::path file) : file_(std::move(file)) {
    if (!regular_file_exists(file_)) return;
    std::ifstream input(file_, std::ios::binary);
    if (!input) throw Error(ErrorCode::io, "Cannot open the version history");
    known_ = fs::file_size(file_);
    const auto start = read_range(input, 0, signature.size());
    if (start != signature) {
        // The first write was interrupted.
        if (start.size() < signature.size() && signature.starts_with(start)) return;
        if (start.starts_with("KJ-PACK ")) throw Error(ErrorCode::version, "A newer KJ wrote this version history");
        throw Error(ErrorCode::format, "The version history is damaged. Its files were preserved.");
    }
    end_ = signature.size();
    bool lost = false;
    while (end_ < known_) {
        const auto header = read_header(read_range(input, end_, std::min<std::uint64_t>(header_bytes, known_ - end_)));
        if (header) {
            const auto stored = end_ + header_bytes;
            if (header->entry.stored > known_ - stored) break; // Torn: the next commit writes over it.
            index(header->entry, stored);
            end_ = stored + header->entry.stored;
            lost = false;
            continue;
        }
        if (!lost) ++damaged_;
        lost = true;
        // Look for the next whole header, a block at a time.
        std::uint64_t at = end_ + 1;
        std::optional<std::uint64_t> next;
        while (!next && at + header_bytes <= known_) {
            constexpr std::uint64_t block = 1u << 20;
            const auto bytes = read_range(input, at, std::min(block + header_bytes, known_ - at));
            for (auto found = bytes.find(mark); found != bytes.npos && !next; found = bytes.find(mark, found + 1))
                if (read_header(std::string_view(bytes).substr(found))) next = at + found;
            at += block;
        }
        if (next) {
            end_ = *next;
            continue;
        }
        // A rest shorter than a header is a torn write. Anything longer stays where it is.
        if (known_ - end_ < header_bytes) --damaged_;
        else end_ = known_;
        break;
    }
}

void HistoryPack::index(Entry entry, std::uint64_t offset) {
    index_[entry.id] = entries_.size();
    offsets_.push_back(offset);
    entries_.push_back(std::move(entry));
}

std::string HistoryPack::stored(std::size_t entry, std::ifstream& input) const {
    const auto offset = offsets_[entry];
    const auto size = entries_[entry].stored;
    std::string bytes;
    if (offset >= end_) {
        const auto from = static_cast<std::size_t>(offset - end_) - header_bytes;
        bytes = pending_.substr(from, header_bytes + static_cast<std::size_t>(size));
    } else {
        if (!input.is_open()) input.open(file_, std::ios::binary);
        if (!input) throw Error(ErrorCode::io, "Cannot open the version history");
        bytes = read_range(input, offset - header_bytes, header_bytes + size);
    }
    // The header again, because the file may have changed since it was indexed.
    const auto header = read_header(bytes);
    const auto body = bytes.size() < header_bytes ? std::string() : bytes.substr(header_bytes);
    if (!header || header->entry.id != entries_[entry].id || body.size() != size || short_check(body) != header->check)
        cannot_open(entries_[entry].id);
    return body;
}

const std::string& HistoryPack::content(std::size_t entry) const {
    if (entry == recent_) return recent_content_;
    // From the document back to a complete copy or to the content used last, then forward again. The last frame of a base counts, so a base that was
    // damaged and written again also brings back what is based on it.
    std::vector<std::size_t> series{entry};
    while (series.back() != recent_ && !entries_[series.back()].base.empty()) {
        const auto base = index_.find(entries_[series.back()].base);
        if (base == index_.end() || series.size() == entries_.size()) cannot_open(entries_[entry].id);
        series.push_back(base->second);
    }
    std::string result;
    if (series.back() == recent_) {
        result = std::move(recent_content_);
        series.pop_back();
    }
    recent_ = SIZE_MAX;
    std::ifstream input;
    for (auto step = series.rbegin(); step != series.rend(); ++step) {
        const auto base = entries_[*step].base.empty() ? std::string_view() : std::string_view(result);
        auto next = expand(stored(*step, input), base, entries_[*step].size);
        if (!next) cannot_open(entries_[entry].id);
        result = std::move(*next);
    }
    if (digest(result) != entries_[entry].id) cannot_open(entries_[entry].id);
    recent_content_ = std::move(result);
    recent_ = entry;
    return recent_content_;
}

std::string HistoryPack::read(std::string_view id) const {
    const auto found = index_.find(std::string(id));
    if (found == index_.end()) throw Error(ErrorCode::missing, "The version history does not hold " + std::string(id.substr(0, 8)));
    return content(found->second);
}

std::string HistoryPack::add(Kind kind, std::string_view bytes, std::span<const std::string> bases) {
    if (bytes.size() > max_project_bytes) throw Error(ErrorCode::limit, "The project is too large for the version history");
    Entry entry{digest(bytes), kind, {}, bytes.size(), 0, 0};
    const auto readable = [&](std::string_view id) -> std::optional<std::string> {
        const auto found = index_.find(std::string(id));
        if (found == index_.end()) return {};
        try { return content(found->second); }
        catch (const Error& error) {
            if (error.code != ErrorCode::format) throw;
            return {};
        }
    };
    // Content that is held already is written again only when it is damaged. The new frame then counts.
    if (readable(entry.id)) return entry.id;
    std::string data, before;
    for (std::size_t i = 0; kind == Kind::document && i < bases.size(); ++i) {
        const auto& base = bases[i];
        if (std::ranges::any_of(bases.first(i), [&](const auto& tried) { return tried == base; })) continue;
        const auto found = index_.find(base);
        if (found == index_.end()) continue;
        const auto& held = entries_[found->second];
        if (base == entry.id || held.kind != kind || held.depth >= longest_series) continue;
        auto text = readable(base);
        if (!text || text->empty()) continue;
        auto patch = compress(bytes, *text);
        // Half of a complete copy is the limit. The one that the series starts with says how large that is.
        auto first = found->second;
        while (!entries_[first].base.empty()) first = index_.at(entries_[first].base);
        if (2 * patch.size() >= entries_[first].stored && 2 * patch.size() >= compress(bytes, {}).size()) continue;
        if (!data.empty() && data.size() <= patch.size()) continue;
        data = std::move(patch);
        before = std::move(*text);
        entry.base = base;
        entry.depth = held.depth + 1;
    }
    if (data.empty()) data = compress(bytes, {});
    entry.stored = data.size();
    // A document that cannot be read again must never replace one that can.
    if (expand(data, before, entry.size) != bytes) throw Error(ErrorCode::io, "Cannot verify a compressed version of the project");
    pending_ += write_header(entry, entry.base.empty() ? Method::compressed : Method::patch, data);
    const auto offset = end_ + pending_.size();
    pending_ += data;
    auto id = entry.id;
    index(std::move(entry), offset);
    recent_ = entries_.size() - 1;
    recent_content_ = bytes;
    return id;
}

void HistoryPack::commit() {
    if (pending_.empty()) return;
    const bool exists = regular_file_exists(file_);
    if (!uncertain_ && (exists ? fs::file_size(file_) : 0) != known_)
        throw Error(ErrorCode::conflict, "The version history changed on disk");
    // An empty pack starts with its signature, in the same write.
    const auto bytes = (end_ ? std::string() : std::string(signature)) + pending_;
    const std::span data{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()};
    uncertain_ = true;
    if (!exists) write_new_local_file(file_, {});
    append_local_file(file_, end_, data);
    if (!end_) flush_project_directory(file_.parent_path());
    uncertain_ = false;
    if (!end_)
        for (auto& offset : offsets_) offset += signature.size();
    end_ += bytes.size();
    known_ = end_;
    pending_.clear();
}

} // namespace kj
