Read and README.md carefully. This project was previously developed in another ChatGPT conversation. Familiarize yourself with the existing codebase, architecture, previous decisions and requirements. Preserve all existing functionality. Summarize your understanding before making any changes.

CODEX_HANDOFF.md
```markdown
# Portage Index development handoff

This is a summary of the original project conversation through December 2026. It accompanies the source snapshot in `portage-index.zip`. If this file is added to a newer checkout, compare the code, README and local changes before relying on snapshot details. The features below were already implemented in the snapshot. Treat the user's next request as the active task.

## What we are building

An unofficial Gentoo package and overlay browser inspired by GPO, backed by Typesense. Keep the project's interface, logs, code comments and documentation in English. The user also discusses development in Russian. The initial reference to Node.js was corrected. Every page and filter should work without JavaScript, including in w3m. Optional JavaScript adds instant search and richer controls.

## Architecture and decisions

- Use C++23, CMake and Conan 2. The local Corral recipe in `conan_local_packages/corral` was adapted from Arniiiii/gyou. Keep dependency resolution in Conan. Use Glaze with typed structs for JSON, pugixml for XML and the static Quill logging library with `QUILL_LOG_*` macros for console and file access logs.
- `src/sync/` handles repository discovery, downloads and history. Each sync refreshes the Layman XML from Gentoo's api-gentoo-org repository and merges `custom-overlays.json`. The selection comes from `GPO_REPOS`. Gentoo is always included. The default also includes GURU.
- Prefer full anonymous Git clones. Reuse managed checkouts and follow upstream even after force pushes. Keep this reset behavior confined to managed data. Probe alternate URLs and fall back when necessary. Support Git over HTTPS, HTTP and git://, Mercurial, CVS and optional rsync. Preserve explicit HTTP and verify TLS for HTTPS. Distinguish skipped SSH sources from failed probes.
- Use bounded Corral workers on Boost.Asio, Beast for HTTP with redirects and Boost.Process for clients. Race operations against `corral::sleepFor` with `corral::anyOf`. Drain stdout and stderr together to EOF before waiting for process exit. Preserve process-group cleanup on cancellation and client-specific stall detection.
- `parser/` is the Rust scanner with pkgcraft and Rayon. Keep independent ebuild parsing parallel and permissive. Report errors and keyword conflicts with safe public excerpts in Issues. Metadata generation can execute ebuild code. Use `GPO_GENERATE=0` for untrusted inputs.
- `src/main.cpp`, `src/index.cpp` and `src/seo.cpp` publish the index and sitemap. `src/http.cpp`, `src/query.cpp`, `src/html.cpp` and `web/` implement HTTP responses, queries, server-rendered pages and optional live search.

## Behavior worth preserving

- Packages and searches default to the newest first appearance of each category/name across all indexed overlays, including deleted versions when history permits. Show last update separately. Filtering by overlay keeps both global dates. Git and Mercurial use history. CVS and rsync use file mtimes. Unknown dates follow dated results and future dates go last. The old Newest route redirects to Packages sorted by update time.
- All positive filters must match the same ebuild. Support multiple required architectures, stable, testing and disabled keywords, and exclusions covering all three forms. Keep the plain HTML controls usable. The JS version updates results while typing and puts Reset before the active filters.
- Keep package and ebuild totals, expandable versions, overlay search links alongside external links, and filter-preserving pagination. Show source and feed status on overlay rows. Expand rows for URLs, the source used and diagnostics. Show a short reason for listed-only overlays. Include news from overlays and affected and unaffected version ranges on GLSAs.

## Last batch of fixes

1. A request to `/sitemap.xml` previously timed out on a large Typesense query. The indexer now generates the XML once per publication and atomically switches the sitemap under `/output/sitemaps` after the collection alias changes. Web streams it from disk, including while Typesense is offline. Preserve the last successful sitemap on import failure. Split at 50,000 URLs or 50 MiB. Keep URLs with query strings out of the sitemap and mark them noindex.
2. Ascending and descending order apply across the full result set. Changing direction preserves filters and resets pagination. See `sort` and `order` in the README.
3. Issues has a repository sidebar with inclusion and exclusion alongside the other issue filters.
4. If Gentoo's `metadata/glsa` lacks usable advisories, sync uses `https://anongit.gentoo.org/git/data/glsa.git` in `/state/glsa`. On failure keep previous advisories with a stale warning, or explain that data is unavailable. Check sync logs if the page appears empty.

## Running and checking changes

Use the README for configuration and exact test commands. From the project root, a normal deployment uses `docker compose up --build -d`. The initial full clones can be large. Open http://127.0.0.1:8080/ after import. `sh scripts/refresh.sh` runs sync, scan and index, then restarts web. Keep existing volumes, local settings and custom overlays. Set the same `GPO_PUBLIC_URL` for index and web. An upgrade needs a successful index run to populate the sitemap.

Start with `python3 tests/compose.py`, `sh tests/refresh.sh` and `docker compose config --quiet` where available. See `.github/workflows/ci.yml` for CTest, Cargo, local transport tests, fixture repositories, real Typesense, HTTP smoke tests and offline sitemap checks. Use isolated fixtures for tests that replace data.

Earlier testing exercised native builds, local repositories, HTTP, browser and w3m flows, large sitemaps and local advisory data. The previous environment lacked a Docker daemon and had a certificate trust problem reaching the live GLSA source. Verify those paths in the target environment before claiming a live deployment. Keep TLS verification enabled.
```


## Clarifications and scope

These decisions take precedence over the original numbered notes below. Leave commented items alone. Maintain this file and mark completed items in the corresponding commits. Track research and implementation in PROGRESS.md.

### Interface

- #2, #15 Show the deployed commit date and short hash linked to https://github.com/g-dingo/gpo alongside the existing timestamps. Move the Gentoo link to the footer.
- #3 List only overlays with ebuilds matching the current filters. Prefer two overlay names and a +N count without an expandable list. Sort overlays by the latest modification time (updated) among their matching ebuilds, including live versions equally. Show remaining names on hover over +N with keyboard access and an HTML title fallback.
- #17 Across pages, expand More into one scrollable list with the most populated options first.
- #18 Use local SVGs with emoji fallbacks for category-specific icons such as the Python logo for dev-python and a gamepad for games-*.
- #22 Count all ebuilds across all overlays when deciding whether to expand one or two automatically.
- #23 Validate exact filter values, offer a JS autocomplete dropdown while typing, require exact filter values on submission, allow free text in general search and return HTTP 400 for invalid URL filters. Preserve legitimate empty intersections.
- #14, #24 Use “Overlays' news”, add an overlay sidebar and individual pages under /news/<overlay>/<item-id> with translations, dates, authors and applicability conditions. Investigate missing Gentoo news and its archive.
- #34 Replace external overlay shortcuts in Packages, Issues and news with internal Links to the expanded overlay entry. Keep overlay filters.
- #42 Copy original source including whitespace and comments in JS-enabled browsers and briefly confirm success.

### Data and tools

- #1 Use Quill across C++ executables with per-service overrides and GPO_LOG_LEVEL (default info) supporting all user-selectable levels including trace_l3. Include attempts, probes, retries, elapsed times and failures by default.
- #6 Allow both maintenance tags simultaneously with no exemptions. Use modification time when commit history is unavailable. If optional hosting API tokens are supported, document setup and link to token creation instructions.
- #7 Include Gentoo and every indexed overlay. Run ordinary pkgcheck checks every refresh without commit checks. Cover every ebuild version including live versions. Run package-level metadata URL checks separately from exact version batches. Allow the initial network scan to span several days without delaying publication. On transient failures retain previous findings and show their age in Issues. Investigate incremental rescans and rate limits as described in PROGRESS.md. Publish all severities and distinguish pkgcheck, pkgcraft and internal diagnostics in entries and source filters. Keep findings from different tools separate even if similar.
- #11, #11b Show the supplying overlay's metadata on each ebuild with mailto links. Count each package metadata.xml once per overlay regardless of version count. Prefer official Gentoo global USE descriptions, otherwise use the most popular descriptions for flags and categories. Default to English and label fallback languages.
- #35 Show the original JSON or XML in one code block with inline source checks, feed checks, linked owner emails and sync annotations. Copy the public definition without annotations. Custom overlays use the same GPO_REPOS selection as Layman. Support a name and a list of typed url_sync sources or a single url. Optional url_homepage must include its HTTP(S) scheme. Each owner can have name, nickname, nicknames and emails.
- #38–40 Keep clang-tidy advisory, require clean Clippy including pedantic, harden production builds and limit sanitizers to development, tests and CI. Prefer hardened GCC 16. Use Gentoo images for all project stages. Trim Gentoo runtime images in place and preserve runtime compatibility. Verify official binary packages and runtime compatibility. Keep #37 deferred.
- C++ diagnostics. Enable broad relevant warnings inspired by Gyou. Keep alignment and pragma diagnostics advisory. Disregard do-while style warnings and inapplicable coroutine ownership warnings for Corral. Prefer std::expected for routine failures and std::variant with match where appropriate. Use supported library APIs, including exception-only APIs for malformed input. Do not rewrite dependencies to change their error handling. Avoid coroutine propagation macros known to trigger GCC internal compiler errors. Log a backtrace for every C++ exception, preferably from the throw site via Boost.Stacktrace and libbacktrace. Consider OmegaException for new exceptions requiring context and Gyou formatting helpers for Quill. Only add a local recipe if a packaging defect is reproduced.

### Research only

Work strictly within this checkout. Do not explore other local directories. If needed, use a Git-ignored ./tmp for research datasets. Minimize internet use from 09:00 to 22:00 UTC. From 22:00 to 09:00 UTC there is no bandwidth restriction.

- #12, #19 Investigate GitHub-hosted sync and parsing with transfer to the VPS. The repository is public. Target about 7 GB of compressed Git history within the 10 GB cache. Consider paid storage only if offloading permits a cheaper serving VPS. Exclude university infrastructure. VPS costs about €12/month with 1 vCPU, 4 GB RAM and 40 GB storage, about 23 GB used. Of 479 overlays, 23 are listed only. The 19 ms mean covers 600 complete web requests including crawlers. Measure Typesense separately.
- #28 Keep both navbar links for now.
- #32, #33, #41 Deployment stays manual with host nginx in front of Compose. Consider approval-gated deployment only if GitHub Actions handles initial sync, parsing and issue checks across all overlays before deployment. Assess staging costs, downtime, maintenance responses, proxy placement and caching before proposing changes.

## Original backlog

1. [x] Making logging of syncing better ( now is only `synced overlay_name` , add `syncing overlay_name via git via schema://link` ,  `syncing overlay_name via git via schema://link failed` , `syncing overlay_name via git just to check: via schema://link` )
2. [x] Add a date of last version (or commit date) of the deployed project at the bottom bar of website.
3. [x] If many overlays propose a package, provide a list of them instead of last overlay with link to it in "Packages" tab
<!-- 4. Checking whether `/sitemap.xml` is correct. SEO stuff. Needs running our own crawler, better a specialized software (I know a guy btw) -->
<!-- 5. Fix CI ? Probably fixed now -->
6. [x] in "Overlays" mark overlay `Probably unmaintained` (on yellowish background) if last commit date is 1 year ago. If on github or whatever it is somehow marked "archived", then `Archived` on orange-ish background-color . Adding filtering to "Overlays" and "Issues" for this. Adding marks for ebuilds from such overlays in "Packages"
7. [x] run `pkgcheck scan --commits --net --repo ./` and put some stuff into "issues" from it. Add filter in "Issues"  like "source: `pkgcraft` `pkgcheck`" . More relevant "causes" filters. Also, entry should tell from which tool the issue is.
<!-- 8. (totally out of scope, data sciency) combined bugzilla tracking? i.e. tracking issues from everything and spewing them in "packages" for specific package ? Also finding "similar" strings: package names vs issues text -->
<!-- 9. (totally out of scope, software engineering-ish) finding publicly accessible ebuilds or overlays that are not in layman at github, codeberg or gitlab. Requires deep API diving. -->
<!-- 10. (probably) relevance searching. What is relevance in the first place? -->
11. [x] parsing of `metadata.xml` to find `longdescription` and maybe some additional stuff like USE flags description and maintainer name and email. The USE flags description could be added to "USE flags" tab, the description that has most packages wins there, but for individual packages in "Packages" their own metadata.xml wins, if such exists.
11b. [x] parsing of `metadata.xml` on level of categories? Also adding categories descriptions ?
descriptions can be in multiple languages, english must be visible always, others should be somehow added on clicking on USE flag or Category entries in the "USE flags" or "Categories" tabs. I do not remember having multiple languages in `metadata.xml` for USE flags though.
12. Maybe doing somehow syncing and parsing in github CI ? that will probably make life easier (now refreshing, i.e. syncing + parsing + putting into typesense new data takes around 80 minutes on the 1-core VPS), but does github's ci supports 20+ GiB images to cache and reuse? Also, does it have enough RAM for multithreaded parsing?
<!-- 13. (totally out of scope, but interesting and data-sciency btw (matching similar names) ) scraping public security CVE trackers, finding and linking to existing packages, something like GLSA but automated. Also, if done, in "Packages" for each package it should show what versions are affected by what. -->
14. [x] Rename "Repository news" to "Overlays' news".
15. [x] Move link `gentoo.org` to the bottom bar.
<!-- 16. pkgcraft : check whether unreleased version from current master works and whether it fixed something -->
17. [x] In "Packages" clicking "more overlays" or anything that is "more ..." is kinda unpleasant. At least in JS-enabled browsers, when clicking such button, it should merge with top options that were before, so one would scroll over all options, not over not-the-ones-on-top. It is a problem not only in "Packages" btw
18. [x] Maybe more icons diversity in "Packages" ? They are great!
19. checking c++ codebase: whether using std::expected beneficiary? In terms of performance vs readability. Overall performance stuff : can typesense be fast via running on better hardware (currently every request via typesense takes 19 ms on average and this is something one may feel during testing) ? Where could we get a better hardware without me paying more for the VPS ? Does Uni Graz or TU Graz provide an option?
<!-- 20. Should crawlers be ban hammered? The meta's crawler is so f...ing dumb,  it says to not go through fucking filters, yet it does. f... them . Also Google does something weird as well. Maybe links to `/ebuild/hash` should be `noindex` or something -->
<!-- 21. (admin) logrotate on VPS, just because. -->
22. [x] In "Packages" when clicking on a package, if only one or two ebuilds, it should expand them automatically, at least in JS-enabled version.o
23. [x] In "Packages", filtering by USE flags by name should fail if no such were to begin with, not silently fail and tell "nothing found". Same for "categories" filters and other filters in most places where it makes sense
24. [x] "Overlays' news" tab should have a filter by overlay on the left as well. Also, the items should be clickable to a new separate page. Also, news from ::gentoo should be synced and parsed from its archive, I suppose, because now no news from it in the tab.
<!-- 25. (later) if we don't find a vps solution from our uni, I would like to add a "donate" button on the right of navbar (in place where currently "Gentoo ->" is) with info regarding how much it costs to run it on the vps and payment options and what is the current "balance" regarding this indexer. -->
<!-- 26. (admin) disable SSH by password. Password there is uncrackable , but yeah, it should be key based. -->
<!-- 27. (in a hypothetical future, if we find a solution of corral + something to get HTTP2 or HTTP3 support for web, also, deeply unnecessary for now) http2 and http3 support -->
28. Design question: do we need both "Packages" and "main logo link" at the same time in navbar?
<!-- 29. (admin) could this shit run on a hardened selinux linux distro? now it is f...ing debian 13 . Also, should we somehow write SELinux policies in such case? If so, where (doesn't it depend whether we run everything via docker or directly on system)? Also, is it even possible to run SELinux on the VPS i.e. on a qemu? -->
<!-- 30. (admin) could this work for both ipv4 and ipv6? (yes, probably, and fairly easy) -->
<!-- 31. (admin) could we delete `ufw` and use plain `nftables` ? (yes, requires f...ing with nftables syntax) -->
32. CD: automatic CD or still have manual one? What about end to end testing of versions while they are not deployed on real website? How to minimize downtime when updating version on main host? How during downtime return http response with sth like "oopsie, plz wait, update is in progress" instead of "503 Gateway fucked up" in nginx reverse proxy?
33. (DevOps) should we , in a such small project, have internal nginx reverse proxy for docker compose stuff, like people do in big projects?
34. [x] In "Issues", "Packages", "Overlays' news" instead of links to homepages (`Homepage ->`), provide a link to an entry in "Overlays" (probably auto-expanded, since it is only one result) (`Links`).
35. [x] In "Overlays", when clicking on entry, add name and email of owner if present. Also, make sure something like this works for custom overlays via `[{"name":"...","type":"git/rsync/cvs/hg","url_sync":["..."],"url_homepage":"...","url_feed":"..."}]`. Also, just put whole `<repo>...</repo>` code block in UI, but with highlighting and stuff. Since feed will be there, remove the used one, but make the url in codeblock clickable (new tab of course, as all links outside of the project)
<!-- 36. (totally out of scope) licenses issue scanner for all packages, I suppose. Could be added to "Issues" as another source -->
<!-- 37. (in very late phase if everything else is done) write docs for API (it exists already, just not documented well, but one can find it via F12 in any contemporary browser) (in very late phase, since it may change significantly). Also, if web still will be on C++, probably we should try using g++-16 or clang-bloomberg with "reflection" and maybe somehow write an openapi.json generator, so that we could have a swagger. -->
38. [x] Add more stuff to `.clang-tidy` and enable more warnings for c++ code. Disable unrelated warnings like object is not under shared ptr for a coroutine (because it doesn't matter for corral, since it works in way that it is impossible to access a "local" data if you don't see it). Add pass to clang-tidy to CI, but only as warning somehow, i.e. it shouldn't mark CI red, but warned (is it even possible on github?).
39. [x] for rust code clippy, if it wasn't run before lol
40. [x] c++ stuff should use hardened stdlib and compiler (everything). less unfindable memory issues. Maybe we also should run tests in CI with ASAN for parts written in c++
41. (not only admin) Maybe let sitemap.xml and related files (robots.txt ?) be somehow cached by outer reverse-proxy nginx, so that it doesn't reach our web front? can it speedup anything? nginx maybe won't be better than any
42. [x] in `/ebuild/hash` add a copy to clipboard button. Also, clipboard stuff should be in all UI code blocks elsewhere, including "Overlays" and "Issues" tab.


Any order.
If you did any point, mark it as done and commit separately(unless something covers multiple things), i.e. just be reasonable in terms of commit history.
