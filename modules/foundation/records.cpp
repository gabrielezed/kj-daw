#include <kj/records.hpp>

#include <cctype>

namespace kj {

std::string Record::word() {
    ++position_;
    last_.clear();
    std::string token;
    if (!(stream_ >> token)) throw Error(ErrorCode::format, "Missing field");
    last_ = token;
    return token;
}

std::string Record::name() {
    ++position_;
    last_.clear();
    stream_ >> std::ws;
    if (stream_.get() != '"') throw Error(ErrorCode::format, "Expected quoted name");
    std::string value;
    for (char byte; stream_.get(byte);) {
        if (byte == '"') {
            const auto next = stream_.peek();
            if (next != std::char_traits<char>::eof() && !std::isspace(next)) {
                throw Error(ErrorCode::format, "Expected field separator after quoted name");
            }
            last_ = value;
            return value;
        }
        if (byte == '\\' && (!stream_.get(byte) || (byte != '\\' && byte != '"'))) {
            throw Error(ErrorCode::format, "Invalid name escape");
        }
        value.push_back(byte);
    }
    throw Error(ErrorCode::format, "Unclosed quoted name");
}

bool Record::more() { return (stream_ >> std::ws).peek() != std::char_traits<char>::eof(); }

bool Record::quoted() { return (stream_ >> std::ws).peek() == '"'; }

void Record::end() {
    if ((stream_ >> std::ws).peek() != std::char_traits<char>::eof()) {
        throw Error(ErrorCode::format, "Unexpected trailing field");
    }
}

bool read_record(std::istream& stream, std::string& line) {
    line.clear();
    for (char byte; stream.get(byte);) {
        if (byte == '\n') return true;
        if (line.size() == max_record_bytes) throw Error(ErrorCode::limit, "Record exceeds 1024 bytes");
        line.push_back(byte);
    }
    if (stream.bad() || !stream.eof()) throw Error(ErrorCode::io, "Input read failed");
    return !line.empty();
}

} // namespace kj
