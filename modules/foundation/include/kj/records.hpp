#pragma once

#include <kj/foundation.hpp>

#include <charconv>
#include <istream>
#include <locale>
#include <sstream>

namespace kj {

class Record {
public:
    explicit Record(std::string line) : stream_(std::move(line)) {
        stream_.imbue(std::locale::classic());
    }

    std::string word();
    std::string name();
    void end();
    bool more(); // True while fields remain.
    bool quoted(); // True when the next field is a quoted name.
    std::size_t position() const { return position_; } // Fields started so far, including the operation name.
    const std::string& last() const { return last_; }  // The last complete field, empty if it could not be read.

    template<class Integer>
    Integer integer() {
        const auto token = word();
        Integer value{};
        const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
        if (result.ec != std::errc{} || result.ptr != token.data() + token.size()) {
            throw Error(ErrorCode::format, "Invalid decimal integer");
        }
        return value;
    }

private:
    std::istringstream stream_;
    std::size_t position_{};
    std::string last_;
};

inline constexpr std::size_t max_record_bytes = 1024;

bool read_record(std::istream& stream, std::string& line);

} // namespace kj
