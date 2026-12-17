#pragma once

#include <cstdint>
#include <format>
#include <functional>
#include <mutex>
#include <string_view>
#include <utility>

class Logger final {
public:
	enum class Level : uint8_t { Debug, Info, Warning, Error };

	using Callback = std::function<void(Level level, std::string_view message)>;

	Logger() = delete;

	static void setCallback(Callback callback);
	static void resetCallback();

	static void log(Level level, std::string_view message);

	static void debug(const std::string_view message) { log(Level::Debug, message); }

	static void info(const std::string_view message) { log(Level::Info, message); }

	static void warning(const std::string_view message) { log(Level::Warning, message); }

	static void error(const std::string_view message) { log(Level::Error, message); }

	template<typename... Args>
		requires(sizeof...(Args) > 0)
	static void log(const Level level, std::format_string<Args...> fmt, Args &&...args) {
		log(level, std::format(fmt, std::forward<Args>(args)...));
	}

	template<typename... Args>
		requires(sizeof...(Args) > 0)
	static void debug(std::format_string<Args...> fmt, Args &&...args) {
		log(Level::Debug, fmt, std::forward<Args>(args)...);
	}

	template<typename... Args>
		requires(sizeof...(Args) > 0)
	static void info(std::format_string<Args...> fmt, Args &&...args) {
		log(Level::Info, fmt, std::forward<Args>(args)...);
	}

	template<typename... Args>
		requires(sizeof...(Args) > 0)
	static void warning(std::format_string<Args...> fmt, Args &&...args) {
		log(Level::Warning, fmt, std::forward<Args>(args)...);
	}

	template<typename... Args>
		requires(sizeof...(Args) > 0)
	static void error(std::format_string<Args...> fmt, Args &&...args) {
		log(Level::Error, fmt, std::forward<Args>(args)...);
	}

private:
	static const char *levelName(Level level);
	static void defaultLog(Level level, std::string_view message);

	static std::mutex s_mutex;
	static Callback s_callback;
};
