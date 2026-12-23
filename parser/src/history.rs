//! Track the first addition and latest edit of each ebuild independently of checkout mtimes.
//! Only the sync binary contacts a remote. The scanner can also read a trusted
//! local Git checkout when it is given a repository path directly.
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{BufRead, BufReader};
use std::path::Path;
use std::process::{Command, Stdio};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;

#[derive(Default, Deserialize, Serialize)]
pub struct History {
    pub url: String,
    head: String,
    #[serde(default)]
    merge_aware: bool,
    pub added: BTreeMap<String, u64>,
    #[serde(default)]
    pub updated: BTreeMap<String, u64>,
}

fn git(dir: &Path) -> Command {
    let mut cmd = Command::new("git");
    cmd.arg("-C")
        .arg(dir)
        .env("GIT_ALLOW_PROTOCOL", "https")
        .env("GIT_TERMINAL_PROMPT", "0")
        .env("GIT_NO_LAZY_FETCH", "1")
        .env("GIT_NO_REPLACE_OBJECTS", "1")
        .args([
            "-c",
            "core.hooksPath=/dev/null",
            "-c",
            "log.showSignature=false",
        ]);
    cmd
}

fn read_git(dir: &Path, args: &[&str]) -> Result<String> {
    let output = git(dir).args(args).output()?;
    if !output.status.success() {
        return Err(format!(
            "git rev-parse: {}",
            String::from_utf8_lossy(&output.stderr).trim()
        )
        .into());
    }
    Ok(String::from_utf8(output.stdout)?.trim().to_owned())
}

fn oid(s: &str) -> bool {
    matches!(s.len(), 40 | 64) && s.bytes().all(|v| v.is_ascii_hexdigit())
}

// Gentoo's sync mirrors include generated caches. Their commit times can
// differ from the original overlay, so prefer the source repository for dates.
pub fn sources(entry: &serde_json::Value) -> impl Iterator<Item = &str> {
    fn generated(url: &str) -> bool {
        url.contains("/gentoo-mirror/") || url.contains("/repo/sync/")
    }
    let selected = entry["source_url"].as_str().filter(|url| !url.is_empty());
    entry["sources"]
        .as_array()
        .into_iter()
        .flatten()
        .filter(move |s| {
            if entry["transport"] == "mercurial" {
                s["type"] == "mercurial" && s["url"] == entry["source_url"]
            } else {
                s["type"] == "git" && selected.is_none_or(|url| generated(url) || s["url"] == url)
            }
        })
        .filter_map(|s| s["url"].as_str())
        .filter(|url| {
            (url.starts_with("https://") || url.starts_with("http://") || url.starts_with("git://"))
                && !url.contains(['@', '?', '#', '\\'])
                && !generated(url)
        })
}

impl History {
    /// # Errors
    /// Returns an error when the history file cannot be opened or decoded.
    pub fn load(path: &Path) -> Result<Self> {
        Ok(serde_json::from_reader(BufReader::new(File::open(path)?))?)
    }

    /// # Errors
    /// Returns an error for missing, shallow or unreadable Git history.
    pub fn local(dir: &Path) -> Result<Self> {
        if !dir.join(".git").exists() {
            return Err("no local Git history".into());
        }
        let mut history = Self::default();
        history.update(dir, "HEAD")?;
        Ok(history)
    }

    fn update(&mut self, dir: &Path, revision: &str) -> Result<()> {
        if read_git(dir, &["rev-parse", "--is-shallow-repository"])? != "false" {
            return Err("shallow Git history".into());
        }
        let head = read_git(dir, &["rev-parse", "--verify", revision])?;
        if !oid(&head) {
            return Err("invalid Git object id".into());
        }
        // Direct (offline) scans start from a fresh history. The sync service
        // maintains the incremental cache for managed checkouts.
        let mut errors = tempfile::tempfile()?;
        let mut child = git(dir)
            .args([
                "log",
                "--root",
                "--no-renames",
                "--no-ext-diff",
                "--no-textconv",
                "--diff-filter=AM",
                "--diff-merges=combined",
                "--format=%x00/%ct",
                "--name-status",
                "-z",
                &head,
                "--",
            ])
            .stderr(errors.try_clone()?)
            .stdout(Stdio::piped())
            .spawn()?;
        let mut timestamp = 0;
        let output = BufReader::new(child.stdout.take().unwrap());
        let parse = (|| -> Result<()> {
            let mut addition = None;
            for field in output.split(0) {
                let field = field?;
                if field.is_empty() {
                    continue;
                }
                if let Some(is_new) = addition.take() {
                    if let Ok(path) = std::str::from_utf8(&field)
                        && timestamp > 0
                        && path.ends_with(".ebuild")
                        && path.split('/').count() == 3
                    {
                        if is_new {
                            self.added
                                .entry(path.to_owned())
                                .and_modify(|t| *t = (*t).min(timestamp))
                                .or_insert(timestamp);
                        }
                        self.updated
                            .entry(path.to_owned())
                            .and_modify(|t| *t = (*t).max(timestamp))
                            .or_insert(timestamp);
                    }
                } else if let Some(date) = field.strip_prefix(b"/") {
                    timestamp = std::str::from_utf8(date)?.parse()?;
                } else {
                    let status = field.strip_prefix(b"\n").unwrap_or(&field);
                    addition = Some(status.iter().all(|c| *c == b'A'));
                }
            }
            if addition.is_some() {
                return Err("Incomplete Git log".into());
            }
            Ok(())
        })();
        if !child.wait()?.success() {
            use std::io::{Read, Seek};
            errors.rewind()?;
            let mut log = Vec::new();
            errors.take(4096).read_to_end(&mut log)?;
            return Err(format!("git log failed: {}", String::from_utf8_lossy(&log)).into());
        }
        parse?;
        self.head = head;
        self.merge_aware = true;
        Ok(())
    }
}
