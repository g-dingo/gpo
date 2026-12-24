//! GLEP 68 descriptions. Count each file once, independently of ebuild count.
use pkgcraft::{
    dep::{Cpv, Dep},
    traits::Intersects,
};
use roxmltree::{Document, Node};
use serde_json::{Value, json};
use std::{
    collections::{BTreeMap, BTreeSet},
    fs,
    path::Path,
};

type Localized = BTreeMap<String, String>;
#[derive(Default)]
pub struct Votes(BTreeMap<(String, String), BTreeMap<String, usize>>);

impl Votes {
    pub fn categories(&mut self, root: &Path, cpvs: &[Cpv]) {
        for name in cpvs.iter().map(Cpv::category).collect::<BTreeSet<_>>() {
            category(root, name, self);
        }
    }

    fn record(&mut self, values: BTreeSet<(String, String, String)>) {
        for (key, lang, text) in values {
            *self
                .0
                .entry((key, lang))
                .or_default()
                .entry(text)
                .or_default() += 1;
        }
    }

    pub fn winners(self) -> BTreeMap<String, Localized> {
        let mut output = BTreeMap::<String, Localized>::new();
        for ((key, lang), choices) in self.0 {
            if let Some((text, _)) = choices.into_iter().max_by_key(|(_, votes)| *votes) {
                output.entry(key).or_default().insert(lang, text);
            }
        }
        output
    }
}

fn read(root: &Path, path: &Path) -> Option<String> {
    let path = path.canonicalize().ok()?;
    let info = path.metadata().ok()?;
    if !path.starts_with(root) || !info.is_file() || info.len() > 1024 * 1024 {
        return None;
    }
    fs::read_to_string(path).ok()
}

fn text(node: Node<'_, '_>) -> String {
    node.descendants()
        .filter(Node::is_text)
        .filter_map(|n| n.text())
        .collect::<String>()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ")
}

fn lang(node: Node<'_, '_>) -> String {
    node.attribute("lang").unwrap_or("en").to_ascii_lowercase()
}

fn parse(input: &str) -> Option<Document<'_>> {
    // Official metadata includes an external DOCTYPE. Never resolve external entities.
    if input.contains("<!ENTITY") {
        return None;
    }
    Document::parse_with_options(
        input,
        roxmltree::ParsingOptions {
            allow_dtd: true,
            nodes_limit: 50_000,
            ..Default::default()
        },
    )
    .ok()
}

fn category(root: &Path, name: &str, votes: &mut Votes) {
    let Some(xml) = read(root, &root.join(name).join("metadata.xml")) else {
        return;
    };
    let Some(doc) = parse(&xml) else { return };
    let values = doc
        .root_element()
        .children()
        .filter(|n| n.has_tag_name("longdescription"))
        .map(|n| (format!("category:{name}"), lang(n), text(n)))
        .filter(|(_, _, s)| !s.is_empty())
        .collect();
    votes.record(values);
}

#[derive(Default)]
pub struct Metadata {
    descriptions: Vec<(Option<Dep>, String, String)>,
    maintainers: Vec<(Option<Dep>, Value)>,
    flags: Vec<(Option<Dep>, String, String, String)>,
}

impl Metadata {
    pub fn load(root: &Path, atom: &str, votes: &mut Votes) -> Self {
        let mut result = Self::default();
        let Some(xml) = read(root, &root.join(atom).join("metadata.xml")) else {
            return result;
        };
        let Some(doc) = parse(&xml) else {
            return result;
        };
        let mut values = BTreeSet::new();
        for n in doc.root_element().children().filter(Node::is_element) {
            let Ok(restrict) = n.attribute("restrict").map(str::parse::<Dep>).transpose() else {
                continue;
            };
            match n.tag_name().name() {
                "longdescription" => result.descriptions.push((restrict, lang(n), text(n))),
                "maintainer" => {
                    let get = |key: &str| {
                        n.children()
                            .find(|c| c.has_tag_name(key))
                            .map(text)
                            .unwrap_or_default()
                    };
                    let name = get("name");
                    let email = get("email");
                    if !name.is_empty() || !email.is_empty() {
                        result
                            .maintainers
                            .push((restrict, json!({"name":name,"email":email})));
                    }
                }
                "use" => {
                    for flag in n.children().filter(|c| c.has_tag_name("flag")) {
                        let Some(key) = flag.attribute("name") else {
                            continue;
                        };
                        let Ok(rule) = flag
                            .attribute("restrict")
                            .map(str::parse::<Dep>)
                            .transpose()
                        else {
                            continue;
                        };
                        let description = text(flag);
                        if !description.is_empty() {
                            values.insert((format!("flag:{key}"), lang(n), description.clone()));
                            result
                                .flags
                                .push((rule, key.to_owned(), lang(n), description));
                        }
                    }
                }
                _ => {}
            }
        }
        votes.record(values);
        result
    }

    pub fn apply(&self, cpv: &Cpv, row: &mut Value) {
        let slot = row["slot"]
            .as_str()
            .unwrap_or("")
            .split('/')
            .next()
            .unwrap_or("");
        let matches = |rule: &Option<Dep>| {
            rule.as_ref()
                .is_none_or(|dep| cpv.intersects(dep) && dep.slot().is_none_or(|s| s == slot))
        };
        let mut descriptions = Localized::new();
        for (rule, language, description) in &self.descriptions {
            if matches(rule) && !description.is_empty() {
                descriptions.insert(language.clone(), description.clone());
            }
        }
        let maintainers: Vec<_> = self
            .maintainers
            .iter()
            .filter(|(rule, _)| matches(rule))
            .map(|(_, value)| value)
            .collect();
        let mut hints = BTreeMap::new();
        for (rule, key, language, description) in &self.flags {
            if matches(rule) && (language == "en" || !hints.contains_key(key)) {
                hints.insert(key, description);
            }
        }
        if !descriptions.is_empty() {
            row["longdescriptions"] = json!(descriptions);
        }
        if !maintainers.is_empty() {
            row["maintainers"] = json!(maintainers);
        }
        if !hints.is_empty() {
            row["flag_help"] = json!(hints);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn restrict_metadata_and_reject_entities() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"))
            .parent()
            .unwrap()
            .join("fixtures/gentoo");
        let mut votes = Votes::default();
        let data = Metadata::load(&root, "app-editors/quill", &mut votes);
        for (version, expected) in [("1.9-r2", true), ("2", false)] {
            let cpv = format!("app-editors/quill-{version}").parse().unwrap();
            let mut row = json!({});
            data.apply(&cpv, &mut row);
            assert_eq!(row["longdescriptions"]["en"].is_string(), expected);
            assert_eq!(row["longdescriptions"]["de"], "Text bearbeiten.");
        }
        assert!(parse("<!DOCTYPE a [<!ENTITY x 'test'>]><a>&x;</a>").is_none());
    }
}
