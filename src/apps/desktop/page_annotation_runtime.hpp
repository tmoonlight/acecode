#pragma once

namespace acecode::desktop {

inline constexpr const char kPageAnnotationRuntime[] = R"ACEANNOTATION(
((command, createTextPreview, createStyles, createChrome) => {
  const key = '__acecodePageAnnotationsV1';
  let runtime = globalThis[key];
  if (runtime && command.action === 'start' && runtime.document_id !== command.document_id) {
    runtime.dispose();
    runtime = null;
  }
  if (!runtime && command.action === 'start') {
    const documentId = command.document_id;
    const rootDocument = document;
    const rootElement = document.documentElement;
    let active = false;
    let selected = null;
    let selectedId = '';
    let open = false;
    let selectionMode = null;
    let region = null;
    let drag = null;
    let hovered = null;
    let modalSuspended = false;
    const targets = [];
    let sequence = 0;
    const ids = new WeakMap();
    const pins = [];
    const draftChains = new Map();
    const ancestors = target => {
      const chain = [];
      for (let node = target; node; node = node.parentNode || node.host) chain.push(node);
      return chain;
    };
    const observed = new WeakSet();
    const textPreview = createTextPreview();
    const styles = createStyles(rootDocument);
    let original = false;
    let markersHidden = false;
    let chrome = null;
    // 每开一份新草稿加一,页内卡片据此重建;编辑号为空表示这是一条新批注。
    let draftId = 0;
    let editingNumber = null;
    let draftDescription = '';
    const host = document.createElement('div');
    host.style.cssText = 'all:initial;position:fixed;inset:0;pointer-events:none;z-index:2147483647';
    host.setAttribute('data-ace-annotation-overlay', '');
    const shadow = host.attachShadow({mode:'closed'});
    document.documentElement.append(host);
    const connected = target => target?.isConnected && target.ownerDocument === rootDocument;
    const rect = target => {
      const bounds = target.getBoundingClientRect();
      return {x:bounds.x, y:bounds.y, width:bounds.width, height:bounds.height};
    };
    const pagePoint = event => ({x:Math.max(0, event.clientX + scrollX), y:Math.max(0, event.clientY + scrollY)});
    const regionRect = (first, last) => ({x:Math.min(first.x, last.x), y:Math.min(first.y, last.y),
      width:Math.abs(last.x - first.x), height:Math.abs(last.y - first.y)});
    const viewportRegion = bounds => ({...bounds, x:bounds.x - scrollX, y:bounds.y - scrollY});
    const clearDraft = () => {
      targets.length = 0;
      draftChains.clear();
      selected = null;
      selectedId = '';
      region = null;
      selectionMode = null;
      drag = null;
      hovered = null;
      open = false;
      editingNumber = null;
      draftDescription = '';
    };
    const cancelDraft = () => {
      textPreview.cancel();
      styles.cancel();
      clearDraft();
    };
    const summary = target => ({id:ids.get(target), tag:target.localName.slice(0, 64),
      text:(target.innerText || target.textContent || '').slice(0, 512),
      locator:target.localName + (target.id ? '#' + target.id.slice(0, 128) : ''), bounds:rect(target),
      text_preview:textPreview.describe(target, ids.get(target)),
      style_preview:styles.describe(target, ids.get(target))});
)ACEANNOTATION" R"ACEANNOTATION(
    // 该画在网页上的东西。真正画的是 page_annotation_marks_runtime.hpp,这里不碰样子。
    const view = () => {
      const shown = active && !modalSuspended;
      const hovering = shown && connected(hovered) && !drag && selectionMode !== 'region' &&
        (!open || selectionMode === 'element');
      const displayedRegion = drag ? regionRect(drag.start, drag.end) : region;
      return {
        hovered:hovering ? {target:hovered, bounds:rect(hovered)} : null,
        selected:shown && connected(selected) && selectionMode !== 'region' ? rect(selected) : null,
        region:shown && displayedRegion ? viewportRegion(displayedRegion) : null,
        dragging:!!drag,
        suspended:modalSuspended,
        pins:markersHidden || original ? [] : pins.filter(pin => !pin.invalid && pin.targets.every(connected))
          .map(pin => ({number:pin.number, styled:pin.styled,
            areas:[...pin.targets.map((target, index) => ({...rect(target), radius:pin.radii[index]})),
              ...(pin.region ? [viewportRegion(pin.region)] : [])]})),
      };
    };
    const layout = () => { chrome?.sync(); };
    const lifecycle = () => ({document_id:documentId,
      invalid_numbers:pins.filter(pin => pin.invalid).map(pin => pin.number)});
    const snapshot = () => {
      layout();
      chrome?.refresh();
      const target = connected(selected) ? summary(selected) : null;
      return {...lifecycle(), active, popup:!!(target || region) && open, target,
        targets:targets.map(summary), region, selection_mode:selectionMode, original,
        markers_hidden:markersHidden, modal_suspended:modalSuspended,
        differences:[...textPreview.differences(), ...styles.differences()],
        editing_number:editingNumber, intent:chrome?.intent() || null,
        viewport:{width:innerWidth, height:innerHeight, scroll_x:scrollX, scroll_y:scrollY}};
    };
    const select = event => {
      if (!active || modalSuspended || !event.isTrusted || event.composedPath().includes(host)) return;
      if (event.button !== 0) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      if (open && selectionMode !== 'element') {
        // 正在保存的草稿不因为又点了一下网页而丢掉。
        if (chrome?.escape()) return;
        cancelDraft();
        layout();
        return;
      }
      const target = event.composedPath().find(node => node?.nodeType === 1);
      if (!connected(target)) return;
      if (!targets.includes(target) && targets.length >= 64) return;
      if (!open) targets.length = 0;
      if (!targets.includes(target)) {
        targets.push(target);
        draftChains.set(target, ancestors(target));
        observe(target);
      }
      selected = target;
      if (!ids.has(target)) ids.set(target, `target-${++sequence}`);
      selectedId = ids.get(target);
      styles.select(target, selectedId);
      selectionMode = null;
      if (!open) draftId += 1;
      open = true;
      layout();
    };
    const pointerDown = event => {
      if (selectionMode !== 'region') { suppress(event); return; }
      if (!active || modalSuspended || !event.isTrusted || event.button !== 0 || event.composedPath().includes(host)) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      drag = {start:pagePoint(event), end:pagePoint(event), pointerId:event.pointerId};
      host.setPointerCapture?.(event.pointerId);
      layout();
    };
    const pointerMove = event => {
      if (drag) {
        if (!event.isTrusted || event.pointerId !== drag.pointerId) return;
        event.preventDefault();
        event.stopImmediatePropagation();
        drag.end = pagePoint(event);
        layout();
        return;
      }
      if (!active || modalSuspended || !event.isTrusted || drag || selectionMode === 'region' ||
          (open && selectionMode !== 'element')) return;
      const path = event.composedPath?.() || [];
      if (path.includes(host)) return;
      const target = path.find(node => node?.nodeType === 1);
      // 指着已有的批注时看的是它的说明,不是下面的元素。
      const next = target && connected(target) && !chrome?.pointed() ? target : null;
      if (next === hovered) return;
      hovered = next;
      layout();
    };
    const pointerUp = event => {
      if (!drag || !event.isTrusted || event.pointerId !== drag.pointerId) return;
      event.preventDefault();
      event.stopImmediatePropagation();
      const next = regionRect(drag.start, pagePoint(event));
      drag = null;
      if (next.width > 0 && next.height > 0) {
        if (!open) {
          targets.length = 0;
          draftChains.clear();
        }
        region = next;
        selected = null;
        selectedId = '';
        selectionMode = null;
        if (!open) draftId += 1;
        open = true;
      }
      layout();
    };
    const pointerCancel = event => {
      if (!drag || !event.isTrusted || event.pointerId !== drag.pointerId) return;
      drag = null;
      layout();
    };
    const suppress = event => {
      if (active && event.isTrusted && !event.composedPath().includes(host)) {
        event.preventDefault();
        event.stopImmediatePropagation();
      }
    };
    // The hover card follows the element under the pointer, so it has to die the
    // moment the pointer is no longer over the page. Pointer moves inside the
    // document already retarget the card, but leaving the webview (onto the app
    // chrome, another window, or off-screen) fires no further pointermove and
    // used to leave the last card pinned over the page.
    const dropHover = () => {
      chrome?.leave();
      if (!hovered) return;
      hovered = null;
      layout();
    };
    const pointerOut = event => {
      if (event.relatedTarget) return;
      dropHover();
    };
    const leave = () => {
      active = false;
      markersHidden = false;
      modalSuspended = false;
      cancelDraft();
      layout();
    };
    const stepBack = () => {
      if (chrome?.escape()) return;
      if (selectionMode) {
        selectionMode = null;
        drag = null;
        layout();
      } else if (chrome && open) {
        cancelDraft();
        layout();
      } else leave();
    };
    const escape = event => {
      if (!active || modalSuspended || !event.isTrusted || event.key !== 'Escape') return;
      event.preventDefault();
      event.stopImmediatePropagation();
      stepBack();
    };
    const setOriginal = enabled => {
      original = enabled;
      textPreview.setOriginal(original);
      styles.setOriginal(original);
    };
    // 页内界面能做的事:取消、退出、隐藏标记、看原图、样式和文字预览都当场生效;
    // 状态变化随下一次 read 回到原生侧。
    const chromeEnv = {host, shadow, rootDocument, layout, view, dropHover, escape:stepBack, exit:leave,
      dragging:() => !!drag,
      state:() => ({active, open, selectionMode, draftId, selectedId, original, markersHidden,
        editing:editingNumber !== null, description:draftDescription}),
      anchor:() => connected(selected) ? rect(selected) : region ? viewportRegion(region) : null,
      tag:() => selected ? selected.localName.slice(0, 64) : '',
      style:() => connected(selected) ? styles.describe(selected, selectedId) : null,
      text:() => connected(selected) ? textPreview.describe(selected, selectedId) : {value:'', editable:false, error:''},
      differences:() => [...textPreview.differences(), ...styles.differences()],
      previewStyle(values, ratio) {
        try { styles.preview(selected, selectedId, values, ratio); }
        catch (error) { return String(error.message); }
        layout();
        return '';
      },
      previewText(value) {
        const result = textPreview.preview(selected, selectedId, value);
        layout();
        return result.error || '';
      },
      cancel() { cancelDraft(); layout(); },
      hideMarkers(enabled) { markersHidden = enabled; layout(); },
      setOriginal(enabled) { setOriginal(enabled); layout(); },
    };
    const configureChrome = config => {
      if (!config || typeof createChrome !== 'function') return;
      chrome = chrome || createChrome(chromeEnv);
      chrome.configure(config);
    };
    document.addEventListener('pointerdown', pointerDown, true);
    document.addEventListener('pointermove', pointerMove, true);
    document.addEventListener('pointerup', pointerUp, true);
    document.addEventListener('pointercancel', pointerCancel, true);
    document.addEventListener('mousedown', suppress, true);
    document.addEventListener('click', select, true);
    document.addEventListener('keydown', escape, true);
    document.addEventListener('pointerout', pointerOut, true);
    globalThis.addEventListener('blur', dropHover);
    globalThis.addEventListener('scroll', layout, true);
    globalThis.addEventListener('resize', layout);
    const removed = (target, chain, records) => !connected(target) || records.some(record =>
      Array.from(record.removedNodes || []).some(node => node === target || chain.includes(node) || node.contains?.(target)));
)ACEANNOTATION" R"ACEANNOTATION(
    const inspect = (records = []) => {
      const invalidIds = new Set();
      for (const pin of pins) {
        if (!pin.invalid && pin.targets.some((target, index) => removed(target, pin.chains[index], records))) {
          pin.invalid = true;
          for (const target of pin.targets) invalidIds.add(ids.get(target));
        }
      }
      if (targets.some(target => removed(target, draftChains.get(target) || ancestors(target), records))) {
        cancelDraft();
      }
      if (invalidIds.size) {
        textPreview.invalidate?.(invalidIds);
        styles.invalidate?.(invalidIds);
      }
      layout();
    };
    const mutations = typeof MutationObserver === 'function' ? new MutationObserver(inspect) : null;
    const observe = target => {
      for (const node of ancestors(target)) {
        const root = node.getRootNode?.();
        if (root && !observed.has(root)) {
          observed.add(root);
          mutations?.observe(root, {subtree:true, childList:true});
        }
      }
    };
    mutations?.observe(rootDocument, {subtree:true, childList:true});
    const sizes = typeof ResizeObserver === 'function' ? new ResizeObserver(layout) : null;
    sizes?.observe(document.documentElement);
    runtime = Object.freeze({document_id:documentId, dispose() {
      chrome?.dispose();
      textPreview.dispose();
      styles.dispose();
      mutations?.disconnect();
      sizes?.disconnect();
      document.removeEventListener('pointerdown', pointerDown, true);
      document.removeEventListener('pointermove', pointerMove, true);
      document.removeEventListener('pointerup', pointerUp, true);
      document.removeEventListener('pointercancel', pointerCancel, true);
      document.removeEventListener('mousedown', suppress, true);
      document.removeEventListener('click', select, true);
      document.removeEventListener('keydown', escape, true);
      document.removeEventListener('pointerout', pointerOut, true);
      globalThis.removeEventListener('blur', dropHover);
      globalThis.removeEventListener('scroll', layout, true);
      globalThis.removeEventListener('resize', layout);
      host.remove();
    }, run(next) {
      if (document !== rootDocument || next.document_id !== documentId) return {error:'stale_document'};
      if (document.documentElement !== rootElement) {
        runtime.dispose();
        return {error:'replaced_document'};
      }
      inspect(mutations?.takeRecords?.() || []);
      switch (next.action) {
        case 'start':
          active = true;
          markersHidden = false;
          modalSuspended = false;
          hovered = null;
          configureChrome(next.chrome);
          break;
        case 'read': break;
        case 'set_chrome': configureChrome(next.chrome); break;
        case 'set_modal_suspended':
          modalSuspended = next.enabled === true;
          if (modalSuspended) hovered = null;
          break;
        case 'exit': chrome?.settle(); leave(); break;
        case 'cancel': chrome?.settle(); cancelDraft(); break;
        case 'hide_markers':
          markersHidden = next.enabled === true;
          break;
        case 'discard':
          textPreview.discardAll();
          styles.discardAll();
          pins.length = 0;
          clearDraft();
          markersHidden = false;
          modalSuspended = false;
          setOriginal(false);
          chrome?.settle();
          break;
        case 'remove_pins': {
          const released = new Set(Array.isArray(next.numbers) ? next.numbers : []);
          for (let index = pins.length - 1; index >= 0; index -= 1) {
            if (released.has(pins[index].number)) pins.splice(index, 1);
          }
          break;
        }
        case 'original': setOriginal(next.enabled); break;
        case 'preview_style': {
          if (!active || !open || selectionMode || !connected(selected) || selectedId !== next.target_id) return {error:'stale_target'};
          try { styles.preview(selected, selectedId, next.styles, next.ratio_lock); }
          catch (error) { return {error:String(error.message)}; }
          break;
        }
        case 'preview_text': {
          if (!active || !open || selectionMode || !connected(selected) || selectedId !== next.target_id) return {error:'stale_target'};
          const result = textPreview.preview(selected, selectedId, next.text);
          if (result.error) return result;
          break;
        }
        case 'add_target':
        case 'add_region':
          if (!active || selectionMode) return {error:'stale_target'};
          selectionMode = next.action === 'add_target' ? 'element' : 'region';
          break;
        case 'select_target': {
          const target = targets.find(item => ids.get(item) === next.target_id);
          if (!active || !open || selectionMode || !connected(target)) return {error:'stale_target'};
          selected = target;
          selectedId = ids.get(target);
          styles.select(target, selectedId);
          break;
        }
        case 'select_region':
          if (!active || !open || selectionMode || !region) return {error:'stale_target'};
          selected = null;
          selectedId = '';
          break;
        case 'edit_record': {
          // 从待发卡片点铅笔回到页面（#217）：按图钉编号取回保存时的元素引用。
          // locator 只是「标签名 + id」，既不唯一也不保证能重新查到；图钉持有的
          // 是活文档里的真实节点，重进对话框不会换成页面上第一个同名元素。
          const number = Number.isSafeInteger(next.number) ? next.number : null;
          if (number === null || selectionMode) return {error:'stale_target'};
          const pin = pins.find(item => item.number === number);
          if (!pin || pin.invalid || !pin.targets.every(connected)) return {error:'stale_target'};
          chrome?.settle();
          cancelDraft();
          active = true;
          markersHidden = false;
          modalSuspended = false;
          targets.length = 0;
          region = pin.region ? {...pin.region} : null;
          selected = null;
          selectedId = '';
          for (const element of pin.targets) {
            targets.push(element);
            draftChains.set(element, ancestors(element));
            observe(element);
            if (!ids.has(element)) ids.set(element, `target-${++sequence}`);
          }
          if (targets.length) {
            selected = targets[0];
            selectedId = ids.get(selected);
            styles.select(selected, selectedId);
          }
          open = true;
          draftId += 1;
          editingNumber = number;
          draftDescription = typeof next.description === 'string' ? next.description : '';
          break;
        }
        case 'save': {
          if (!active || !open || selectionMode || !targets.every(connected) ||
              (!selected && !region) || (selected ? selectedId : null) !== next.target_id ||
              JSON.stringify(targets.map(target => ids.get(target))) !== JSON.stringify(next.target_ids) ||
              (region ? !next.region || ['x','y','width','height'].some(field => region[field] !== next.region[field])
                : next.region !== null) || !Number.isSafeInteger(next.number)) return {error:'stale_target'};
          // 原生侧以为还在编辑旧记录、页内其实已经换成新草稿时不能存:会盖掉那条旧批注。
          // 正在编辑的那条已被删除时,这份草稿按新批注存。
          if (editingNumber !== next.number && pins.some(pin => pin.number === next.number || pin.number === editingNumber)) return {error:'stale_target'};
          if (original) return {error:'original_view_active'};
          const result = textPreview.save();
          if (result.error) return result;
          const styleDifferences = styles.save();
          const differences = [...result.differences, ...styleDifferences];
          for (const target of targets) observe(target);
          // 编辑保存复用原编号：先撤掉同编号的旧图钉，让图钉与记录一一对应。
          const previous = pins.findIndex(item => item.number === next.number);
          if (previous >= 0) pins.splice(previous, 1);
          pins.push({number:next.number, targets:[...targets], chains:targets.map(ancestors), region,
            radii:targets.map(target => getComputedStyle(target).borderRadius), styled:styleDifferences.length > 0, invalid:false});
          if (editingNumber !== next.number) chrome?.hold();
          chrome?.settle();
          clearDraft();
          return {...snapshot(), differences};
        }
        default: return {error:'unsupported_action'};
      }
      return snapshot();
    }});
    Object.defineProperty(globalThis, key, {value:runtime, configurable:true});
  }
  if (!runtime) return {error:'stale_document'};
  return runtime.run(command);
})
)ACEANNOTATION";

} // namespace acecode::desktop
