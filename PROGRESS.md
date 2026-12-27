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

## 2026-12-23 — Research conclusions before implementation

### All-version scanning (#7)

The requested scope includes every version and live ebuild. A second localhost fixture with one package, versions 1, 2 and 9999, distinct homepage and source URLs per version and a shared metadata bugs-to URL reproduced the following behavior under pkgcheck 0.10.49. Every URL returned 404.

| Targets and checks | Homepage | Source | Metadata |
|---|---:|---:|---:|
| Whole repo or package, all three checks | 1 | 1 | 1 |
| Three exact version atoms, all three checks | 3 | 3 | 0 |
| Package atom, MetadataUrlCheck alone | 0 | 0 | 1 |

Exact atoms plus MetadataUrlCheck alone returned exit 2 with no matching checks. An absent exact version in a combined run returned success with zero requests. Validate expected targets against the scan inventory before replacing findings.

1. Keep normal offline repository checks on each refresh. Retain repository, category and package diagnostics. Compare version coverage per check before adding any supplementary offline pass.
2. Batch exact version atoms per overlay for HomepageUrlCheck and FetchablesUrlCheck. Use package atoms for MetadataUrlCheck. Test PyPIAttestationAvailableCheck separately before enabling it in the appropriate scope. No external package URLs were probed.
3. Persist network results independently of publication. Include source, repository, package, version where applicable, check, URL, timestamps and last successful revision. Reconcile removals after a successful scan. Retain prior findings on transient failure. Avoid giving an old finding to a new URL.
4. Isolate scans from credentials, private destinations and deployment jobs. Use bounded batches with backoff and separate a host's rate-limit responses from broken URLs. The CLI alone did not demonstrate a per-host limiter. Verify a network policy or a supported request hook before enabling high concurrency.
5. The same offline fixture emitted raw structured fields in JsonStream and severity plus human-readable descriptions in JsonReporter. Test a single reporter adapter that exposes both. Preserve all findings and sanitize public excerpts. Measure report size and search latency because the current web process holds the complete report in memory and scans it for issue filters.

### Build and diagnostics (#1, #19, #38–40)

- The [Gentoo hardened binhost](https://distfiles.gentoo.org/releases/amd64/binpackages/23.0/x86-64_hardened/sys-devel/gcc/) listed two GCC 16.2.1_p20260926 packages at 122 MiB each. [Gentoo image sources](https://github.com/gentoo/gentoo-docker-images) list an amd64 hardened OpenRC stage. Verify the actual image digest, profile, package signatures, USE compatibility, Conan compiler settings and runtime libraries together in a pilot. Keep the third-party Typesense service separate.
- A local Gentoo GCC 15.3 C++23 test executable built with -O2 -fhardened showed PIE, GNU_RELRO, BIND_NOW, _GLIBCXX_ASSERTIONS and effective fortification level 3. The compiler already set level 2 and warned about redefinition. Check the target compiler's defaults before enforcing warnings. [GCC 16 hardening options](https://gcc.gnu.org/onlinedocs/gcc-16.1.0/gcc/Instrumentation-Options.html) can be affected by explicit build flags. Verify production binaries and dependency builds. This was not a GCC 16 image test.
- A local microbenchmark used a million shuffled integer inputs, non-inlined functions, std::runtime_error versus std::expected<int,int>, seven runs and no stack capture or logging. Median milliseconds follow. These figures describe a tiny synthetic operation and cannot predict request latency.

| Failure rate | Throw and catch | Expected |
|---|---:|---:|
| 0% | 0.418 | 0.632 |
| 0.1% | 1.070 | 0.632 |
| 1% | 6.868 | 0.630 |
| 10% | 64.687 | 0.633 |

- Prefer explicit results for routine outcomes. Capture exceptional failures once at a handling boundary and distinguish a fallback catch-site trace from a throw-site trace. [Boost 1.88 guidance](https://www.boost.org/doc/libs/1_88_0/doc/html/stacktrace/getting_started.html) describes extra memory use. Test a real throw through Corral and a process boundary failure, with symbols, before depending on stack recovery. Initialize Quill before exception-prone work in each executable. The current sync target does not link gpo_logging.
- Scope warnings to project targets. Keep the agreed advisory categories separate from required Clippy pedantic checks. Check that release Quill builds retain selectable trace levels.

### Data and interface

- #3 The existing query groups by atom with group_limit=1. Raising that limit alone can return several versions of one overlay. Keep page ordering and counts, then batch a second lookup restricted to the visible atoms under the identical filters. Group by atom and repo, select the maximum matching updated timestamp, and page through all groups. Index updated for sorting. Test text matching, overflow, unknown dates, live versions and tied dates. [Typesense grouping](https://typesense.org/docs/30.2/api/search.html) and [multi-search limits](https://typesense.org/docs/30.2/api/federated-multi-search.html).
- #6 Cache archive status by canonical hosting project. Unknown status must remain distinguishable from a negative answer. [GitHub limits](https://docs.github.com/en/rest/using-the-rest-api/rate-limits-for-the-rest-api) allow 60 unauthenticated requests per hour and typically 5,000 with personal authentication. Use a staggered queue, provider-specific clients and optional credentials scoped to known provider origins. [GitHub repository API](https://docs.github.com/en/rest/repos/repos) and [GitLab projects](https://docs.gitlab.com/api/projects/). Verify Codeberg support separately. Include token setup links when implementing each provider.
- #11 [GLEP 68](https://www.gentoo.org/glep/glep-0068.html) allows localized USE descriptions and version restrictions on package descriptions, maintainers and individual flags. Parse once per file, preserve mixed text and apply restrictions per ebuild with existing package version semantics. Count votes once per file per description and language.
- #23 Validate exact names against a complete publication-specific dictionary. The top 64 returned facets are incomplete. Keep invalid names distinct from valid filters with an empty intersection.
- #24 The [Gentoo news mirror](https://github.com/gentoo/gentoo-news) master tree contained 120 item directories at the root plus README. The earliest visible directory was dated 2017-04-10. The current reader expects metadata/news and stops after the first usable translation. Accept the external root and retain translations, author, date and conditions under one overlay/item identity. Follow [GLEP 42](https://www.gentoo.org/glep/glep-0042.html) and preserve [upstream attribution and license information](https://github.com/gentoo/gentoo-news/blob/master/README). Completeness of older items remains unverified.

### Hosting, refresh and deployment (#12, #19, #32, #33, #41)

**Recommendation.** Keep production refresh and deployment manual for now. Pilot a manually triggered full-data release test before committing to recurring GitHub work or a smaller VPS. No infrastructure was changed.

- [Standard public Ubuntu runners](https://docs.github.com/en/actions/reference/runners/github-hosted-runners) have 4 CPUs, 16 GB RAM and 14 GB SSD. [Hosted jobs](https://docs.github.com/en/actions/reference/limits) have a six-hour limit. [Actions caches](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching) are immutable, share a 10 GB default budget and are evicted after seven days without access. Two complete 7 GB generations would exceed the budget. A cache miss must remain recoverable. Keep the software testing and release use case distinct from continuous production data processing when evaluating [GitHub's terms](https://docs.github.com/en/site-policy/github-terms/github-terms-for-additional-products-and-features).
- A local synthetic two-commit repository restored from a base bundle and incremental bundle passed git bundle verify and git fsck, with identical HEAD. The clone lacked .git/gpo-source. src/sync/git.cpp requires that identity marker and a non-shallow clone. Preserve the guard. Validate restored data, provenance, source URL and profiles inside managed storage before reuse. Rebuild a base when prerequisites disappear. Benchmark rolling shards before trying heavier compression.
- Start with one parser invocation if disk allows. For split jobs the parser must retain master dependencies and recompute global version rank, alphabetical rank, first_seen and last_updated. Concatenating per-job JSONL would silently break ranking and dates. Compare output with a single scan on identical revisions. Avoid attaching deployment secrets to untrusted scans.
- Measure compressed and restored bytes per overlay, peak working disk including Docker and caches, elapsed time, memory, output transfer and Typesense import peak with old and new collections. The full 456-overlay population is unavailable here. The earlier sample cannot establish a 7 GB fit. [Typesense's sizing guide](https://typesense.org/docs/guide/system-requirements.html) bases estimates on indexed fields. Retain the current VPS until measured import and serving peaks justify a cheaper one.
- The web process loads registry.json and issues.json at startup. Ebuild source comes from Typesense. A serving host could receive validated packages.jsonl for import plus matching registry and issue snapshots without the repository volume. Keep snapshots generation-specific. Instrument request p50/p95/p99 by route, Typesense round trips and search time, rendering, and response size. Current HTML requests overlap publication time, search and any alternative facet lookups. A 19 ms mixed mean cannot identify the bottleneck.
- Keep host nginx. No additional Compose proxy is needed for the current single host. Test the candidate web process against its own collection and matching snapshot on a second loopback port. Run end-to-end checks before switching upstreams. Retain the previous generation through a rollback window if capacity allows. The current indexer immediately attempts to delete the previous collection. Running two web containers against the same switched alias alone would not ensure consistency. A [protected deployment environment](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments) can gate promotion after an all-overlay test.
- For planned downtime serve a local maintenance response with HTTP 503 and Retry-After. Preserve JSON errors for APIs and distinguish unplanned outages in monitoring. [nginx error_page](https://nginx.org/en/docs/http/ngx_http_core_module.html#error_page) and [proxy settings](https://nginx.org/en/docs/http/ngx_http_proxy_module.html#proxy_intercept_errors).
- #41 The checkout differs from the original handoff. src/main.cpp queries the alias on each sitemap request and builds an in-memory export on collection changes. Robots is generated locally. Consider short, exact-path [nginx caching](https://nginx.org/en/docs/http/ngx_http_proxy_module.html#proxy_cache_use_stale) only after measuring traffic. Cache successful GET/HEAD responses, invalidate related pages together on publication and avoid caching errors. No crawler audit performed.

### Suggested implementation order

1. Shared logging, sync diagnostics and release identity. Establish compiler checks and a separate toolchain pilot.
2. Registry and news data, package metadata, exact filter validation and overlay summaries with plain HTML and JS tests.
3. Offline pkgcheck inclusion, then bounded all-version and package-level network jobs with stale-state tests.
4. Full-data release pilot and performance measurements. Decide hosting and deployment only from those results.

No full-data release test, production network scan, remote workflow, paid resource, or container migration has been performed.

## Implementation

- #1 Shared Quill configuration for web, sync and index. Sync attempts, probes, retries, failures and durations are visible by default. Added service-level overrides and transport assertions. Compose and refresh tests passed.
- #2, #14, #15 Release identity and Gentoo links in the footer, updated news label and Compose release build script.
- #17, #22, #42 Merged scrollable filters, small package expansion and copy controls. Verified sort, collapse, expansion, clipboard content and feedback in an isolated jsdom test.
- #34 Internal overlay shortcuts and exact auto-expanded overlay entries. CTest passed.
- #39 Split scanner parsing, reporting and output steps. Enforce pedantic Clippy during Docker builds. Local Clippy, formatting and all 15 Rust tests passed with local IPC enabled.
- #38 and part of #40 Compiler warnings, advisory clang-tidy configuration and CI builds for sanitizer tests. CTest passed in optimized and ASan/UBSan builds. GCC 16 and the Gentoo container migration are pending.
- #35 Owner contacts, original highlighted registry definitions and alternate custom source fields. Native fixture pipeline and all 26 HTTP tests passed with Typesense 30.2.
- #3, #18 Matching overlay ordering with keyboard and hover details, plus locally embedded category icons. CTest and the 27-test HTTP suite passed.
- #23 Published exact-name dictionaries and JS suggestions. All 28 HTTP tests and CTest passed. Refresh the scanner report to enable validation on existing installations.
- #24 Added a dedicated Gentoo archive import with stale cache, per-item pages, translations and sidebar. The local Git archive fixture and all 28 HTTP tests passed. No live archive sync was run.
- #11 and #11b Read localized GLEP 68 metadata, restrict package details by version, and aggregate votes per file. Pedantic Clippy, 16 Rust tests, CTest and 29 HTTP tests passed.

### 2026-12-24 — #6 maintenance tags

Added independent calendar-year and archive markers, intersection and exclusion filters, and anonymous public project lookups with persistent host budgets. CTest passed including anniversary and combined-tag checks. All 30 HTTP tests passed with local Git dates. The fixture registry skips external archive APIs, so live provider responses and quotas remain unverified.

### 2026-12-24 — #7 issue sources

Added per-diagnostic attribution and path-specific source filters. App checks such as KEYWORDS conflicts remain internal even when pkgcraft parsed the package. CTest, Clippy, 16 Rust tests and 31 fixture HTTP tests passed. The ordinary pkgcheck fixture emitted 11 diagnostics before exiting with an error on a missing Manifest. Preserve partial output and report incomplete scans separately.

### 2026-12-24 — #7 offline pkgcheck

Compose runs pkgcheck 0.10.49 without networking after the parser. The first CLI test picked up default Gentoo profiles and reported dev-libs/ink missing. An isolated pkgcore config bound to the fixture Gentoo tree removed the spurious finding. The final fixture run retained 16 findings and one incomplete-scan warning alongside seven existing diagnostics. All 31 HTTP tests passed including the pkgcheck source filter. Compose argument tests, refresh script tests and Compose validation passed. Docker image builds and a full-scale scan remain untested. Network work remains open.

### 2026-12-24 — Routine C++ results

Moved path decoding, filter parsing, request planning and vocabulary validation to std::expected. Switched subprocess pipes to Corral's asio_nothrow_awaitable for normal EOF. CTest and the 31 HTTP tests passed with offline pkgcheck enabled.

### 2026-12-24 — Exception diagnostics

Conan libbacktrace/cci.20210118 built libbacktrace.a and both headers. Linked Boost 1.88 stacktrace_backtrace and stacktrace_from_exception. The latter requires pulling its interposer from the static archive on Linux. Traces go to stderr with the handler location and an explicit throw-site or catch-site label. The release build passed CTest including an invalid sync option test. The loopback pipeline logged 11 throw-site traces from fixture failures and passed 31 HTTP tests. No replacement Conan recipe was needed.

### 2026-12-24 — #40 hardened container stages

Pinned Gentoo hardened amd64 stage3 and Portage digests. The official hardened Packages index lists GCC 16 with hardened, CET, PIE, SSP and sanitize support. Checked the rustup checksum, Dockerfile shell syntax, Compose config, job argument tests and local binary startup probes. The native GCC 15 fixture suite passed 31 HTTP tests with generation enabled and disabled. Docker builds and container smoke tests remain unverified. A daemon build would write outside the checkout.

### 2026-12-24 — #7 post-publication network QA

The separate worker reads the staged package inventory after indexing. It batches exact versions, checks package metadata separately, and writes a persistent volume for the next snapshot. Defaults are 256 packages per refresh and groups of 32. The internal checks network only connects the worker and its egress proxy. The proxy uses checked numeric IPv4 destinations and paces connections per host and address. The tests use no public package URLs.

Three network QA tests passed. Ordinary checks covered 1, 2 and 9999 without requests. Network checks produced six version findings and one metadata finding. Repeats skipped unchanged inputs, HTTP 429 retained old dates, changed input retired old findings, and the proxy rejected loopback HTTP and CONNECT. A separate local integration run rendered a cached issue with its original date and passed 31 HTTP tests. Compose configuration and refresh ordering passed. Sanitized CTest passed both tests outside ptrace. Production-scale throughput, live provider behavior, Docker builds and container networking remain unverified.

### Overlay definitions, selection and package labels

The catalog uses Overlay for the domain type and keeps repo keys in public URLs and snapshots. Custom overlays support per-source transports, owner nicknames and email lists. Explicit HTTP(S) homepage schemes are required. GPO_REPOS selects entries from both registries. Combined annotations are excluded from clipboard output. Partial metadata links now target the exact overlay and version. Both CTests and 31 fixture HTTP tests passed. A DOM check compared four copied entries with their XML or JSON sources.

### Process handling and owner aliases

Added multiple owner nicknames and verified the edited custom file with --list. GPO_REPOS selection covered an omitted custom overlay, explicit selection and all. Process launch, exit, drain, timeout and wait errors now propagate as results through sync, probes, news and history. Per-operation Quill trace_l2 loggers record pipe reads. Exception messages appear alongside frames. CTest, all 31 HTTP tests, clipboard comparisons, process timeout and cancellation tests, Compose checks and refresh ordering passed. The full external transport matrix was not run.

### Limit probes to the requested overlays

Source probes, feed checks and hosting archive lookups use the checkout selection, including Gentoo and requested overlays whose checkout failed. Unselected entries stay listed with unchecked URLs and produce no feed issues. Verified explicit and all selections, both CTests and 31 fixture HTTP tests. A fake downloader verified archive request selection and cache reuse without contacting providers.

### pkgcheck maintainer role compatibility

Reproduced the maintainer-and-proxy KeyError in 0.10.49 with the metadata schema shipped by pkgcore 0.12.51. The same fixture completed under 0.10.50. Updated the Docker pin and checked for the expected ProxyWithoutProxied finding so a schema rejection cannot silently bypass the regression. All three local QA tests passed.

### Issues overlay sidebar

Added overlay selection and exclusion links with counts ordered by frequency. Counts follow the other filters and keep alternative overlays visible when one is selected. Both native tests and all 32 HTTP smoke tests passed.

### Shared filter styling

Issues and News share the Packages filter panel, mobile toggle and expandable overlay list. Maintenance uses the compact filter rows on Issues and Overlays. Both native tests, DOM checks and 33 HTTP tests passed.

### Overlay URLs and Gentoo advisories

Preserve overlay URL text in definitions, copy output and sync logs. Checkout and link validation remain separate. Sync now fetches Gentoo's dedicated GLSA archive, merges IDs and falls back to cached advisories on failure. Verified 3,872 distinct IDs from 3,872 XML files in a shallow upstream checkout. Both native tests and 33 HTTP tests passed, including the offline fallback.

### Package category icons

Replaced package tile SVGs with 30 glyphs from Symbols Nerd Font v3.4.0, subset with FontTools and embedded as a 4,264-byte WOFF2. Verified CSS glyph coverage, both native tests and 34 HTTP tests.

### Category directory icons

Categories now reuse the Packages tiles. Verified category glyphs, descriptions and absence of tiles on USE flags in the HTTP suite.

### Browser font loading

Allowed same-origin fonts in the Content Security Policy. Verified visible glyphs on Packages and Categories in headless Firefox and added policy checks to the HTTP suite.

### Overlay category icon coverage

Expanded the shared font to 151 glyphs across 251 category and family mappings. Verified the mapping against CSS and the WOFF2 character map. Reviewed the glyph gallery and both fixture pages in Firefox. Both native tests and 34 HTTP tests passed.

### Search ranking and versioned atoms

Search uses exact name priority and relevance unless a sort was requested. Added a version field to the index and tested qualified ebuild queries, revisions, filters and provider lookup. Native tests and 35 HTTP tests passed.

### Issue causes by source

Split cause counts by reporting source and added twelve pkgcheck groups. Verified the classifier, native tests and 35 HTTP tests. A separate local fixture placed dev-build/cmake first among 13 matches and returned exactly one hit for media-libs/gst-plugins-base-1.28.10::gentoo.

### Color category icons

Bundled 71 Noto Color Emoji glyphs and 80 Nerd Font glyphs in separate WOFF2 subsets. Checked the full gallery and fixture pages in Firefox. Both native tests and 35 HTTP tests passed. Rebuild with scripts/subset_icons.py using the TTF versions listed in its help and the license files.

### pkgcheck fixture coverage

Checked result names against pkgcheck 0.10.50 and added account, security, Git and version groups. Added empty Manifests to distfile-free fixtures so the scanner completes. Verified live style and maintainer filters, both native tests, all 35 HTTP tests and all four pinned QA tests.

### Persistent CI build caches

Separated the Gentoo LLVM stage from application inputs. GitHub Actions now exports LLVM and runtime layers to separate BuildKit caches, loads the application under all six Compose tags and reuses the layers in sanitizer and lint checks. Verified workflow YAML, shell syntax, stage dependencies, Compose tags, settings and refresh behavior locally. Cold and warm builds on a GitHub runner remain unverified.

### Expected sync HTTP failures

The downloader returns Status and Result values for ordinary HTTP, redirect, DNS, proxy, TLS and timeout failures. Feed diagnostics retain the HTTP code. Verified a feed 404 without exception logging, TLS verification, connection and transfer timeouts, redirects and registry preservation against loopback servers. Both native tests and 35 HTTP tests passed. The full transport suite subsequently passed with the installed Mercurial and CVS clients and a checksum-verified Debian CVS 1.12.13 server under `./tmp`. The installed CVS 1.12.12 is client-only.

### Archive API rate limiting

Paced GitLab.com archive requests and recorded per-host cooldowns from numeric server retry and reset headers. Simulated exhausted quotas, HTTP 429 responses, cache restoration and host isolation in unit tests. Both native tests and the full loopback transport suite passed. No live project API quota was consumed for verification.

### pkgcheck overlay masters and termination diagnostics

Registered selected master chains for offline and network checks. Tested a 2xsaiko fixture with Gentoo and guru, and rejection of an unselected guru checkout. Gentoo's offline timeout defaults to 7200 seconds and large offline reports spool to the output volume. Timeout and external SIGKILL tests, six QA checks, Compose tests and 35 HTTP tests passed. The original -9 log cannot establish whether the old deadline or an external kill ended the live scan.

### CVS server support in CI

Enabled the Gentoo CVS server USE flag only for CI and added a build-time pserver capability check. Verified the probe against client-only and server-capable binaries, Compose settings and the complete local transport suite with a client/server CVS binary. The Gentoo image build awaits CI.

### Offline pkgcheck after publication

Compose now starts low-priority offline QA after import. Issues accepts the
current snapshot's findings on refresh. Reproduced the missing Manifest crash
with pkgcheck 0.10.50 and verified a bounded retry preserves MissingManifest
and reports skipped collision coverage. Both native fixture modes passed 35
HTTP tests each. Eight QA tests, two C++ tests, Compose configuration and
refresh ordering passed. Full VPS timing remains unmeasured.

### Gentoo CI offline QA settings

Adopted stable and development profiles, PerlCheck, strict sandboxing and
persistent pkgcheck caches from repo-mirror-ci b3645cf. Complete findings
can be reused for seven days on unchanged clean Git trees with unchanged
masters. Kept single-worker JSON scans and the separate network pass.
Verified nine QA tests, Compose and refresh checks, 35 native HTTP tests,
and identical findings across two real fixture passes with pkgcheck 0.10.50
and Gentoo::PerlMod::Version v0.8.1. Container build and VPS timing pending.

### Live pagination and reversible package sorting

Page and sort links use the existing negotiated JSON fragment response,
including on ebuild detail pages. Plain GET links still render full HTML.
Added reverse directions for name, first appearance, update date and relevance.
Verified both C++ tests, 36 HTTP tests and nine QA tests. A local jsdom run
exercised page navigation, sorting, Back, Forward and typing after sorting
against the fixture server. No interactive browser or w3m run.

### Consistent category URLs

Directory links, breadcrumbs and sitemap entries now support category names
without hyphens. Reserved names use /browse/category/<name>. Verified /any
and /browse/category/about against a temporary Typesense fixture including
canonical tags and sitemap membership. Both C++ tests and 36 HTTP tests passed.

### Full-history compression benchmark

Added scripts/benchmark_history.py for a separate all-overlay gpo-sync run
and resumable, verified Git bundle comparisons. Native fixture runs covered
both Git object formats, two bundle modes and seven compression settings.
On the 85,331-object stefantalpalaru sample, single-thread plzip -9 produced
19,692,093 bytes from the regular bundle and 8,112,429 after repacking with
Git compression disabled. A full production run remains unmeasured.

### Issues filters and offline QA deadlines

The Issues overlay sidebar accepts exact names and comma-separated exclusions.
Suggestions include failed checkouts. pkgcheck filters use individual result
names and reported severities from the existing diagnostics. Old grouped URLs
still resolve. Removed the 1,800-second deadline for non-Gentoo offline scans.
Gentoo and network limits remain separate. Both C++ tests, nine QA tests,
36 HTTP tests and fixture DOM checks passed. No full GURU run.

### Issues severity filter

Added severity counts, selection and exclusions for reported levels. Verified
combinations with overlays and exact pkgcheck causes, including empty results.
Two C++ tests, nine QA tests, 36 HTTP tests and fixture DOM checks passed.
