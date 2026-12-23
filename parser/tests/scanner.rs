use serde_json::Value;
use std::{fs, path::Path, process::Command};

fn fixtures() -> &'static Path {
    Path::new(concat!(env!("CARGO_MANIFEST_DIR"), "/../fixtures"))
}

#[test]
fn cached_repos_preserve_gentoo_semantics() {
    let dir = tempfile::tempdir().unwrap();
    let file = dir.path().join("packages.jsonl");
    let status = Command::new(env!("CARGO_BIN_EXE_gpo-scan"))
        .args(["--output", file.to_str().unwrap()])
        .arg(fixtures().join("gentoo"))
        .arg(fixtures().join("local-kit"))
        .status()
        .unwrap();
    assert!(status.success());
    let rows = fs::read_to_string(file)
        .unwrap()
        .lines()
        .map(|s| serde_json::from_str::<Value>(s).unwrap())
        .collect::<Vec<_>>();
    assert_eq!(rows.len(), 3);
    let r = rows.iter().find(|r| r["version"] == "1.9-r2").unwrap();
    let newer = rows.iter().find(|r| r["version"] == "1.10").unwrap();
    assert!(r["rank"].as_i64() < newer["rank"].as_i64());
    assert_eq!(r["atom"], newer["atom"]);
    assert_ne!(r["id"], newer["id"]);
    assert_eq!(r["alpha"], newer["alpha"]);
    assert_eq!(r["arch"], serde_json::json!(["amd64", "~arm64", "-x86"]));
    assert_eq!(newer["arch"], serde_json::json!(["~amd64"]));
    assert_eq!(r["deps"], serde_json::json!(["dev-libs/ink"]));
    assert!(r["flags"].as_array().unwrap().iter().any(|f| f == "spell"));
    assert!(r["iuse"].as_array().unwrap().iter().any(|f| f == "+gtk"));
    assert!(r["source"].as_str().unwrap().contains("inherit paper"));
}

#[test]
fn failed_scan_keeps_the_last_snapshot() {
    let dir = tempfile::tempdir().unwrap();
    let file = dir.path().join("packages.jsonl");
    fs::write(&file, "old").unwrap();
    let broken = dir.path().join("broken");
    fs::create_dir_all(broken.join("profiles")).unwrap();
    fs::write(broken.join("profiles/repo_name"), "broken\n").unwrap();
    let result = Command::new(env!("CARGO_BIN_EXE_gpo-scan"))
        .arg("--strict")
        .arg("--output")
        .arg(&file)
        .arg(fixtures().join("gentoo"))
        .arg(&broken)
        .output()
        .unwrap();
    assert!(!result.status.success());
    assert_eq!(fs::read_to_string(file).unwrap(), "old");
}

fn overlay(base: &Path) -> std::path::PathBuf {
    let dst = base.join("local-kit");
    assert!(
        Command::new("cp")
            .arg("-R")
            .arg(fixtures().join("local-kit"))
            .arg(&dst)
            .status()
            .unwrap()
            .success()
    );
    dst
}

fn inspect(repo: &Path) -> (Vec<Value>, Value) {
    let file = repo.parent().unwrap().join("test.jsonl");
    let run = Command::new(env!("CARGO_BIN_EXE_gpo-scan"))
        .arg("--output")
        .arg(&file)
        .arg(fixtures().join("gentoo"))
        .arg(repo)
        .output()
        .unwrap();
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
    let rows = fs::read_to_string(&file)
        .unwrap()
        .lines()
        .map(|s| serde_json::from_str::<Value>(s).unwrap())
        .filter(|v| v["repo"] != "gentoo")
        .collect();
    let report =
        serde_json::from_slice(&fs::read(file.with_extension("issues.json")).unwrap()).unwrap();
    (rows, report)
}

#[test]
fn empty_overlay_and_invalid_files_have_different_reasons() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let package = repo.join("app-editors/quill");
    fs::remove_file(package.join("quill-1.10.ebuild")).unwrap();
    let (rows, report) = inspect(&repo);
    assert_eq!(rows, [] as [serde_json::Value; 0]);
    assert_eq!(report["empty_repos"], serde_json::json!(["local-kit"]));

    fs::write(package.join("wrong-name.ebuild"), "EAPI=8\n").unwrap();
    let (rows, report) = inspect(&repo);
    assert_eq!(rows, [] as [serde_json::Value; 0]);
    assert_eq!(report["empty_repos"], serde_json::json!([]));
    assert_eq!(report["skipped"], 1);
}

#[test]
fn compatibility_is_local_and_preserves_real_ebuild_eapi() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let name = "asus-vivobook-16-snapdragon-x";
    fs::write(repo.join("profiles/repo_name"), name).unwrap();
    let cache = repo.join("metadata/md5-cache/app-editors/quill-1.10");
    fs::write(
        &cache,
        fs::read_to_string(&cache).unwrap().replace(
            "~amd64",
            "~amd64-linux ia64 ppc-macos ~sh ~amd64-fbsd ~x86-fbsd",
        ),
    )
    .unwrap();
    let eapi = repo.join("profiles/eapi");
    for old in [None, Some("0"), Some("2"), Some("4")] {
        if let Some(old) = old {
            fs::write(&eapi, old).unwrap();
        } else {
            fs::remove_file(&eapi).unwrap();
        }
        let (rows, report) = inspect(&repo);
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0]["partial"], false, "{report}");
        assert_eq!(rows[0]["repo"], name);
        assert_eq!(rows[0]["eapi"], "8");
        assert!(
            rows[0]["arch"]
                .as_array()
                .unwrap()
                .iter()
                .any(|v| v == "ia64")
        );
        assert!(!report.to_string().contains("\"invalid\""));
        assert_eq!(fs::read_to_string(&eapi).ok().as_deref(), old);
        assert_eq!(
            fs::read_to_string(repo.join("profiles/repo_name")).unwrap(),
            name
        );
    }
}

#[test]
fn incorrect_metadata_remains_searchable_and_gets_a_diagnostic() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let cache = repo.join("metadata/md5-cache/app-editors/quill-1.10");
    let original = fs::read_to_string(&cache).unwrap();
    for (good, bad, reason) in [
        ("~amd64", "~ar64", "ar64"),
        ("~amd64", "*", "KEYWORDS"),
        ("RDEPEND=dev-libs/ink", "RDEPEND=test? ( )", "dependency"),
        (
            "DESCRIPTION=Small editor with Markdown support\n",
            "",
            "DESCRIPTION",
        ),
    ] {
        fs::write(&cache, original.replace(good, bad)).unwrap();
        let (rows, report) = inspect(&repo);
        assert_eq!(rows[0]["partial"], true, "{report}");
        assert_eq!(rows[0]["description"], "Small editor with Markdown support");
        assert_eq!(rows[0]["arch"], serde_json::json!(["~amd64"]));
        assert_eq!(report["partial"], 1);
        assert!(
            report["issues"]
                .as_array()
                .unwrap()
                .iter()
                .any(|r| r["kind"] == "invalid"
                    && r["subject"] == "app-editors/quill-1.10"
                    && r["message"].as_str().unwrap().contains(reason)
                    && r["log"]
                        .as_str()
                        .unwrap()
                        .starts_with("pkgcraft: app-editors/quill-1.10::")
                    && r["log"] != r["message"]),
            "{report}"
        );
        assert!(!report.to_string().contains(tmp.path().to_str().unwrap()));
    }
}

#[test]
fn stale_cache_is_not_an_invalid_ebuild() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let path = repo.join("app-editors/quill/quill-1.10.ebuild");
    let source = fs::read_to_string(&path).unwrap();
    fs::write(&path, format!("{source}\n# new revision\n")).unwrap();
    let (rows, report) = inspect(&repo);
    assert_eq!(rows[0]["partial"], true);
    assert!(
        report["issues"]
            .as_array()
            .unwrap()
            .iter()
            .any(|issue| issue["kind"] == "unavailable"
                && issue["log"]
                    .as_str()
                    .unwrap()
                    .contains("mismatched ebuild checksum")),
        "{report}"
    );
}

#[test]
fn missing_master_only_recovers_static_fields() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    fs::write(
        repo.join("metadata/layout.conf"),
        "masters = gentoo-bootstrap\n",
    )
    .unwrap();
    fs::write(
        repo.join("app-editors/quill/quill-1.10.ebuild"),
        "EAPI=8\nDESCRIPTION=\"$EMPTY\"\nSLOT=2\nf() { DESCRIPTION='private'; }\n",
    )
    .unwrap();
    let (rows, report) = inspect(&repo);
    assert_eq!(rows[0]["description"], "");
    assert_eq!(rows[0]["slot"], "2");
    assert_eq!(rows[0]["partial"], true);
    assert!(report.to_string().contains("gentoo-bootstrap"));
}

#[test]
fn safe_internal_links_are_read_and_unreadable_files_are_all_reported() {
    use std::os::unix::fs::symlink;
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let dir = repo.join("app-editors/quill");
    symlink("quill-1.10.ebuild", dir.join("quill-1.10-r1.ebuild")).unwrap();
    fs::copy(dir.join("quill-1.10.ebuild"), dir.join("quill.template")).unwrap();
    symlink("quill.template", dir.join("quill-1.10-r2.ebuild")).unwrap();
    let outside = tmp.path().join("secret.ebuild");
    fs::write(&outside, "NEVER_PUBLISH").unwrap();
    symlink(&outside, dir.join("quill-3.ebuild")).unwrap();
    fs::write(dir.join("wrong-name.ebuild"), "NEVER_PUBLISH").unwrap();
    for i in 4..17 {
        fs::write(dir.join(format!("quill-{i}.ebuild")), "").unwrap();
    }
    let (rows, report) = inspect(&repo);
    assert_eq!(rows.len(), 3);
    assert_eq!(report["skipped"], 15);
    assert_eq!(
        report["issues"]
            .as_array()
            .unwrap()
            .iter()
            .filter(|v| v["kind"] == "invalid")
            .count(),
        15
    );
    assert!(!format!("{rows:?}{report}").contains("NEVER_PUBLISH"));
    assert!(rows.iter().all(|v| v["added"] == 0));
}

fn git(root: &Path, args: &[&str], time: u64) {
    let date = format!("@{time} +0000");
    let status = Command::new("git")
        .current_dir(root)
        .env("GIT_AUTHOR_DATE", &date)
        .env("GIT_COMMITTER_DATE", &date)
        .args([
            "-c",
            "user.name=Test",
            "-c",
            "user.email=test@example.org",
            "-c",
            "commit.gpgsign=false",
        ])
        .args(args)
        .status()
        .unwrap();
    assert!(status.success());
}

#[test]
fn first_git_addition_survives_edits_readds_and_new_versions() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let file = repo.join("app-editors/quill/quill-1.10.ebuild");
    let commit = |time| {
        git(&repo, &["add", "-A"], time);
        git(&repo, &["commit", "-qm", "test"], time);
    };
    git(&repo, &["init", "-q"], 1_600_000_000);
    commit(1_600_000_000);
    fs::write(&file, "EAPI=8\nDESCRIPTION=Revised\n").unwrap();
    commit(1_610_000_000);
    let (rows, _) = inspect(&repo);
    assert_eq!(rows[0]["added"], 1_600_000_000);
    assert_eq!(rows[0]["updated"], 1_610_000_000);
    assert_eq!(rows[0]["last_updated"], 1_610_000_000);
    fs::remove_file(&file).unwrap();
    commit(1_620_000_000);
    fs::write(&file, "EAPI=8\nDESCRIPTION=Returned\n").unwrap();
    fs::copy(&file, file.with_file_name("quill-1.11.ebuild")).unwrap();
    commit(1_630_000_000);
    let (rows, _) = inspect(&repo);
    assert_eq!(rows[0]["added"], 1_600_000_000);
    assert_eq!(rows[1]["added"], 1_630_000_000);
    assert!(rows.iter().all(|r| r["first_seen"] == 1_600_000_000));
    assert!(rows.iter().all(|r| r["last_updated"] == 1_630_000_000));
    fs::remove_file(&file).unwrap();
    commit(1_635_000_000);
    let (rows, _) = inspect(&repo);
    assert_eq!(rows.len(), 1);
    assert_eq!(rows[0]["added"], 1_630_000_000);
    assert_eq!(rows[0]["first_seen"], 1_600_000_000);
    git(
        tmp.path(),
        &[
            "clone",
            "-q",
            "--depth=1",
            &format!("file://{}", repo.display()),
            "shallow",
        ],
        1_640_000_000,
    );
    let (rows, _) = inspect(&tmp.path().join("shallow"));
    assert!(rows.iter().all(|r| r["added"] == 0 && r["first_seen"] == 0));
}

#[test]
fn files_created_while_merging_get_the_merge_date() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let file = repo.join("app-editors/quill/quill-1.10.ebuild");
    let commit = |time| {
        git(&repo, &["add", "-A"], time);
        git(&repo, &["commit", "-qm", "test"], time);
    };
    git(&repo, &["init", "-q", "-b", "main"], 1_600_000_000);
    commit(1_600_000_000);
    git(&repo, &["checkout", "-qb", "side"], 1_610_000_000);
    fs::copy(&file, file.with_file_name("quill-1.11.ebuild")).unwrap();
    commit(1_610_000_000);
    git(&repo, &["checkout", "-q", "main"], 1_620_000_000);
    git(
        &repo,
        &["merge", "--quiet", "--no-ff", "--no-commit", "side"],
        1_620_000_000,
    );
    fs::copy(&file, file.with_file_name("quill-1.12.ebuild")).unwrap();
    commit(1_620_000_000);
    let history = gpo_scan::history::History::local(&repo).unwrap();
    assert_eq!(
        history.added["app-editors/quill/quill-1.10.ebuild"],
        1_600_000_000
    );
    assert_eq!(
        history.added["app-editors/quill/quill-1.11.ebuild"],
        1_610_000_000
    );
    assert_eq!(
        history.added["app-editors/quill/quill-1.12.ebuild"],
        1_620_000_000
    );
}

#[test]
fn conflicting_keyword_states_are_reported_for_cached_and_partial_ebuilds() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    let cache = repo.join("metadata/md5-cache/app-editors/quill-1.10");
    let original = fs::read_to_string(&cache).unwrap();
    let keyword_issues = |report: &Value| {
        report["issues"]
            .as_array()
            .unwrap()
            .iter()
            .filter(|i| {
                i["cause"] == "keyword-conflict"
                    && i["kind"] == "invalid"
                    && i["atom"] == "app-editors/quill"
            })
            .count()
    };
    for words in [
        "amd64 ~amd64",
        "~amd64 -amd64",
        "amd64 -amd64",
        "amd64 ~amd64 -amd64",
    ] {
        fs::write(&cache, original.replace("~amd64", words)).unwrap();
        let (rows, report) = inspect(&repo);
        assert_eq!(keyword_issues(&report), 1, "{report}");
        assert_eq!(rows[0]["keyword_conflict"], true);
        assert_eq!(
            rows[0]["arch"].as_array().unwrap().len(),
            words.split_whitespace().count()
        );
    }
    fs::remove_file(cache).unwrap();
    for (words, expected) in [
        ("amd64\n~amd64", 1),
        ("amd64 amd64 -x86", 0),
        ("ar64 ~ar64", 1),
        ("-* amd64", 0),
        ("$DYNAMIC", 0),
    ] {
        fs::write(
            repo.join("app-editors/quill/quill-1.10.ebuild"),
            format!("EAPI=8\nKEYWORDS=\"{words}\"\n"),
        )
        .unwrap();
        let (rows, report) = inspect(&repo);
        assert_eq!(rows[0]["partial"], true);
        assert_eq!(keyword_issues(&report), expected, "{report}");
        if words == "ar64 ~ar64" {
            assert_eq!(rows[0]["arch"], serde_json::json!([]));
        }
        assert!(
            report["issues"]
                .as_array()
                .unwrap()
                .iter()
                .any(|i| i["cause"] == "missing-cache")
        );
    }
}

#[test]
fn no_cache_still_reports_invalid_literal_fields() {
    let tmp = tempfile::tempdir().unwrap();
    let repo = overlay(tmp.path());
    fs::remove_dir_all(repo.join("metadata/md5-cache")).unwrap();
    fs::write(
        repo.join("app-editors/quill/quill-1.10.ebuild"),
        "EAPI=8\nKEYWORDS=\"*\"\nBDEPEND=\"test? ( )\"\nRDEPEND=\"$DYNAMIC\"\nPDEPEND=\"  net-fs/samba  \"\n",
    )
    .unwrap();
    let (rows, report) = inspect(&repo);
    assert_eq!(rows.len(), 1);
    let diagnostics = report.to_string();
    assert!(
        diagnostics.contains("KEYWORDS") && diagnostics.contains("BDEPEND"),
        "{diagnostics}"
    );
    assert!(!diagnostics.contains("RDEPEND") && !diagnostics.contains("DYNAMIC"));
    assert!(!diagnostics.contains("PDEPEND"));
}

#[test]
fn history_must_match_the_selected_git_tree_or_a_generated_mirrors_upstream() {
    use gpo_scan::history::sources;
    let upstream = "https://example.org/dev";
    let backup = "git://example.org/backup";
    let mirror = "https://example.org/gentoo-mirror/tree";
    let mut entry = serde_json::json!({"transport":"git", "source_url":backup, "sources":[
        {"type":"git","url":upstream}, {"type":"git","url":backup}, {"type":"git","url":mirror}
    ]});
    assert_eq!(sources(&entry).collect::<Vec<_>>(), [backup]);
    entry["source_url"] = serde_json::json!(mirror);
    assert_eq!(sources(&entry).collect::<Vec<_>>(), [upstream, backup]);
}
