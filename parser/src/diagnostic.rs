//! Diagnostics cross a trust boundary. Only publish bounded text from the
//! failed operation, never its environment, a log file or the whole process.
use regex::Regex;
use std::sync::LazyLock;

pub fn public_log(raw: &str) -> String {
    static ESCAPES: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r"\x1b\[[0-?]*[ -/]*[@-~]").unwrap());
    static SECRET: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r#"(?i)(?:authorization|cookie|(?:\w*[-_])?(?:token|password|passwd|secret|api[-_]?key|credential)s?)["']?\s*[:=]|(?:bearer|basic)\s+\S+|-----BEGIN .*PRIVATE KEY|(?:gh[pousr]_|github_pat_|glpat-)\w+"#).unwrap()
    });
    static URL: LazyLock<Regex> = LazyLock::new(|| {
        Regex::new(r#"(?i)\b(?:https?|rsync|ssh|git|file)://[^\s"'<>]+"#).unwrap()
    });
    static PATH: LazyLock<Regex> =
        LazyLock::new(|| Regex::new(r#"(^|[\s:='"(])/[^/\s:"'<>)](?:[^\s:"'<>)]*)"#).unwrap());
    let text = &raw[..raw.floor_char_boundary(16 * 1024)];
    let clean = ESCAPES.replace_all(text, "");
    let mut result = String::new();
    let mut private = false;
    for line in clean.lines() {
        let line: String = line
            .chars()
            .filter(|&c| {
                !c.is_control() && !matches!(c, '\u{202a}'..='\u{202e}' | '\u{2066}'..='\u{2069}')
            })
            .collect();
        if line.contains("-----BEGIN ") && line.contains("PRIVATE KEY") {
            private = true;
        }
        if private || SECRET.is_match(&line) {
            result.push_str("[redacted]\n");
            if line.contains("-----END ") && line.contains("PRIVATE KEY") {
                private = false;
            }
            continue;
        }
        let line = URL.replace_all(&line, |caps: &regex::Captures| {
            let url = &caps[0];
            if url.contains(['@', '?', '#']) || url.starts_with("file:") {
                "[redacted URL]".to_string()
            } else {
                url.to_string()
            }
        });
        let line = PATH.replace_all(&line, "$1[path]");
        result.push_str(&line);
        result.push('\n');
    }
    if result.len() > 4096 || raw.len() > text.len() {
        result.truncate(result.floor_char_boundary(4070.min(result.len())));
        result.push_str("\n[log truncated]");
    }
    result.trim().to_owned()
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn published_text_is_bounded_and_redacted() {
        let message = public_log(
            "\x1b[31mfatal:\x1b[0m invalid keyword: foo\nhttps://bob:SECRET@example.org/repo\nhttps://x/y?a=SECRET\nAuthorization: Bearer SECRET\n/private/SECRET /state/repos/foo\nX-Typesense-API-Key: SECRET\npath='/tmp/SECRET'\n",
        );
        assert!(message.contains("fatal: invalid keyword: foo"));
        for secret in ["SECRET", "/state/", "\x1b", "/tmp"] {
            assert!(!message.contains(secret), "{message}");
        }
        assert_eq!(
            public_log("https://example.org/a.git"),
            "https://example.org/a.git"
        );
        assert!(public_log(&"ä".repeat(9000)).len() <= 4096);
    }
}
