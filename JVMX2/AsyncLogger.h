#pragma once

#ifndef _ASYNCLOGGER__H_
#define _ASYNCLOGGER__H_

#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <string>
#include <memory>
#include <atomic>

#include "ILogger.h"

enum class LogLevel {
    Error,
    Warning,
    Information,
    Debug
};

struct LogEntry {
    LogLevel level;
    std::string message;
};

class AsyncLogger : public ILogger
{
public:
    AsyncLogger(std::shared_ptr<ILogger> pWrappedLogger);
    virtual ~AsyncLogger() JVMX_NOEXCEPT;

    virtual void LogError(const JVMX_ANSI_CHAR_TYPE* pMessage, ...) JVMX_OVERRIDE;
    virtual void LogWarning(const JVMX_ANSI_CHAR_TYPE* pMessage, ...) JVMX_OVERRIDE;
    virtual void LogInformation(const JVMX_ANSI_CHAR_TYPE* pMessage, ...) JVMX_OVERRIDE;
    virtual void LogDebug(const JVMX_ANSI_CHAR_TYPE* pMessage, ...) JVMX_OVERRIDE;

    virtual void Flush() JVMX_OVERRIDE;

    void EmergencyFlush();

    static void InstallCrashHandlers();
    static void UninstallCrashHandlers();
    static void CrashHandlerFlush();

private:
    void WorkerThread();
    void Enqueue(LogLevel level, const char* pFormat, va_list args);

    std::shared_ptr<ILogger> m_pWrappedLogger;
    std::deque<LogEntry> m_Queue;
    std::mutex m_Mutex;
    std::condition_variable m_Condition;
    std::thread m_Thread;
    bool m_Shutdown;
    bool m_IsProcessingBatch;

    static std::atomic<AsyncLogger*> s_pActiveAsyncLogger;
};

#endif // _ASYNCLOGGER__H_
