# Portage Index progress

## 2026-12-23 — Requirements and research

No application changes or full scans. See prompt.md for the backlog and decisions.

- Inspected installed pkgcheck 0.10.49 network checks. They contact third-party URLs from ebuilds and metadata. Measure request volume, timeouts and runtime in an isolated pilot before selecting a schedule.
- [GitHub runner specifications](https://docs.github.com/en/actions/reference/runners/github-hosted-runners) list 14 GB SSD for standard public Ubuntu runners. [Actions billing](https://docs.github.com/en/billing/concepts/product-billing/github-actions) lists 10 GB included cache per repository and $0.07 per extra GB-month. Measure compressed cache and peak working space separately. No spending approved.
- Local Quill headers include three trace levels, notice and none. Backtrace is internal.
- Current C++ builder and runtime use Debian trixie. Before switching, verify GCC 16 binary package availability for the selected Gentoo profile, Conan dependencies, standard library and glibc runtime compatibility, and effective hardening flags. No builder tested yet.
