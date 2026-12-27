// Progressive enhancement. Every enhanced link still works as a plain GET.
(() => {
  function enhancePage(root) {
    for (const pre of root.querySelectorAll("pre")) {
      const block = document.createElement("div");
      block.className = "code-block";
      pre.replaceWith(block);
      const button = document.createElement("button");
      button.type = "button";
      button.className = "copy-code";
      button.textContent = "Copy";
      button.setAttribute("aria-live", "polite");
      button.addEventListener("click", async () => {
        const source = pre.cloneNode(true);
        source.querySelectorAll("[data-annotation]").forEach(node => node.remove());
        const text = source.textContent;
        try {
          await navigator.clipboard.writeText(text);
          button.textContent = "Copied!";
        } catch {
          const manual = document.createElement("textarea");
          manual.readOnly = true;
          manual.value = text;
          manual.setAttribute("aria-label", "Source to copy");
          block.append(manual);
          manual.addEventListener("blur", () => manual.remove(), {once: true});
          manual.select();
          button.textContent = "Selected — copy manually";
        }
        setTimeout(() => { button.textContent = "Copy"; }, 2000);
      });
      block.append(pre, button);
    }

    for (const more of root.querySelectorAll("details[id^='more-']")) {
      const top = [...more.parentElement.querySelectorAll(":scope > .choice, :scope > .arch-row")];
      const rest = [...more.querySelectorAll(".choice, .arch-row")];
      const all = [...top, ...rest].sort((a, b) => Number(b.dataset.count) - Number(a.dataset.count));
      const list = document.createElement("div");
      list.className = "choices";
      more.before(list);
      more.querySelector(".choices")?.remove();
      const summary = more.querySelector("summary");
      const label = summary.firstChild.textContent;
      function display() {
        list.replaceChildren(...(more.open ? all : top));
        list.classList.toggle("choices", more.open);
        if (!more.open) more.append(...rest);
        summary.firstChild.textContent = more.open ? "Show fewer" : label;
      }
      more.addEventListener("toggle", display);
      display();
    }
  }
  enhancePage(document);
  const releases = document.querySelectorAll(".detail[data-auto-expand] details.release");
  for (const release of releases) release.open = true;

  const form = document.getElementById("search");
  const results = document.getElementById("results");
  const status = document.getElementById("status");
  if (!results || !status || !window.fetch || !window.AbortController) return;
  const input = form?.elements.q;
  const initialPath = location.pathname;
  const initialCanonical = document.querySelector('link[rel="canonical"]')?.href;
  let timer, pending, sequence = 0;
  let displayed = location.pathname + location.search;

  function cancel() {
    ++sequence;
    clearTimeout(timer);
    if (pending) pending.abort();
    results.removeAttribute("aria-busy");
  }

  function enhanceFilters() {
    const actions = results.querySelector(".filter-actions");
    if (!actions) return;
    const chips = results.querySelector(".results .chips");
    if (chips) {
      const reset = actions.querySelector(".reset");
      reset.classList.add("chip");
      chips.prepend(reset);
    }
    actions.remove();
    results.querySelector(".filters .apply")?.remove();
  }
  enhanceFilters();

  function updateResults(html) {
    // The form stays mounted. Its sidebar controls are in the new fragment.
    const expanded = results.querySelector("#filters")?.checked;
    const sections = new Map(Array.from(results.querySelectorAll("aside details[id]"),
      section => [section.id, section.open]));
    const active = document.activeElement;
    const retain = active.matches(".choice input, .arch-row input[type=submit]") && results.contains(active);
    results.innerHTML = html;
    enhancePage(results);
    enhanceFilters();
    const toggle = results.querySelector("#filters");
    if (toggle) toggle.checked = expanded;
    for (const section of results.querySelectorAll("aside details[id]")) {
      if (sections.has(section.id)) section.open = sections.get(section.id);
    }
    if (retain) {
      const field = Array.from(results.querySelectorAll(".choice input, .arch-row input[type=submit]")).find(
        box => box.name === active.name && box.value === active.value);
      if (field) field.focus({preventScroll: true});
    }
  }

  function search(id) {
    const url = new URL(form.action);
    for (const [key, value] of new FormData(form)) {
      if (value) url.searchParams.append(key, value);
    }
    loadResults(id, url, "replace");
  }

  function syncForm(url) {
    if (!form) return;
    input.value = url.searchParams.get("q") || "";
    const sort = url.searchParams.get("sort");
    let field = form.querySelector('input[name="sort"]');
    if (!sort) {
      field?.remove();
    } else {
      if (!field) {
        field = document.createElement("input");
        field.type = "hidden";
        field.name = "sort";
        input.after(field);
      }
      field.value = sort;
    }
  }

  async function loadResults(id, url, mode) {
    pending = new AbortController();
    results.setAttribute("aria-busy", "true");
    try {
      const response = await fetch(url, {
        headers: {Accept: "application/vnd.portage-index+json"},
        signal: pending.signal
      });
      if (!response.ok) throw new Error("Unavailable");
      const data = await response.json();
      if (id !== sequence) return;
      // The response contains the same escaped results fragment as a full GET.
      // Keep the search form in place to preserve the cursor and IME state.
      if (typeof data.html !== "string") throw new Error("Missing results");
      updateResults(data.html);
      if (mode !== "replace") syncForm(url);
      document.title = data.title;
      const stamp = document.getElementById("index-time");
      if (stamp && data.index_time) stamp.innerHTML = data.index_time;
      if (mode === "push") history.pushState(null, "", url);
      if (mode === "replace") history.replaceState(null, "", url);
      displayed = url.pathname + url.search;
      const canonical = !url.search && (url.pathname === initialPath && initialCanonical ||
        form?.dataset.canonical || (!form && url.href));
      document.querySelector('meta[name="robots"]').content = canonical ? "index, follow" : "noindex, follow";
      const link = document.querySelector('link[rel="canonical"]');
      if (canonical) {
        const tag = link || document.createElement("link");
        tag.rel = "canonical";
        tag.href = canonical;
        if (!link) document.head.append(tag);
      } else {
        link?.remove();
      }
      const heading = results.querySelector(".results h2, .catalog h2, .detail h2");
      status.textContent = (heading?.textContent || "Results updated") +
        ", page " + (url.searchParams.get("page") || "1");
      if (mode === "push") {
        const top = heading || results;
        top.tabIndex = -1;
        top.focus({preventScroll: true});
        top.scrollIntoView?.({block: "start"});
      }
      status.className = "sr";
    } catch (error) {
      if (id !== sequence || error.name === "AbortError") return;
      if (mode !== "replace") {
        location.assign(url.href);
        return;
      }
      status.className = "wrap note search-error";
      status.textContent = "Live search is unavailable. Press Enter to search.";
    } finally {
      if (id === sequence) results.removeAttribute("aria-busy");
    }
  }

  results.addEventListener("click", event => {
    const link = event.target.closest(".pager a[href], .sort a[href]");
    if (!link || event.defaultPrevented || event.button !== 0 || event.ctrlKey ||
        event.metaKey || event.shiftKey || event.altKey || link.target || link.hasAttribute("download")) return;
    const url = new URL(link.href);
    if (url.origin !== location.origin) return;
    event.preventDefault();
    cancel();
    loadResults(sequence, url, url.href === location.href ? "restore" : "push");
  });
  window.addEventListener("popstate", () => {
    cancel();
    if (displayed !== location.pathname + location.search)
      loadResults(sequence, new URL(location.href), "restore");
  });
  window.addEventListener("pagehide", cancel);
  if (!form) return;

  function schedule(event) {
    cancel();
    if (!event.isComposing) timer = setTimeout(search, 180, sequence);
  }
  results.addEventListener("change", event => {
    const box = event.target;
    if (!box.matches(".choice input")) return;
    if (box.checked) {
      for (const other of box.closest(".choice").querySelectorAll("input")) {
        if (other !== box) other.checked = false;
      }
    }
    schedule(event);
  });
  // Only complete the last comma-separated name. The server validates exact
  // values against the published vocabulary even when JavaScript is disabled.
  let suggestionTimer, suggesting;
  function suggest(field) {
    clearTimeout(suggestionTimer);
    suggesting?.abort();
    const id = "suggest-" + field.name;
    let list = document.getElementById(id);
    if (!list) {
      list = document.createElement("datalist");
      list.id = id;
      field.after(list);
      field.setAttribute("list", id);
      field.autocomplete = "off";
    }
    list.replaceChildren();
    const value = field.value;
    const prefix = value.slice(0, value.lastIndexOf(",") + 1);
    const q = value.slice(prefix.length).trimStart();
    // Failed overlays can have issues without any indexed packages.
    if (form.getAttribute("action") === "/issues" && field.closest("#facet-repo")) {
      const names = Array.from(results.querySelectorAll("#facet-repo .value[title]"), node => node.title);
      const matches = names.filter(name => name.includes(q)).slice(0, 12);
      list.replaceChildren(...matches.map(name => new Option(prefix + name, prefix + name)));
      return;
    }
    const params = new URLSearchParams({field: field.name.replace(/^exclude_/, ""), q});
    suggestionTimer = setTimeout(async () => {
      suggesting = new AbortController();
      try {
        const response = await fetch("/api/filters?" + params, {signal: suggesting.signal});
        if (!response.ok) return;
        const names = await response.json();
        if (field.isConnected && field.value === value)
          list.replaceChildren(...names.map(name => new Option(prefix + name, prefix + name)));
      } catch {
        // Native exact-name submission remains available.
      }
    }, 140);
  }
  results.addEventListener("focusin", event => {
    if (event.target.matches(".by-name input")) suggest(event.target);
  });
  // Keep a pending response from overwriting an unfinished exact name.
  results.addEventListener("input", event => {
    if (event.target.matches(".by-name input")) {
      cancel();
      if (!event.isComposing) suggest(event.target);
    }
  });
  input.addEventListener("input", schedule);
  input.addEventListener("compositionend", schedule);
  // Native submissions use the same cycle on the server. With JS update
  // immediately so several fast clicks can share one search request.
  const states = ["any", "testing", "stable", "disabled", "excluded"];
  form.addEventListener("submit", event => {
    cancel();
    const row = event.submitter;
    if (!row || row.name !== "cycle_arch") return;
    event.preventDefault();
    const state = states[(states.indexOf(row.dataset.state) + 1) % states.length];
    const field = row.previousElementSibling || document.createElement("input");
    if (!field.parentNode) {
      field.type = "hidden";
      row.before(field);
    }
    field.name = state === "excluded" ? "exclude_arch" : "arch";
    field.disabled = state === "any";
    field.value = (state === "testing" ? "~" : state === "disabled" ? "-" : "") + row.value;
    row.dataset.state = state;
    const label = state[0].toUpperCase() + state.slice(1);
    row.setAttribute("aria-label", row.value + " · " + label);
    row.nextElementSibling.querySelector("code").textContent = field.value;
    row.nextElementSibling.querySelector("span").textContent = label;
    schedule(event);
  });
  // Empty exact-name fields can share a name with checked boxes.
  form.addEventListener("formdata", ({formData}) => {
    for (const field of results.querySelectorAll(".by-name input")) {
      const values = formData.getAll(field.name);
      if (!values.includes("")) continue;
      formData.delete(field.name);
      for (const value of values) if (value) formData.append(field.name, value);
    }
  });
})();
