import { useEffect, useId, useLayoutEffect, useRef, useState } from 'react';
import { api } from '../lib/api.js';
import { normalizeAgentBrowserAddress } from '../lib/agentBrowser.js';
import {
  nextAddressHistoryIndex,
  normalizeAgentBrowserHistorySuggestions,
} from '../lib/agentBrowserAddressHistory.js';
import { notifyNativeSurfaceOverlayChange } from '../lib/agentBrowserSurfaceCoordinator.js';
import { AgentBrowserSiteFavicon } from './AgentBrowserSiteFavicon.jsx';
import { VsIcon } from './Icon.jsx';
import { toast } from './Toast.jsx';

const EMPTY_SUGGESTIONS = [];

export function AgentBrowserAddressBar({ url, title, onNavigate, children }) {
  const inputRef = useRef(null);
  const listRef = useRef(null);
  const listId = useId();
  const [draft, setDraft] = useState(null);
  const [open, setOpen] = useState(false);
  const [composing, setComposing] = useState(false);
  const [result, setResult] = useState(null);
  const [activeIndex, setActiveIndex] = useState(-1);
  const address = draft ?? (url === 'about:blank' ? '' : String(url || ''));
  const query = draft?.trim() ?? '';
  const suggestions = open && !composing && result?.query === query
    ? result.sites : EMPTY_SUGGESTIONS;
  const expanded = suggestions.length > 0;
  const active = suggestions[activeIndex];
  const optionId = (index) => `${listId}-${index}`;

  useEffect(() => {
    if (!open || composing) return undefined;
    const request = new AbortController();
    const timer = setTimeout(async () => {
      try {
        const response = await api.getAgentBrowserHistorySuggestions(query, { signal: request.signal });
        if (!request.signal.aborted) {
          setResult({ query, sites: normalizeAgentBrowserHistorySuggestions(response) });
        }
      } catch {
        // History is optional; the address bar can still navigate directly.
      }
    }, query ? 120 : 0);
    return () => {
      clearTimeout(timer);
      request.abort();
    };
  }, [open, composing, query]);

  useLayoutEffect(() => {
    const list = listRef.current;
    if (!expanded || !list) return undefined;
    const panel = list.closest('.ace-agent-browser-panel');
    const measure = () => {
      if (panel) {
        const room = panel.getBoundingClientRect().bottom - list.getBoundingClientRect().top - 6;
        list.style.maxHeight = `${Math.max(0, Math.floor(room))}px`;
      }
      notifyNativeSurfaceOverlayChange();
    };
    measure();
    const observer = typeof ResizeObserver === 'function' ? new ResizeObserver(measure) : null;
    if (panel) observer?.observe(panel);
    observer?.observe(list);
    return () => {
      observer?.disconnect();
      notifyNativeSurfaceOverlayChange();
    };
  }, [expanded]);

  useLayoutEffect(() => {
    const list = listRef.current;
    const option = list?.children[activeIndex];
    if (!option) return;
    const optionRect = option.getBoundingClientRect();
    const listRect = list.getBoundingClientRect();
    const bottom = listRect.top + list.clientTop + list.clientHeight;
    if (optionRect.top < listRect.top + list.clientTop) {
      list.scrollTop += optionRect.top - listRect.top - list.clientTop;
    } else if (optionRect.bottom > bottom) {
      list.scrollTop += optionRect.bottom - bottom;
    }
  }, [activeIndex, suggestions]);

  const close = () => {
    setOpen(false);
    setResult(null);
    setActiveIndex(-1);
  };

  const navigate = (next) => {
    inputRef.current?.blur();
    void onNavigate(next);
  };

  const submit = (event) => {
    event.preventDefault();
    if (composing) return;
    const next = active?.url || normalizeAgentBrowserAddress(address);
    if (!next) {
      toast({ kind: 'err', text: '请输入 http 或 https 地址' });
      return;
    }
    navigate(next);
  };

  const handleKeyDown = (event) => {
    if (composing || event.nativeEvent.isComposing || event.keyCode === 229) return;
    if (event.key === 'Enter') {
      event.stopPropagation();
      submit(event);
    } else if (event.key === 'Escape' && open) {
      event.preventDefault();
      event.stopPropagation();
      close();
    } else if (expanded && !event.altKey && !event.ctrlKey && !event.metaKey && !event.shiftKey
      && (event.key === 'ArrowDown' || event.key === 'ArrowUp')) {
      event.preventDefault();
      event.stopPropagation();
      const direction = event.key === 'ArrowDown' ? 1 : -1;
      setActiveIndex((index) => nextAddressHistoryIndex(index, suggestions.length, direction));
    }
  };

  return (
    <div className="ace-agent-browser-address-anchor">
      <form className="ace-agent-browser-address-form" onSubmit={submit}>
        <VsIcon name="globe" size={15} className="ace-agent-browser-address-icon" />
        <input
          ref={inputRef}
          type="text"
          className="ace-agent-browser-address"
          value={address}
          spellCheck="false"
          autoComplete="off"
          autoCapitalize="off"
          autoCorrect="off"
          placeholder="输入 URL"
          role="combobox"
          aria-autocomplete="list"
          aria-expanded={expanded}
          aria-controls={expanded ? listId : undefined}
          aria-activedescendant={active ? optionId(activeIndex) : undefined}
          aria-label="浏览器地址"
          title={title || url || '浏览器地址'}
          onFocus={() => setOpen(true)}
          onClick={() => setOpen(true)}
          onBlur={() => {
            close();
            setComposing(false);
            setDraft(null);
          }}
          onChange={(event) => {
            const next = event.target.value;
            if (next.trim() !== query) setResult(null);
            setDraft(next);
            setActiveIndex(-1);
            setOpen(true);
          }}
          onCompositionStart={() => {
            setComposing(true);
            setActiveIndex(-1);
          }}
          onCompositionEnd={() => setComposing(false)}
          onKeyDown={handleKeyDown}
        />
        {children}
      </form>
      {expanded && (
        <ul
          ref={listRef}
          id={listId}
          role="listbox"
          aria-label="浏览历史"
          className="ace-agent-browser-address-suggestions"
          data-ace-native-overlay="overlap"
          data-ace-native-overlay-bleed="2"
        >
          {suggestions.map((site, index) => (
            <li
              key={site.url}
              id={optionId(index)}
              role="option"
              aria-selected={index === activeIndex}
              className="ace-agent-browser-address-suggestion"
              onMouseDown={(event) => { if (event.button === 0) event.preventDefault(); }}
              onMouseMove={() => setActiveIndex(index)}
              onClick={() => navigate(site.url)}
            >
              <AgentBrowserSiteFavicon favicon={site.favicon} size={16} className="ace-agent-browser-address-favicon" />
              {site.title && <span className="ace-agent-browser-address-suggestion-title">{site.title}</span>}
              {site.title && <span aria-hidden="true">—</span>}
              <span className="ace-agent-browser-address-suggestion-url">{site.displayUrl}</span>
            </li>
          ))}
        </ul>
      )}
    </div>
  );
}
