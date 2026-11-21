#include <cstdarg>
#include <cstdio>
#include <vector>
#include <csignal>

#if defined(_WIN32) || defined(_WIN64)
#include <windows.h>
#endif

#include "AsyncLogger.h"

const size_t c_AsyncLoggerBufferSize = 1024 * 10;

std::atomic<AsyncLogger*> AsyncLogger::s_pActiveAsyncLogger(nullptr);

#if defined(_WIN32) || defined(_WIN64)
static LPTOP_LEVEL_EXCEPTION_FILTER s_pPrevExceptionFilter = nullptr;

static LONG WINAPI JvmxUnhandledExceptionFilter(EXCEPTION_POINTERS* pExceptionPointers)
{
    (void)pExceptionPointers;
    AsyncLogger::CrashHandlerFlush();
    if (s_pPrevExceptionFilter != nullptr)
    {
        return s_pPrevExceptionFilter(pExceptionPointers);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

static void JvmxSignalHandler(int signum)
{
    // Re-instate default handler first so any secondary crash doesn't loop
    std::signal(signum, SIG_DFL);

    AsyncLogger::CrashHandlerFlush();

    // Re-raise signal so default behavior (e.g. exit / core dump) occurs
    std::raise(signum);
}

static void JvmxTerminateHandler()
{
    AsyncLogger::CrashHandlerFlush();
    std::abort();
}

void AsyncLogger::InstallCrashHandlers()
{
#if defined(_WIN32) || defined(_WIN64)
    s_pPrevExceptionFilter = SetUnhandledExceptionFilter(JvmxUnhandledExceptionFilter);
#endif
    std::signal(SIGSEGV, JvmxSignalHandler);
    std::signal(SIGABRT, JvmxSignalHandler);
    std::signal(SIGINT, JvmxSignalHandler);
    std::signal(SIGTERM, JvmxSignalHandler);
    std::signal(SIGFPE, JvmxSignalHandler);
    std::signal(SIGILL, JvmxSignalHandler);

    std::set_terminate(JvmxTerminateHandler);
}

void AsyncLogger::UninstallCrashHandlers()
{
#if defined(_WIN32) || defined(_WIN64)
    if (s_pPrevExceptionFilter != nullptr)
    {
        SetUnhandledExceptionFilter(s_pPrevExceptionFilter);
        s_pPrevExceptionFilter = nullptr;
    }
#endif
    std::signal(SIGSEGV, SIG_DFL);
    std::signal(SIGABRT, SIG_DFL);
    std::signal(SIGINT, SIG_DFL);
    std::signal(SIGTERM, SIG_DFL);
    std::signal(SIGFPE, SIG_DFL);
    std::signal(SIGILL, SIG_DFL);
}

void AsyncLogger::CrashHandlerFlush()
{
    AsyncLogger* pActive = s_pActiveAsyncLogger.load();
    if (pActive != nullptr)
    {
        pActive->EmergencyFlush();
    }
}

AsyncLogger::AsyncLogger(std::shared_ptr<ILogger> pWrappedLogger)
    : m_pWrappedLogger(pWrappedLogger)
    , m_Shutdown(false)
    , m_IsProcessingBatch(false)
{
    s_pActiveAsyncLogger.store(this);
    InstallCrashHandlers();
    m_Thread = std::thread(&AsyncLogger::WorkerThread, this);
}

AsyncLogger::~AsyncLogger() JVMX_NOEXCEPT
{
    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Shutdown = true;
    }
    m_Condition.notify_all();
    if (m_Thread.joinable())
    {
        m_Thread.join();
    }

    AsyncLogger* expected = this;
    s_pActiveAsyncLogger.compare_exchange_strong(expected, nullptr);
    UninstallCrashHandlers();
}

void AsyncLogger::LogError(const JVMX_ANSI_CHAR_TYPE* pMessage, ...)
{
    va_list args;
    va_start(args, pMessage);
    Enqueue(LogLevel::Error, pMessage, args);
    va_end(args);
}

void AsyncLogger::LogWarning(const JVMX_ANSI_CHAR_TYPE* pMessage, ...)
{
    va_list args;
    va_start(args, pMessage);
    Enqueue(LogLevel::Warning, pMessage, args);
    va_end(args);
}

void AsyncLogger::LogInformation(const JVMX_ANSI_CHAR_TYPE* pMessage, ...)
{
    va_list args;
    va_start(args, pMessage);
    Enqueue(LogLevel::Information, pMessage, args);
    va_end(args);
}

void AsyncLogger::LogDebug(const JVMX_ANSI_CHAR_TYPE* pMessage, ...)
{
    va_list args;
    va_start(args, pMessage);
    Enqueue(LogLevel::Debug, pMessage, args);
    va_end(args);
}

void AsyncLogger::Flush()
{
    // Wait for the queue to be empty and any active batch to finish flushing
    std::unique_lock<std::mutex> lock(m_Mutex);
    m_Condition.wait(lock, [this] { return m_Queue.empty() && !m_IsProcessingBatch; });

    // Also flush the wrapped logger
    if (m_pWrappedLogger != nullptr)
    {
        m_pWrappedLogger->Flush();
    }
}

void AsyncLogger::EmergencyFlush()
{
    // Prevent recursion during crash handling
    static std::atomic<bool> inEmergency(false);
    bool expected = false;
    if (!inEmergency.compare_exchange_strong(expected, true))
    {
        return;
    }

    // Try to acquire the queue lock without deadlocking if the crashing thread held it
    if (m_Mutex.try_lock())
    {
        while (!m_Queue.empty())
        {
            LogEntry entry = std::move(m_Queue.front());
            m_Queue.pop_front();

            if (m_pWrappedLogger != nullptr)
            {
                switch (entry.level)
                {
                case LogLevel::Error:
                    m_pWrappedLogger->LogError("%s", entry.message.c_str());
                    break;
                case LogLevel::Warning:
                    m_pWrappedLogger->LogWarning("%s", entry.message.c_str());
                    break;
                case LogLevel::Information:
                    m_pWrappedLogger->LogInformation("%s", entry.message.c_str());
                    break;
                case LogLevel::Debug:
                    m_pWrappedLogger->LogDebug("%s", entry.message.c_str());
                    break;
                }
            }
        }
        m_Mutex.unlock();
    }

    if (m_pWrappedLogger != nullptr)
    {
        m_pWrappedLogger->Flush();
    }
}

void AsyncLogger::Enqueue(LogLevel level, const char* pFormat, va_list args)
{
    char buffer[c_AsyncLoggerBufferSize];
#if defined(_MSC_VER)
    _vsnprintf(buffer, c_AsyncLoggerBufferSize - 1, pFormat, args);
#else
    std::vsnprintf(buffer, c_AsyncLoggerBufferSize - 1, pFormat, args);
#endif

    {
        std::lock_guard<std::mutex> lock(m_Mutex);
        m_Queue.push_back({ level, std::string(buffer) });
    }
    m_Condition.notify_one();
}

void AsyncLogger::WorkerThread()
{
    while (true)
    {
        std::deque<LogEntry> localBatch;
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            m_Condition.wait(lock, [this] { return m_Shutdown || !m_Queue.empty(); });

            if (m_Shutdown && m_Queue.empty())
            {
                break;
            }

            localBatch.swap(m_Queue);
            m_IsProcessingBatch = true;
        }

        for (auto& entry : localBatch)
        {
            if (m_pWrappedLogger != nullptr)
            {
                switch (entry.level)
                {
                case LogLevel::Error:
                    m_pWrappedLogger->LogError("%s", entry.message.c_str());
                    break;
                case LogLevel::Warning:
                    m_pWrappedLogger->LogWarning("%s", entry.message.c_str());
                    break;
                case LogLevel::Information:
                    m_pWrappedLogger->LogInformation("%s", entry.message.c_str());
                    break;
                case LogLevel::Debug:
                    m_pWrappedLogger->LogDebug("%s", entry.message.c_str());
                    break;
                }
            }
        }

        // As soon as this batch is written, flush to disk so buffers are never stale
        if (m_pWrappedLogger != nullptr)
        {
            m_pWrappedLogger->Flush();
        }

        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_IsProcessingBatch = false;
        }
        m_Condition.notify_all();
    }

    if (m_pWrappedLogger != nullptr)
    {
        m_pWrappedLogger->Flush();
    }
}
