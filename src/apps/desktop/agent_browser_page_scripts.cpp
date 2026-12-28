#include "agent_browser_page_scripts.hpp"

#include "utils/encoding.hpp"

namespace acecode::desktop::agent_browser_common {

bool valid_agent_browser_favicon(const std::string& value) {
    if (value.empty() || value.size() > kAgentBrowserMaxFaviconBytes) {
        return false;
    }
    return value.rfind("https://", 0) == 0 ||
        value.rfind("http://", 0) == 0 ||
        value.rfind("data:image/", 0) == 0;
}

const char* agent_browser_favicon_expression() {
    return R"JS((async () => {
  const maxDataUrlLength = 256 * 1024;
  const links = [...document.querySelectorAll('link[rel][href]')];
  const icon = links.find((link) => String(link.rel || '').toLowerCase().split(/\s+/).includes('icon'));
  let href = icon?.href || '';
  if (!href && (location.protocol === 'http:' || location.protocol === 'https:')) {
    href = new URL('/favicon.ico', location.href).href;
  }
  if (!href) return '';
  try {
    const parsed = new URL(href, location.href);
    if (!['http:', 'https:', 'data:'].includes(parsed.protocol)) return '';
    href = parsed.href;
  } catch (_) {
    return '';
  }
  if (href.startsWith('data:')) {
    return href.startsWith('data:image/') && href.length <= maxDataUrlLength ? href : '';
  }
  if (new URL(href).origin !== location.origin) {
    return href.length <= 4096 ? href : '';
  }
  try {
    const response = await fetch(href, { credentials: 'include', cache: 'force-cache' });
    if (!response.ok) return href.length <= 4096 ? href : '';
    const declaredLength = Number(response.headers.get('content-length') || 0);
    if (declaredLength > 128 * 1024) return href.length <= 4096 ? href : '';
    const blob = await response.blob();
    if (!String(blob.type || '').toLowerCase().startsWith('image/') || blob.size > 128 * 1024) {
      return href.length <= 4096 ? href : '';
    }
    const dataUrl = await new Promise((resolve) => {
      const reader = new FileReader();
      reader.onload = () => resolve(typeof reader.result === 'string' ? reader.result : '');
      reader.onerror = () => resolve('');
      reader.readAsDataURL(blob);
    });
    return dataUrl.length <= maxDataUrlLength ? dataUrl : (href.length <= 4096 ? href : '');
  } catch (_) {
    return href.length <= 4096 ? href : '';
  }
})())JS";
}

std::string clip_agent_browser_text(std::string value,
                                    std::size_t max_bytes) {
    if (value.size() <= max_bytes) return value;
    // 不能切在一个字符中间:这段文字接着要放进 JSON。
    return truncate_utf8_prefix(value, max_bytes, "") + "\n[truncated]";
}

std::string cdp_remote_object_text(const nlohmann::json& object) {
    if (!object.is_object()) return object.dump();
    if (object.contains("value") && !object["value"].is_null()) {
        return object["value"].is_string()
            ? object["value"].get<std::string>()
            : object["value"].dump();
    }
    if (object.contains("unserializableValue") &&
        object["unserializableValue"].is_string()) {
        return object["unserializableValue"].get<std::string>();
    }
    if (object.contains("description") && object["description"].is_string()) {
        return object["description"].get<std::string>();
    }
    return object.value("type", std::string("value"));
}

const char* agent_browser_element_picker_expression() {
    return R"JS((() => {
  const key = '__acecodeAgentBrowserElementPickerV1';
  const previous = globalThis[key];
  if (previous && typeof previous.cancel === 'function') previous.cancel();
  return new Promise((resolve) => {
    const root = document.documentElement || document.body;
    if (!root) { resolve({ cancelled: true }); return; }
    let finished = false;
    let commitPending = false;
    let dragStart = null;
    let dragTarget = null;
    let highlighted = null;
    const host = document.createElement('div');
    host.setAttribute('data-acecode-element-picker', '');
    host.style.cssText = 'position:fixed;inset:0;width:0;height:0;z-index:2147483647;pointer-events:none';
    const shadow = host.attachShadow({ mode: 'closed' });
    const styleNode = document.createElement('style');
    styleNode.textContent = `
      .box{display:none;position:fixed;box-sizing:border-box;border:2px solid #0e70c0;background:rgba(14,112,192,.14);pointer-events:none;z-index:2}
      .label{display:none;position:fixed;max-width:70vw;padding:3px 6px;border-radius:3px;background:#0e70c0;color:#fff;font:11px/16px "Segoe UI",sans-serif;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;pointer-events:none;z-index:3;box-shadow:0 2px 8px rgba(0,0,0,.22)}
      .drag{display:none;position:fixed;box-sizing:border-box;border:1px dashed #0e70c0;background:rgba(14,112,192,.08);pointer-events:none;z-index:1}
    `;
    const box = document.createElement('div'); box.className = 'box';
    const label = document.createElement('div'); label.className = 'label';
    const drag = document.createElement('div'); drag.className = 'drag';
    shadow.append(styleNode, box, drag, label);
    root.appendChild(host);

    const cursor = document.createElement('style');
    cursor.setAttribute('data-acecode-element-picker-cursor', '');
    cursor.textContent = '*{cursor:default!important}';
    (document.head || root).appendChild(cursor);

    const clip = (value, limit) => {
      const text = String(value == null ? '' : value);
      return text.length > limit ? `${text.slice(0, limit)}\n[truncated]` : text;
    };
    const elementAt = (x, y) => {
      const values = document.elementsFromPoint(x, y);
      return values.find((value) => value !== host && !host.contains(value));
    };
    const commonAncestor = (values) => {
      const unique = [...new Set(values.filter(Boolean))];
      if (!unique.length) return null;
      let chain = [];
      for (let node = unique[0]; node; node = node.parentElement) chain.unshift(node);
      for (let i = 1; i < unique.length && chain.length; i += 1) {
        const other = [];
        for (let node = unique[i]; node; node = node.parentElement) other.unshift(node);
        let index = 0;
        while (index < chain.length && index < other.length && chain[index] === other[index]) index += 1;
        chain = chain.slice(0, index);
      }
      return chain[chain.length - 1] || null;
    };
    const regionTarget = (left, top, width, height) => {
      const right = left + width;
      const bottom = top + height;
      const centerX = left + width / 2;
      const centerY = top + height / 2;
      return commonAncestor([
        elementAt(left, top), elementAt(right, top), elementAt(left, bottom),
        elementAt(right, bottom), elementAt(centerX, top), elementAt(centerX, bottom),
        elementAt(left, centerY), elementAt(right, centerY), elementAt(centerX, centerY),
      ]);
    };
    const selectorName = (element) => {
      if (!element) return '';
      const tag = String(element.tagName || 'element').toLowerCase();
      const id = element.id ? `#${element.id}` : '';
      const classes = [...element.classList].slice(0, 4).map((name) => `.${name}`).join('');
      return `${tag}${id}${classes}`;
    };
    const render = (element) => {
      highlighted = element || null;
      if (!element) { box.style.display = 'none'; label.style.display = 'none'; return; }
      const rect = element.getBoundingClientRect();
      box.style.display = 'block';
      box.style.left = `${rect.left}px`; box.style.top = `${rect.top}px`;
      box.style.width = `${Math.max(0, rect.width)}px`; box.style.height = `${Math.max(0, rect.height)}px`;
      label.textContent = `${selectorName(element)}  ${Math.round(rect.width)} × ${Math.round(rect.height)}`;
      label.style.display = 'block';
      label.style.left = `${Math.max(2, Math.min(rect.left, innerWidth - 180))}px`;
      label.style.top = `${Math.max(2, rect.top >= 24 ? rect.top - 22 : rect.bottom + 2)}px`;
    };
    const collect = (element) => {
      const rect = element.getBoundingClientRect();
      const attributes = {};
      [...element.attributes].slice(0, 100).forEach((attr) => { attributes[attr.name] = clip(attr.value, 2048); });
      const computed = getComputedStyle(element);
      const computedStyles = {};
      const cssLines = [];
      for (let i = 0; i < computed.length && i < 200; i += 1) {
        const name = computed[i];
        const value = clip(computed.getPropertyValue(name), 512);
        computedStyles[name] = value;
        cssLines.push(`${name}: ${value};`);
      }
      const ancestors = [];
      for (let node = element; node && ancestors.length < 16; node = node.parentElement) {
        ancestors.unshift({
          tagName: String(node.tagName || '').toLowerCase(),
          id: clip(node.id || '', 512),
          classNames: [...node.classList].slice(0, 12).map((name) => clip(name, 256)),
        });
      }
      return {
        url: location.href,
        title: document.title,
        name: selectorName(element),
        tagName: String(element.tagName || '').toLowerCase(),
        outerHTML: clip(element.outerHTML || '', 40000),
        innerText: clip(element.innerText || element.textContent || '', 20000),
        attributes,
        computedStyle: clip(cssLines.join('\n'), 40000),
        computedStyles,
        ancestors,
        bounds: { x: rect.left, y: rect.top, width: rect.width, height: rect.height },
        dimensions: { top: rect.top, left: rect.left, width: rect.width, height: rect.height },
      };
    };
    const listeners = [
      ['pointermove', onPointerMove], ['pointerdown', onPointerDown],
      ['pointerup', onPointerUp], ['click', suppress], ['contextmenu', suppress],
      ['keydown', onKeyDown], ['scroll', onViewportChange], ['resize', onViewportChange],
    ];
    function cleanup() {
      listeners.forEach(([name, handler]) => window.removeEventListener(name, handler, true));
      cursor.remove(); host.remove();
      try { delete globalThis[key]; } catch (_) { globalThis[key] = undefined; }
    }
    function finish(value) {
      if (finished) return;
      finished = true; cleanup(); resolve(value);
    }
    function suppress(event) {
      event.preventDefault(); event.stopImmediatePropagation();
    }
    function onPointerMove(event) {
      suppress(event);
      if (commitPending) return;
      if (!dragStart) { render(elementAt(event.clientX, event.clientY)); return; }
      const left = Math.min(dragStart.x, event.clientX);
      const top = Math.min(dragStart.y, event.clientY);
      const width = Math.abs(event.clientX - dragStart.x);
      const height = Math.abs(event.clientY - dragStart.y);
      if (width < 4 && height < 4) return;
      drag.style.display = 'block'; drag.style.left = `${left}px`; drag.style.top = `${top}px`;
      drag.style.width = `${width}px`; drag.style.height = `${height}px`;
      render(regionTarget(left, top, width, height));
    }
    function onPointerDown(event) {
      if (commitPending) { suppress(event); return; }
      if (event.button !== 0) { suppress(event); return; }
      dragStart = { x: event.clientX, y: event.clientY };
      dragTarget = elementAt(event.clientX, event.clientY);
      cursor.textContent = '*{cursor:crosshair!important}';
      suppress(event);
    }
    function onPointerUp(event) {
      if (!dragStart) { suppress(event); return; }
      const start = dragStart; dragStart = null;
      const width = Math.abs(event.clientX - start.x);
      const height = Math.abs(event.clientY - start.y);
      const target = width < 4 && height < 4
        ? (dragTarget || elementAt(event.clientX, event.clientY))
        : regionTarget(Math.min(start.x, event.clientX), Math.min(start.y, event.clientY), width, height);
      dragTarget = null; suppress(event);
      if (target) {
        const selection = { cancelled: false, element: collect(target) };
        commitPending = true;
        requestAnimationFrame(() => finish(selection));
      }
    }
    function onKeyDown(event) {
      if (event.key === 'Escape') { suppress(event); finish({ cancelled: true }); }
    }
    function onViewportChange() { if (highlighted) render(highlighted); }
    listeners.forEach(([name, handler]) => window.addEventListener(name, handler, true));
    const controller = { cancel: () => finish({ cancelled: true }) };
    try { Object.defineProperty(globalThis, key, { configurable: true, value: controller }); }
    catch (_) { globalThis[key] = controller; }
  });
})())JS";
}

nlohmann::json agent_browser_selected_element(const nlohmann::json& response) {
    if (!response.is_object()) return {};
    const auto remote = response.value("result", nlohmann::json::object());
    if (!remote.is_object() || !remote.contains("value") || !remote["value"].is_object()) return {};
    const auto& value = remote["value"];
    if (value.value("cancelled", true) || !value.contains("element") ||
        !value["element"].is_object()) {
        return {};
    }
    return value["element"];
}

} // namespace acecode::desktop::agent_browser_common
