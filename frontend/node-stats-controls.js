// The node form and link fields use native inputs so browser editing, selection
// and assistive technology continue to work alongside the canvas roster.
function createNodeStatsControls(group, canvas) {
  const elements = new Map();
  const drawn = new Set();
  const drawer = group.querySelector("#node-stats-drawer");
  const form = drawer.querySelector("form");
  const fields = form.querySelector("fieldset");
  const save = form.querySelector('[type="submit"]');
  const { enabled, path, port, retry } = form.elements;
  let formDrawn = false;
  let formScope;
  let formLoaded = false;
  let dismissible = false;
  let changed = false;
  let action = "";
  let moveFocus;
  let submitFocus;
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
  form.addEventListener("keydown", event => {
    if (event.key === "Escape" && dismissible) {
      event.preventDefault();
      action = "cancel";
    }
  });
  function options(scope, node, loaded, pending, saving, ready, transport, on, base, number,
                   left, top, width, clipLeft, clipTop, clipRight, clipBottom) {
    formDrawn = true;
    if (scope !== formScope) {
      formScope = scope;
      formLoaded = false;
      changed = false;
      action = "";
      submitFocus = undefined;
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
    dismissible = !saving;
    form.setAttribute("aria-busy", String(pending));
    if (submitFocus && !pending && !action) {
      moveFocus = submitFocus;
      submitFocus = undefined;
    }
    drawer.hidden = false;
    form.style.width = width + "px";
    const height = form.getBoundingClientRect().height;
    const x = Math.max(left, clipLeft);
    const y = Math.max(top, clipTop);
    const visibleWidth = Math.min(left + width, clipRight) - x;
    const visibleHeight = Math.min(top + height, clipBottom) - y;
    drawer.hidden = visibleWidth <= 0 || visibleHeight <= 0;
    if (!drawer.hidden) {
      if (loaded && !formLoaded && document.activeElement === canvas &&
          visibleWidth >= width - 1) moveFocus = enabled;
      formLoaded = formLoaded || (loaded && visibleWidth >= width - 1);
      Object.assign(drawer.style, { left: x + "px", top: y + "px",
        width: visibleWidth + "px", height: visibleHeight + "px" });
      form.style.left = (left - x) + "px";
      form.style.top = (top - y) + "px";
    }
    if (!action && !changed) return { height, input: null };
    const input = JSON.stringify({ action, enabled: enabled.checked, path: path.value, port: port.value });
    changed = false;
    action = "";
    return { height, input };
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
    group.querySelector('button[aria-label="Node options"]')
      ?.setAttribute("aria-expanded", String(formDrawn && !hidden));
    if (!formDrawn || hidden) drawer.hidden = true;
    if (!formDrawn) formScope = undefined;
    if (moveFocus && !hidden && moveFocus.isConnected && !moveFocus.closest("[hidden]")) {
      moveFocus.focus({ preventScroll: true });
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
  function show(id, kind, label, value, disabled, ...bounds) {
    drawn.add(id);
    let input = elements.get(id);
    if (!input) {
      input = document.createElement(kind === "url" ? "input" : "button");
      if (kind === "url") {
        input.type = "text";
        input.autocomplete = "off";
        input.readOnly = true;
      } else {
        input.type = "button";
        input.textContent = label;
        if (kind === "open") {
          input.setAttribute("aria-controls", drawer.id);
        }
        if (kind === "copy") input.className = "account-copy";
        input.addEventListener("click", () => {
          if (kind === "copy-picture") {
            Module['_wave_copy_user_share_picture']();
            return;
          }
          input.activated = true;
          if (kind === "open" || kind === "popup") canvas.focus({ preventScroll: true });
        });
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
