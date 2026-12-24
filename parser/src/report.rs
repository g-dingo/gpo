//! Keep the short classification separate from the public diagnostic excerpt.
use gpo_scan::diagnostic::public_log;
use pkgcraft::dep::Cpv;
use serde::Serialize;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Serialize)]
pub struct Issue {
    source: &'static str,
    repo: String,
    kind: &'static str,
    cause: &'static str,
    subject: String,
    atom: String,
    message: String,
    log: String,
    action: &'static str,
}

impl Issue {
    pub fn pkgcraft(&mut self) -> &mut Self {
        self.source = "pkgcraft";
        self
    }

    pub fn with_log(&mut self, log: &str) {
        let log = public_log(log);
        if !log.is_empty() {
            self.log = log;
        }
    }

    pub fn priority(&self) -> u8 {
        match self.kind {
            "invalid" => 0,
            "unavailable" => 1,
            _ => 2,
        }
    }
}

#[derive(Default, Serialize)]
pub struct Report {
    pub issues: Vec<Issue>,
    pub indexed: usize,
    pub partial: usize,
    pub skipped: usize,
    pub dated: usize,
    pub empty_repos: Vec<String>,
    pub descriptions: BTreeMap<String, BTreeMap<String, String>>,
    pub filters: BTreeMap<&'static str, BTreeSet<String>>,
}

impl Report {
    pub fn record_filters(&mut self, row: &serde_json::Value) {
        for key in ["repo", "category"] {
            if let Some(name) = row[key].as_str() {
                self.filters.entry(key).or_default().insert(name.to_owned());
            }
        }
        let deps = self.filters.entry("dep").or_default();
        if let Some(atom) = row["atom"].as_str() {
            deps.insert(atom.to_owned());
        }
        for (key, field) in [("arch", "arch"), ("flag", "flags"), ("dep", "deps")] {
            let names = self.filters.entry(key).or_default();
            for name in row[field]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(serde_json::Value::as_str)
            {
                let name = if key == "arch" {
                    name.trim_start_matches(['~', '-'])
                } else {
                    name
                };
                names.insert(name.to_owned());
            }
        }
    }

    pub fn has_skipped_files(&self, repo: &str) -> bool {
        self.issues.iter().any(|issue| {
            issue.repo == repo && issue.action == "Skipped" && issue.subject.ends_with(".ebuild")
        })
    }

    pub fn record(
        &mut self,
        repo: &str,
        kind: &'static str,
        cause: &'static str,
        subject: &str,
        message: impl Into<String>,
        action: &'static str,
    ) -> &mut Issue {
        let message = message.into();
        let log = public_log(&format!("gpo-scan: [{repo}] {subject}: {message}"));
        self.issues.push(Issue {
            source: "internal",
            repo: repo.to_owned(),
            kind,
            cause,
            subject: subject.to_owned(),
            atom: String::new(),
            message,
            log,
            action,
        });
        self.issues.last_mut().unwrap()
    }

    pub fn package(
        &mut self,
        repo: &str,
        cpv: &Cpv,
        kind: &'static str,
        cause: &'static str,
        message: impl Into<String>,
        action: &'static str,
    ) -> &mut Issue {
        let issue = self.record(repo, kind, cause, &cpv.to_string(), message, action);
        issue.atom = cpv.cpn().to_string();
        issue
    }
}

fn token_after<'a>(s: &'a str, prefix: &str) -> Option<&'a str> {
    s.split_once(prefix)?
        .1
        .split_whitespace()
        .next()
        .filter(|v| {
            v.len() <= 48
                && v.chars()
                    .all(|c| c.is_ascii_alphanumeric() || "_-+.*~".contains(c))
        })
}

pub fn classify(s: &str, generating: bool) -> (&'static str, &'static str, String) {
    if let Some(arch) = token_after(s, "nonexistent arch: ") {
        return (
            "invalid",
            "keywords",
            format!("Unknown architecture in KEYWORDS ({arch})."),
        );
    }
    if let Some(key) = token_after(s, "missing required value: ") {
        return (
            "invalid",
            "metadata",
            format!("Missing required metadata field {key}."),
        );
    }
    if let Some(master) = token_after(s, "nonexistent masters: ") {
        return (
            "unavailable",
            "masters",
            format!("Required master {master} is unavailable."),
        );
    }
    if let Some(eapi) = token_after(s, "unsupported EAPI: ") {
        return (
            "compatibility",
            "eapi",
            format!("pkgcraft does not support EAPI {eapi}."),
        );
    }
    let (kind, cause, message) = if s.contains("invalid keyword: *") {
        (
            "invalid",
            "keywords",
            "pkgcraft rejects a bare * in KEYWORDS.",
        )
    } else if s.contains("invalid keyword") {
        ("invalid", "keywords", "Invalid value in KEYWORDS.")
    } else if s.contains("invalid dependency") {
        ("invalid", "dependencies", "Invalid dependency expression.")
    } else if s.contains("PYTHON_COMPAT") {
        (
            "compatibility",
            "python",
            "No supported implementation in PYTHON_COMPAT.",
        )
    } else if s.contains("failed loading eclass") || s.contains("nonexistent eclass") {
        (
            "compatibility",
            "eclass",
            "An inherited eclass is missing or incompatible with this ebuild.",
        )
    } else if s.contains("mismatched eclass checksum") || s.contains("mismatched ebuild checksum") {
        (
            "unavailable",
            "stale-cache",
            "The cached metadata no longer matches the ebuild or its eclasses.",
        )
    } else if s.contains("missing md5-cache") {
        (
            "unavailable",
            "missing-cache",
            "No metadata cache entry. Generation is disabled.",
        )
    } else if s.contains("nonexistent masters") {
        (
            "unavailable",
            "masters",
            "One or more required masters are unavailable.",
        )
    } else if s.contains("invalid repo") {
        (
            "invalid",
            "repository",
            "Repository configuration could not be parsed.",
        )
    } else if s.contains("invalid metadata") || s.contains("parsing failure") {
        (
            "invalid",
            "metadata",
            "pkgcraft rejected the ebuild metadata.",
        )
    } else if generating {
        (
            "unavailable",
            "generation",
            "pkgcraft could not load metadata with generation enabled.",
        )
    } else {
        (
            "unavailable",
            "metadata",
            "pkgcraft could not load metadata.",
        )
    };
    (kind, cause, message.to_owned())
}

#[test]
fn generation_errors_are_separate_from_invalid_metadata_and_cache_misses() {
    assert_eq!(
        classify("Bad file descriptor (os error 9)", true).1,
        "generation"
    );
    assert_eq!(classify("invalid metadata", true).1, "metadata");
    assert_eq!(classify("missing md5-cache", false).1, "missing-cache");
}
