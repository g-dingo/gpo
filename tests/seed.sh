#!/bin/sh
# Use real Git and gpo-sync. Resolve the example.org URLs to local fixture
# repositories so the test exercises the full pipeline without external I/O.
set -eu
state=${GPO_STATE:-/state}
fixtures=${GPO_FIXTURES:-/fixtures}
export GPO_CUSTOM_OVERLAYS=${GPO_CUSTOM_OVERLAYS:-"$fixtures/custom-overlays.json"}
export GPO_XML=${GPO_XML:-"$fixtures/repositories.xml"}
export GPO_REPOS=${GPO_REPOS:-"gentoo gone local-kit"}
job=gpo-job
if [ -x ./scripts/job.sh ]; then job=./scripts/job.sh; fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

seed_git() {
    dest="$tmp/$1.git"
    cp -R "$fixtures/$1" "$dest"
    # pkgcheck reads Manifests even for these packages without distfiles.
    for ebuild in "$dest"/*/*/*.ebuild; do touch "$(dirname "$ebuild")/Manifest"; done
    format=sha1
    if [ "$1" = local-kit ]; then format=sha256; fi
    git -C "$dest" init -q --object-format="$format"
    # The first quill version was removed before the current two existed.
    # Ink was first published in an overlay which no longer ships it.
    if [ "$1" = gentoo ]; then
        retired=app-editors/quill/quill-0.8.ebuild
        first=1500000000
    else
        retired=dev-libs/ink/ink-0.5.ebuild
        first=1550000000
    fi
    mkdir -p "$dest/$(dirname "$retired")"
    printf 'EAPI=7\n' > "$dest/$retired"
    git -C "$dest" add -f "$retired"
    GIT_AUTHOR_DATE="@$first +0000" GIT_COMMITTER_DATE="@$first +0000" \
        git -C "$dest" -c user.name=Tests -c user.email=tests@example.org \
        -c commit.gpgsign=false commit -qm "First appearance"
    git -C "$dest" rm -q "$retired"
    git -C "$dest" add -f .
    if [ "$1" = gentoo ]; then
        # The scanner should leave a version with no recorded Git date undated.
        git -C "$dest" rm -q --cached dev-libs/ink/ink-1.ebuild
    fi
    GIT_AUTHOR_DATE="@$2 +0000" GIT_COMMITTER_DATE="@$2 +0000" \
        git -C "$dest" -c user.name=Tests -c user.email=tests@example.org \
        -c commit.gpgsign=false commit -qm "Seed $1"
}
seed_git gentoo 1630000000
seed_git local-kit 1600000000
# Simulate a clock set much too far ahead on a later commit.
kit="$tmp/local-kit.git"
mkdir -p "$kit/app-editors/archive"
printf '%s\n' 'EAPI=4' 'DESCRIPTION="Legacy editor"' 'KEYWORDS="~arm64 -arm64"' > "$kit/app-editors/archive/archive-1.ebuild"
git -C "$kit" add -f app-editors/archive
GIT_AUTHOR_DATE="@1600000001 +0000" GIT_COMMITTER_DATE="@4070908800 +0000" \
  git -C "$kit" -c user.name=Tests -c user.email=tests@example.org \
  -c commit.gpgsign=false commit -qm "Future timestamp"
# External news lives at the archive root, separate from metadata/news.
archive="$tmp/news.git"
git init -q "$archive"
mkdir -p "$archive/2024-01-01-external"
printf '%s\n' 'Title: Archived Gentoo notice' 'Posted: 2024-01-01' 'Author: Fixture' \
    'Display-If-Keyword: amd64' '' 'External news.' > "$archive/2024-01-01-external/2024-01-01-external.en.txt"
git -C "$archive" add -f .
git -C "$archive" -c user.name=Tests -c user.email=tests@example.org -c commit.gpgsign=false commit -qm News
export GPO_NEWS_URL=https://example.org/news.git
# The dedicated archive overlaps the checkout and adds one advisory.
archive="$tmp/glsa.git"
git init -q "$archive"
cp "$fixtures/gentoo/metadata/glsa/test.xml" "$archive/local.xml"
sed 's/000000-00/202602-01/g;s/Ink fixture/External advisory/g' "$archive/local.xml" > "$archive/extra.xml"
git -C "$archive" add -f .
git -C "$archive" -c user.name=Tests -c user.email=tests@example.org -c commit.gpgsign=false commit -qm GLSA
export GPO_GLSA_URL=https://example.org/glsa.git
export TEST_GIT="$(command -v git)" TEST_ORIGIN="$tmp"
cat > "$tmp/git" <<'GIT'
#!/bin/sh
export GIT_ALLOW_PROTOCOL=file
printf '%s\n' "$*" >> "$TEST_ORIGIN/git-calls"
exec "$TEST_GIT" -c "url.file://$TEST_ORIGIN/.insteadOf=https://example.org/" "$@"
GIT
chmod +x "$tmp/git"
export PATH="$tmp:$PATH"

gpo-sync --xml "$GPO_XML" --state "$state" --list | grep -q '^local-kit[[:space:]]'
# Custom entries are listed even when only Gentoo is selected.
GPO_STATE="$tmp/only" GPO_REPOS=gentoo "$job" sync
test ! -d "$tmp/only/repos/local-kit"
if grep -Eq 'example.org/(local-kit|unselected|gone)\.git' "$tmp/git-calls"; then
    echo "Unexpected Git request for an unselected overlay" >&2
    exit 1
fi
grep -q '"local-kit"' "$tmp/only/registry.json"
# "gone" stays unavailable, "gentoo" uses its second URL, and local-kit
# comes from the custom file. A repeat exercises incremental history fetch.
for pass in 1 2; do
    if [ "$pass" = 2 ]; then mv "$tmp/glsa.git" "$tmp/offline.git"; fi
    "$job" sync
    grep -q 'External advisory' "$state/registry.json"
    if [ "$pass" = 2 ]; then grep -q 'Showing cached Gentoo GLSAs' "$state/registry.json"; fi
    test "$(git -C "$state/repos/local-kit" rev-parse --show-object-format)" = sha256
    test "$(git -C "$state/repos/gentoo" rev-parse --is-shallow-repository)" = false
    test "$(git -C "$state/repos/gentoo" rev-parse --is-bare-repository)" = false
    test "$(cat "$state/managed/gentoo")" = https://example.org/gentoo.git
    if [ "$pass" = 1 ]; then
        # The second sync must count this edit without resetting first appearance.
        master="$tmp/gentoo.git"
        file=app-editors/quill/quill-1.9-r2.ebuild
        printf '\n# Edit without a version bump\n' >> "$master/$file"
        digest=$(md5sum "$master/$file")
        sed -i "s/^_md5_=.*/_md5_=${digest%% *}/" "$master/metadata/md5-cache/app-editors/quill-1.9-r2"
        GIT_AUTHOR_DATE="@1640000000 +0000" GIT_COMMITTER_DATE="@1640000000 +0000" \
            git -C "$master" -c user.name=Tests -c user.email=tests@example.org \
            -c commit.gpgsign=false commit -qam "Edit quill"
    fi
done
mkdir -p "$state/repos/gentoo/dev-libs/ink"
cp "$fixtures/gentoo/dev-libs/ink/ink-1.ebuild" "$state/repos/gentoo/dev-libs/ink/"
case "$(printf '%s' "${GPO_TEST_GENERATE:-0}" | tr '[:upper:]' '[:lower:]')" in
    1|true|yes|on) rm -f "$state/repos/gentoo/metadata/md5-cache/app-editors/quill-1.9-r2";;
esac
kit="$state/repos/local-kit"
rm -f "$kit/profiles/eapi"
touch "$kit/app-editors/archive/wrong-name.ebuild"
