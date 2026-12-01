# Java 7 Classpath Compliance Roadmap

This document tracks the gaps between JVMX2's current classpath implementation and the Java SE 7 specification, serving as a roadmap for incremental improvements.

## 1. Compliance Status Overview

| Feature | Standard Java 7 Behavior | JVMX2 Current Behavior | Status |
| :--- | :--- | :--- | :--- |
| **-cp / -classpath** | Search directories and JARs for package roots. | Search directories, plus implicit `classpath/` subfolders. | Pragmatic Hybrid |
| **Separation** | Distinct Bootstrap, Extension, and System loaders. | Single unified `FileSearchPathCollection`. | Non-Compliant |
| **Implicit Paths** | No hardcoded relative paths. | Hardcoded fallbacks (`../classpath/`, etc.). | Convenience Extension |
| **Wildcards** | `lib/*` expands to all `.jar` files in `lib/`. | No wildcard support. | Missing |
| **JARs in -cp** | individual `.jar` files can be entries in the path. | JARs only supported via the `-jar` entrypoint. | Missing |
| **Env Variable** | Checks `CLASSPATH` if `-cp` is missing. | Ignores `CLASSPATH`. | Missing |
| **Default** | Defaults to `.` if no path is specified. | Defaults to `.` plus several relative fallbacks. | Divergent |

## 2. Implementation Roadmap

- [x] **Task 1: CLASSPATH Environment Variable Support**
  - Read `CLASSPATH` environment variable if the command line argument is missing.
- [x] **Task 2: Separating Bootstrap and Application Search Paths**
  - Create a dedicated `m_pBootstrapSearchPathCollection` for standard library classes.
- [ ] **Task 3: Individual JAR Support in Classpath**
  - Allow `.jar` files to be listed in the classpath string.
  - Update `FileLoader` or create a `ZipLoader` to probe these archives.
- [ ] **Task 4: Classpath Wildcard Expansion**
  - Implement expansion of `*` to all JAR files within a directory during initialization.
- [ ] **Task 5: Cleanup Convenience Concessions**
  - Optionally remove implicit `classpath/` subfolder probing once Bootstrap paths are correctly isolated.
