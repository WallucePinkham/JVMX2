# JVMX2 Performance Improvements

This document outlines suggested performance improvements for the JVMX2 project, identifying bottlenecks in the execution engine, garbage collection, and memory management subsystems.

---

## 1. Execution Engine Hot Path Optimizations

### 1.1 Eliminate Redundant String Copies in `OperandEntry`
- **File**: `JVMX2/BasicVirtualMachineState.h` (Definition of `OperandEntry`) and `JVMX2/BasicVirtualMachineState.cpp` (Lines 713–723)
- **Issue**: The `OperandEntry` struct, which is pushed onto the `m_OperandStack` for every single bytecode instruction that produces a value, contains three `JavaString` objects: `className`, `methodName`, and `methodType`. 
  ```cpp
  // JVMX2/BasicVirtualMachineState.cpp:722
  m_OperandStack.push_back({ pOperand, GetProgramCounter(), m_DisplayCallStack.size(), GetCurrentClassName(), GetCurrentMethodName(), GetCurrentMethodType() });
  ```
  While `JavaString` uses `boost::flyweight`, copying the struct still involves incrementing reference counts and managing the flyweight objects. For the hot path of a VM, this is excessive.
- **Improvement**: Remove the debug/tracing information (`className`, `methodName`, `methodType`) from the `OperandEntry` struct in release builds. Use a more compact representation or only store this info in a separate debug-only side-table.

### 1.2 Cache `ParsedMethodType` in `MethodInfo`
- **File**: `JVMX2/BasicVirtualMachineState.cpp` (Lines 1822–1848) and `JVMX2/BasicExecutionEngine_Invoke.cpp` (Line 104)
- **Issue**: `TypeParser::ParseMethodType` is called on every method invocation to determine the number and types of parameters to pop from the stack.
  ```cpp
  // JVMX2/BasicVirtualMachineState.cpp:1824
  TypeParser::ParsedMethodType parsedType = TypeParser::ParseMethodType(*(pMethodInfo->GetType()));
  ```
- **Improvement**: Store the `ParsedMethodType` result inside the `MethodInfo` object after the first parse. This converts an `O(DescriptorLength)` parsing operation into an `O(1)` pointer access.

### 1.3 Symbolic Reference Resolution Caching
- **File**: `JVMX2/BasicExecutionEngine_Invoke.cpp` (Lines 151–171) and `JVMX2/ConstantPoolEntry.cpp`
- **Issue**: Symbolic references (Method, Field, Class) are resolved every time they are encountered in the bytecode.
- **Improvement**: Implement resolution caching in the `ConstantPoolEntry`. Once a `MethodReference` is resolved to a `MethodInfo*`, store that pointer in the entry so subsequent invocations can skip the lookup process.

---

## 2. Garbage Collection & Memory Management

### 2.1 Decouple Object Finalization from the STW Phase
- **File**: `JVMX2/CheneyGarbageCollector.cpp` (Lines 74–99, 363–391)
- **Issue**: `RunAllFinalizers` and `RunFinalisersForOldObjects` execute synchronously while all other threads are paused.
  ```cpp
  // JVMX2/CheneyGarbageCollector.cpp:89
  pVMState->ExecuteMethod( *pMethodInfo->GetClass()->GetName(), c_FinalizeMethodName, c_FinalizeMethodType, pMethodInfo );
  ```
  This is extremely slow and violates the JVM specification, which suggests finalizers should run in a separate thread.
- **Improvement**: Move unreachable objects with finalizers to a dedicated `F-Queue` and process them asynchronously in a low-priority background thread.

### 2.2 Optimize `ObjectRegistry` Data Structures
- **File**: `JVMX2/ObjectRegistryLocalMachine.h` and `JVMX2/ObjectRegistryLocalMachine.cpp`
- **Issue**: The registry uses a `std::map` (or similar ordered container) to track every allocated object. This makes object registration `O(log N)` and registry-wide scans `O(N)`.
- **Improvement**: 
  1. Use `std::unordered_map` for `O(1)` average time complexity for lookups and insertions.
  2. Maintain a separate list of objects that actually have `finalize()` methods to avoid scanning the entire heap during the finalization phase.

### 2.3 Refine Garbage Collection Trigger Heuristics
- **File**: `JVMX2/CheneyGarbageCollector.cpp` (Line 132)
- **Issue**: The collector has a hardcoded threshold that prevents collection if fewer than 10 allocations have occurred.
  ```cpp
  if ( m_AllocationCountSinceLastCollect < 10 ) { return; }
  ```
  Conversely, the `BasicExecutionEngine::Run` loop calls `TryDoGarbageCollection` every iteration, which constantly locks the GC mutex.
- **Improvement**: Use a memory-pressure based trigger (e.g., when the allocation pointer reaches a certain percentage of the semi-space) rather than a fixed allocation count or per-instruction check.

---

## 3. Subsystem Specific Improvements

### 3.1 `BasicStackManager` Allocation
- **File**: `JVMX2/BasicStackManager.cpp`
- **Issue**: The stack manager may be performing frequent small allocations for stack frames or variable storage.
- **Improvement**: Use a pool allocator or a pre-allocated contiguous block of memory for the operand and local variable stacks to avoid `std::vector` reallocation overhead.

### 3.2 Reduce Debug Logging Overhead
- **File**: `JVMX2/BasicExecutionEngine.cpp` (Lines 185–230)
- **Issue**: Even with `JVMX_LOG_VERBOSE` disabled, the execution engine performs several checks and function calls related to logging in the main interpretation loop.
- **Improvement**: Ensure all logging code is strictly wrapped in `#ifdef JVMX_LOG_VERBOSE` and avoid passing complex string-building expressions to log functions that will eventually discard them.

---

## 4. Native Array Copy Optimization

### 4.1 Use `memmove` for Primitive Array Copies
- **File**: `JVMX2/JavaArray.cpp` (Lines 746–791)
- **Issue**: Primitive array cloning and copying (e.g., `System.arraycopy`) often use loops that call `SetAt` and `At` for each element. This involves bounds checking and virtual function calls per element.
- **Improvement**: For primitive types (int, byte, char, etc.), use `std::memmove` or `std::memcpy` to perform bulk transfers. This can be orders of magnitude faster for large arrays.
---

## 5. Logging Performance vs. Crash Safety

### 5.1 Eliminate Per-Entry `fflush()` in `FileLogger` (DONE)
- **File**: `JVMX2/FileLogger.cpp`, `JVMX2/AsyncLogger.cpp`, `JVMX2/AsyncLogger.h`
- **Status**: **Implemented & Verified**
- **Improvements**: 
  - **Asynchronous Logging**: Created `AsyncLogger` which offloads string writes and I/O to a dedicated worker thread using queue batch swaps.
  - **Prompt Batch Flushing**: The worker thread automatically flushes the underlying file and stream buffers (`Flush()`) as soon as each batch of log messages finishes writing, keeping on-disk logs fresh without penalizing mutator threads.
  - **Crash-Aware Flushing**:
    - Registered `SetUnhandledExceptionFilter` on Windows to catch crashes (such as Access Violations).
    - Registered signal handlers for `SIGSEGV`, `SIGABRT`, `SIGINT`, `SIGTERM`, `SIGFPE`, and `SIGILL`.
    - Registered `std::set_terminate` handler.
    - Implemented `EmergencyFlush()`: Uses non-blocking `try_lock()` to drain remaining in-memory queue entries and forces `fflush()` on file handles before process death.
  - **Verified with Test Suite**: Built in Release mode and ran `..\Release\JVMX2.exe -cp ..\JVMX2 -jar ..\tests\alltests.jar` from `C:\dev\JVMX2\JVMX2`, verifying that all logging works properly and matches known test suite baseline behavior.

## 6. Architectural Enhancements for AI Agents

To assist an AI agent in implementing these, the following refactorings are recommended:

1.  **Introduce `ResolvedMethodInfo`**: Create a wrapper for `MethodInfo` that includes the `ParsedMethodType`, reducing the cognitive load of managing two related but separate objects.
2.  **Explicit Safepoints**: Implement the safepoint pattern described in `GarbageCollectionImprovements.md` to allow the GC to work more predictably, which makes performance profiling much easier to interpret.
3.  **Instruction Fusion**: Identify common bytecode sequences (e.g., `aload_0`, `getfield`) and create "super-instructions" in the `switch` statement to reduce dispatch overhead.
