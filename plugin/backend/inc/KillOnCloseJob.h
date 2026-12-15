#pragma once

class QProcess;

void attachToKillOnCloseJob(QProcess *process);

// Asks a child to exit and kills it if it is still running after the grace period.
// Windows console children ignore QProcess::terminate() (WM_CLOSE), so they are killed at once.
void requestProcessStop(QProcess *process);

// Blocking variant of requestProcessStop() for destructors and restarts.
void stopProcessAndWait(QProcess *process);
