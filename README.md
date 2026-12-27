# Portage Index

A Gentoo package and overlay browser inspired by [GPO](https://gpo.zugaina.org/). All pages, search forms, filters and expandable entries work with JavaScript disabled. When JavaScript is available, a small same-origin script updates results while you type or select a page or sort order. Page and sort links support Back and Forward. No frontend build or Node.js runtime is required.

## Run with Docker Compose

For a release build, use `sh scripts/build.sh` followed by `docker compose up -d --no-build`. This embeds the current Git commit date and revision in the footer. Native CMake builds read the revision at configure time. A standalone Docker build without those arguments shows the build date and project link.

Use Docker with Linux containers and the Compose plugin. From this directory, run

```sh
docker compose up --build -d
docker compose logs -f sync scan index
```

Open [Portage Index](http://127.0.0.1:8080/) after the first import. Check [service health](http://127.0.0.1:8080/healthz) or run `docker compose ps -a`. The startup jobs `sync`, `scan` and `index` exit successfully. The `web` and `typesense` services keep running. Offline QA runs separately after import. Follow it with `docker compose logs -f qa-offline`. Only the web port is published, on loopback by default.

The first run makes full Git clones of Gentoo and GURU and builds a new Typesense collection. Allow extra time, bandwidth and disk space for the initial clones. Generated sync mirrors can require a second checkout to recover upstream dates. Later runs fetch changes and reuse local history.

**Upgrading an existing deployment**  
Keep your volumes, `.env` and `custom-overlays.json`. Run `docker compose up --build -d` to rebuild, sync, scan and publish the new Typesense schema. The first successful sync replaces managed archives and shallow checkouts with full clones. Old bare Git caches in `/state/history/*.git` are left untouched and can be removed after verifying the upgrade. Keep the date files and any `*.upstream` checkouts. Run `sh scripts/refresh.sh` after changing your overlay selection. Recreate services with `docker compose up --build -d` after changing the web port, public URL, collection alias or API key.

## Packages and news

[Packages](http://127.0.0.1:8080/) defaults to **First appearance** when browsing. Text searches default to **Relevance**, with exact package names first. Paste a versioned atom such as `media-libs/gst-plugins-base-1.28.10::gentoo` to match that ebuild. Existing installations need to rerun the index job once to index the version field. Each `category/name` gets the earliest known date for any of its versions across all indexed overlays. The most recently introduced packages appear first. Adding another version or applying an overlay filter keeps the original package date. A package that moves to another category gets a new identity.

The number next to the heading counts matching packages. The second count covers all ebuilds in the published index, including partial records. Each row shows **First seen** and **Last updated**. [Sort by Last updated](http://127.0.0.1:8080/?sort=updated) to see the newest addition or edit to any current ebuild for that package. Both dates stay the same when you filter by overlay.

The scanner includes deleted versions from available Git and Mercurial history when calculating first appearance. CVS and rsync supply file modification times for current ebuilds as an estimate. Incomplete history can affect the dates. Undated packages follow dated packages, and future dates appear last. Old `/newest` links redirect to Packages sorted by **Last updated**, keeping any search terms and filters.

The footer links to [About](http://127.0.0.1:8080/about) and shows two UTC timestamps. **Web started** records the start of the current web process. **Last indexed** records the last successful Typesense import. The indexer saves that timestamp in the validated collection before publishing it. A rejected import leaves the previous time in place. If no timestamp is available, the footer shows **Unavailable**.

Package rows show up to two matching overlays ordered by the most recently modified matching ebuild. Hover over or focus +N for the other names. On [search results](http://127.0.0.1:8080/?q=cmake), the overlay name filters the index. The adjacent **Links** shortcut opens the expanded overlay entry. All arrow links, including the Layman registry shortcut, request a new tab. With JavaScript, packages with one or two ebuilds expand automatically. Copy buttons preserve code text and offer manual selection when clipboard access fails. Expanding More combines filter choices in one scrollable list with popular options first. On a [package page](http://127.0.0.1:8080/llvm-core/clang), select a version row to reveal its metadata, dependencies, source and download links. The overlay name in the version atom opens the overlay entry. Expand the row for **All packages in** that overlay.

[Overlays' news](http://127.0.0.1:8080/news) combines `metadata/news` from the selected checkouts, sorted by posting date. A normal refresh also imports the [Gentoo news archive](https://github.com/gentoo/gentoo-news). Set `GPO_NEWS_URL` to an alternate public Git URL or `off`. With a custom registry (`GPO_XML`), set the URL explicitly to enable archive downloads. On failure the previous usable archive is retained and marked stale. Each item appears once per overlay. Open the title for translations, attribution and applicability conditions. The reader prefers English and falls back to another readable translation. Select an overlay name to filter the feed, or open [gentoo-zh news](http://127.0.0.1:8080/news?repo=gentoo-zh) after adding `gentoo-zh` to `GPO_REPOS`.

[GLSAs](http://127.0.0.1:8080/glsa) come from [Gentoo’s advisory archive](https://gitweb.gentoo.org/data/glsa.git/) and the Gentoo checkout. Sync merges by advisory ID, preferring the dedicated archive. A failed download uses the previous successful snapshot and displays a warning. Set `GPO_GLSA_URL` to an alternate Git URL or `off` to use only the checkout. With `GPO_XML`, set the archive URL explicitly to enable downloads. Each package lists affected versions in red and unaffected versions in green when the advisory provides them. The labels include architecture, slot and revision restrictions where applicable. You can also search by version.

Package pages use each overlay’s `metadata.xml` for descriptions, maintainer contacts and local USE hints. The category and USE directories choose the most common description per language, with one vote per file. Global Gentoo USE descriptions take precedence. Expand **Translations** to read other languages.

### Combining and excluding filters

On **Packages**, tick the box beside a category, overlay, USE flag or dependency to include it. Select **−** to exclude it. Active exclusions appear in red above the results. Click a filter chip to remove one value. **Reset** clears all filters and keeps the query and sort order. With JavaScript enabled, changes take effect automatically. **Reset** is the first chip when filters are active. Press Enter to submit an exact name. JavaScript suggests names as you type. With a refreshed scan report, unknown filters return HTTP 400, while combinations of valid names can return zero matches. With JavaScript disabled, select any combination of checkboxes and press **Apply filters**.

Each architecture has one clickable row. `amd64` and `arm64` come first. Click anywhere on a row or press Enter with the row focused. Each click advances one step and applies the change, including with JavaScript off. In `w3m`, focus the native button such as `[amd64]` and press Enter. The state beside it changes while the search, sort order and other filters are preserved.

| State | Appearance | Effect for amd64 |
|---|---|---|
| Testing | Yellow | Require `~amd64` |
| Stable | Green | Require `amd64` |
| Disabled | Red | Require the explicit keyword `-amd64` |
| Excluded | Red strikethrough | Hide versions with any of `amd64`, `~amd64` or `-amd64` |
| Any | Neutral | Remove this constraint |

Every required keyword must appear on the **same ebuild**. For example, [stable amd64 with testing arm64](http://127.0.0.1:8080/?arch=amd64&arch=~arm64) requires both `amd64` and `~arm64`. A global `-*` alone does not count as a named architecture.

To [find Pi-hole packages without the account entries](http://127.0.0.1:8080/?q=pihole&exclude_category=acct-user&exclude_category=acct-group), search for `pihole` and press **−** beside both `acct-user` and `acct-group`. If a value is missing from the list, open **Filter by name** and enter exact names separated by commas. The **Dependency** section takes `category/name` values.

Exclusions apply to each ebuild before grouping. A package stays in the results if another ebuild matches all remaining criteria. Overlays' news and Issues keep their own exclusion controls. Categories, USE flags and Overlays link directly to the corresponding package search.

## Overlays and settings

`gpo-sync` reads [Gentoo's Layman registry on GitHub](https://github.com/gentoo/api-gentoo-org/blob/master/files/overlays/repositories.xml) with [api.gentoo.org](https://api.gentoo.org/overlays/repositories.xml) as a fallback. The [Overlays page](http://127.0.0.1:8080/overlays) includes the complete registry and any custom overlays. Select **Layman** to filter the list or use the arrow beside it to open the upstream registry. **Listed only** means that the current index has no packages for that name.

Every sync refreshes the Layman XML, merges the custom list, selects the requested names and always includes Gentoo. A successful refresh writes a new `registry.json`. The web service reads that snapshot and the latest published issue report at startup. Run `sh scripts/refresh.sh` to do all four steps, including the final web restart. Use [Listed only](http://127.0.0.1:8080/overlays?status=listed) or **Indexed** alongside the name and source filters. A listed row shows whether it was unselected, failed to sync, failed to parse or contained no ebuilds. Click anywhere on an overlay row outside its links to see all sources, the successful one highlighted in green, and any public error excerpt. If the last sync failed and an older checkout was reused, the highlight identifies that earlier checkout.

Each collapsed row shows one status per sync URL in registry order and one per feed when present. Expand the row for the actual feed links, source list and diagnostics. The web service displays the last sync snapshot. Opening a page makes no requests to overlay servers.

For sync URLs, ✅ means a checkout succeeded or the endpoint answered an anonymous protocol check. Workers check alternate URLs of selected overlays with `git ls-remote` for HEAD, `hg identify`, `rsync --list-only` or CVS `rlog` on `profiles/repo_name`. These checks do not download another tree. ❌ means the checkout or check failed, timed out or uses an unsupported method. ⭕️ means the URL requires SSH and was skipped because sync is anonymous. No login is attempted. A dash means no result was recorded. A successful check alone cannot guarantee a complete checkout.

For feeds, ✅ means the response contained RSS or Atom XML. ❌ indicates a failure. The diagnostic appears inside the expanded row and on [Issues](http://127.0.0.1:8080/issues?cause=feed). A feed failure does not block indexing. Workers check feeds of selected overlays, follow up to five redirects and read at most 4 MiB per feed. Each destination must resolve to a public address. For local tests a loopback registry can serve feeds on its own origin. Both source and feed checks respect `GPO_JOBS`.

Each C++ worker takes one overlay from a shared queue. It tries all usable anonymous Git URLs before falling back to another transport, even if rsync is listed first. A reusable full Git clone takes priority, followed by GitHub HTTPS, other HTTPS Git mirrors, then HTTP Git and `git://`. Ties follow registry order. Mercurial, CVS and optionally rsync are fallback checkouts. Once a Git URL works, the worker only probes the remaining URLs. The worker stops at the first viable checkout and records both the original source and the public repository URL. With keep-going enabled, a failed download can fall back to the last usable managed checkout.

Beast handles registry and feed downloads. HTTPS verifies the certificate chain against the system trust store, checks the hostname and sends SNI. It follows up to five redirects (301, 302, 303, 307 and 308), including relative destinations, and rejects redirects from HTTPS to HTTP. Explicit `http://` sources keep their scheme. An invalid certificate never causes the sync service to invent an HTTP mirror. An overlay can list HTTP separately. Git, Mercurial, CVS and rsync use their native clients. Beast also honors unauthenticated HTTP proxies configured via `HTTPS_PROXY`, `HTTP_PROXY` and host exclusions in `NO_PROXY`.

For reproducible runs, `gpo-sync --xml FILE --list` reads a saved registry. `--xml` also accepts an HTTP or HTTPS URL.

Copy `.env.example` to `.env` to keep settings across runs. For example, select a subset with

```dotenv
GPO_REPOS="gentoo guru steam-overlay wayland-desktop"
```

Gentoo is always included. Include any additional masters that your overlays need. To request all registered repositories, including optional rsync sources, set `GPO_REPOS=all` and `GPO_RSYNC=1`. A full sync may need substantially more disk space, memory and bandwidth.

### Benchmark full Git history compression

Run from the checkout when bandwidth, disk and CPU are available.

```sh
python3 scripts/benchmark_history.py
```

Install Python 3, Git, zstd, xz, plzip and zpaq on the host. The script runs
`gpo-sync` through the usual job wrapper, preferring `build/gpo-sync` then
`PATH`. Otherwise it builds and runs the Compose sync service in a separate
project. A native installation also needs the normal sync transport tools.
It requests all registered and custom overlays, including rsync sources,
with history and keep-going enabled. Only successful Git checkouts count
towards the Git cache estimate. Check the printed failures and exclusions.

Allow space for a separate sync plus temporary files for the largest
repository. A previous full sync used about 13 GiB before scratch space.
Each checkout is processed separately. The normal mode bundles all refs.
The store mode repacks a disposable mirror with Git compression disabled
before bundling. Both verify the bundle against an empty repository and
compare refs, then test each compressor with one thread and compare the
decompressed bytes. ZPAQ 511 can require substantial RAM and hours of CPU.

All output stays under `tmp/history-benchmark/`. See `summary.csv` for total
bytes and timings and `results.csv` for individual measurements. Compare
totals only when the verified count equals the Git repository count.
Checkpoints are saved after each successful comparison. The script removes
temporary archives and keeps the synced checkouts. These measurements cover
reachable Git history only. They exclude working trees and GPO state files.

```sh
# Continue after interruption without synchronizing again
python3 scripts/benchmark_history.py --resume
# Or start with a smaller comparison before running the rest with --resume
python3 scripts/benchmark_history.py --modes store --methods zstd3 zstd22 xz9e plzip9
```

A new sync reuses measurements for unchanged Git refs. To retest with new
compressor versions, move the checkpoints directory aside before resuming.

### Index overlays outside Layman

Edit `custom-overlays.json` in the project root. Add one object for each overlay.
Use its `profiles/repo_name` and one or more public checkout URLs.

```json
[
  {
    "name": "my-overlay",
    "url_sync": [{"type": "git", "url": "https://github.com/OWNER/REPOSITORY.git"}],
    "url_homepage": "https://github.com/OWNER/REPOSITORY",
    "url_feed": "https://github.com/OWNER/REPOSITORY/commits/main.atom",
    "owners": [{"name": "Maintainer", "nickname": "owner", "emails": ["maintainer@example.org"]}]
  }
]
```

Each sync source can specify its own transport and CVS module. The default type is Git, except for rsync URLs. Set `GPO_RSYNC=1` for rsync. Homepage, feed, description and owner details are optional. Each owner can provide a single `nickname`, a list such as `"nicknames": ["owner", "alias"]`, or both. Homepage URLs require an explicit HTTP or HTTPS scheme. Expanded overlay entries show the public definition with inline checks and linked owner emails. Copy omits the annotations. Overlay URLs appear verbatim in definitions and sync logs. Use public values only and omit credentials.

For a single source, you can also use the shorter `url` form. The following examples show the other formats. Substitute real names and URLs before enabling them.

```json
[
  {"name":"lab-kit","url":"git://git.example.org/lab-kit.git"},
  {"name":"legacy-kit","url":"http://git.example.org/legacy-kit.git"},
  {"name":"hg-kit","type":"mercurial","url":"https://hg.example.org/hg-kit"},
  {"name":"cvs-kit","type":"cvs","url":":pserver:anonymous@cvs.example.org:/cvsroot","module":"overlay"},
  {"name":"rs-kit","type":"rsync","url":"rsync://rsync.example.org/rs-kit"}
]
```

Mercurial also accepts `"type": "hg"`. For anonymous CVS pserver the Layman shorthand `anonymous@host:/root/module` uses the last component as the module. Specify `module` separately for a nested path. A CVS root is a checkout address, so supplying `homepage` gives readers a browser link.

Select custom overlays by name in `GPO_REPOS`, for example `GPO_REPOS="guru my-overlay"`. Include any additional masters too. `GPO_REPOS=all` selects both Layman and custom overlays. Gentoo stays selected automatically. Other unselected overlays remain listed. A duplicate name within the file or a collision with Layman stops the refresh before any checkout changes. The previous index stays available.

**Use trusted overlays for metadata generation.** HTTP, `git://`, anonymous CVS and rsync do not authenticate the content in transit. In automatic mode these checkouts and overlays inheriting their eclasses use cached metadata and static parsing. Force `GPO_GENERATE=0` to keep every overlay in this mode. Explicit `GPO_GENERATE=1` enables execution even for sources using plaintext transports.

Run `sh scripts/refresh.sh` and open [Overlays → Custom](http://127.0.0.1:8080/overlays?source=custom). Packages from these repositories participate in normal search, version details, date sorting and Issues. To stop indexing one, remove its object from the file and refresh again. Existing checkout and history caches can remain on disk.

Compose mounts the file read-only into `sync`. To keep it outside the checkout, set `GPO_CUSTOM_OVERLAYS=/absolute/path/to/overlays.json` in `.env`. Make the file readable by container UID 10001. The native `scripts/job.sh sync` command uses the file in the project root by default. To preview the merged list with the standalone binary, run

```sh
gpo-sync --custom-overlays ./custom-overlays.json --list
```

### Configuration

Compose reads `.env` and applies shell overrides. Run `docker compose config --quiet` to validate the files. The `gpo-job` script translates each service's settings to the arguments below. Only `sync` selects repositories. The scanner uses the resulting `/state/registry.json` so custom and reused checkouts stay in the selection.

Switches accept `0`/`1`, `false`/`true`, `no`/`yes` or `off`/`on`, regardless of case. Only `GPO_KEEP_GOING` and `GPO_GENERATE` also accept `auto`. An empty value uses the default. An unrecognized switch stops the affected job.

| Setting | Default | Service and effect |
|---|---|---|
| `GPO_REPOS` | `gentoo guru` | Sync takes space- or comma-separated names as individual arguments. `all` becomes `--all` |
| `GPO_XML` | Gentoo registry | Sync accepts `--xml` with an HTTP(S) URL or a file path inside the container |
| `GPO_CUSTOM_OVERLAYS` | `./custom-overlays.json` | Host file mounted read-only and passed to sync as `--custom-overlays /etc/gpo-custom-overlays.json` |
| `GPO_JOBS` | `4` | Sync `--jobs` sets concurrent overlay workers, from 1 to 16 |
| `GPO_SCAN_JOBS` | `4` | Scan `--jobs` sets parser threads per overlay, from 1 to 16 |
| `GPO_SYNC_TIMEOUT` | `900` | Sync `--sync-timeout` sets the limit per network transfer, including Git clones and updates |
| `GPO_CHECK_TIMEOUT` | `15` | Sync `--check-timeout` limits each alternate URL check |
| `GPO_FEED_TIMEOUT` | `15` | Sync `--feed-timeout` limits each feed check, including redirects |
| `GPO_CONNECT_TIMEOUT` | `45` | Sync `--connect-timeout` sets the Beast and rsync connection timeout |
| `GPO_STALL_TIMEOUT` | `240` | Sync `--stall-timeout` sets the Git low-speed window below 100 bytes/s and the rsync inactivity timeout |
| `GPO_RSYNC` | `0` | Enable `--rsync` on sync |
| `GPO_HISTORY` | `1` | Disable to pass `--no-history` and skip package dates, including CVS and rsync file times |
| `GPO_GENERATE` | `auto` | Scan uses `--generate-auto` for automatic selection, `--generate` when enabled and cache-only mode when disabled |
| `GPO_KEEP_GOING` | `auto` | Enabled or automatic adds `--keep-going` to both jobs. Disabled uses strict sync and passes `--strict` to scan |
| `GPO_PORT` | `8080` | Host port on `127.0.0.1`. The web service and its health check use port 8080 inside the container |
| `GPO_PUBLIC_URL` | `http://127.0.0.1:<GPO_PORT>` | Origin used by the web service for canonical URLs and sitemaps. Set it to the external HTTP or HTTPS origin when deploying publicly. |
| `GPO_COLLECTION` | `gpo_packages` | Typesense collection alias shared by index and web |
| `TYPESENSE_API_KEY` | Local development key | Environment only for Typesense, index and web. Set a private value before deployment |

Automatic generation reads caches for the default selection. Additional overlays enable generation for HTTPS sources with trusted masters. Forcing generation can execute ebuild code from every selected overlay. Use `GPO_GENERATE=0` for cache-only operation.

Explicit timeout arguments and scan `--jobs` take precedence over their environment defaults when using the binaries directly. Both feed and source checks are capped at `GPO_SYNC_TIMEOUT`.

Timeouts accept 1 to 86,400 seconds. Git clones and fetches retry transient connection errors once. A server can still refuse a connection before the timeout. After a successful publication, **Overlays** shows individual URL failures and **Issues** lists overlays that failed to sync. With keep-going enabled the previous checkout can be reused if its source URL is still in the registry.

**Trust boundary**  
Generating metadata can execute ebuild and eclass code. Enable it only for repositories you trust. Use `GPO_GENERATE=0` to read caches and recover static fields without running ebuild code. The Compose scanner runs as an unprivileged user with a read-only repository volume, a private temporary directory, no network and no Typesense key. Only the sync service downloads sources. The web service displays ebuild text from the indexed snapshot.

## Manual and daily refresh

Keep the stack running and invoke `sh scripts/refresh.sh`. It synchronizes repositories, scans the checkouts, imports the new snapshot and restarts the web service to load the new registry and diagnostics. The script waits for offline QA after restarting web and holds the refresh lock throughout. Network QA then runs and contributes findings to the next snapshot. A failed stage stops the sequence. Use `.env` for persistent options or set them for a single invocation.

```sh
GPO_REPOS=all GPO_GENERATE=0 GPO_RSYNC=1 sh scripts/refresh.sh
```

For an optional daily refresh at 03:00 in the host's local time, add this entry to the crontab of a user who can run Docker Compose. Replace the installation path and ensure `docker` is on cron's PATH.

```cron
0 3 * * * /bin/sh /srv/portage-index/scripts/refresh.sh >> /srv/portage-index/refresh.log 2>&1
```

No schedule is enabled by default. On Linux hosts with `flock` the script rejects overlapping manual and scheduled runs. On other hosts run a single publisher at a time. This setup keeps Docker control on the host and requires no Docker socket mount.

Compose `annotations` carry metadata. Docker also offers [experimental scheduled jobs](https://docs.docker.com/reference/compose-file/jobs/) in Compose 5.8+ with Engine 29.10+ and the jobs extension enabled. The engine [ignores job dependencies for scheduled runs](https://docs.docker.com/reference/compose-file/workload-spec/#depends_on). Scheduling the existing script preserves ordering and isolation for the refresh stages.

## Package and ebuild dates

The JSON fields `first_seen` and `last_updated` apply to a `category/name` across all indexed overlays. Per ebuild, `date_source` names the transport, `added` is the first addition and `updated` is the latest addition or edit. Timestamps are Unix seconds, with `0` meaning unknown. The website displays dates in UTC.

| Checkout | First addition | Latest update |
|---|---|---|
| Git | Earliest committer time adding this path | Latest committer time adding or editing this path |
| Mercurial | Earliest changeset adding the path | Latest changeset adding or editing the path among ancestors of the checked-out revision |
| CVS | Checkout file modification time | Same file time |
| rsync | File modification time preserved by `rsync -t` | Same file time |

Editing or re-adding a path keeps its earliest recorded addition. A removed version still contributes to `first_seen`. Only paths in the current scan contribute to `last_updated`. A future timestamp appears after all current and past entries, with a notice on its row. Typesense evaluates date ordering before pagination on every search, so entries become eligible automatically when the clock catches up.

Git sync starts with a full working clone, including history, branches and tags. Git negotiates SHA-1 or SHA-256 with the remote. A subsequent sync fetches changed refs and prunes removed ones, checks that the advertised remote HEAD contains a `profiles` tree, then resets the managed worktree to that revision. This also handles force-pushes and default branch changes. A change of object format triggers a staged replacement.

**Treat the indexer’s checkouts as disposable.** The sync service runs `git reset --hard` and `git clean -ffdxq` in its own managed trees. Save any local work elsewhere. These commands discard local edits, untracked and ignored files. Local commits never merge into the index.

The service reads the commit log locally and caches dates in `/state/history/<name>.json`. An unchanged revision reuses the saved dates. A fast-forward processes only new commits. Rewritten history triggers a full local traversal so dropped commits stop contributing dates. Mercurial also reuses saved dates for an unchanged revision.

Generated Git mirrors under `/gentoo-mirror/` or `/repo/sync/` supply metadata caches but can have different commit timestamps. With history enabled, sync uses a full development checkout in `/state/history/<name>.upstream` for their original dates, updated by the same fetch and reset procedure. Ordinary Git overlays use a single working clone.

If an upstream is unreachable, the scanner can still use previously recorded dates for a matching source. Missing dates and shallow standalone Git checkouts show **Unknown**. Undated packages remain searchable.

## Public scan report

[Issues](http://127.0.0.1:8080/issues) shows the most recently published scan. Combine text search and overlay selection with **Issue type**, **Source**, **Maintenance**, **Cause** and **Outcome**. Counts reflect the other active filters. Click a cause to focus on it or **−** to hide it. For example, [hide missing caches](http://127.0.0.1:8080/issues?exclude_cause=missing-cache), [show only skipped entries](http://127.0.0.1:8080/issues?outcome=skipped) or [inspect conflicting keywords](http://127.0.0.1:8080/issues?cause=keyword-conflict). The report lists each issue even when the operator log limits repeated messages.

When an ebuild lists different states of one architecture, the scanner records one **Conflicting KEYWORDS** issue for that architecture. It marks the version and preserves its declared states. Repeating an identical keyword is harmless. An ebuild with two conflicting architectures produces two issues.

| Filter | Examples | Result |
|---|---|---|
| [Invalid data](http://127.0.0.1:8080/issues?kind=invalid) | Malformed dependency, missing DESCRIPTION, unknown architecture, invalid filename | Index recoverable versions as partial. Skip unreadable or unsafe paths |
| [Unavailable](http://127.0.0.1:8080/issues?kind=unavailable) | Unreachable repository or feed, missing master, missing or stale cache, unavailable history | Reuse the last checkout when possible, retain partial records or omit unverified dates |
| [Compatibility](http://127.0.0.1:8080/issues?kind=compatibility) | Missing or old profile EAPI, historical keywords, incompatible eclasses | Read through a temporary compatibility view or show a partial version |

The scanner interprets missing and legacy profile EAPIs 0–4 as profile EAPI 5 in a temporary directory. It preserves the ebuild's own EAPI, the Layman name and the original source. Historical keywords such as `ia64`, `sh`, `amd64-fbsd` and `x86-fbsd` are accepted. A spelling such as `ar64` is reported and never guessed. The scanner follows links to regular ebuilds inside the same checkout. A link to a local `.template` file is also allowed when the target is in the same package directory and starts with an EAPI declaration.

**Partial** means the path has a valid pkgcraft package/version and readable source, but full metadata could not be verified. The scanner uses pkgcraft's Bash syntax tree to recover literal top-level values for description, homepage, license, slot, EAPI and KEYWORDS. It checks explicit keywords and dependency expressions for errors. Dynamic keyword assignments, USE flags and dependency lists remain unverified. A partial record is included in the indexed count. **Skipped** means the ebuild or repository was omitted.

Expand **Error log** to see a diagnostic for that issue, including captured Git, Mercurial, CVS, rsync or pkgcraft errors when available. Each issue links to the homepage if present, then falls back to the original clone URL or a listed source if sync failed. For CVS roots without a homepage, expand **CVS source** to copy the checkout address. Scanner checks can show a validation failure or a sample of undated paths. Each public excerpt is capped at 4 KiB and HTML-escaped. The scanner strips control sequences and redacts common secret formats, credential-bearing URLs and local paths. Redaction is best effort. Only index repositories whose source and diagnostics can be shared publicly. Check `docker compose logs sync scan index` for operator diagnostics. An empty Gentoo tree, an empty snapshot or a rejected Typesense import stops publication.

## Web access logs

The web process writes to the console and `/logs/logs.txt` in the persistent Compose volume `logs`. The root filesystem stays read-only. Files rotate at 32 MiB with up to five backups. To follow either destination, run one of these commands.

```sh
docker compose logs -f web
docker compose exec web tail -F /logs/logs.txt
```

Each completed HTTP exchange records the UTC timestamp, peer address, method, path, recognized search parameters, status, response body size and elapsed microseconds. The logger omits headers and unknown query parameters. Access logs include search terms and IP addresses. Keep them private. The public Issues page reads only the published scanner report.

For a native run, set `GPO_LOG_FILE` to a writable file path. The default is `logs.txt` in the working directory. Following [Quill's example](https://github.com/odygrd/quill/tree/v13.1.0/examples/recommended_usage), the `gpo_logging` static library owns backend and sink setup. Its public header `gpo/log.hpp` exposes the global logger and the `QUILL_LOG_*` macros. All three C++ services use it. Sync and index log to stderr. Web also writes the rotating file. Set `GPO_LOG_LEVEL` (default `info`) or override it with `GPO_SYNC_LOG_LEVEL`, `GPO_INDEX_LOG_LEVEL` or `GPO_WEB_LOG_LEVEL`. Accepted levels are `trace_l3`, `trace_l2`, `trace_l1`, `debug`, `info`, `notice`, `warning`, `error`, `critical` and `none`. At info level sync distinguishes checkout attempts, fallback probes, retries, failures and elapsed times. The repository list stays on stdout.

Set `GPO_SYNC_LOG_LEVEL=trace_l2` to trace subprocess pipe reads. Loggers such as `sync.git clone` and `sync.hg log` include the process ID, stream, byte count and read status. Pipe contents are omitted. Normal command failures, timeouts and pipe errors use explicit results. Exception diagnostics include the exception message and stacktrace on stderr, even when the error is also collected for Issues.

## Services and endpoints

| Service | Responsibility |
|---|---|
| `sync` | C++23 `gpo-sync` reads the registry, checks sync URLs and feeds, fetches trees and reads local history, and extracts USE descriptions, overlay news and Gentoo GLSAs |
| `scan` | Rust `gpo-scan` uses pkgcraft 0.0.31, computes Gentoo version ordering and writes `packages.jsonl` and `packages.issues.json` |
| `qa-offline` | Runs offline pkgcheck after import and publishes findings for the live snapshot |
| `index` | C++23 imports into a new collection, checks every result and document count, then switches the `GPO_COLLECTION` alias. The job publishes `issues.json` after a successful import |
| `web` | C++23, Boost.Asio, Beast and Corral handle connections, timeouts and shutdown. Glaze maps JSON to reflected structs and Quill records web requests |
| `typesense` | Typesense 30.2 stores one document per repository and ebuild version on the internal network |

| Request | Result |
|---|---|
| `/?q=neovim&arch=amd64` | Search names, atoms and descriptions, grouped by `category/package` |
| `/?sort=updated&repo=guru` | Packages in GURU ordered by the latest package update across overlays |
| `/issues?kind=invalid&repo=guru` | Invalid data in one overlay |
| `/browse`, `/overlays`, `/use` | Filterable directories. Use `/overlays?source=custom` or `/overlays?source=layman` to select a list |
| `/app-editors` | Packages in a category, with the same filters as the main search |
| `/app-editors/neovim` | Versions across repositories, metadata, dependencies and source links |
| `/?dep=dev-libs/openssl` | Reverse dependency mentions, including alternatives and conditional dependencies, excluding blockers |
| `/news`, `/news?repo=gentoo-zh` | News from all indexed overlays or a single repository |
| `/glsa` | Gentoo security advisories with affected and unaffected version ranges |
| `/about` | Index coverage, date sources and the meaning of both footer timestamps |
| `/api/search?q=neovim` | Grouped results, facets, matching package count (`found`) and full ebuild count (`total_ebuilds`) |
| `/api/package?atom=app-editors%2Fneovim` | Version metadata without source text |
| `/ebuild/<id>`, `/ebuild/<id>?download=1` | Escaped source view or plain-text download |
| `/healthz` | Active collection status and ebuild count |
| `/robots.txt`, `/sitemap.xml` | Crawler rules and canonical URLs from the published collection |

Search accepts `q`, `category`, `repo`, `arch`, `flag`, `dep`, `page` and `sort`. HTML and `/api/search` default to `sort=relevance` with a search term and `sort=first_seen` otherwise. Use `sort=updated` for the most recently updated packages, `sort=name` for alphabetical order or `sort=relevance` for text matches. Use `sort=name_desc`, `sort=first_seen_asc`, `sort=updated_asc` or `sort=relevance_asc` for the reverse direction. Unknown and future dates sort after valid dates. The package field `first_seen` is a Unix timestamp in seconds, or `0` for unknown dates. All filters have to match the same ebuild version. Reverse dependencies show references without resolving a particular Portage profile.

The same filter syntax works on `/` and `/api/search`. Repeat a filter parameter or separate values with commas. Duplicate selections count once. Up to 48 distinct filter values fit in a request, subject to the 4,096-byte request target limit. If the same value is both included and excluded, the exclusion takes precedence.

| Include | Exclude | Matching rule for included values |
|---|---|---|
| `arch` | `exclude_arch` | One exact state per architecture, including `~` for testing and `-` for disabled |
| `flag` | `exclude_flag` | All named USE flags declared in IUSE |
| `dep` | `exclude_dep` | All named dependency atoms |
| `category` | `exclude_category` | Any selected category |
| `repo` | `exclude_repo` | Any selected overlay |

Any excluded value rejects the matching ebuild. `exclude_arch=amd64` rejects `amd64`, `~amd64` and `-amd64`. Prefixed exclusions normalize to the architecture name. If a URL specifies several positive states for one architecture, the last one wins. An exclusion takes precedence over all of them.

On `/news` and `/issues` use `exclude_repo`. On `/issues` combine `kind`, `cause`, `outcome`, `repo` and `q`. Repeat `exclude_kind` or `exclude_cause` to hide several types or causes, for example [both missing and stale caches](http://127.0.0.1:8080/issues?exclude_cause=missing-cache&exclude_cause=stale-cache). Use `/overlays?status=listed` or `/overlays?status=indexed` to narrow the overlay directory. You can combine status with `source=custom` or `source=layman` and a text query.

### Search engine indexing

For a public deployment, set `GPO_PUBLIC_URL=https://packages.example.org` in `.env` using your public hostname, scheme and optional port. Omit any path, query or fragment. Recreate the web service with `docker compose up -d --no-deps web` after a configuration change. The server ignores request headers when generating public links.

`/robots.txt` advertises the sitemap and allows crawlers to read the indexing instructions on each page. The main directories, category pages and package pages have descriptions and canonical links. Every URL containing `?`, including searches, sorting, filters and pagination, returns `X-Robots-Tag: noindex, follow`. HTML also contains a matching robots meta tag. Issues, raw ebuilds, downloads, JSON responses and errors are excluded from indexing. These rules do not restrict access.

Categories use direct paths such as `/acct-group` and `/any`. A name that collides with a site route or asset uses a reserved path such as `/browse/category/about`. The category directory, package breadcrumbs and sitemap share these URLs. Search filters such as `/?category=any` remain available.

`/sitemap.xml` lists each category and package once across all versions and overlays. The first request after a Typesense alias change rebuilds the cached XML from an export of just the `atom` field. A failed publication keeps the previous collection active. If the sitemap would exceed 50,000 URLs or 50 MiB, the root document becomes an index of numbered sitemap files.

### Live search and concurrency

Search forms use GET. The optional `/search.js` waits 180 ms after typing, changing a checkbox or cycling an architecture, cancels older requests and sends the current form filters with `Accept: application/vnd.portage-index+json`. The server replies with a JSON object containing `title`, the same escaped results fragment in `html` and the footer timestamp fragment in `index_time`. The response has `Vary: Accept`. Pagination and sorting use the same JSON format immediately on click. If loading fails, the browser follows the original link. A failed live request leaves native search available. The separate `/api/search` and `/api/package` routes serve structured package data.

The C++ sync service runs a fixed number of Corral workers in one nursery on Boost.Asio. Boost.Process starts clients with argument vectors. The worker drains stdout and stderr together to EOF before awaiting exit.

Transfer and connection deadlines race the operation against `corral::sleepFor` with `corral::anyOf`. A connection includes proxy tunneling and TLS. The outer deadline covers the entire HTTP transfer and redirects. For commands, cancelling a pipe read or process wait leaves the program free to run. The worker starts each command in its own process group, sends `SIGTERM` on timeout, waits up to ten seconds for the leader to exit, kills remaining helpers with `SIGKILL` and reaps the child. No external `timeout` program is needed. Git low-speed detection and rsync connection and inactivity limits stay in the clients because only those clients see transfer progress.

The Rust scanner initializes pkgcraft before starting a Rayon pool. Each batch contains up to 64 versions. A single writer retains their sorted order and publishes deterministic JSON Lines and diagnostics. Choose download and parse concurrency independently with `GPO_JOBS` and `GPO_SCAN_JOBS`.

## Build without Docker

Use Linux with a C++23 compiler, CMake 3.24+, Ninja, Conan 2, Rust, Git with SHA-256 support, Mercurial, CVS, rsync, curl, tar, OpenSSL development headers, Clang, libclang, Bison, Make and pkg-config. The container uses GCC 14, Conan 2.35.0 and Rust 1.100.1.

Conan provides Boost 1.88, Glaze 8.4.0, Quill 13.1.0, pugixml 1.15 and Corral. Export the included local recipe before installing dependencies. The [original gyou recipe](https://github.com/Arniiiii/gyou/blob/61c44262f42d06113b137da939f67bf8064c39c0/conan_local_packages/corral/conanfile.py) is adapted under `conan_local_packages/corral/` with its license. It uses the same pinned Corral commit and verifies the source archive with SHA-256. CMake resolves `corral::corral` through Conan's generated package configuration.

```sh
conan profile detect --exist-ok
conan export conan_local_packages/corral
conan install . -of build -s compiler.cppstd=23 --build=missing -c tools.build:jobs=3
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=build/conan_toolchain.cmake
cmake --build build -j 2
ctest --test-dir build --output-on-failure
cargo test --manifest-path parser/Cargo.toml --locked
cargo build --manifest-path parser/Cargo.toml --locked --release
```

With Typesense already running, export `TYPESENSE_API_KEY`. The defaults are `TYPESENSE_HOST=127.0.0.1` and `TYPESENSE_PORT=8108`. The client uses HTTP and is intended for a private network.

```sh
export PATH="$PWD/build:$PWD/parser/target/release:$PATH"
export GPO_STATE="$PWD/state" GPO_OUTPUT="$PWD/output"
export GPO_REGISTRY="$GPO_STATE/registry.json" GPO_ISSUES="$GPO_OUTPUT/issues.json"
mkdir -p "$GPO_OUTPUT"
sh scripts/job.sh sync
sh scripts/job.sh scan
sh scripts/job.sh index
gpo serve
```

You can also scan trusted local repositories directly with `gpo-scan --output output/packages.jsonl /var/db/repos/gentoo /var/db/repos/guru`. Local Git history is read directly from each checkout. Use `--strict` to stop on invalid metadata or `--generate` to generate missing metadata in a temporary view. The standalone `gpo index` command updates Typesense only. The `index` job above also publishes the report.

## Tests and GitHub Actions

The Docker build requires `cargo clippy --locked --all-targets --release -- -D warnings -W clippy::pedantic` to pass in `parser/`.

Run `python3 tests/compose.py` to check Compose interpolation, service overrides and the exact job arguments without a Docker daemon. `.github/workflows/ci.yml` runs this check, builds the image, runs CTest and Cargo tests, starts two synthetic repositories and a real Typesense instance, then checks the HTTP endpoints. The loopback suite in `tests/transports.py` runs the real clients against local Git, HTTP, Mercurial, CVS and rsync servers. It checks cancellation during TLS setup, pipe reads and process waits, cleanup of helpers, Git priority over other transports, sync URL probes, full clone reuse, generated mirrors, rewritten branches, fallback after an invalid revision, TLS verification, redirect limits, preserved file times and identical scan output with one and four parser threads. The CVS fixture needs a build with `pserver` support. CI builds the runtime with `--build-arg GPO_CVS_SERVER=1` to enable the Gentoo `dev-vcs/cvs` server USE flag. Normal builds keep the profile default. Check that `cvs --version` reports `(client/server)`. Run the suite natively with `python3 tests/transports.py` after putting the built executables on `PATH`. The fixture sync reads Gentoo from the test Layman XML and `local-kit` exclusively from a separate custom file. It uses local SHA-1 and SHA-256 repositories with fixed commit dates, a failed primary URL and an unavailable overlay. CI forces one cache miss to exercise eclass generation. The Rust suite creates local Git commits with fixed dates and tests shallow clones, edits, re-additions, merge commits, invalid metadata, symlinks and missing masters. The HTTP suite verifies all five architecture states, exclusions, issue causes and outcomes, filter retention, new-tab links, future-date ordering, live search responses, expandable diagnostics and versions, feed errors, overlay status filters, source selection, GLSA ranges, package dates and totals, repository links, news filters, partial records, escaping, source downloads, canonical links, sitemap contents, indexing directives and concurrent requests. CI checks the console and file access logs for status codes and accidental inclusion of a test secret. It verifies that a failed import preserves the active timestamp and that publishing another snapshot updates it while keeping the web startup time unchanged.

To run the fixture stack in a separate project, use a subshell so the settings do not affect your normal stack.

```sh
(
  set -e
  export COMPOSE_FILE=compose.yaml:compose.test.yaml
  export COMPOSE_PROJECT_NAME=portage-index-ci
  export GPO_PORT=18080 GPO_BASE=http://127.0.0.1:18080
  export GPO_PUBLIC_URL="$GPO_BASE"
  docker compose up --build -d
  curl --fail --retry 30 --retry-connrefused --retry-delay 2 "$GPO_BASE/healthz"
  python3 tests/smoke.py
  docker compose down --volumes
)
```

For the same regeneration check as CI, export `GPO_TEST_GENERATE=1` inside the subshell before starting the stack. The final cleanup command removes the test project's volumes.

If the [metadata generation report](http://127.0.0.1:8080/issues?cause=generation) shows `Bad file descriptor (os error 9)` for cache misses, check whether the scanner can create Unix-domain sockets. The pkgcraft worker pool uses them to return generated metadata. In a restricted environment, `GPO_GENERATE=0` reads existing caches and falls back to literal fields. Inherited USE flags and dependencies may be missing on those partial records. CI intentionally exercises regeneration by removing a cache entry.

Portage Index is independent of Gentoo, GPO and the overlay maintainers. Ebuilds and repository metadata retain their upstream licenses.


### Native diagnostics

Optimized Linux builds enable compiler and standard library hardening by default. For local tests use a separate CMake build directory and pass `-DGPO_SANITIZE=ON` to enable AddressSanitizer and UndefinedBehaviorSanitizer. CI runs the `sanitizers` Docker build target and reports clang-tidy findings from the advisory `tidy` target. Run either locally with `docker build --target sanitizers .` or `docker build --target tidy .`.

### Overlay maintenance

“Probably unmaintained” means a calendar year has passed since the latest
Git or Mercurial commit, or the newest regular file modification when no
commit date is available. Unknown dates remain untagged. “Archived” is
independent. Select both filters to require both tags.

Only overlays selected by `GPO_REPOS`, including Gentoo, receive sync URL probes, feed checks and archive lookups. Unselected overlays stay listed with unchecked URLs.

With the default registry, sync queries public GitHub, GitLab.com and
Codeberg project APIs anonymously. No token is needed. Each host gets up
to 40 requests per hour across normal refreshes. GitLab.com archive requests
start at least one second apart within a sync. HTTP 429, HTTP 403 or zero
remaining quota pauses that host immediately. Sync saves the cooldown in
`archives.json`, respecting numeric `Retry-After` and `RateLimit-Reset` hints
up to seven days, with a one-hour fallback. Other hosts continue normally.
Successful responses are cached for seven days. Errors keep the last known
status. Rate-limited projects become eligible after the cooldown, and other
failures retry after a day. Initial coverage takes multiple
refreshes. Explicit --xml registries skip these public lookups.

### Offline package QA

Compose defaults to `GPO_PKGCHECK=1` and `GPO_PKGCHECK_BACKGROUND=1`.
After import, `web` can start alongside the low-priority, network-disabled
`qa-offline` worker. This shortens time to first search on a single CPU.
The full QA pass still takes CPU time. Issues shows a pending notice until
the worker publishes the complete batch. Reload Issues to see the findings.
The web process accepts only results tagged for its own snapshot.
If the worker is interrupted, rerun `docker compose run --rm --no-deps qa-offline`.
Set `GPO_PKGCHECK_BACKGROUND=0` to wait for offline checks before import.

If pkgcheck crashes in `ManifestCollisionCheck` on a missing Manifest,
the worker retries that checkout once within its original timeout, disabling
only that check. Issues reports the coverage gap under Manifests. Ordinary
package Manifest checks remain active.

The container follows [Gentoo CI's full scan options](https://github.com/gentoo/repo-mirror-ci/blob/b3645cfea5129cd31e445499d4fbc68a787ef61f/repo-mirror-ci.conf#L96-L102).
It uses stable and development profiles, adds PerlCheck and requires the
pkgcheck sandbox. All package versions remain in scope. If Landlock is
unavailable, strict sandboxing fails the scan. Set `GPO_PKGCHECK_SANDBOX=auto`
to use pkgcheck's best-effort sandbox on those hosts. For native runs, install
`dev-perl/Gentoo-PerlMod-Version` and set `GPO_PKGCHECK_PERL=1` for PerlCheck.

Compose stores pkgcheck's own caches and complete offline findings in the
`offline-qa` volume. Native runs can set `GPO_PKGCHECK_CACHE` to a writable
directory. GPO reuses findings for up to seven days when the Git checkout,
Gentoo and all declared masters are clean and unchanged. Gentoo provides
the base domain, so a new Gentoo commit can invalidate every overlay.
Changed QA code, options or pkgcheck and pkgcore versions invalidate saved
findings too. Partial scans, non-Git trees and dirty checkouts are retried
on the next refresh. Network QA keeps its separate schedule.

Offline scans use one worker. Gentoo has a two-hour limit by default, configurable in
seconds with `GPO_PKGCHECK_GENTOO_TIMEOUT`. Other overlays have no offline scan timeout. Network checks retain their separate time limits.
The scan spools its temporary JSON on the output volume. A timeout and an
external SIGKILL are reported separately in the logs and Issues.
Both offline and network checks register the selected masters specified in
`metadata/layout.conf`. Include required masters in `GPO_REPOS`, for example
`GPO_REPOS="gentoo guru 2xsaiko"`. The report retains all severities
and marks incomplete scans. Issue filters accept `source=pkgcheck`,
`source=pkgcraft` and `source=internal`. Causes are counted per source.
The Issues sidebar accepts comma-separated overlay names for inclusion or exclusion.
Selecting a pkgcheck result sets both filters, for example
`source=pkgcheck&cause=RedundantVersion`. Each result shows its reported
severity and count. Select a level with `severity=error` or hide multiple levels
with `exclude_severity=info,style`. Issues without a severity remain visible
under All. Use `exclude_cause=UnstableOnly` to hide one result.
Older grouped cause URLs remain usable.
Publication still follows a successful
index update. No commit checks run.

pkgcheck can evaluate ebuild metadata even when the Rust scanner uses cached
data. Set `GPO_PKGCHECK=0` as well as `GPO_GENERATE=0` for static-only scans.

### Hardened container build

The application images target Linux amd64 with BuildKit. The Dockerfile pins
Gentoo hardened OpenRC stage3 and the Portage tree by digest. Update them
together. Portage prefers the official 23.0 x86-64 hardened binhost and can
build missing packages from source. Allow extra time and disk space on cold
builders, particularly for the optional clang-tidy target.

GitHub Actions uses BuildKit layer caches with separate scopes for the
application (`gpo-runtime`) and Gentoo LLVM (`gpo-llvm`). The first build
after a cache miss may compile LLVM from source. The workflow saves the
compiler before running clang-tidy. Source edits and changes to `.clang-tidy`
reuse that compiler layer. Updating the pinned Portage tree, hardened base
or compiler toolchain can trigger a rebuild. A cancelled compile cannot be
resumed from a partial layer. Check the LLVM build log for `CACHED` on the
`emerge` step. Cache exports are best effort and do not publish images.

The runtime keeps
Gentoo's system libraries and removes compiler helpers, headers and manuals.
Typesense uses its upstream image.

The release build runs CTest, Clippy and Rust tests. The final image runs
startup probes as the service user. C++ exception traces go to stderr with
throw-site frames where supported and a labeled catch-site fallback.

### Network package QA

By default, after publication the separate `qa-net` worker checks up to
`GPO_QA_BATCH=256` packages per refresh, in groups of at most 32 packages.
Each group targets every exact version including live versions for homepage,
source and PyPI attestation checks. Package metadata URLs use a separate pass.
The worker stops starting groups after ten minutes. Each of the two commands
in a group can run for up to three minutes. The initial scan may take many
refreshes. Set `GPO_PKGCHECK_NET=0` to skip this step and hide cached network
findings. `GPO_PKGCHECK=0` disables both QA passes.

The worker has read-only checkouts and snapshots, a separate cache volume,
and an internal network shared with a forwarding proxy. The proxy accepts
HTTP on port 80 and HTTPS tunnels on 443 to public IPv4 addresses. It spaces
connections to each host and IP by at least a second. No proxy port is
published. URLs requiring private networks, IPv6-only service or nonstandard
ports may be unreachable. The worker has no search API key.

The next regular scan imports cached results only when the package's versions,
ebuild sources, homepages and metadata.xml still match. Changes enqueue fresh
checks. Successful checks expire after 30 days. Transient errors retain the
previous findings and their check dates for matching inputs. Failed attempts
become eligible after a day. HTTP 429 stops further groups in the current pass.
The report does not imply that every remote URL has been checked.
