#pragma once

#include <QProcess>
#include <QTimer>

namespace process_stop {

inline constexpr int c_gracefulStopMs = 2000;
inline constexpr int c_killWaitMs = 5000;

inline void request(QProcess *process) {
#ifdef _WIN32
	process->kill();
#else
	process->terminate();
	QTimer::singleShot(c_gracefulStopMs, process, &QProcess::kill);
#endif
}

inline void andWait(QProcess *process) {
#ifndef _WIN32
	process->terminate();
	if (process->waitForFinished(c_gracefulStopMs)) {
		return;
	}
#endif
	process->kill();
	process->waitForFinished(c_killWaitMs);
}

} // namespace process_stop
