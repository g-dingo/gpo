"""End-to-end tests for the fixture stack. Uses only Python's standard library."""
import concurrent.futures
from datetime import datetime
import json
import os
import re
import sys
import unittest
import xml.etree.ElementTree as ET
from urllib.error import HTTPError
from urllib.request import Request, urlopen

BASE = os.getenv("GPO_BASE", "http://127.0.0.1:8080")


def fetch(path, method="GET"):
    with urlopen(Request(BASE + path, method=method), timeout=15) as response:
        return response.read().decode("utf-8"), response.headers


def api(path):
    body, headers = fetch(path)
    assert headers.get_content_type() == "application/json"
    return json.loads(body)


class IndexTests(unittest.TestCase):
    def test_grouped_search(self):
        self.assertEqual(api("/healthz"), {"ok": True, "ebuilds": 4})
        self.assertEqual(api("/api/search")["found"], 3)
        results = api("/api/search?q=quill")
        self.assertEqual(results["found"], 1)
        self.assertEqual(results["items"][0]["ebuilds"], 2)
        self.assertNotIn("source", results["items"][0])
        self.assertEqual(api("/api/search?q=quill&page=2")["items"], [])

    def test_ebuild_search(self):
        query = "q=app-editors/quill-1.9-r2::gentoo"
        self.assertIn("Relevance", fetch("/?q=quill")[0])
        self.assertIn("1.9-r2", fetch("/?" + query)[0])
        versions = api("/api/search?" + query)["items"]
        self.assertEqual([(v["repo"], v["version"]) for v in versions], [("gentoo", "1.9-r2")])
        self.assertFalse(api("/api/search?" + query + "&repo=local-kit")["items"])
        self.assertFalse(api("/api/search?q=app-editors/quill-1.9-r2::local-kit")["items"])
        self.assertEqual(api("/api/search?q=%3Dapp-editors/quill-1.10")["items"][0]["version"], "1.10")

    def test_first_appearance(self):
        # Both packages match "for". The newer package has an undated
        # surviving ebuild and its first version was removed in another repo.
        for query in ("", "?repo=gentoo&q=for&sort=first_seen", "?q=for&sort=first_seen"):
            items = api("/api/search" + query)["items"]
            self.assertEqual([r["atom"] for r in items[:2]], ["dev-libs/ink", "app-editors/quill"])
            self.assertEqual([r["first_seen"] for r in items[:2]], [1550000000, 1500000000])
            html = fetch("/" + query)[0]
            self.assertIn("earliest known appearance", html)
            self.assertLess(html.index('href="/dev-libs/ink"'), html.index('href="/app-editors/quill"'))
            self.assertIn("First seen 14 Jul 2017", html)
        self.assertEqual(api("/api/search")["items"][-1]["atom"], "app-editors/archive")
        self.assertEqual(api("/api/search?q=for&sort=updated")["items"][0]["atom"], "app-editors/quill")
        versions = api("/api/package?atom=app-editors%2Fquill")["items"]
        self.assertEqual([r["first_seen"] for r in versions], [1500000000, 1500000000])
        self.assertEqual([r["added"] for r in versions], [1600000000, 1630000000])
        self.assertEqual(api("/api/search?repo=local-kit&q=quill")["items"][0]["first_seen"], 1500000000)
        self.assertEqual(api("/api/search?q=ink&repo=gentoo")["items"][0]["added"], 0)

    def test_about_and_footer(self):
        timestamps = set()
        for path in ["/", "/newest", "/about", "/issues", "/overlays", "/app-editors/quill"]:
            page = fetch(path)[0]
            footer = page.split("<footer>")[1].split("</footer>")[0]
            self.assertIn('href="/about"', footer)
            self.assertIn('href="https://www.gentoo.org/"', footer)
            self.assertIn('href="https://github.com/g-dingo/gpo', footer)
            self.assertNotIn('href="https://www.gentoo.org/"', page.split("</header>")[0])
            self.assertIn("Unofficial Gentoo Portage indexer", footer)
            self.assertIn("Last indexed", footer)
            self.assertIn("Web started", footer)
            times = re.findall(r'<time datetime="([^"]+)">([^<]+)</time>', footer)
            self.assertEqual(len(times), 2)
            for iso, human in times:
                date = datetime.strptime(iso, "%Y-%m-%dT%H:%M:%SZ")
                self.assertEqual(human, date.strftime("%d %b %Y, %H:%M:%S UTC"))
            timestamps.add(tuple(times))
        self.assertEqual(len(timestamps), 1)
        self.assertIn("<h1>About Portage Index</h1>", fetch("/about")[0])

    def test_layman_registry_icon(self):
        for path in ["/overlays", "/overlays?source=custom"]:
            html = fetch(path)[0]
            nav = html.split('aria-label="Overlay source">')[1].split("</nav>")[0]
            self.assertIn('href="/overlays?source=layman"', nav)
            self.assertIn('href="/overlays?source=custom"', nav)
            self.assertRegex(nav, r'Layman \d+</a><a class="registry-link" href="https://github\.com/'
                                  r'gentoo/api-gentoo-org/blob/master/files/overlays/repositories\.xml" '
                                  r'aria-label="[^"]+"[^>]*><svg')

    def test_matching_overlay_order(self):
        def providers(url):
            html = fetch(url)[0].split('<article class="row">', 1)[1].split('</article>', 1)[0]
            return re.findall(r'href="/overlays\?repo=([^"]+)"', html)
        self.assertEqual(providers("/?q=quill"), ["gentoo", "local-kit"])
        self.assertEqual(providers("/?q=quill&repo=local-kit"), ["local-kit"])
        self.assertEqual(providers("/?q=quill&flag=spell"), ["gentoo"])

    def test_repository_links(self):
        for path in ["/?repo=local-kit&q=quill", "/newest?repo=local-kit"]:
            html = fetch(path)[0]
            self.assertIn('href="/?repo=local-kit"', html)
            self.assertIn('href="/overlays?repo=local-kit"', html)
        detail = fetch("/overlays?repo=local-kit")[0]
        self.assertIn('<details class="overlay" open>', detail)
        self.assertIn('href="https://example.org/local-kit"', detail)
        directory = fetch("/overlays?source=layman")[0]
        self.assertIn("example.org/retired.git", directory)
        self.assertIn("git@example.org:gentoo.git", directory)
        highlighted = [line for line in directory.splitlines() if 'class="synced"' in line]
        self.assertEqual(len(highlighted), 1)
        self.assertIn("gentoo.git", highlighted[0])
        self.assertIn("← synced via this", highlighted[0])
        self.assertNotIn("retired", highlighted[0])
        self.assertIn('href="https://example.org/gentoo.git"', directory)

    def test_sort_directions(self):
        def atoms(order):
            return [item["atom"] for item in api("/api/search?q=for&sort=" + order)["items"]]

        for key, reverse in [("name", "name_desc"), ("first_seen", "first_seen_asc")]:
            self.assertEqual(atoms(key), list(reversed(atoms(reverse))))
        # Ink has an unknown update date and stays last in both directions.
        for order in ("updated", "updated_asc"):
            self.assertEqual(atoms(order), ["app-editors/quill", "dev-libs/ink"])
        self.assertEqual(api("/api/search?sort=first_seen_asc")["items"][-1]["atom"], "app-editors/archive")
        self.assertTrue(api("/api/search?q=quill&sort=relevance_asc")["items"])
        self.assertIn("sort=name_desc", fetch("/?sort=name")[0])

    def test_live_search(self):
        for path, phrase in [("/?q=quill&repo=gentoo", "app-editors/quill"),
                             ("/?sort=name_desc&page=2", "Previous"),
                             ("/app-editors/quill", "Ebuilds"),
                             ("/?arch=amd64&arch=~arm64&exclude_category=dev-libs", "app-editors/quill"),
                             ("/?sort=updated&exclude_flag=spell&arch=~amd64", "app-editors/quill"),
                             ("/issues?repo=gone", "fatal:"),
                             ("/issues?cause=keyword-conflict&outcome=partial", "Conflicting KEYWORDS"),
                             ("/news?q=editor", "Editor update"),
                             ("/overlays?status=listed", "Failed to sync"),
                             ("/overlays?source=custom", "local-kit")]:
            request = Request(BASE + path, headers={"Accept": "application/vnd.portage-index+json"})
            with urlopen(request, timeout=15) as response:
                self.assertEqual(response.headers.get_content_type(), "application/json")
                self.assertEqual(response.headers.get("Vary"), "Accept")
                data = json.load(response)
                self.assertIn(phrase, data["html"])
                self.assertNotIn("<script", data["html"])
                page = fetch(path)[0]
                self.assertIn(data["html"], page)
                self.assertIn(" UTC</time>", data["index_time"])
                self.assertIn(data["index_time"], page)
        self.assertIn("AbortController", fetch("/search.js")[0])

    def test_listed_only_and_sources(self):
        page = fetch("/overlays?q=gone")[0]
        summary = page.split('<details class="overlay"><summary>')[1].split('</summary>')[0]
        self.assertIn("Unavailable test repository", summary)
        self.assertIn("Failed to sync", summary)
        self.assertIn("Listed only", summary)
        self.assertIn('<pre class="definition">', page)
        self.assertNotIn("synced via this", page)
        listed = fetch("/overlays?status=listed&source=layman")[0]
        self.assertIn("Not selected", listed)
        skipped = fetch("/overlays?repo=unselected")[0]
        self.assertIn("Sync URL 1 · Not checked", skipped)
        self.assertIn("Feed 1 · Not checked", skipped)
        self.assertNotIn("View overlay issues", skipped)
        self.assertIn("No matching issues", fetch("/issues?repo=unselected")[0])
        self.assertIn('name="status" value="listed"', listed)
        self.assertIn('href="/overlays?source=layman&amp;status=indexed"', listed)
        self.assertNotIn("Test master", listed)
        indexed = fetch("/overlays?status=indexed")[0]
        self.assertIn("Test master", indexed)
        self.assertNotIn("Unavailable test repository", indexed)
        summary = indexed.split('<details class="overlay"><summary>')[1].split('</summary>')[0]
        self.assertIn("Sync URLs", summary)
        self.assertIn("Feed", summary)
        self.assertEqual(re.findall("✅|❌|⭕️", summary), ["❌", "✅", "⭕️", "❌"])
        self.assertNotIn("nonfeed", summary)
        self.assertIn("SSH is disabled", indexed)
        self.assertIn("⭕️", indexed.split('<pre class="definition">')[1].split('</pre>')[0])
        self.assertIn('href="http://127.0.0.1:9/nonfeed"', indexed)
        issues = fetch("/issues?repo=gentoo&q=feed")[0]
        self.assertIn("Feed unavailable", issues)
        self.assertIn("Non-public feed address", issues)
        self.assertIn("fatal:", page)
        self.assertNotIn("/tmp/", page)
        self.assertIn('href="/overlays?repo=gone"', fetch("/issues?repo=gone")[0])
        self.assertIn('href="/overlays?repo=gentoo"', fetch("/issues?repo=gentoo")[0])
        nav = fetch("/")[0].split("</header>")[0]
        self.assertIn('href="/news"', nav)
        self.assertIn('href="/glsa"', nav)

    def test_access_log_request(self):
        html, _ = fetch("/?q=quill&api_key=SECRET_CANARY")
        self.assertIn("app-editors", html)

    def test_matching_version(self):
        results = api("/api/search?repo=gentoo&arch=~arm64&flag=spell")
        self.assertEqual(results["items"][0]["version"], "1.9-r2")
        self.assertEqual(api("/api/search?repo=local-kit&flag=gtk")["found"], 0)
        self.assertEqual(api("/api/search?q=quill&arch=x86")["found"], 0)
        self.assertEqual(api("/api/search?dep=dev-libs%2Fink")["items"][0]["atom"],
                         "app-editors/quill")

    def test_architecture_intersection(self):
        def query(args):
            return api("/api/search?" + args)["items"]

        for args in ("arch=amd64&arch=x86", "arch=amd64,x86", "arch=amd64&arch=x86&arch=x86"):
            self.assertEqual([r["atom"] for r in query(args)], ["dev-libs/ink"])
        self.assertEqual(query("arch=amd64&arch=arm64"), [])
        self.assertEqual(query("q=quill&arch=~amd64&arch=~arm64"), [])
        self.assertEqual(query("q=quill&arch=~amd64&flag=spell"), [])
        self.assertEqual(query("q=quill&arch=amd64&arch=%7Earm64")[0]["version"], "1.9-r2")
        self.assertEqual(query("arch=~amd64")[0]["version"], "1.10")
        self.assertEqual(query("arch=arm64"), [])
        self.assertEqual(query("arch=~x86"), [])
        self.assertEqual(query("flag=gtk&flag=spell")[0]["version"], "1.9-r2")
        self.assertEqual(query("flag=gtk&flag=markdown"), [])
        keywords = {r["value"] for r in api("/api/search")["facets"]["arch"]}
        self.assertEqual(keywords, {"amd64", "~amd64", "~arm64", "-arm64", "x86", "-x86"})
        self.assertEqual([r["atom"] for r in query("arch=-x86")], ["app-editors/quill"])
        self.assertEqual([r["atom"] for r in query("arch=x86")], ["dev-libs/ink"])
        self.assertEqual(query("arch=-arm64")[0]["keyword_conflict"], True)
        self.assertIn("Conflicting KEYWORDS", fetch("/app-editors/archive")[0])

    def test_filter_exclusions(self):
        def atoms(args):
            return [r["atom"] for r in api("/api/search?" + args)["items"]]

        ink, quill, archive = "dev-libs/ink", "app-editors/quill", "app-editors/archive"
        self.assertEqual(atoms("exclude_category=app-editors"), [ink])
        self.assertEqual(atoms("exclude_category=dev-libs&exclude_category=app-editors"), [])
        self.assertEqual(atoms("exclude_category=app-editors,dev-libs"), [])
        self.assertEqual(atoms("category=dev-libs&category=app-editors"), [ink, quill, archive])
        self.assertEqual(atoms("q=quill&exclude_repo=gentoo&exclude_arch=~amd64"), [])
        self.assertEqual(atoms("repo=gentoo&exclude_flag=spell"), [ink])
        self.assertEqual(atoms("exclude_flag=spell&exclude_flag=markdown"), [ink, archive])
        self.assertEqual(atoms("exclude_dep=dev-libs%2Fink"), [ink, archive])
        self.assertEqual(atoms("arch=amd64&exclude_arch=~arm64"), [ink])
        self.assertEqual(atoms("exclude_arch=amd64&exclude_arch=~amd64"), [archive])
        for key in ["amd64", "~amd64", "-amd64"]:
            self.assertEqual(atoms("q=quill&exclude_arch=" + key), [])
        self.assertEqual(atoms("exclude_arch=x86&repo=gentoo"), [])
        self.assertEqual(atoms("exclude_arch=x86&exclude_arch=amd64"), [archive])
        self.assertEqual(atoms("arch=~amd64&exclude_arch=amd64"), [archive])
        self.assertEqual(api("/api/search?q=quill&exclude_arch=x86")["items"][0]["repo"], "local-kit")
        body = fetch("/newest?arch=amd64&arch=~arm64&exclude_repo=local-kit")[0]
        self.assertIn('href="/app-editors/quill"', body)
        self.assertNotIn('href="/app-editors/archive"', body)

    def test_localized_metadata(self):
        page = fetch("/app-editors/quill")[0]
        self.assertIn("Edit text with dev-libs/ink.", page)
        self.assertIn("Text bearbeiten.", page)
        self.assertIn("mailto:editor%40example.org", page)
        self.assertIn("Check spelling while editing", page)
        self.assertEqual(page.count("Test Editor"), 1)
        flags = fetch("/use")[0]
        self.assertIn("Enable spelling support", flags)
        self.assertIn("Rechtschreibprüfung", flags)
        self.assertNotIn("Check spelling while editing", flags)
        categories = fetch("/browse")[0]
        self.assertIn('class="tile nf-editor" aria-hidden="true"', categories)
        self.assertIn('class="tile nf-code" aria-hidden="true"', categories)
        self.assertNotIn('class="tile ', fetch("/use")[0])
        self.assertIn("Texteditoren", categories)
        self.assertIn("Editors for documents and source code.", categories)

    def test_exact_names(self):
        self.assertEqual(api("/api/filters?field=flag&q=spe"), ["spell"])
        self.assertIn("dev-libs/ink", api("/api/filters?field=dep&q=ink"))
        self.assertEqual(api("/api/search?flag=spell&repo=local-kit")["found"], 0)
        self.assertEqual(api("/api/search?q=never-ever")["found"], 0)
        for key in ("flag", "exclude_flag", "repo", "category", "exclude_category", "arch"):
            with self.assertRaises(HTTPError) as error:
                fetch("/?" + key + "=never-ever")
            self.assertEqual(error.exception.code, 400)

    def test_filter_controls(self):
        query = "/?q=quill&arch=amd64&arch=~arm64&exclude_repo=local-kit&exclude_flag=markdown"
        html = fetch(query)[0]
        self.assertIn('id="search"', html)
        native = html.split('<form id="search"', 1)[1].split('</form>', 1)[0]
        self.assertEqual(native.count('value="Apply filters"'), 2)
        self.assertIn('type="submit" name="cycle_arch" value="amd64"', native)
        options = re.findall(r'name="cycle_arch" value="([^"]+)" data-state="([^"]+)"', html)
        self.assertEqual(options[:3], [("amd64", "stable"), ("arm64", "testing"), ("x86", "any")])
        self.assertEqual(len(options), len({name for name, state in options}))
        self.assertNotIn('type="checkbox" form="search" name="arch"', html)
        self.assertIn('name="arch" value="amd64">', html)
        self.assertIn('name="arch" value="~arm64">', html)
        for key, value in [("exclude_repo", "local-kit"), ("exclude_flag", "markdown")]:
            self.assertRegex(html, f'name="{key}" value="{value}" [^>]+ checked>')
        self.assertEqual(html.count('class="chip excluded"'), 2)
        self.assertIn('name="category" value="dev-libs"', fetch("/?category=app-editors")[0])
        self.assertIn('name="repo" value="local-kit"', fetch("/?repo=gentoo")[0])
        with urlopen(BASE + "/?arch=amd64&arch=~arm64&flag=&exclude_flag=") as response:
            self.assertEqual(response.geturl(), BASE + "/?arch=amd64&arch=~arm64")

    def test_arch_row_native_cycle(self):
        path = "/?arch=~arm64&q=quill"
        for state, expected in [("testing", "arch=~amd64"), ("stable", "arch=amd64"),
                                ("disabled", "arch=-amd64"), ("excluded", "exclude_arch=amd64"),
                                ("any", None)]:
            with urlopen(BASE + path + "&cycle_arch=amd64&page=2") as response:
                path = response.geturl()[len(BASE):]
                body = response.read().decode()
            self.assertNotIn("cycle_arch", path)
            self.assertNotIn("page=", path)
            self.assertIn("arch=~arm64", path)
            self.assertIn("q=quill", path)
            if expected:
                self.assertIn(expected, path)
            else:
                self.assertNotIn("amd64", path)
            self.assertIn(f'name="cycle_arch" value="amd64" data-state="{state}"', body)

    def test_issue_sources(self):
        if os.environ.get("GPO_PKGCHECK") == "1":
            qa, _ = fetch("/issues?source=pkgcheck")
            self.assertIn("pkgcheck causes", qa)
            self.assertNotIn("Internal causes", qa)
            self.assertNotIn("pkgcraft causes", qa)
            self.assertIn("InvalidCopyright", fetch("/issues?source=pkgcheck&cause=qa-style")[0])
            self.assertIn("MaintainerWithoutProxy", fetch("/issues?source=pkgcheck&cause=qa-maintainers")[0])
            self.assertNotIn("nonexistent package: dev-libs/ink", qa)
            self.assertIn("pkgcheck · error", qa)
            self.assertIn('aria-label="Severity"', qa)
            warnings = fetch("/issues?repo=gentoo&severity=warning&source=pkgcheck")[0]
            self.assertIn('name="severity" value="warning"', warnings)
            self.assertIn('severity=error&amp;source=pkgcheck', warnings)
            self.assertIn("MaintainerWithoutProxy:", warnings)
            self.assertNotIn("pkgcheck · error", warnings)
            self.assertNotIn("pkgcheck · style", warnings)
            style = fetch("/issues?source=pkgcheck&exclude_severity=warning&exclude_severity=error")[0]
            self.assertIn("RedundantLongDescription:", style)
            self.assertNotIn("pkgcheck · warning", style)
            self.assertNotIn("pkgcheck · error", style)
            self.assertIn("Remove exclusion for Severity · warning", style)
            exact_level = fetch("/issues?severity=warning&cause=InvalidCopyright")[0]
            self.assertIn("No matching issues", exact_level)
            self.assertIn("severity=error", exact_level)
            self.assertIn('MaintainerWithoutProxy <span class="severity">warning</span>', qa)
            self.assertIn('cause=InvalidCopyright&amp;source=pkgcheck', qa)
            self.assertNotIn('cause=qa-style', qa)
            exact = fetch("/issues?source=pkgcheck&cause=InvalidCopyright")[0]
            self.assertIn("InvalidCopyright:", exact)
            self.assertNotIn("InvalidLicenseHeader:", exact)
            hidden = fetch("/issues?source=pkgcheck&exclude_cause=InvalidCopyright")[0]
            self.assertNotIn("InvalidCopyright:", hidden)
            self.assertIn("InvalidLicenseHeader:", hidden)
            self.assertNotIn("Non-public feed address", qa)
        issues, _ = fetch("/issues?source=pkgcraft")
        self.assertIn("wrong-name.ebuild", issues)
        self.assertNotIn("Non-public feed address", issues)
        internal, _ = fetch("/issues?source=internal")
        self.assertIn("Non-public feed address", internal)
        self.assertNotIn("wrong-name.ebuild", internal)
        self.assertNotIn("wrong-name.ebuild", fetch("/issues?exclude_source=pkgcraft")[0])

    def test_package_icons(self):
        for path in ("/", "/browse"):
            page, headers = fetch(path)
            self.assertIn('class="tile nf-editor" aria-hidden="true"', page)
            policy = headers["Content-Security-Policy"]
            self.assertIn("font-src 'self'", [rule.strip() for rule in policy.split(";")])
        css = fetch("/style.css?v=6")[0]
        for path in ("/icons.woff2?v=3", "/color.woff2"):
            self.assertIn(f'url("{path}")', css)
            with urlopen(BASE + path, timeout=15) as response:
                self.assertEqual(response.headers.get_content_type(), "font/woff2")
                font = response.read()
                self.assertEqual(font[:4], b"wOF2")
                self.assertEqual(len(font), int.from_bytes(font[8:12], "big"))

    def test_shared_filters(self):
        for path in ("/", "/issues", "/news"):
            panel = fetch(path)[0].split("<aside>", 1)[1].split("</aside>", 1)[0]
            self.assertIn('for="filters"', panel)
            self.assertIn('class="panel filters"', panel)
            self.assertIn('id="facet-repo"', panel)
            self.assertIn('class="choice"', panel)
        for path in ("/issues", "/overlays"):
            self.assertIn('class="chips directory-filters filter-group" aria-label="Maintenance"', fetch(path)[0])
        news = fetch("/news?repo=gentoo")[0]
        self.assertIn('class="filter" href="/news" aria-current="page"', news)

    def test_issue_overlay_sidebar(self):
        def sidebar(query):
            page = fetch("/issues?" + query)[0]
            return page.split('<aside>', 1)[1].split("</aside>", 1)[0]

        feeds = sidebar("cause=feed")
        self.assertIn('id="name-repo"', feeds)
        self.assertIn('name="repo" placeholder="overlay"', feeds)
        self.assertIn('name="exclude_repo" placeholder="overlay"', feeds)
        self.assertIn('value="Apply filters"', feeds)
        self.assertIn("gentoo</span><small>1", feeds)
        self.assertIn('href="/issues?cause=feed&amp;repo=gentoo"', feeds)
        self.assertIn('href="/issues?cause=feed&amp;exclude_repo=gentoo"', feeds)
        self.assertNotIn("local-kit", feeds)
        selected = sidebar("repo=gentoo&source=internal")
        self.assertIn('aria-current="page"><span class="value" title="gentoo">gentoo', selected)
        self.assertIn("local-kit", selected)
        self.assertIn('href="/issues?source=internal">All overlays', selected)
        self.assertNotIn("gentoo</span>", sidebar("exclude_repo=gentoo"))

    def test_issue_filters(self):
        reports = fetch("/issues?repo=local-kit&cause=keyword-conflict&outcome=partial&kind=invalid")[0]
        self.assertIn("Conflicting KEYWORDS for arm64", reports)
        self.assertEqual(reports.count('<article class="entry issue">'), 1)
        self.assertIn('name="cause" value="keyword-conflict"', reports)
        self.assertIn('name="outcome" value="partial"', reports)
        self.assertNotIn("wrong-name.ebuild", reports)
        self.assertIn("No matching issues", fetch("/issues?cause=keyword-conflict&outcome=skipped")[0])
        hidden = fetch("/issues?exclude_cause=feed&exclude_cause=keyword-conflict")[0]
        self.assertNotIn("Conflicting KEYWORDS for", hidden)
        self.assertNotIn("Non-public feed address", hidden)
        self.assertIn("wrong-name.ebuild", hidden)
        self.assertIn("Non-public feed address", fetch("/issues?cause=feed")[0])
        self.assertIn("gone.git", fetch("/issues?cause=sync&outcome=skipped")[0])
        self.assertIn("wrong-name.ebuild", fetch("/issues?cause=path")[0])

    def test_directory_exclusions(self):
        news = fetch("/news?exclude_repo=local-kit")[0]
        self.assertNotIn("Toolchain update", news)
        self.assertIn("Example repository", news)
        self.assertIn('name="exclude_repo" value="local-kit"', news)
        self.assertNotIn("fatal:", fetch("/issues?exclude_repo=gone")[0])
        self.assertNotIn("wrong-name.ebuild", fetch("/issues?exclude_kind=invalid")[0])
        for path, key, value in [("/overlays", "repo", "local-kit"), ("/browse", "category", "dev-libs"),
                                 ("/use", "flag", "spell")]:
            directory = fetch(path)[0]
            target = f"/{value}" if key == "category" else f"/?{key}={value}"
            self.assertIn(f'href="{target}"', directory)
            self.assertNotIn('class="minus"', directory.split('<div class="panel">')[-1])
            self.assertNotIn(f"exclude_{key}", directory)

    def test_arrow_links_open_new_tabs(self):
        for path in ("/", "/newest", "/about", "/news", "/issues", "/overlays", "/glsa", "/app-editors/quill"):
            html = fetch(path)[0]
            arrows = re.findall(r'<a ([^>]+)>((?:(?!</a>).)*?)</a>', html, re.S)
            checked = 0
            for attrs, body in arrows:
                if "M5 19 19 5" in body or "M4 12h16" in body:
                    self.assertIn('target="_blank"', attrs)
                    self.assertIn('rel="noopener noreferrer"', attrs)
                    checked += 1
            self.assertGreater(checked, 0)
            self.assertNotRegex(html, r'<a [^>]*href="/about"[^>]*target=')

    def test_detail_and_ebuild(self):
        versions = api("/api/package?atom=app-editors%2Fquill")["items"]
        self.assertEqual([v["version"] for v in versions], ["1.10", "1.9-r2"])
        self.assertIn("spell", versions[1]["flags"])
        self.assertEqual(versions[1]["deps"], ["dev-libs/ink"])
        self.assertNotIn("source", versions[1])
        path = "/ebuild/" + versions[1]["id"]
        html, _ = fetch("/app-editors/quill")
        self.assertIn(path, html)
        self.assertIn("Reverse dependencies", html)
        self.assertEqual(html.count('<details id="v'), 2)
        self.assertIn("data-auto-expand", html)
        self.assertEqual(html.count('src="/search.js"'), 1)
        self.assertNotRegex(html, r'<details [^>]*class="panel release"[^>]* open')
        summaries = re.findall(r'<summary class="release-head">(.*?)</summary>', html)
        self.assertEqual(len(summaries), 2)
        self.assertIn('=app-editors/quill-1.10::', summaries[0])
        self.assertIn('href="/overlays?repo=local-kit"', summaries[0])
        self.assertIn('Added in Git · 13 Sep 2020', summaries[0])
        self.assertIn("Keywords", html)
        self.assertTrue(all("Keywords" not in row for row in summaries))
        self.assertIn('href="/?repo=local-kit"', html)
        html, _ = fetch(path)
        self.assertIn("notes &amp; letters", html)
        code, headers = fetch(path + "?download=1")
        self.assertIn("quill-1.9-r2.ebuild", headers["Content-Disposition"])
        self.assertIn("inherit paper", code)
        self.assertEqual(headers.get_content_type(), "text/plain")

    def test_sitemap_and_canonicals(self):
        origin = os.environ.get("GPO_PUBLIC_URL", BASE).rstrip("/")
        robots, headers = fetch("/robots.txt")
        self.assertEqual(headers.get_content_type(), "text/plain")
        self.assertIn("User-agent: *", robots)
        self.assertIn("Sitemap: " + origin + "/sitemap.xml", robots)
        self.assertNotIn("Disallow:", robots)
        with concurrent.futures.ThreadPoolExecutor(4) as pool:
            responses = list(pool.map(fetch, ["/sitemap.xml"] * 4))
        xml, headers = responses[0]
        self.assertTrue(all(body == xml for body, _ in responses))
        self.assertEqual(headers.get_content_type(), "application/xml")
        root = ET.fromstring(xml)
        ns = "{http://www.sitemaps.org/schemas/sitemap/0.9}"
        self.assertEqual(root.tag, ns + "urlset")
        paths = ["/", "/browse", "/overlays", "/use", "/glsa", "/news", "/about",
                 "/app-editors", "/dev-libs", "/app-editors/quill", "/app-editors/archive", "/dev-libs/ink"]
        self.assertCountEqual([loc.text for loc in root.iter(ns + "loc")], [origin + p for p in paths])
        for path in paths:
            body, headers = fetch(path)
            self.assertNotIn("X-Robots-Tag", headers)
            self.assertIn('<meta name="robots" content="index, follow">', body)
            self.assertIn('<meta name="description" content="', body)
            self.assertIn(f'<link rel="canonical" href="{origin}{path}">', body)
        self.assertIn('href="/app-editors"', fetch("/browse")[0])
        self.assertIn('href="/dev-libs"', fetch("/dev-libs/ink")[0])
        self.assertIn("&lt;ink&gt;", fetch("/dev-libs/ink")[0].split("</head>")[0])
        for invalid in ["/sitemap-0.xml", "/sitemap-1.xml", "/sitemap-.xml", "/sitemap-2x.xml",
                        "/nonexistent-category"]:
            with self.assertRaises(HTTPError) as err:
                fetch(invalid)
            self.assertEqual(err.exception.code, 404)
            self.assertEqual(err.exception.headers["X-Robots-Tag"], "noindex, follow")

    def test_noindex(self):
        item = api("/api/package?atom=app-editors%2Fquill")["items"][0]
        source = "/ebuild/" + item["id"]
        for path in ["/?q=quill", "/?arch=amd64", "/?page=2", "/about?utm_source=example",
                     "/overlays?status=listed", "/app-editors/quill?foo", "/dev-libs?sort=name",
                     "/issues", "/healthz", "/api/search", source, source + "?download=1"]:
            body, headers = fetch(path)
            self.assertEqual(headers["X-Robots-Tag"], "noindex, follow", path)
            self.assertEqual(fetch(path, "HEAD")[1]["X-Robots-Tag"], "noindex, follow", path)
            if headers.get_content_type() == "text/html":
                self.assertIn('<meta name="robots" content="noindex, follow">', body, path)
                self.assertNotIn('rel="canonical"', body, path)

    def test_no_js(self):
        for path, phrase in [("/", "app-editors"), ("/overlays", "local-kit"),
                             ("/use", "spell"), ("/browse", "dev-libs"),
                             ("/?sort=updated", "Last updated"), ("/dev-libs/ink", "&lt;ink&gt;")]:
            body, headers = fetch(path)
            self.assertIn(phrase, body)
            self.assertIn("script-src 'self'", headers["Content-Security-Policy"])
            self.assertNotRegex(body, re.compile(r'<script(?! defer src="/search.js"></script>)|javascript:|\sonclick=', re.I))
        self.assertIn('method="get"', fetch("/")[0])
        self.assertIn("No matching packages", fetch("/?q=qzzttvyxw")[0])
        self.assertIn("local-kit", fetch("/overlays?q=local")[0])
        self.assertNotIn("<img", fetch("/?q=%3Cimg%3E")[0])
        self.assertEqual(fetch("/style.css","HEAD")[0], "")

    def test_package_updates(self):
        for path in ["/", "/?q=quill", "/?sort=updated", "/?q=unknown-thing"]:
            page = fetch(path)[0]
            self.assertIn("4 ebuilds in the full index", page)
            self.assertNotIn('href="/newest"', page)
        with urlopen(BASE + "/newest?repo=local-kit") as response:
            self.assertEqual(response.geturl(), BASE + "/?repo=local-kit&sort=updated")
        body = fetch("/?sort=updated")[0]
        self.assertIn("timestamp in the future", body)
        self.assertLess(body.index("20 Dec 2021"), body.index("01 Jan 2099"))
        self.assertIn("Added in Git · Unknown", fetch("/dev-libs/ink")[0])
        results = api("/api/search?repo=local-kit&sort=updated")
        self.assertEqual(results["total_ebuilds"], 4)
        self.assertEqual(results["items"][0]["atom"], "app-editors/quill")
        self.assertEqual(results["items"][0]["last_updated"], 1640000000)
        releases = api("/api/package?atom=app-editors%2Fquill")["items"]
        self.assertEqual([r["added"] for r in releases], [1600000000, 1630000000])
        self.assertEqual([r["updated"] for r in releases], [1600000000, 1640000000])
        self.assertEqual([r["last_updated"] for r in releases], [1640000000, 1640000000])

    def test_public_diagnostics(self):
        body, headers = fetch("/issues")
        self.assertIn('href="/issues" aria-current="page"', body)
        self.assertIn("script-src 'self'", headers["Content-Security-Policy"])
        self.assertIn("Invalid data", body)
        self.assertIn("Compatibility", body)
        self.assertIn("wrong-name.ebuild", body)
        self.assertIn("profiles/eapi", body)
        self.assertNotIn("/state/", body)
        self.assertNotIn("/tmp/", body)
        self.assertIn('<details class="diagnostic"><summary>Error log', body)
        self.assertIn("pkgcraft: app-editors/wrong-name", body)
        failed = fetch("/issues?repo=gone")[0]
        self.assertIn("https://example.org/gone.git", failed)
        self.assertIn("fatal:", failed)
        self.assertIn("git clone", fetch("/issues?q=git+clone")[0])
        self.assertNotIn("SECRET_CANARY", body)
        self.assertNotIn("<script>", body)
        invalid, _ = fetch("/issues?kind=invalid")
        self.assertNotIn("profiles/eapi", invalid)
        self.assertIn("wrong-name.ebuild", invalid)
        self.assertNotIn("wrong-name.ebuild", fetch("/issues?repo=gentoo")[0])
        self.assertIn("No matching issues", fetch("/issues?q=missing-substring")[0])
        detail = fetch("/app-editors/archive")[0]
        self.assertIn("Partial metadata", detail)
        self.assertIn('href="/issues?q=app-editors%2Farchive-1&amp;repo=local-kit"', detail)
        self.assertNotIn(">Partial</span>", fetch("/?q=archive")[0])
        entry = api("/api/search?q=archive")["items"][0]
        self.assertTrue(entry["partial"])
        self.assertEqual(entry["description"], "Legacy editor")
        self.assertEqual(api("/api/search?q=archive&arch=amd64")["found"], 0)

    def test_maintenance(self):
        for path in ("/overlays?maintenance=unmaintained&repo=gentoo", "/app-editors/quill"):
            page, _ = fetch(path)
            self.assertIn('class="maintenance unmaintained"', page)
        page, _ = fetch("/overlays?maintenance=archived")
        self.assertNotIn('class="overlay"', page)

    def test_custom_overlays(self):
        combined, _ = fetch("/overlays")
        self.assertIn('href="/overlays?source=custom"', combined)
        self.assertIn('>Custom</span>', combined)
        custom, _ = fetch("/overlays?source=custom")
        self.assertIn('name="source" value="custom"', custom)
        self.assertIn('href="/?repo=local-kit"', custom)
        self.assertIn('Test overlay outside Layman', custom)
        self.assertIn("Fixture maintainer", custom)
        self.assertIn("kit-dev", custom)
        self.assertIn("kit-maintainer", custom)
        self.assertIn("mailto:kit2%40example.org", custom)
        self.assertNotIn('class="sources"', custom)
        self.assertIn("← synced via this", custom)
        self.assertIn("mailto:kit%40example.org", custom)
        self.assertIn("&quot;owners&quot;", custom)
        self.assertNotIn('Test master', custom)
        self.assertIn('local-kit.git', custom)
        layman, _ = fetch("/overlays?source=layman")
        self.assertIn('Test master', layman)
        self.assertIn("Test Owner", layman)
        self.assertIn("&lt;repo quality=", layman)
        self.assertNotIn('local-kit', layman)
        self.assertIn("No entries found", fetch("/overlays?source=custom&q=master")[0])
        entry = api("/api/search?repo=local-kit&q=quill")["items"][0]
        self.assertEqual(entry["version"], "1.10")
        self.assertEqual(entry["added"], 1600000000)
        self.assertFalse(entry["partial"])
        self.assertIn("Last updated 20 Dec 2021", fetch("/?repo=local-kit")[0])

    def test_repository_feeds(self):
        news, _ = fetch("/news?q=repository")
        self.assertIn("A &lt;test&gt; news item.", news)
        all_news = fetch("/news")[0]
        self.assertLess(all_news.index("Toolchain update"), all_news.index("Example repository"))
        self.assertIn("Editor update", all_news)
        self.assertIn('href="/news/local-kit/2026-02-02-toolchain"', all_news)
        self.assertIn("Duplicate translation", fetch("/news/local-kit/2026-02-02-toolchain")[0])
        article = fetch("/news/gentoo/2024-01-01-external")[0]
        self.assertIn("Author: Fixture", article)
        self.assertIn("Keyword: amd64", article)
        self.assertIn("External news.", article)
        self.assertNotIn("Duplicate translation", all_news)
        self.assertIn('href="/news?repo=local-kit"', all_news)
        local = fetch("/news?repo=local-kit")[0]
        self.assertIn("Build with &lt;clang&gt; &amp; friends.", local)
        self.assertNotIn("Example repository", local)
        self.assertIn('name="repo" value="local-kit"', local)
        self.assertNotIn("Toolchain update", fetch("/news?repo=gentoo")[0])
        archive = fetch("/glsa")[0]
        self.assertIn("External advisory", archive)
        self.assertEqual(archive.count("Ink fixture"), 1)
        self.assertIn("Showing cached Gentoo GLSAs", archive)
        advisory = fetch("/glsa?q=dev-libs%2Fink")[0]
        self.assertIn("Ink fixture", advisory)
        self.assertIn("amd64 arm64", advisory)
        self.assertIn('<span class="vulnerable"><b>Affected</b><code>&lt; 1.2 · slot 0', advisory)
        self.assertIn('<span class="unaffected"><b>Unaffected</b><code>≥ 1.2 · slot 0', advisory)
        self.assertIn("≥ 1.0-r4 (same version, revisions only)", advisory)
        self.assertIn("Ink fixture", fetch("/glsa?q=1.0-r4")[0])
        self.assertNotIn("Ink fixture", fetch("/glsa?q=quill")[0])

    def test_http_errors(self):
        for path, code in [("/api/search?arch=~", 400), ("/api/search?arch=--x86", 400),
                           ("/?cycle_arch=~amd64",400), ("/issues?cause=made-up",400),
                           ("/issues?exclude_cause=made-up",400), ("/issues?outcome=made-up",400),
                           ("/api/search?exclude_arch=~amd64%60", 400),
                           ("/api/search?exclude_dep=invalid", 400),
                           ("/api/search?exclude_category=ok&exclude_category=%60", 400),
                           ("/issues?exclude_kind=bogus", 400), ("/overlays?exclude_source=bogus", 400),
                           ("/overlays?status=bogus", 400), ("/overlays?source=unknown", 400), ("/api/search?page=0", 400), ("/api/search?flag=%60", 400),
                           ("/api/package?atom=not-an-atom", 400), ("/missing/thing", 404),
                           ("/ebuild/" + "0"*64, 404)]:
            with self.assertRaises(HTTPError) as err:
                fetch(path)
            self.assertEqual(err.exception.code, code)
        with self.assertRaises(HTTPError) as err:
            fetch("/", "POST")
        self.assertEqual(err.exception.code, 405)

    def test_concurrent_reads(self):
        with concurrent.futures.ThreadPoolExecutor(5) as pool:
            responses = list(pool.map(api, ["/api/search?q=quill"] * 20))
        self.assertTrue(all(r["found"] == 1 for r in responses))


if __name__ == "__main__":
    if sys.argv[1:] in (["--index-time"], ["--web-time"]):
        footer = fetch("/about")[0].split("<footer>")[1]
        times = re.findall(r'<time datetime="([^"]+)">', footer)
        print(times[1 if sys.argv[1] == "--web-time" else 0])
    else:
        unittest.main(verbosity=2)
