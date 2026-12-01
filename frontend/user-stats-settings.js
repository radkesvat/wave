function createUserStatsSettings(canvas) {
  const get = id => document.getElementById(id);
  const panel = get("wave-user-stats");
  const settings = get("stats-settings");
  const nodes = get("stats-node");
  const path = get("stats-base-path");
  const accountId = get("stats-account-id");
  const roster = get("stats-users");
  const grants = get("stats-grants");
  const fallback = get("stats-private-url");
  const canvasTabIndex = canvas.tabIndex;
  const requests = new Map();
  let send;
  let abandon;
  let nextRequest = 0;
  let connection = null;
  let registeredNodes = [];
  let target;
  let viewVersion = 0;
  let targetVersion = 0;
  let grantVersion = 0;
  let privateVersion = 0;
  let nextPage;
  let pages = [{}];
  let rosterQuery = "";
  let rosterName;
  let confirmation;
  let privateLink = "";
  let lastBounds;

  function request(action, fields = {}) {
    return new Promise((resolve, reject) => {
      const id = ++nextRequest;
      if (send?.(id, JSON.stringify({ action, ...fields }))) requests.set(id, { action, resolve, reject });
      else reject(new Error("The workspace connection is unavailable."));
    });
  }

  function reply(id, ok, message, result) {
    const pending = requests.get(id);
    if (!pending) return;
    requests.delete(id);
    if (ok) pending.resolve({ result, message });
    else pending.reject(Object.assign(new Error(message || "Wave did not confirm the User Stats request."), { result }));
  }

  function status(id, text) {
    get(id).textContent = text;
  }

  function hideFallback() {
    fallback.value = "";
    get("stats-fallback").hidden = true;
    get("stats-reveal").setAttribute("aria-expanded", "false");
    get("stats-reveal").textContent = "Reveal private link";
  }

  function clearPrivate() {
    ++privateVersion;
    confirmation = undefined;
    privateLink = "";
    status("stats-confirm-identity", "");
    hideFallback();
    get("stats-confirmation").hidden = true;
    get("stats-link").hidden = true;
  }

  function setIssuingLink(pending) {
    settings.disabled = pending;
    status("stats-issue-status", pending ? "Issuing private link…" : "");
  }

  function cancelView() {
    ++viewVersion;
    ++targetVersion;
    clearPrivate();
    setIssuingLink(false);
    for (const { reject } of requests.values()) reject(new Error("The User Stats view closed."));
    requests.clear();
    registeredNodes = [];
    target = undefined;
    settings.hidden = true;
    get("stats-path-form").hidden = true;
    get("stats-node-actions").hidden = true;
    nodes.replaceChildren();
    grants.replaceChildren();
    roster.replaceChildren();
    path.value = accountId.value = get("stats-search").value = "";
    get("stats-save-path").disabled = false;
    get("stats-revoke").disabled = false;
    get("stats-confirm-account").disabled = false;
    get("stats-copy").disabled = false;
  }

  function fields(node = target) {
    return { config_id: node.config_id, node: node.node, node_id: node.node_id };
  }

  function accountLabel(account) {
    return `ID ${account.id}${account.username ? ` — ${account.username}` : ""}`;
  }

  async function loadGrants() {
    const version = targetVersion;
    const listing = ++grantVersion;
    const current = () => version === targetVersion && listing === grantVersion;
    const refresh = get("stats-refresh-grants");
    const form = get("stats-revoke-form");
    const id = grants.value;
    refresh.disabled = true;
    form.hidden = true;
    status("stats-grants-status", "Loading active links…");
    try {
      const { result } = await request("user_stats_grants", fields());
      if (!current()) return;
      grants.replaceChildren(...result.grants.map(account => new Option(accountLabel(account), account.id)));
      if ([...grants.options].some(option => option.value === id)) grants.value = id;
      form.hidden = !grants.length;
      status("stats-grants-status", grants.length ? "" : "No active links.");
    } catch (error) {
      if (current()) status("stats-grants-status", error.message);
    } finally {
      if (current()) refresh.disabled = false;
    }
  }

  async function loadRoster() {
    const version = targetVersion;
    const refresh = get("stats-refresh-users");
    const search = get("stats-search-button");
    const back = get("stats-back");
    const next = get("stats-next");
    refresh.disabled = search.disabled = back.disabled = next.disabled = true;
    get("stats-user-picker").hidden = true;
    status("stats-roster-status", "Loading users…");
    try {
      const requestFields = fields();
      if (rosterQuery) requestFields.query = rosterQuery;
      const page = pages.at(-1);
      const { result } = await request("user_stats_users", { ...requestFields, ...page }).catch(error => {
        if (version !== targetVersion || !page?.cursor || error.result?.reset_cursor !== true) throw error;
        pages = [{}];
        nextPage = undefined;
        back.hidden = next.hidden = true;
        status("stats-roster-status", error.message);
        return request("user_stats_users", requestFields);
      });
      if (version !== targetVersion) return;
      roster.replaceChildren(new Option("Choose a user", "", true, true),
        ...result.users.map(account => new Option(accountLabel(account), account.id)));
      get("stats-user-picker").hidden = result.users.length === 0;
      status("stats-roster-status", result.users.length ? "" : "No users found.");
      get("stats-search-form").hidden = result.source === "live";
      nextPage = result.next_cursor ? { cursor: result.next_cursor } :
        result.next_offset ? { offset: result.next_offset } : undefined;
      next.hidden = !nextPage;
      back.hidden = pages.length < 2;
    } catch (error) {
      if (version !== targetVersion) return;
      next.hidden = true;
      back.hidden = pages.length < 2;
      status("stats-roster-status", error.message);
    } finally {
      if (version === targetVersion) refresh.disabled = search.disabled = back.disabled = next.disabled = false;
    }
  }

  function selectNode(node) {
    ++targetVersion;
    for (const [id, { action, reject }] of requests) {
      if (action === "user_stats_users" || action === "user_stats_grants") {
        abandon(id);
        requests.delete(id);
        reject(new Error("The User Stats node selection changed."));
      }
    }
    clearPrivate();
    target = node;
    rosterName = undefined;
    rosterQuery = "";
    pages = [{}];
    nextPage = undefined;
    grants.replaceChildren();
    path.value = node?.base_path ?? "";
    accountId.value = get("stats-search").value = "";
    get("stats-confirm-account").disabled = get("stats-revoke").disabled = false;
    get("stats-copy").disabled = false;
    get("stats-path-form").hidden = !node;
    get("stats-save-path").disabled = false;
    get("stats-node-actions").hidden = !node?.base_path;
    get("stats-search-form").hidden = false;
    get("stats-back").hidden = get("stats-next").hidden = true;
    if (node?.base_path) {
      loadRoster();
      loadGrants();
    }
  }

  async function loadNodes(notice = "") {
    const version = viewVersion;
    const refresh = get("stats-refresh-nodes");
    nodes.disabled = refresh.disabled = get("stats-save-path").disabled = true;
    status("stats-status", notice || "Loading AuthenticationServer nodes…");
    try {
      const { result } = await request("user_stats_list");
      if (version !== viewVersion) return;
      const selected = result.nodes.findIndex(node => node.config_id === target?.config_id && node.node === target.node);
      registeredNodes = result.nodes;
      nodes.replaceChildren(...registeredNodes.map((node, index) =>
        new Option(`${node.config_name} / ${node.node}`, String(index))));
      nodes.selectedIndex = Math.max(0, selected);
      selectNode(registeredNodes[nodes.selectedIndex]);
      status("stats-status", registeredNodes.length ? notice : "No saved AuthenticationServer nodes are available.");
    } catch (error) {
      if (version === viewVersion) status("stats-status", error.message);
    } finally {
      if (version === viewVersion) nodes.disabled = refresh.disabled = get("stats-save-path").disabled = false;
    }
  }

  function update(active, covered, nextConnection, left, top, width, height) {
    const hidden = !active || covered;
    if (panel.hidden !== hidden) {
      canvas.tabIndex = hidden ? canvasTabIndex : -1;
      if (hidden && panel.contains(document.activeElement)) canvas.focus({ preventScroll: true });
      panel.hidden = hidden;
    }
    if (!active) {
      if (connection !== null) cancelView();
      connection = null;
      return;
    }
    const bounds = `${left},${top},${width},${height}`;
    if (bounds !== lastBounds) {
      lastBounds = bounds;
      Object.assign(panel.style, { left: `${left}px`, top: `${top}px`, width: `${width}px`, height: `${height}px` });
    }
    if (connection === nextConnection) return;
    connection = nextConnection;
    if (connection === 1) {
      settings.hidden = false;
      get("stats-reconnect").hidden = true;
      loadNodes();
    } else {
      cancelView();
      get("stats-reconnect").hidden = connection !== -1;
      status("stats-status", connection === -1 ? "Settings connection unavailable." : "Connecting to Wave…");
    }
  }

  // SDL handles keyboard events on the canvas, including after a pointer click.
  canvas.addEventListener("keydown", event => {
    if (!panel.hidden && event.key === "Tab") event.stopImmediatePropagation();
  }, { capture: true });

  nodes.addEventListener("change", () => {
    status("stats-status", "");
    selectNode(registeredNodes[nodes.selectedIndex]);
  });
  get("stats-reconnect").addEventListener("click", () => send?.(0, JSON.stringify({ action: "reconnect" })));
  get("stats-refresh-nodes").addEventListener("click", () => { clearPrivate(); loadNodes(); });
  get("stats-path-form").addEventListener("submit", async event => {
    event.preventDefault();
    if (get("stats-save-path").disabled) return;
    const version = targetVersion;
    clearPrivate();
    nodes.disabled = get("stats-save-path").disabled = get("stats-refresh-nodes").disabled = true;
    try {
      const { message } = await request("user_stats_set_path", {
        ...fields(), previous_base_path: target.base_path, base_path: path.value
      });
      if (version === targetVersion) await loadNodes(message || "Saved the User Stats path.");
    } catch (error) {
      if (version === targetVersion) status("stats-status", error.message);
    } finally {
      if (version === targetVersion) nodes.disabled = get("stats-save-path").disabled = get("stats-refresh-nodes").disabled = false;
    }
  });

  get("stats-search-form").addEventListener("submit", event => {
    event.preventDefault();
    if (get("stats-search-button").disabled) return;
    rosterQuery = get("stats-search").value;
    pages = [{}];
    loadRoster();
  });
  get("stats-refresh-users").addEventListener("click", () => { pages = [{}]; loadRoster(); });
  get("stats-back").addEventListener("click", () => { pages.pop(); loadRoster(); });
  get("stats-next").addEventListener("click", () => { pages.push(nextPage); loadRoster(); });
  roster.addEventListener("change", () => {
    clearPrivate();
    accountId.value = roster.value;
    rosterName = roster.value ? roster.selectedOptions[0].textContent : undefined;
  });
  accountId.addEventListener("input", () => { clearPrivate(); roster.value = ""; rosterName = undefined; });
  get("stats-account-form").addEventListener("submit", async event => {
    event.preventDefault();
    const button = get("stats-confirm-account");
    if (button.disabled) return;
    clearPrivate();
    const version = privateVersion;
    const targetAtRequest = targetVersion;
    const id = accountId.value;
    button.disabled = true;
    try {
      const { result } = await request("user_stats_confirm_link", { ...fields(), user_id: id });
      if (version !== privateVersion || document.hidden) return;
      if (!result?.confirmation || result.user_id !== id) throw new Error("Wave did not confirm the selected account.");
      confirmation = { value: result.confirmation, id };
      const label = accountLabel({ id, username: result.username });
      const date = new Date(Number(result.created_at));
      const created = Number.isFinite(date.getTime()) ? date.toISOString() : `${result.created_at} ms since Unix epoch`;
      status("stats-confirm-identity", `${label}. Created ${created}.`);
      get("stats-confirm-changed").hidden = !rosterName || rosterName === label;
      get("stats-confirmation").hidden = false;
      get("stats-confirm-heading").focus();
    } catch (error) {
      if (version === privateVersion) status("stats-status", error.message);
    } finally {
      if (targetAtRequest === targetVersion) button.disabled = false;
    }
  });
  get("stats-issue").addEventListener("click", async () => {
    const selected = confirmation;
    if (!selected || settings.disabled || document.hidden) return;
    if (nodes.disabled) {
      status("stats-status", "Wait for the User Stats node settings to finish updating.");
      return;
    }
    const version = privateVersion;
    const targetAtRequest = targetVersion;
    const basePath = target.base_path;
    let focusTarget;
    status("stats-status", "");
    setIssuingLink(true);
    try {
      const { result } = await request("user_stats_issue_link", {
        ...fields(), user_id: selected.id, confirmation: selected.value
      });
      if (targetAtRequest === targetVersion) loadGrants();
      if (version !== privateVersion || document.hidden) return;
      const [linkPath, secret] = result.link?.split("#") ?? [];
      if (linkPath !== basePath || !/^[a-f0-9]{32}\.[a-f0-9]{64}$/.test(secret ?? "")) {
        throw new Error("Wave did not return a valid private link.");
      }
      clearPrivate();
      privateLink = new URL(result.link, location.origin).href;
      get("stats-link").hidden = false;
      status("stats-status", "Private link ready to copy.");
      focusTarget = get("stats-copy");
    } catch (error) {
      if (version === privateVersion) {
        clearPrivate();
        status("stats-status", error.message);
        focusTarget = accountId;
      }
    } finally {
      if (targetAtRequest === targetVersion) {
        setIssuingLink(false);
        focusTarget?.focus();
      }
    }
  });
  get("stats-cancel").addEventListener("click", () => { clearPrivate(); accountId.focus(); });
  get("stats-dismiss").addEventListener("click", () => { clearPrivate(); status("stats-status", "Private link dismissed."); accountId.focus(); });
  get("stats-copy").addEventListener("click", async () => {
    const version = privateVersion;
    if (!privateLink || document.hidden) return;
    try {
      await navigator.clipboard.writeText(privateLink);
      if (version === privateVersion) status("stats-status", "Private link copied.");
    } catch {
      if (version === privateVersion) status("stats-status", "Clipboard unavailable. Reveal the private link to copy it manually.");
    }
  });
  get("stats-reveal").addEventListener("click", () => {
    if (!privateLink || document.hidden) return;
    if (!get("stats-fallback").hidden) { hideFallback(); return; }
    fallback.value = privateLink;
    get("stats-fallback").hidden = false;
    get("stats-reveal").setAttribute("aria-expanded", "true");
    get("stats-reveal").textContent = "Hide private link";
    fallback.focus();
    fallback.select();
  });
  get("stats-refresh-grants").addEventListener("click", loadGrants);
  get("stats-revoke-form").addEventListener("submit", async event => {
    event.preventDefault();
    const button = get("stats-revoke");
    if (button.disabled) return;
    const version = targetVersion;
    clearPrivate();
    button.disabled = true;
    try {
      const { message } = await request("user_stats_revoke_link", { ...fields(), user_id: grants.value });
      if (version !== targetVersion) return;
      status("stats-status", message || "Private link revoked.");
      get("stats-refresh-grants").focus();
      await loadGrants();
    } catch (error) {
      if (version === targetVersion) status("stats-status", error.message);
    } finally {
      if (version === targetVersion) button.disabled = false;
    }
  });
  document.addEventListener("visibilitychange", () => { if (document.hidden) clearPrivate(); });
  window.addEventListener("pagehide", clearPrivate);
  return {
    update, reply,
    setTransport: (sender, abandoner) => { send = sender; abandon = abandoner; },
  };
}
