#pragma once

class QProcess;

class KillOnCloseJob final {
public:
	KillOnCloseJob() = delete;

	static void attach(QProcess *process);
	static void requestStop(QProcess *process);
	static void stopAndWait(QProcess *process);

private:
	static constexpr int c_gracefulStopMs = 1500;
	static constexpr int c_killWaitMs = 5000;

#ifdef _WIN32
	static bool currentProcessIsInJob();
	static unsigned long currentJobLimitFlags();
	static void *killOnCloseJobHandle();
#endif
};
