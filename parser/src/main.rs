//! Emit one JSON document per (repository, category, package, version).
//! The scanner has no connection to Typesense or to the HTTP server.
mod checkout;
mod descriptions;
mod report;
use checkout::LEGACY;
use gpo_scan::history::History;
use gpo_scan::valid_id;
use pkgcraft::{
    config::Config,
    dep::{Cpv, DependencySet, Flatten, Version},
    pkg::{
        Package,
        ebuild::{EbuildPkg, keyword::Keyword},
    },
    repo::{
        EbuildRepo, Repo, Repository,
        ebuild::cache::{Cache, CacheEntry},
    },
};
use rayon::prelude::*;
use report::{Report, classify};
use serde_json::{Value, json};
use std::{
    collections::{BTreeMap, BTreeSet},
    env, fs,
    io::{BufWriter, Write},
    path::{Path, PathBuf},
};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;

fn metadata(repo: &EbuildRepo, cpv: &Cpv, generate: bool) -> Result<Value> {
    let raw = repo.get_pkg_raw(cpv.clone())?;
    if !generate {
        repo.metadata()
            .cache()
            .get(&raw)
            .ok_or("missing md5-cache")??
            .to_metadata(&raw)?;
    }
    let pkg = EbuildPkg::try_from(raw)?;
    let keywords = pkg
        .keywords()
        .iter()
        .map(ToString::to_string)
        .collect::<Vec<_>>();
    let flags = pkg
        .iuse()
        .iter()
        .map(pkgcraft::pkg::ebuild::iuse::Iuse::flag)
        .collect::<Vec<_>>();
    let iuse = pkg
        .iuse()
        .iter()
        .map(ToString::to_string)
        .collect::<Vec<_>>();
    let deps = pkg
        .dependencies([])
        .into_iter_flatten()
        .filter(|dep| dep.blocker().is_none())
        .map(|dep| dep.cpn().to_string())
        .collect::<BTreeSet<_>>();
    let mut expressions = BTreeMap::new();
    for (name, value) in [
        ("RDEPEND", pkg.rdepend()),
        ("DEPEND", pkg.depend()),
        ("BDEPEND", pkg.bdepend()),
        ("IDEPEND", pkg.idepend()),
        ("PDEPEND", pkg.pdepend()),
    ] {
        if !value.is_empty() {
            expressions.insert(name, value.to_string());
        }
    }
    Ok(json!({
        "partial":false, "description":pkg.description(),
        "homepage": pkg.homepage().iter().collect::<Vec<_>>(),
        "license": pkg.license().to_string(), "eapi": pkg.eapi().to_string(),
        "slot": pkg.fullslot().to_string(), "masked": pkg.masked(), "live": pkg.live(),
        "keywords": keywords, "flags": flags, "iuse": iuse,
        "required_use": pkg.required_use().to_string(),
        "deps": deps, "expressions": expressions,
    }))
}

// Only recover literal, unconditional global assignments from pkgcraft's Bash
// syntax tree. Do not execute shell fragments or invent missing dependencies.
fn literal_fields(source: &str) -> BTreeMap<String, String> {
    let tree = pkgcraft::bash::Tree::new(source.into());
    let mut fields = BTreeMap::new();
    for node in tree
        .iter_global()
        .filter(|n| n.kind() == "variable_assignment")
    {
        let Some(key) = node.name() else { continue };
        if !matches!(
            key,
            "DESCRIPTION"
                | "SLOT"
                | "EAPI"
                | "HOMEPAGE"
                | "LICENSE"
                | "KEYWORDS"
                | "DEPEND"
                | "RDEPEND"
                | "BDEPEND"
                | "IDEPEND"
                | "PDEPEND"
        ) {
            continue;
        }
        fields.remove(key);
        if node.has_error() || node.parent().is_none_or(|n| n.kind() != "program") {
            continue;
        }
        let Some(v) = node
            .as_str()
            .strip_prefix(key)
            .and_then(|v| v.strip_prefix('='))
        else {
            continue;
        };
        if v.contains(['$', '`', '\\']) || (key != "KEYWORDS" && v.contains('\n')) {
            continue;
        }
        let value = if let Some(inner) = v.strip_prefix('"').and_then(|s| s.strip_suffix('"')) {
            if inner.contains('"') {
                continue;
            }
            inner
        } else if let Some(inner) = v.strip_prefix('\'').and_then(|s| s.strip_suffix('\'')) {
            if inner.contains('\'') {
                continue;
            }
            inner
        } else if v.chars().all(|c| {
            c.is_ascii_alphanumeric() || "._/-+".contains(c) || (key == "KEYWORDS" && c == '~')
        }) {
            v
        } else {
            continue;
        };
        fields.insert(key.to_owned(), value.to_owned());
    }
    fields
}

fn partial(
    source: &str,
    overlay: &Overlay,
    cpv: &Cpv,
    report: &mut Report,
    check_literals: bool,
) -> Value {
    let fields = literal_fields(source);
    let field = |k: &str| fields.get(k).map_or("", String::as_str);
    // A missing cache or master can hide independent errors in the file.
    // Validate explicit values without assuming what an eclass would export.
    if check_literals {
        let invalid = |cause, message: String, log: String, report: &mut Report| {
            report
                .package(&overlay.name, cpv, "invalid", cause, message, "Partial")
                .pkgcraft()
                .with_log(&log);
        };
        for word in field("KEYWORDS").split_whitespace() {
            let Ok(keyword) = Keyword::try_new(word) else {
                let msg = if word == "*" {
                    "pkgcraft rejects a bare * in KEYWORDS."
                } else {
                    "Invalid literal value in KEYWORDS."
                };
                invalid(
                    "keywords",
                    msg.into(),
                    format!("pkgcraft: invalid keyword: {word}"),
                    report,
                );
                break;
            };
            if let Some(repo) = &overlay.repo
                && keyword.arch() != "*"
                && !repo.arches().is_empty()
                && !repo.arches().contains(keyword.arch())
            {
                invalid(
                    "keywords",
                    format!("Unknown architecture in KEYWORDS ({}).", keyword.arch()),
                    format!("KEYWORDS: {word} is absent from the repository architecture list."),
                    report,
                );
                break;
            }
        }
        if let Ok(eapi) = field("EAPI").parse::<&'static pkgcraft::eapi::Eapi>() {
            for key in ["DEPEND", "RDEPEND", "BDEPEND", "IDEPEND", "PDEPEND"] {
                // Match the whitespace normalization of generated metadata.
                let value = field(key).split_whitespace().collect::<Vec<_>>().join(" ");
                if !value.is_empty()
                    && let Err(e) = DependencySet::package(&value, eapi)
                {
                    invalid(
                        "dependencies",
                        format!("Invalid dependency expression in {key}."),
                        format!("pkgcraft: {key}: {e}"),
                        report,
                    );
                }
            }
        }
    }
    // Keep literal keywords even if unrelated metadata is missing. Do not
    // evaluate shell expressions or turn the wildcard into an architecture.
    let keywords = field("KEYWORDS")
        .split_whitespace()
        .filter_map(|word| Keyword::try_new(word).ok())
        .map(|kw| kw.to_string())
        .collect::<Vec<_>>();
    json!({
        "partial":true,"description":field("DESCRIPTION"),"slot":field("SLOT"),
        "license":field("LICENSE"),"eapi":field("EAPI"),
        "homepage":field("HOMEPAGE").split_whitespace().filter(|v|v.starts_with("https://") || v.starts_with("http://")).collect::<Vec<_>>(),
        "flags":[],"keywords":keywords,"deps":[],"expressions":{},
        "iuse":[],"flag_help":{},"required_use":""
    })
}

#[derive(Default)]
struct Options {
    jobs: usize,
    generate: bool,
    cache_only: BTreeSet<String>,
    tolerant: bool,
    output: PathBuf,
    state: Option<PathBuf>,
    catalog: Value,
    paths: Vec<(String, PathBuf)>,
}

fn options() -> Result<Options> {
    let mut args = env::args().skip(1);
    let mut jobs = env::var("GPO_SCAN_JOBS").unwrap_or_else(|_| "4".into());
    let mut auto_generate = false;
    let mut opts = Options {
        tolerant: true,
        ..Options::default()
    };
    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--jobs" => jobs = args.next().ok_or("missing --jobs value")?,
            "--generate" => opts.generate = true,
            "--generate-auto" => auto_generate = true,
            "--keep-going" => opts.tolerant = true,
            "--strict" => opts.tolerant = false,
            "--output" => opts.output = PathBuf::from(args.next().ok_or("missing output file")?),
            "--state" if opts.paths.is_empty() => {
                let dir = PathBuf::from(args.next().ok_or("missing state directory")?);
                opts.catalog = serde_json::from_slice(&fs::read(dir.join("registry.json"))?)?;
                for name in opts.catalog["selected"]
                    .as_array()
                    .ok_or("missing selected repos")?
                {
                    let name = name.as_str().ok_or("invalid repository name")?;
                    opts.paths
                        .push((name.to_owned(), dir.join("repos").join(name)));
                }
                opts.state = Some(dir);
            }
            s if s.starts_with('-') || opts.state.is_some() => {
                return Err(format!("invalid argument: {s}").into());
            }
            _ => {
                let path = PathBuf::from(arg);
                let name = fs::read_to_string(path.join("profiles/repo_name"))?;
                opts.paths.push((name.trim().to_owned(), path));
            }
        }
    }
    opts.jobs = jobs
        .parse::<usize>()
        .ok()
        .filter(|n| (1..=16).contains(n))
        .ok_or("--jobs (GPO_SCAN_JOBS) must be between 1 and 16")?;
    // The catalog includes local additions even if GPO_REPOS still has its default value.
    if auto_generate
        && !opts.generate
        && opts
            .paths
            .iter()
            .any(|(id, _)| !matches!(id.as_str(), "gentoo" | "guru"))
    {
        for (id, _) in &opts.paths {
            let entry = &opts.catalog["repos"][id];
            if matches!(entry["transport"].as_str(), Some("cvs" | "rsync"))
                || entry["source_url"]
                    .as_str()
                    .is_some_and(|url| url.starts_with("git://") || url.starts_with("http://"))
            {
                opts.cache_only.insert(id.clone());
            }
        }
        opts.generate = opts.cache_only.len() < opts.paths.len();
    }
    let mut seen = BTreeSet::new();
    if opts
        .paths
        .iter()
        .any(|(name, _)| !valid_id(name) || !seen.insert(name))
    {
        return Err("invalid or duplicate repository name".into());
    }
    if opts.paths.is_empty() || opts.output.as_os_str().is_empty() {
        return Err("usage: gpo-scan --output FILE [--jobs N] [--generate|--generate-auto] [--strict|--keep-going] (--state DIR | REPO...)".into());
    }
    Ok(opts)
}

struct Overlay {
    name: String,
    root: PathBuf,
    view: PathBuf,
    repo: Option<EbuildRepo>,
    cpvs: Vec<Cpv>,
}

fn open(
    opts: &Options,
    config: &mut Config,
    base: &Path,
    report: &mut Report,
) -> Result<Vec<Overlay>> {
    let mut overlays = Vec::new();
    let mut pending = Vec::new();
    for (name, path) in &opts.paths {
        let mut prepare = || -> Result<Overlay> {
            let root = path.canonicalize()?;
            let cpvs = checkout::discover(&root, name, opts.tolerant, report)?;
            let view = checkout::view(&root, base, name, opts.tolerant, opts.generate, report)?;
            Ok(Overlay {
                name: name.clone(),
                root,
                view,
                repo: None,
                cpvs,
            })
        };
        match prepare() {
            Ok(overlay) => pending.push(overlay),
            Err(e) if opts.tolerant && name != "gentoo" => {
                eprintln!("{name}: {e}");
                report
                    .record(
                        name,
                        "unavailable",
                        "repository",
                        "Repository",
                        "Cannot read this repository.",
                        "Skipped",
                    )
                    .with_log(&e.to_string());
            }
            Err(e) => return Err(e),
        }
    }
    // Retry overlays of overlays after loading their masters.
    while !pending.is_empty() {
        let before = pending.len();
        let mut next = Vec::new();
        for mut overlay in pending {
            let path = overlay.view.to_str().ok_or("non-UTF8 path")?;
            match config.add_repo_path(&overlay.name, path, 0) {
                Ok(Repo::Ebuild(repo)) => {
                    overlay.repo = Some(repo);
                    overlays.push(overlay);
                }
                Ok(_) => next.push((overlay, "invalid repo format".to_owned())),
                Err(e) => next.push((overlay, e.to_string())),
            }
        }
        if next.len() == before {
            for (overlay, msg) in next {
                if !opts.tolerant || overlay.name == "gentoo" {
                    return Err(msg.into());
                }
                eprintln!("{}: {msg}", overlay.name);
                let (kind, cause, reason) = classify(&msg, false);
                report
                    .record(&overlay.name, kind, cause, "Repository", reason, "Partial")
                    .pkgcraft()
                    .with_log(&msg);
                overlays.push(overlay);
            }
            break;
        }
        pending = next.into_iter().map(|(overlay, _)| overlay).collect();
    }
    Ok(overlays)
}

// Analyze both pkgcraft metadata and the static fallback. A repeated copy of
// the same token is harmless. Distinct states of one architecture conflict.
fn index_keywords(row: &mut Value, overlay: &Overlay, cpv: &Cpv, report: &mut Report) {
    let name = &overlay.name;
    let mut groups: BTreeMap<&str, BTreeSet<&str>> = BTreeMap::new();
    let mut arch = Vec::new();
    for token in row["keywords"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(Value::as_str)
    {
        let base = token.trim_start_matches(['~', '-']);
        if base == "*" || !groups.entry(base).or_default().insert(token) {
            continue;
        }
        // Diagnose even unrecognized literal architectures, but avoid putting
        // typos in the architecture selector.
        if overlay
            .repo
            .as_ref()
            .is_none_or(|repo| repo.arches().is_empty() || repo.arches().contains(base))
        {
            arch.push(token);
        }
    }
    let mut conflict = false;
    for (base, states) in groups {
        if states.len() > 1 {
            conflict = true;
            let tokens = states.into_iter().collect::<Vec<_>>().join(" ");
            report
                .package(
                    name,
                    cpv,
                    "invalid",
                    "keyword-conflict",
                    format!("Conflicting KEYWORDS for {base} ({tokens})."),
                    if row["partial"] == true {
                        "Partial"
                    } else {
                        "Indexed"
                    },
                )
                .with_log(&format!(
                    "{cpv}::{name}\nKEYWORDS contains {tokens} for the same architecture."
                ));
        }
    }
    row["arch"] = json!(arch);
    row["keyword_conflict"] = json!(conflict);
}

fn parse_one(
    overlay: &Overlay,
    cpv: &Cpv,
    generate: bool,
    tolerant: bool,
    report: &mut Report,
    warning: &mut Option<String>,
) -> Result<Option<(String, Value)>> {
    let name = &overlay.name;
    let source = match checkout::read_source(&overlay.root, cpv) {
        Ok(source) => source,
        Err(reason) if tolerant => {
            report.record(name, "invalid", "read", &cpv.to_string(), reason, "Skipped");
            report.skipped += 1;
            return Ok(None);
        }
        Err(reason) => return Err(format!("{cpv}: {reason}").into()),
    };
    let mut row = match &overlay.repo {
        Some(repo) => match metadata(repo, cpv, generate) {
            Ok(row) => {
                for arch in row["keywords"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .filter_map(Value::as_str)
                    .map(|s| s.trim_start_matches(['~', '-']))
                    .filter(|a| LEGACY.contains(a))
                {
                    report.package(
                        name,
                        cpv,
                        "compatibility",
                        "keywords",
                        format!("Historical architecture {arch} in KEYWORDS."),
                        "Indexed",
                    );
                }
                row
            }
            Err(e) if tolerant => {
                *warning = Some(format!("{name}: {cpv}: {e}"));
                let error = e.to_string();
                let (kind, cause, reason) = classify(&error, generate);
                let prefix = format!("{cpv}::{name}: ");
                let detail = error.strip_prefix(&prefix).unwrap_or(&error);
                report
                    .package(name, cpv, kind, cause, reason, "Partial")
                    .pkgcraft()
                    .with_log(&format!("pkgcraft: {prefix}{detail}"));
                partial(&source, overlay, cpv, report, kind != "invalid")
            }
            Err(e) => return Err(e),
        },
        None => partial(&source, overlay, cpv, report, true),
    };

    index_keywords(&mut row, overlay, cpv, report);
    Ok(Some((source, row)))
}

fn modified(root: &Path, cpv: &Cpv) -> u64 {
    fs::symlink_metadata(root.join(cpv.relpath().as_str()))
        .ok()
        .filter(std::fs::Metadata::is_file)
        .and_then(|meta| meta.modified().ok())
        .and_then(|time| time.duration_since(std::time::UNIX_EPOCH).ok())
        .map_or(0, |time| time.as_secs())
}
fn transport<'a>(opts: &'a Options, name: &str) -> &'a str {
    opts.catalog["repos"][name]["transport"]
        .as_str()
        .unwrap_or("git")
}
fn date_label(transport: &str) -> &'static str {
    match transport {
        "mercurial" => "Mercurial history",
        "cvs" | "rsync" => "Modification times",
        _ => "Git history",
    }
}

fn dates(opts: &Options, overlay: &Overlay, report: &mut Report) -> History {
    let name = &overlay.name;
    let history = if let Some(state) = &opts.state {
        if opts.catalog["history"] == false || matches!(transport(opts, name), "rsync" | "cvs") {
            return History::default();
        }
        History::load(&state.join("history").join(format!("{name}.json"))).and_then(|history| {
            let entry = &opts.catalog["repos"][name];
            if entry.get("sources").is_some()
                && !gpo_scan::history::sources(entry).any(|s| s == history.url)
            {
                return Err("history source changed".into());
            }
            Ok(history)
        })
    } else {
        History::local(&overlay.root)
    };
    if history.is_err()
        || opts.catalog["missing_history"]
            .as_array()
            .is_some_and(|v| v.iter().any(|s| s == name))
    {
        let issue = report.record(
            name,
            "unavailable",
            "history",
            date_label(transport(opts, name)),
            "Complete upstream history is unavailable. Package dates may be incomplete.",
            if history.is_ok() {
                "Cached dates"
            } else {
                "No dates"
            },
        );
        if let Some(log) = opts.catalog["history_errors"][name].as_str() {
            issue.with_log(log);
        } else if let Err(e) = &history {
            issue.with_log(&format!("{}: {e}", date_label(transport(opts, name))));
        }
    }
    history.unwrap_or_default()
}

// Keep only the dates of current ebuilds between the history pass and
// the parallel parser. A full history can contain many more deleted paths.
struct OverlayDates {
    dates: Vec<(u64, u64)>,
    has_history: bool,
}

fn overlay_dates(
    opts: &Options,
    overlay: &Overlay,
    report: &mut Report,
    package_dates: &mut BTreeMap<&str, (u64, u64)>,
) -> OverlayDates {
    let history = dates(opts, overlay, report);
    let mtime = matches!(transport(opts, &overlay.name), "cvs" | "rsync")
        && opts.catalog["history"] != false;
    let record = |dates: &mut BTreeMap<&str, (u64, u64)>, atom: &str, timestamp: u64| {
        if timestamp > 0
            && let Some((first, _)) = dates.get_mut(atom)
            && (*first == 0 || timestamp < *first)
        {
            *first = timestamp;
        }
    };
    // A package can move between overlays or lose all of its original
    // versions. Validate historical paths even when no such file remains.
    for (path, &timestamp) in &history.added {
        if let Some((atom, file)) = path.rsplit_once('/')
            && let Some((category, name)) = atom.split_once('/')
            && let Some(stem) = file.strip_suffix(".ebuild")
            && let Ok(cpv) = Cpv::try_new(format!("{category}/{stem}"))
            && cpv.package() == name
            && cpv.relpath().as_str() == path
        {
            record(package_dates, atom, timestamp);
        }
    }
    let dates = overlay
        .cpvs
        .iter()
        .map(|cpv| {
            let atom = cpv.cpn().to_string();
            let (added, updated) = if mtime {
                let time = modified(&overlay.root, cpv);
                record(package_dates, &atom, time);
                (time, time)
            } else {
                let path = cpv.relpath();
                let added = history.added.get(path.as_str()).copied().unwrap_or(0);
                let updated = history.updated.get(path.as_str()).copied().unwrap_or(added);
                (added, updated)
            };
            if let Some((_, last)) = package_dates.get_mut(atom.as_str()) {
                *last = (*last).max(updated);
            }
            (added, updated)
        })
        .collect();
    OverlayDates {
        dates,
        has_history: mtime || !history.added.is_empty(),
    }
}

fn sync_report(opts: &Options) -> Report {
    let mut report = Report::default();
    if let Some(repos) = opts.catalog["repos"].as_object() {
        for (name, repo) in repos {
            for feed in repo["feeds"].as_array().into_iter().flatten() {
                if feed["ok"] == false {
                    let url = feed["url"].as_str().unwrap_or_default();
                    let error = feed["error"].as_str().unwrap_or("Feed check failed");
                    report
                        .record(
                            name,
                            "unavailable",
                            "feed",
                            "Repository feed",
                            format!("Feed check failed. {error}"),
                            "Feed unavailable",
                        )
                        .with_log(&format!("{url}\n{error}"));
                }
            }
        }
    }
    for name in opts.catalog["failed"]
        .as_array()
        .into_iter()
        .flatten()
        .filter_map(Value::as_str)
        .filter(|n| valid_id(n))
    {
        let reused = opts.paths.iter().any(|(id, _)| name == id);
        let issue = report.record(
            name,
            "unavailable",
            "sync",
            "Sync",
            "No enabled source could be synchronized.",
            if reused { "Reused checkout" } else { "Skipped" },
        );
        if let Some(log) = opts.catalog["sync_errors"][name].as_str() {
            issue.with_log(log);
        }
    }
    report
}

struct ScanContext<'a> {
    opts: &'a Options,
    pool: &'a rayon::ThreadPool,
    package_dates: &'a BTreeMap<&'a str, (u64, u64)>,
    ranks: &'a BTreeMap<Version, usize>,
    alphabetical: &'a BTreeMap<String, usize>,
}
impl ScanContext<'_> {
    fn write_packages(
        &self,
        overlays: Vec<Overlay>,
        timelines: Vec<OverlayDates>,
        report: &mut Report,
        mut out: impl Write,
    ) -> Result<()> {
        let mut votes = descriptions::Votes::default();
        for (overlay, timeline) in overlays.into_iter().zip(timelines) {
            let mut docs = BTreeMap::new();
            votes.categories(&overlay.root, &overlay.cpvs);
            let name = &overlay.name;
            let dated_start = report.dated;
            let mut undated = Vec::new();
            let start = report.indexed;
            let partial_start = report.partial;

            // A master can supply executable eclasses. In auto mode use cache
            // and static data for that tree, without limiting unrelated overlays.
            let generate = self.opts.generate
                && overlay.repo.as_ref().is_some_and(|repo| {
                    !repo
                        .trees()
                        .any(|tree| self.opts.cache_only.contains(tree.id()))
                });
            let kind = transport(self.opts, name);
            // Bound memory even for Gentoo. Rayon preserves input order on collect,
            // so the only writer emits reproducible documents and diagnostics.
            for (batch, times) in overlay.cpvs.chunks(64).zip(timeline.dates.chunks(64)) {
                let parsed = self.pool.install(|| {
                    batch
                        .par_iter()
                        .map(|cpv| {
                            let mut local = Report::default();
                            let mut warning = None;
                            let parsed = parse_one(
                                &overlay,
                                cpv,
                                generate,
                                self.opts.tolerant,
                                &mut local,
                                &mut warning,
                            )
                            .map_err(|e| e.to_string());
                            (parsed, local, warning)
                        })
                        .collect::<Vec<_>>()
                });
                for ((cpv, &(added, updated)), (result, mut local, warning)) in
                    batch.iter().zip(times).zip(parsed)
                {
                    report.skipped += local.skipped;
                    report.issues.append(&mut local.issues);
                    if report.partial - partial_start < 8
                        && let Some(message) = warning
                    {
                        eprintln!("{message}");
                    }
                    let Some((source, mut row)) = result? else {
                        continue;
                    };
                    if added == 0 && undated.len() < 12 {
                        undated.push(cpv.relpath().to_string());
                    }
                    let atom = cpv.cpn().to_string();
                    docs.entry(atom.clone())
                        .or_insert_with(|| {
                            descriptions::Metadata::load(&overlay.root, &atom, &mut votes)
                        })
                        .apply(cpv, &mut row);
                    let id = blake3::hash(format!("{cpv}::{name}").as_bytes()).to_hex();
                    let (first_seen, last_updated) = self.package_dates[atom.as_str()];
                    let mut base = json!({
                        "id":id.as_str(),"atom":atom,"name":cpv.package(),"category":cpv.category(),
                        "version":cpv.pvr(),"repo":name,"rank":self.ranks[cpv.version()],"alpha":self.alphabetical[&atom],
                        "first_seen":first_seen,"last_updated":last_updated,"added":added,"updated":updated,"date_source":kind,"source":source
                    });
                    row.as_object_mut()
                        .unwrap()
                        .append(base.as_object_mut().unwrap());
                    report.record_filters(&row);
                    report.partial += usize::from(row["partial"] == true);
                    report.dated += usize::from(added > 0);
                    serde_json::to_writer(&mut out, &row)?;
                    writeln!(&mut out)?;
                    report.indexed += 1;
                }
            }
            let count = report.indexed - start;
            if timeline.has_history {
                missing_dates(
                    report,
                    name,
                    kind,
                    count - (report.dated - dated_start),
                    &undated,
                );
            }
            check_empty(report, &overlay, count, self.opts.tolerant)?;
            eprintln!(
                "{name}: {count} ebuilds, {} partial",
                report.partial - partial_start
            );
        }
        report.descriptions = votes.winners();
        Ok(())
    }
}
fn missing_dates(
    report: &mut Report,
    name: &str,
    kind: &str,
    without_dates: usize,
    undated: &[String],
) {
    let mtime = matches!(kind, "cvs" | "rsync");
    if without_dates > 0 {
        report
            .record(
                name,
                "unavailable",
                "history",
                date_label(kind),
                if mtime {
                    format!("{without_dates} ebuilds have no readable modification time.")
                } else if without_dates == 1 {
                    "One ebuild path has no recorded addition in this history.".to_owned()
                } else {
                    format!(
                        "{without_dates} ebuild paths have no recorded addition in this history."
                    )
                },
                "Dates omitted",
            )
            .with_log(&format!(
                "No timestamp found. Showing {} of {without_dates} undated paths.\n{}",
                undated.len(),
                undated.join("\n")
            ));
    }
}
fn check_empty(report: &mut Report, overlay: &Overlay, count: usize, tolerant: bool) -> Result<()> {
    let name = &overlay.name;
    if count == 0 {
        if !tolerant || name == "gentoo" {
            return Err(format!("{name} has no readable ebuilds").into());
        }
        let empty = overlay.cpvs.is_empty() && !report.has_skipped_files(name);
        if empty {
            report.empty_repos.push(name.clone());
        }
        report.record(
            name,
            "unavailable",
            if empty { "empty" } else { "repository" },
            "Repository",
            if empty {
                "No ebuild files found."
            } else {
                "No readable ebuilds found."
            },
            "Skipped",
        );
    }
    Ok(())
}
fn scan() -> Result<()> {
    let opts = options()?;
    let temp = tempfile::tempdir()?;
    let mut config = Config::new("gpo", "");
    let mut report = sync_report(&opts);
    let overlays = open(&opts, &mut config, temp.path(), &mut report)?;
    if opts.generate {
        config.finalize()?;
    }
    let pool = rayon::ThreadPoolBuilder::new()
        .num_threads(opts.jobs)
        .build()?;
    let mut versions = BTreeSet::<Version>::new();
    let mut names = BTreeSet::new();
    for cpv in overlays.iter().flat_map(|o| &o.cpvs) {
        versions.insert(cpv.version().clone());
        names.insert((cpv.package().to_ascii_lowercase(), cpv.cpn().to_string()));
    }
    let alphabetical: BTreeMap<_, _> = names
        .into_iter()
        .enumerate()
        .map(|(i, (_, atom))| (atom, i))
        .collect();
    let ranks: BTreeMap<_, _> = versions
        .into_iter()
        .enumerate()
        .map(|(i, v)| (v, i))
        .collect();
    // Resolve package dates across every selected overlay before writing
    // any document. A later filter must never change the first appearance date.
    let mut package_dates: BTreeMap<_, _> = alphabetical
        .keys()
        .map(|name| (name.as_str(), (0, 0)))
        .collect();
    let timelines: Vec<_> = overlays
        .iter()
        .map(|overlay| overlay_dates(&opts, overlay, &mut report, &mut package_dates))
        .collect();
    let parent = opts
        .output
        .parent()
        .filter(|v| !v.as_os_str().is_empty())
        .unwrap_or_else(|| Path::new("."));
    let snapshot = tempfile::NamedTempFile::new_in(parent)?;
    let mut out = BufWriter::new(snapshot.as_file());
    let context = ScanContext {
        opts: &opts,
        pool: &pool,
        package_dates: &package_dates,
        ranks: &ranks,
        alphabetical: &alphabetical,
    };
    context.write_packages(overlays, timelines, &mut report, &mut out)?;
    if report.indexed == 0 {
        return Err("no ebuilds to publish".into());
    }
    out.flush()?;
    drop(out);
    report.issues.sort_by_key(report::Issue::priority);
    let issues = tempfile::NamedTempFile::new_in(parent)?;
    serde_json::to_writer(issues.as_file(), &report)?;
    issues.persist(opts.output.with_extension("issues.json"))?;
    snapshot.persist(&opts.output)?;
    eprintln!(
        "Wrote {} ebuilds ({} partial, {} with dates), {} skipped, {} diagnostics",
        report.indexed,
        report.partial,
        report.dated,
        report.skipped,
        report.issues.len()
    );
    Ok(())
}
fn main() -> std::process::ExitCode {
    match scan() {
        Ok(()) => std::process::ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("gpo-scan: {e}");
            std::process::ExitCode::FAILURE
        }
    }
}
