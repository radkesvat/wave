// The node form and revealed URL use native inputs so browser editing, selection
// and assistive technology continue to work alongside the canvas roster.
function createNodeStatsControls(group, canvas) {
  const elements = new Map();
  const drawn = new Set();
  const dialog = group.querySelector("dialog");
  const title = dialog.querySelector("h2");
  const form = dialog.querySelector("form");
  const fields = form.querySelector("fieldset");
  const save = form.querySelector('[type="submit"]');
  const { enabled, path, port, retry, cancel } = form.elements;
  let formDrawn = false;
  let formScope;
  let formLoaded = false;
  let changed = false;
  let action = "";
  let moveFocus;
  let submitFocus;
  function showText(element, text) {
    if (element.textContent !== text) element.textContent = text;
  }
  function position(element, left, top, width, height, clipLeft, clipTop, clipRight, clipBottom) {
    const style = element.style;
    if (element.className === "account-copy") {
      // These shortcuts can be partially visible while the user drawer slides in.
      style.setProperty("--shortcut-left", Math.max(left, clipLeft) + "px");
      style.setProperty("--shortcut-top", Math.max(top, clipTop) + "px");
      style.setProperty("--shortcut-right", Math.min(left + width, clipRight) + "px");
      style.setProperty("--shortcut-bottom", Math.min(top + height, clipBottom) + "px");
      return;
    }
    if (element.readOnly) {
      const right = Math.min(left + width, clipRight);
      const bottom = Math.min(top + height, clipBottom);
      left = Math.max(left, clipLeft);
      top = Math.max(top, clipTop);
      width = right - left;
      height = bottom - top;
    }
    style.left = left + "px";
    style.top = top + "px";
    style.width = width + "px";
    style.height = height + "px";
    const insets = [clipTop - top, left + width - clipRight, top + height - clipBottom, clipLeft - left];
    style.clipPath = insets.some(v => v > 0) ? 'inset(' + insets.map(v => Math.max(0, v) + 'px').join(' ') + ')' : "";
  }
  form.addEventListener("input", () => { changed = true; });
  form.addEventListener("submit", event => {
    event.preventDefault();
    if (!save.disabled) {
      action = "save";
      submitFocus = document.activeElement;
    }
  });
  retry.addEventListener("click", () => { action = "retry"; });
  cancel.addEventListener("click", () => { action = "cancel"; });
  dialog.addEventListener("cancel", event => {
    event.preventDefault();
    if (!cancel.disabled) action = "cancel";
  });
  function options(scope, node, loaded, pending, saving, ready, transport, on, base, number) {
    formDrawn = true;
    if (scope !== formScope) {
      formScope = scope;
      formLoaded = false;
      changed = false;
      action = "";
      submitFocus = undefined;
      showText(title, "Options for " + node);
      form.setAttribute("aria-label", "Per-user stats options for " + node);
    }
    if (!changed) {
      enabled.checked = on;
      if (path.value !== base) path.value = base;
      if (port.value !== number) port.value = number;
    }
    fields.hidden = save.hidden = !loaded;
    fields.disabled = pending;
    save.disabled = pending || !ready || (enabled.checked && !transport);
    retry.hidden = loaded || pending;
    cancel.disabled = saving;
    form.setAttribute("aria-busy", String(pending));
    if (loaded && !formLoaded) moveFocus = enabled;
    if (submitFocus && !pending && !action) {
      moveFocus = submitFocus;
      submitFocus = undefined;
    }
    formLoaded = loaded;
    if (!action && !changed) return null;
    const event = { action, enabled: enabled.checked, path: path.value, port: port.value };
    changed = false;
    action = "";
    return JSON.stringify(event);
  }
  function finish(covered) {
    const hidden = covered || document.hidden;
    for (const [id, input] of elements) {
      if (!drawn.has(id) || document.hidden) {
        if (input.readOnly) input.value = "";
        input.remove();
        elements.delete(id);
      } else input.hidden = hidden;
    }
    if (formDrawn && !hidden && !dialog.open) dialog.showModal();
    if ((!formDrawn || hidden) && dialog.open) dialog.close();
    if (!formDrawn) formScope = undefined;
    if (moveFocus && !hidden && moveFocus.isConnected && !moveFocus.closest("[hidden]")) {
      moveFocus.focus({ preventScroll: true });
      if (moveFocus.readOnly) moveFocus.select();
    }
    moveFocus = undefined;
    formDrawn = false;
    drawn.clear();
  }
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      drawn.clear();
      finish(true);
    }
  });
  function show(id, kind, label, value, disabled, autofocus, ...bounds) {
    drawn.add(id);
    let input = elements.get(id);
    if (!input) {
      input = document.createElement(kind === "url" ? "input" : "button");
      if (kind === "url") {
        input.type = "text";
        input.autocomplete = "off";
        input.readOnly = true;
        if (autofocus) moveFocus = input;
      } else {
        input.type = "button";
        input.textContent = label;
        if (kind === "open") {
          input.setAttribute("aria-haspopup", "dialog");
          input.setAttribute("aria-controls", dialog.id);
        }
        if (kind === "copy" || kind === "reveal") input.className = "account-copy";
        input.addEventListener("click", () => { input.activated = true; });
      }
      if (kind === "open") group.prepend(input);
      else group.append(input);
      elements.set(id, input);
    }
    if (input.getAttribute("aria-label") !== label) input.setAttribute("aria-label", label);
    if (kind === "url" && input.value !== value) input.value = value;
    input.disabled = disabled;
    position(input, ...bounds);
    const activated = input.activated;
    input.activated = false;
    return !!activated;
  }
  function focusOptions() {
    formDrawn = false;
    moveFocus = group.querySelector('button[aria-label="Node options"]') ?? canvas;
  }
  return { show, options, finish, focusOptions };
}
