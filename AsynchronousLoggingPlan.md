# Implementation Plan - Asynchronous Logging

This plan outlines the implementation of a dedicated background logging thread to improve JVM performance while maintaining crash safety.

## Objective
Implement an `AsyncLogger` that offloads I/O operations to a background thread using a thread-safe queue.

## Proposed Changes

### 1. `ILogger` Interface Update
- **File**: `JVMX2/ILogger.h`
- **Change**: Add a virtual `Flush()` method to the interface.
  ```cpp
  virtual void Flush() {}
  ```

### 2. Implement `AsyncLogger`
- **New Files**: `JVMX2/AsyncLogger.h`, `JVMX2/AsyncLogger.cpp`
- **Class Structure**:
  - Inherit from `ILogger`.
  - Wrapper for an underlying `ILogger` (e.g., `AgregateLogger`).
  - Thread-safe `std::deque` for log messages with double-buffering batch swaps to minimize producer lock time.
  - Background thread that processes the queue in batches and flushes immediately when a batch completes.
  - Graceful shutdown in the destructor (waits for queue to empty).
  - Robust `Flush()` implementation.
  - **Crash-Safety Handlers**:
    - Windows SEH: `SetUnhandledExceptionFilter` to intercept unhandled crashes (e.g., Access Violations).
    - POSIX / C runtime signals: `signal` handlers for `SIGSEGV`, `SIGABRT`, `SIGFPE`, `SIGILL`, `SIGTERM`, `SIGINT`.
    - C++ runtime: `std::set_terminate` handler.
    - `EmergencyFlush()`: Non-blocking emergency queue drain via `try_lock()` and forced flush of underlying `FILE*` and stream buffers without deadlocks.

### 3. Update Existing Loggers
- **Files**: `JVMX2/FileLogger.cpp`, `JVMX2/ConsoleLogger.cpp`, `JVMX2/AgregateLogger.cpp`
- **Change**: Implement the `Flush()` method.
  - `FileLogger::Flush()`: Calls `fflush(m_pFile)`.
  - `ConsoleLogger::Flush()`: Calls `fflush(stdout)` and `fflush(stderr)`.
  - `AgregateLogger::Flush()`: Forwards `Flush()` to all registered loggers.

### 4. Integration into Virtual Machine
- **File**: `JVMX2/VirtualMachine.cpp`
- **Change**: Modify `SetupDependencies` to wrap the `AgregateLogger` in an `AsyncLogger`.
- **Change**: Update `Stop` to call `m_pLogger->Flush()` before shutting down.

### 5. Remove redundant `fflush()` from `FileLogger`
- **File**: `JVMX2/FileLogger.cpp`
- **Change**: Remove `fflush()` calls from `LogInformation`, `LogWarning`, `LogError`, and `LogDebug`. The `AsyncLogger` will manage flushing.

## Implementation Details

### Thread-Safe Queue
Using `std::mutex` and `std::condition_variable` with `std::deque<LogEntry>`.

### Log Entry Structure
```cpp
struct LogEntry {
    e_LogLevel level;
    std::string message;
    unsigned long threadId;
};
```

### Shutdown Mechanism
A boolean flag `m_Shutdown` used with the condition variable to wake up the worker thread and exit after processing the remaining queue.

## Verification & Testing

### 1. Compilation
- Build the solution in Debug and Release modes.

### 2. Unit Testing
- Ensure existing tests pass.
- Add a small verification script or manual test to confirm logs are still being written and that the background thread doesn't crash.

### 3. Performance Check
- Manually verify that the VM feels more responsive during heavy logging (e.g., with `JVMX_LOG_VERBOSE` enabled).
