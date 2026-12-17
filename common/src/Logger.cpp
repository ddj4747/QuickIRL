#include <Logger.h>

#include <cstdio>

std::mutex Logger::s_mutex;
Logger::Callback Logger::s_callback;

void Logger::setCallback(Callback callback) {
	std::lock_guard lock(s_mutex);
	s_callback = std::move(callback);
}

void Logger::resetCallback() {
	std::lock_guard lock(s_mutex);
	s_callback = nullptr;
}

void Logger::log(const Level level, const std::string_view message) {
	Callback callback;
	{
		std::lock_guard lock(s_mutex);
		callback = s_callback;
	}

	if (callback) {
		callback(level, message);
		return;
	}

	defaultLog(level, message);
}

const char *Logger::levelName(const Level level) {
	switch (level) {
	case Level::Debug:
		return "DEBUG";
	case Level::Info:
		return "INFO";
	case Level::Warning:
		return "WARNING";
	case Level::Error:
		return "ERROR";
	}

	return "INFO";
}

void Logger::defaultLog(const Level level, const std::string_view message) {
	FILE *const stream = (level == Level::Warning || level == Level::Error) ? stderr : stdout;
	std::fprintf(stream, "[%s] %.*s\n", levelName(level), static_cast<int>(message.size()), message.data());
}
