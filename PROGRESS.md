# Portage Index progress

## 2026-12-23 — Requirements and research

No application changes or full scans. See prompt.md for the backlog and decisions.

- Inspected installed pkgcheck 0.10.49 network checks. They contact third-party URLs from ebuilds and metadata. Keep network probes alongside ordinary checks on every refresh, with a separate schedule for network work. Existing sync checks cover repository sources and feeds.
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

### Incremental network checks (proposal, untested)

- Compare Git and Mercurial revisions with the last successful network scan. src/sync/history.cpp already reads revisions for date tracking. Keep the network checkpoint separate so failed probes remain eligible for retry. For CVS and rsync compare relevant file content.
- Prioritize changed packages on refresh. A whole-overlay scan on every Gentoo commit could repeat most requests. Account for metadata, eclass and master changes, deleted packages, rewritten history and scanner configuration changes.
- The initial scan may span several days while ordinary indexing continues. Retain prior findings and display their age in Issues during transient failures. Periodically revisit unchanged URLs in small batches. Honor Retry-After, back off on 429 responses and avoid reporting rate limits as dead links.
- Verify pkgcheck's targeting, caching and concurrency controls before selecting an implementation. Measure per-host request counts and refresh time. No network scans performed.

The parser already exposes per-ebuild updated separately from package-wide last_updated. Use the former for overlay ordering. No tracked .clang-tidy file was found.

### 2026-12-23 — pkgcheck 0.10.49 localhost benchmark

Tested 12 synthetic packages with two versions each, six distinct HTTP homepages shared across packages, and a 50 ms server delay. Two URLs each returned 200, 404 and 429. Network runs used `pkgcheck scan --config false --repo REPO -j1 -t TASKS -R JsonStream --net --timeout 2 -c HomepageUrlCheck`. Ordinary runs omitted the network and check selection options. No external traffic or production data. Timings are individual observations including startup.

| Run | HTTP requests | Peak concurrent requests | Elapsed |
|---|---:|---:|---:|
| Full, two tasks | 6 | 2 | 483 ms |
| Immediate repeat, two tasks | 6 | 2 | 449 ms |
| Full, four tasks | 6 | 4 | 398 ms |
| Single package, one task | 1 | 1 | 333 ms |
| Ordinary full scan | 0 | 0 | 299 ms |
| Ordinary single package | 0 | 0 | 249 ms |

- Each full homepage pass requested each distinct URL once. The next invocation repeated all requests, including 429 responses with Retry-After of five seconds. All concurrent requests could reach one host. The task setting alone cannot enforce a per-host request rate.
- Both 404 and 429 appeared as DeadUrl. Preserve previous results on throttling and defer retries. The observed JSON message included the status but no retry header. Verify how to access response headers before promising exact Retry-After handling.
- Batch changed package atoms in a single invocation to share URL checks and startup cost. Start conservatively with one network worker and two tasks total. Measure actual host traffic before increasing parallelism. Other network checks and production throughput remain untested.
- An initial fixture lacking Manifests produced partial output followed by a scan error. Validate completion before replacing a prior report.

### 2026-12-23 — Incremental homepage scan comparison

Repeated the localhost experiment with 404, 429 and 503 responses. Compared sorted JsonStream records for six packages sharing three URLs. All three approaches produced identical findings for those packages.

| Selection | Elapsed | Requests | Findings across the selection |
|---|---:|---:|---:|
| Full repository (12 packages) | 489 ms | 6 | 12 |
| Six package atoms together | 380 ms | 3 | 6 |
| Six individual invocations combined | 1,989 ms | 6 | 6 |

- A comment-only ebuild edit prompted another request when the package was targeted. Replacing its homepage with a healthy URL cleared the finding for that package. Another package sharing the original URL retained its finding in the next full scan.
- With two versions in the same slot, the full and package-level HomepageUrlCheck runs checked only version 2. Targeting both exact atoms together checked both distinct URLs and reported the failing version 1. Three exact atoms sharing one failing URL produced one request and three version-specific findings.
- HTTP 503 and a read timeout both produced DeadUrl with exit status zero, like HTTP 429. Inspect individual results for temporary failures. Retain prior results only for the same URL and association, and remove obsolete links after successful updates.
- Recommendation for parity with default full scans: batch package atoms and refresh the whole affected package's homepage findings. If complete version coverage is desired, batch exact version atoms and use that scope consistently for initial and incremental scans. This test covers HomepageUrlCheck only. Single-run local timings do not predict production throughput.
