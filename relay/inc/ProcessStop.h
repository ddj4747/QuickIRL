#pragma once

#include <QProcess>
#include <QTimer>

// Stops go-irl and mediamtx. Windows console children ignore QProcess::terminate() (it only posts
// WM_CLOSE), so they are killed directly there instead of waiting out the grace period.
namespace process_stop {

inline constexpr int c_gracefulStopMs = 2000;
inline constexpr int c_killWaitMs = 5000;

// Non-blocking: asks the child to exit and kills it if it is still running after the grace period.
inline void request(QProcess *process) {
#ifdef _WIN32
	process->kill();
#else
	process->terminate();
	QTimer::singleShot(c_gracefulStopMs, process, &QProcess::kill);
#endif
}

// Blocking variant for destructors and restarts.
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
