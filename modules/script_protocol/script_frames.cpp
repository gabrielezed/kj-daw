#include <kj/script_frames.hpp>

#include <algorithm>
#include <bit>
#include <limits>
#include <unordered_set>

namespace kj::script {
namespace {

template<class Unsigned>
void append(std::string& bytes, Unsigned value) {
    for (std::size_t index = 0; index < sizeof value; ++index)
        bytes += static_cast<char>(static_cast<unsigned char>(value >> (8 * index)));
}

template<class Unsigned>
Unsigned decode(std::string_view bytes) {
    Unsigned value{};
    for (std::size_t index = 0; index < sizeof value; ++index)
        value |= static_cast<Unsigned>(static_cast<unsigned char>(bytes[index])) << (8 * index);
    return value;
}

} // namespace

Writer::Writer(FrameKind kind) : bytes_(frame_header_bytes, '\0') { bytes_[4] = static_cast<char>(kind); }

void Writer::tag(Tag tag) { bytes_ += static_cast<char>(tag); }

void Writer::length(std::size_t count) {
    if (count > max_frame_to_child) throw ProtocolError("A value is too large for one frame");
    append(bytes_, static_cast<std::uint32_t>(count));
}

void Writer::nil() { tag(Tag::nil); }
void Writer::boolean(bool value) { tag(value ? Tag::yes : Tag::no); }
void Writer::integer(std::int64_t value) { tag(Tag::integer), append(bytes_, static_cast<std::uint64_t>(value)); }
void Writer::number(double value) { tag(Tag::number), append(bytes_, std::bit_cast<std::uint64_t>(value)); }
void Writer::text(std::string_view value) { tag(Tag::text), length(value.size()), bytes_ += value; }
void Writer::list(std::size_t items) { tag(Tag::list), length(items); }
void Writer::record(std::size_t fields) { tag(Tag::record), length(fields); }

void Writer::value(const Value& value) {
    struct {
        Writer& to;
        void operator()(std::monostate) const { to.nil(); }
        void operator()(bool item) const { to.boolean(item); }
        void operator()(std::int64_t item) const { to.integer(item); }
        void operator()(std::uint64_t item) const {
            if (item > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) throw ProtocolError("A number is too large");
            to.integer(static_cast<std::int64_t>(item));
        }
        void operator()(double item) const { to.number(item); }
        void operator()(const std::string& item) const { to.text(item); }
        void operator()(const List& items) const {
            to.list(items.size());
            for (const auto& item : items) to.value(item);
        }
        void operator()(const Record& fields) const {
            to.record(fields.size());
            for (const auto& [name, item] : fields) to.text(name), to.value(item);
        }
    } write{*this};
    std::visit(write, value.data);
}

void Writer::failure(const Failure& failure) {
    for (const auto* part : {&failure.code, &failure.message, &failure.operation, &failure.field, &failure.expected, &failure.received})
        text(*part);
    integer(failure.line);
}

std::string Writer::take() {
    if (size() > max_frame_to_child) throw ProtocolError("The frame is too large");
    std::string header;
    append(header, static_cast<std::uint32_t>(size()));
    bytes_.replace(0, header.size(), header);
    return std::move(bytes_);
}

std::string_view Reader::raw(std::size_t count) {
    if (count > bytes_.size()) throw ProtocolError("The frame ends inside a value");
    const auto part = bytes_.substr(0, count);
    bytes_.remove_prefix(count);
    return part;
}

Tag Reader::peek() const {
    if (bytes_.empty()) throw ProtocolError("The frame has too few values");
    const auto byte = static_cast<unsigned char>(bytes_.front());
    if (byte > static_cast<unsigned char>(Tag::record)) throw ProtocolError("Unknown value type");
    return static_cast<Tag>(byte);
}

void Reader::take(Tag tag) {
    if (peek() != tag) throw ProtocolError("Unexpected value type");
    if (!values_) throw ProtocolError("The frame has too many values");
    --values_;
    bytes_.remove_prefix(1);
}

std::size_t Reader::length() { return decode<std::uint32_t>(raw(sizeof(std::uint32_t))); }

void Reader::nil() { take(Tag::nil); }

bool Reader::boolean() {
    const bool value = peek() == Tag::yes;
    take(value ? Tag::yes : Tag::no);
    return value;
}

std::int64_t Reader::integer() {
    take(Tag::integer);
    return static_cast<std::int64_t>(decode<std::uint64_t>(raw(sizeof(std::uint64_t))));
}

double Reader::number() {
    take(Tag::number);
    return std::bit_cast<double>(decode<std::uint64_t>(raw(sizeof(std::uint64_t))));
}

std::string_view Reader::text() {
    take(Tag::text);
    return raw(length());
}

// Every value takes at least one byte, so a count above the remaining bytes is false. Checking here bounds allocations.
std::size_t Reader::list() {
    take(Tag::list);
    const auto items = length();
    if (items > bytes_.size()) throw ProtocolError("A list is longer than its frame");
    return items;
}

std::size_t Reader::record() {
    take(Tag::record);
    const auto fields = length();
    if (fields > bytes_.size() / 2) throw ProtocolError("A record is longer than its frame");
    return fields;
}

Value Reader::value(std::size_t depth) {
    if (depth > max_value_depth) throw ProtocolError("Values are nested too deeply");
    switch (peek()) {
        case Tag::nil: nil(); return {};
        case Tag::no:
        case Tag::yes: return {boolean()};
        case Tag::integer: return {integer()};
        case Tag::number: return {number()};
        case Tag::text: return {std::string(text())};
        case Tag::list: {
            List items;
            // Grown item by item: a false count must not reserve memory for values that never arrive.
            for (auto left = list(); left; --left) items.push_back(value(depth + 1));
            return {std::move(items)};
        }
        case Tag::record: {
            Record fields;
            std::unordered_set<std::string_view> names; // Views into the payload.
            for (auto left = record(); left; --left) {
                const auto name = text();
                if (!names.insert(name).second) throw ProtocolError("A record repeats a field");
                fields.emplace_back(std::string(name), value(depth + 1));
            }
            return {std::move(fields)};
        }
    }
    throw ProtocolError("Unknown value type");
}

Failure Reader::failure() {
    Failure failure;
    for (auto* part : {&failure.code, &failure.message, &failure.operation, &failure.field, &failure.expected, &failure.received})
        *part = text();
    failure.line = integer();
    return failure;
}

void Reader::end() const {
    if (!bytes_.empty()) throw ProtocolError("The frame has too many values");
}

FrameHeader read_header(std::string_view header, std::size_t max_bytes) {
    if (header.size() != frame_header_bytes) throw ProtocolError("Incomplete frame header");
    const auto bytes = decode<std::uint32_t>(header.substr(0, 4));
    const auto kind = static_cast<unsigned char>(header[4]);
    if (kind < static_cast<unsigned char>(FrameKind::ready) || kind > static_cast<unsigned char>(FrameKind::failed))
        throw ProtocolError("Unknown frame");
    if (bytes > max_bytes) throw ProtocolError("The frame is too large");
    return {static_cast<FrameKind>(kind), bytes};
}

void write_start(Writer& to, const Start& start) {
    to.integer(protocol_version);
    to.text(start.source);
    to.value(start.args);
    to.value({start.constants});
    to.integer(start.seed);
    to.boolean(start.check_only);
    for (const auto limit : {start.limits.script_ms, start.limits.total_ms, start.limits.memory_bytes, start.limits.printed_bytes})
        to.integer(limit);
    to.list(start.functions.size());
    for (const auto& name : start.functions) to.text(name);
    to.integer(static_cast<std::int64_t>(start.listening));
}

} // namespace kj::script
