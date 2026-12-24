use crate::{Result, report::Report};
use pkgcraft::dep::{Cpv, parse};
use std::fs;
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};

// These older keywords occur on valid historical ebuilds. Do not blanket-accept
// new architecture names or map a misspelling to a supported architecture.
pub const LEGACY: &[&str] = &[
    "amd64-fbsd",
    "amd64-linux",
    "ppc-macos",
    "ia64",
    "sh",
    "x86-fbsd",
    "x86-linux",
    "ppc-linux",
    "x86-macos",
];

fn entries(dir: &Path) -> std::io::Result<Vec<fs::DirEntry>> {
    let mut list = fs::read_dir(dir)?.collect::<std::io::Result<Vec<_>>>()?;
    list.sort_unstable_by_key(std::fs::DirEntry::file_name);
    Ok(list)
}

fn link_children(src: &Path, dst: &Path, except: &[&str]) -> Result<()> {
    for entry in entries(src)? {
        let name = entry.file_name();
        if name.as_encoded_bytes().starts_with(b".")
            || except.contains(&name.to_string_lossy().as_ref())
        {
            continue;
        }
        let Ok(path) = entry.path().canonicalize() else {
            continue;
        };
        if path.starts_with(src) {
            symlink(path, dst.join(name))?;
        }
    }
    Ok(())
}

// pkgcraft writes regenerated cache entries. Give it a private writable cache
// so a refresh works with a read-only repository volume and never edits a checkout.
fn private_cache(src: &Path, dst: &Path) -> Result<()> {
    fs::create_dir(dst)?;
    if !src.is_dir() || src.is_symlink() {
        return Ok(());
    }
    for cat in entries(src)? {
        if !cat.file_type()?.is_dir() {
            continue;
        }
        let dir = dst.join(cat.file_name());
        fs::create_dir(&dir)?;
        for entry in entries(&cat.path())? {
            if entry.file_type()?.is_file() {
                fs::copy(entry.path(), dir.join(entry.file_name()))?;
            }
        }
    }
    Ok(())
}

/// Project an overlay into an isolated pkgcraft view. The ebuild's own EAPI,
/// eclasses, repository identity and the original source files are preserved.
pub fn view(
    root: &Path,
    base: &Path,
    name: &str,
    tolerant: bool,
    generate: bool,
    report: &mut Report,
) -> Result<PathBuf> {
    if !tolerant && !generate {
        return Ok(root.to_owned());
    }
    let view = base.join(name);
    let profiles = view.join("profiles");
    let src = root.join("profiles");
    if !src.is_dir() || src.is_symlink() {
        return Err("invalid repo: profiles directory".into());
    }
    fs::create_dir_all(&profiles)?;
    link_children(root, &view, &["profiles", "metadata"])?;
    link_children(&src, &profiles, &["repo_name", "eapi", "arch.list"])?;
    let id = fs::read_to_string(src.join("repo_name")).unwrap_or_default();
    if tolerant && let Err(error) = parse::repo(id.trim()) {
        let internal = format!("gpo{}", &blake3::hash(name.as_bytes()).to_hex()[..16]);
        fs::write(profiles.join("repo_name"), format!("{internal}\n"))?;
        report
            .record(
                name,
                "compatibility",
                "profile",
                "profiles/repo_name",
                "pkgcraft needs an internal name. The Layman name is preserved.",
                "Adapted",
            )
            .pkgcraft()
            .with_log(&format!("profiles/repo_name: {error}"));
    } else {
        fs::write(profiles.join("repo_name"), id)?;
    }
    let eapi = fs::read_to_string(src.join("eapi")).unwrap_or_default();
    let value = eapi
        .lines()
        .map(|l| l.split('#').next().unwrap().trim())
        .find(|s| !s.is_empty())
        .unwrap_or("0");
    if tolerant && matches!(value, "0" | "1" | "2" | "3" | "4") {
        fs::write(profiles.join("eapi"), "5\n")?;
        report.record(
            name,
            "compatibility", "profile",
            "profiles/eapi",
            format!(
                "Profile EAPI {value} read as 5 in a temporary view. Ebuild EAPIs are unchanged."
            ),
            "Adapted",
        ).with_log(&if eapi.trim().is_empty() {
            "profiles/eapi: missing or empty. The implicit profile EAPI is 0.".to_owned()
        } else {
            format!("profiles/eapi: {value} is older than the supported profile EAPI range.")
        });
    } else if !eapi.is_empty() {
        fs::write(profiles.join("eapi"), eapi)?;
    }
    let mut arches = fs::read_to_string(src.join("arch.list")).unwrap_or_default();
    if tolerant {
        arches.push('\n');
        arches.push_str(&LEGACY.join("\n"));
        arches.push('\n');
    }
    fs::write(profiles.join("arch.list"), arches)?;
    let meta = root.join("metadata");
    if meta.is_symlink() {
        return Err("invalid repo: metadata symlink".into());
    }
    let private = view.join("metadata");
    fs::create_dir(&private)?;
    if meta.is_dir() {
        link_children(&meta, &private, if generate { &["md5-cache"] } else { &[] })?;
    }
    if generate {
        private_cache(&meta.join("md5-cache"), &private.join("md5-cache"))?;
    }
    Ok(view)
}

/// pkgcraft's normal iterator silently omits malformed filenames and unlisted
/// categories. Discover paths first and use pkgcraft to validate each CPV.
pub fn discover(root: &Path, name: &str, tolerant: bool, report: &mut Report) -> Result<Vec<Cpv>> {
    let mut items = Vec::new();
    for cat in entries(root)? {
        let category = cat.file_name().to_string_lossy().into_owned();
        if !cat.file_type()?.is_dir()
            || category.starts_with('.')
            || matches!(
                category.as_str(),
                "metadata"
                    | "profiles"
                    | "eclass"
                    | "licenses"
                    | "distfiles"
                    | "scripts"
                    | "packages"
            )
        {
            continue;
        }
        for pkg in entries(&cat.path())? {
            if !pkg.file_type()?.is_dir() || pkg.file_name().as_encoded_bytes().starts_with(b".") {
                continue;
            }
            for entry in entries(&pkg.path())? {
                let file = entry.file_name();
                let file = file.to_string_lossy();
                let Some(stem) = file.strip_suffix(".ebuild") else {
                    continue;
                };
                let subject = format!("{category}/{stem}");
                let cpv = Cpv::try_new(&subject);
                if let Ok(ref cpv) = cpv
                    && cpv.package() == pkg.file_name()
                    && cpv.relpath().as_std_path() == entry.path().strip_prefix(root)?
                {
                    items.push(cpv.clone());
                } else {
                    if !tolerant {
                        return Err(format!("invalid ebuild path: {subject}").into());
                    }
                    let log = match cpv {
                        Err(e) => format!("pkgcraft: {subject}: {e}"),
                        Ok(cpv) => {
                            format!("Unexpected path. Expected {} for {cpv}.", cpv.relpath())
                        }
                    };
                    let issue = report.record(name,"invalid","path",&format!("{category}/{}/{file}",pkg.file_name().to_string_lossy()),
                        "The filename does not match a valid package and version in this directory.","Skipped");
                    if log.starts_with("pkgcraft:") {
                        issue.pkgcraft();
                    }
                    issue.with_log(&log);
                    report.skipped += 1;
                }
            }
        }
    }
    Ok(items)
}

pub fn read_source(root: &Path, cpv: &Cpv) -> std::result::Result<String, &'static str> {
    let path = root
        .join(cpv.relpath())
        .canonicalize()
        .map_err(|_| "Missing ebuild or broken symbolic link.")?;
    let rel = path
        .strip_prefix(root)
        .map_err(|_| "Ebuild link leaves this overlay.")?;
    if !path.is_file()
        || rel
            .components()
            .any(|c| c.as_os_str().as_encoded_bytes().starts_with(b"."))
    {
        return Err("Not a public regular file in this overlay.");
    }
    let template = path.extension().is_some_and(|v| v == "template")
        && path.parent() == root.join(cpv.relpath()).parent();
    if !template && path.extension().is_none_or(|v| v != "ebuild") {
        return Err("Unexpected ebuild link target.");
    }
    if path.metadata().map_err(|_| "Unreadable ebuild.")?.len() > 1024 * 1024 {
        return Err("Ebuild exceeds the 1 MiB source limit.");
    }
    let source = fs::read_to_string(path).map_err(|_| "Cannot read the ebuild as UTF-8.")?;
    if source.trim().is_empty() || source.contains('\0') {
        return Err("Empty or binary ebuild.");
    }
    if template
        && !source
            .lines()
            .map(str::trim)
            .find(|s| !s.is_empty() && !s.starts_with('#'))
            .is_some_and(|s| s.starts_with("EAPI="))
    {
        return Err("Template has no ebuild EAPI declaration.");
    }
    Ok(source)
}
