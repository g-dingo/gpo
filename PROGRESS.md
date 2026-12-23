# Portage Index progress

## 2026-12-23 — Requirements and research

No application changes or full scans. See prompt.md for the backlog and decisions.

- Inspected installed pkgcheck 0.10.49 network checks. They contact third-party URLs from ebuilds and metadata. Skip these extra probes and run offline checks every refresh. Existing sync checks cover repository sources and feeds.
- [GitHub runner specifications](https://docs.github.com/en/actions/reference/runners/github-hosted-runners) list 14 GB SSD for standard public Ubuntu runners. [Actions billing](https://docs.github.com/en/billing/concepts/product-billing/github-actions) lists 10 GB included cache per repository and $0.07 per extra GB-month. Measure compressed cache and peak working space separately. No spending approved.
- Local Quill headers include three trace levels, notice and none. Backtrace is internal.
- Current C++ builder and runtime use Debian trixie. Before switching, verify GCC 16 binary package availability for the selected Gentoo profile, Conan dependencies, standard library and glibc runtime compatibility, and effective hardening flags. No builder tested yet.

### Git history cache sample

Measured local non-shallow clones. Each row compares the byte count of concatenated Git object pack files with the same stream through `zstd -3 -T2`. Excludes indexes, refs, working trees and loose objects. Snapshot dates are local HEAD dates.

| Repository | Date | Pack bytes | zstd bytes |
|---|---|---:|---:|
| Gentoo | 2026-11-01 | 2,409,444,464 | 2,309,535,371 |
| GURU | 2026-07-15 | 103,908,419 | 101,450,113 |
| tatsh-overlay | 2025-07-03 | 24,331,823 | 23,087,757 |
| stefantalpalaru-overlay | 2025-08-17 | 13,212,802 | 12,265,309 |

ZPAQ method 3 with two threads produced 101,113,117 bytes on GURU. Gentoo's complete pack directory including indexes through tar and zstd was 2,673,901,261 bytes. These samples do not establish the size of all production clones. Benchmark restorable bare repositories or Git bundles across the full selection before choosing cache layout. Include peak disk space and cache turnover.

### C++ diagnostics

Verified [Gyou master](https://github.com/Arniiiii/gyou/tree/61c44262f42d06113b137da939f67bf8064c39c0) against the remote. Reviewed cmake/warnings.cmake, CMakeLists.txt, main.cpp and include/gyou/utils. Start with target-scoped conversion, shadowing, format and GCC logic warnings. Keep traces in operator logs. Use the stored trace for contextual exceptions and test from_current_exception for ordinary exceptions.

Built the Conan Center recipe at 7fc80e7d9 for libbacktrace/cci.20210118 in an isolated Linux cache with the checksum-verified source supplied via a local file URL. The package contained lib/libbacktrace.a. Its CMake test linked that exact archive and ran successfully. No custom recipe justified yet.

GPO disables Stacktrace. The cached Boost recipe connects stacktrace_backtrace to libbacktrace::libbacktrace when enabled. Gyou links stacktrace_from_exception and raw backtrace. Test both Boost components together on the target architecture with symbols before relying on throw-site traces. Full Boost integration remains untested.
