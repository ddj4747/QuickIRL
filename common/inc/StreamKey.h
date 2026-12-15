#pragma once

#include <cstddef>
#include <string_view>

// Stream keys accepted by the relay. Every allowed character is unreserved in URLs and valid in a
// MediaMTX path name, so publish links and SRT stream IDs carry the key unchanged.
namespace stream_key {

inline constexpr std::size_t c_maxLength = 128;
inline constexpr const char *c_rule = "1-128 ASCII letters, digits, '-', '_', '.' or '~' (not \".\" or \"..\")";

constexpr bool isValid(const std::string_view key) {
	if (key.empty() || key.size() > c_maxLength || key == "." || key == "..") {
		return false;
	}

	for (const char ch : key) {
		const bool letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
		const bool digit = ch >= '0' && ch <= '9';
		if (!letter && !digit && ch != '-' && ch != '_' && ch != '.' && ch != '~') {
			return false;
		}
	}

	return true;
}

} // namespace stream_key
