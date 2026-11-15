# JVMX2

JVMX2 is a Java 7 virtual machine written in C++11 as a learning project and research platform. The codebase is focused on understanding class loading, bytecode execution, native method dispatch, and platform abstractions rather than on producing a production-ready JVM.

The project is intentionally designed to be cross-platform over time: Windows remains the established development environment and reference build, Linux is the active portability target, and macOS is a planned future target. The work is not about replacing Windows support with Linux support; it is about making JVMX2 portable while preserving a solid Windows baseline.

## Current status

JVMX2 is designed to support multiple operating systems over time, not to abandon Windows. The current repository still maintains a Windows x86 Visual Studio workflow as the established reference build, while the Linux port is actively underway and macOS is a future target.

The current work is tracked in [Porting.md](./Porting.md), which documents the target matrix, known limitations, and the remaining platform and JNI work.

The current platform posture is:

- Windows x86: preserved and kept working as the primary established build path
- Linux x86_64: active porting target with a CMake-based build path under development
- macOS: planned future target once the Linux and Windows ABI work is stable

The Linux and Windows variants both share the same expected baseline failures in the test suite:

- `TestJNIEntrypoints` still reports the expected JNI entrypoint failures.
- `TestRuntimeAccessControlFailure` still expects an `IllegalAccessError` that the VM does not raise yet.

These are not new regressions; they are tracked as known limitations while the cross-platform work continues.

## Why JVMX2?

This project began as a personal challenge to understand how a JVM actually works at the VM boundary: class files, constant pools, stacks, method dispatch, object layout, and native interfaces. The goal is not to replace a mature JVM, but to provide a clear learning-oriented implementation.

## Project goals

- Learn virtual machine architecture by implementing the Java 7 runtime model.
- Stay compatible with C++11 and avoid modern language features that would hide implementation details.
- Keep OS-specific behavior isolated behind platform delegates.
- Preserve the established Windows build while making Linux support viable and keeping the project on a path toward macOS support.

## Build requirements

The current source tree expects a CMake-based Linux build. Dependencies are declared in [vcpkg.json](./vcpkg.json) and the main runtime uses Boost and libffi.

Required tools:

- CMake 3.16 or newer
- A C++11 compiler
- vcpkg with the repo's manifest dependencies
- libffi
- Boost 1.78.0-compatible dependencies

Example configure/build flow from the repository root:

```sh
cmake -S . -B build/linux-x64 \
  -DCMAKE_TOOLCHAIN_FILE=/mnt/c/dev/vcpkg/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=x64-linux \
  -DVCPKG_INSTALLED_DIR="$PWD/vcpkg_installed" \
  -DVCPKG_INSTALL_OPTIONS="--x-buildtrees-root=$HOME/.cache/jvmx2/vcpkg-buildtrees;--x-packages-root=$HOME/.cache/jvmx2/vcpkg-packages"
cmake --build build/linux-x64
```

The Windows Visual Studio solution remains in the repository as the original x86 workflow and is kept working alongside the Linux CMake configuration. The goal is cross-platform support, not replacing the Windows-based development path.

## Running the VM and tests

From the repository root, the test entry point is currently:

```sh
build/linux-x64/JVMX2 -cp JVMX2 -jar Tests/AllTests.jar
```

This uses the Java classpath under `JVMX2/` and the bundled test jar under `Tests/`.

## Repository layout

- `JVMX2/` - VM implementation and runtime components
- `Tests/` - Java test cases and the generated `AllTests.jar`
- `zlib/` - bundled zlib sources used by the archive support code
- `wallaroo/` - third-party library sources used by the project
- `Porting.md` - current Linux port status and target plan
- `Design.md` - architecture-level design notes
- `HACKING.md` - local build and environment notes

## Attribution and licensing

JVMX2 was authored by Walluce Pinkham and is intended for learning and experimentation.

It uses:

- [GNU Classpath](https://www.gnu.org/software/classpath/home.html)
- [Boost](https://www.boost.org/) 1.78.0
- [wallaroo](https://wallaroolib.sourceforge.net/index.html)
- bundled [zlib](https://zlib.net) and minizip code for archive support

The project license is in [LICENSE](./LICENSE).

## Notes

This is a research-oriented VM, not a complete replacement for a mainstream JVM. Many Java SE features and some platform-specific behaviors remain intentionally unimplemented or incomplete, and the porting notes should be treated as the source of truth for current support status.
