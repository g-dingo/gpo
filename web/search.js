// Progressive enhancement. Submit, filters and page links stay native.
(() => {
  const form = document.getElementById("search");
  const results = document.getElementById("results");
  const status = document.getElementById("status");
  if (!form || !results || !window.fetch || !window.AbortController) return;
  const input = form.elements.q;
  let timer, pending, sequence = 0;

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

  async function search(id) {
    const url = new URL(form.action);
    for (const [key, value] of new FormData(form)) {
      if (value) url.searchParams.append(key, value);
    }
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
      updateResults(data.html);
      document.title = data.title;
      const stamp = document.getElementById("index-time");
      if (stamp && data.index_time) stamp.innerHTML = data.index_time;
      history.replaceState(null, "", url);
      const canonical = !url.search && form.dataset.canonical;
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
      const heading = results.querySelector(".results h2, .catalog h2");
      status.textContent = heading ? heading.textContent : "Results updated";
      status.className = "sr";
    } catch (error) {
      if (id !== sequence || error.name === "AbortError") return;
      status.className = "wrap note search-error";
      status.textContent = "Live search is unavailable. Press Enter to search.";
    } finally {
      if (id === sequence) results.removeAttribute("aria-busy");
    }
  }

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
  // Keep a pending response from overwriting an unfinished exact name.
  results.addEventListener("input", event => {
    if (event.target.matches(".by-name input")) cancel();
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
  window.addEventListener("pagehide", cancel);
})();
