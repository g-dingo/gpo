#pragma once
#include <glaze/glaze.hpp>
#include <string>
#include <string_view>
#include <stdexcept>

namespace gpo {
struct JsonOptions : glz::opts {
    bool validate_trailing_whitespace = true;
    bool validate_utf8 = true;
};

template <class T, bool strict = false> T read_json(std::string_view input) {
    constexpr auto options = [] {
        JsonOptions o{};
        o.error_on_unknown_keys = strict;
        return o;
    }();
    T value{};
    if (auto ec = glz::read<options>(value, input))
        throw std::runtime_error(glz::format_error(ec, input));
    return value;
}

template <class T> std::string write_json(const T& value) {
    std::string output;
    if (auto ec = glz::write_json(value, output))
        throw std::runtime_error(glz::format_error(ec));
    return output;
}
} // namespace gpo
