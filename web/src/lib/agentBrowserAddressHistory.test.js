import assert from 'node:assert/strict';
import {
  nextAddressHistoryIndex,
  normalizeAgentBrowserHistorySuggestions,
} from './agentBrowserAddressHistory.js';

const dataIcon = 'data:image/png;base64,AAAA';
assert.deepEqual(normalizeAgentBrowserHistorySuggestions({ sites: [
  { url: 'https://docs.example/guide#install', title: '安装指南', favicon: dataIcon },
  { url: 'https://docs.example/guide', title: 'Duplicate' },
  { url: 'http://127.0.0.1:8080/t/one', favicon: 'javascript:alert(1)' },
  { url: 'data:text/html,test' },
  { url: 'https://user:password@docs.example/' },
  { url: 'https://[]/invalid' },
] }), [
  { url: 'https://docs.example/guide', displayUrl: 'docs.example/guide', title: '安装指南', favicon: dataIcon },
  { url: 'http://127.0.0.1:8080/t/one', displayUrl: '127.0.0.1:8080/t/one', title: '', favicon: '' },
]);
assert.deepEqual(normalizeAgentBrowserHistorySuggestions(null), []);
assert.equal(normalizeAgentBrowserHistorySuggestions({
  sites: Array.from({ length: 10 }, (_, i) => ({ url: `https://docs.example/${i}` })),
}).length, 8);
console.log('[pass] address history validates, deduplicates, and bounds suggestions without inventing titles or icons');

assert.equal(nextAddressHistoryIndex(-1, 0, 1), -1);
assert.equal(nextAddressHistoryIndex(-1, 3, 1), 0);
assert.equal(nextAddressHistoryIndex(-1, 3, -1), 2);
assert.equal(nextAddressHistoryIndex(0, 3, 1), 1);
assert.equal(nextAddressHistoryIndex(2, 3, 1), -1);
assert.equal(nextAddressHistoryIndex(0, 3, -1), -1);
console.log('[pass] arrow navigation can select a history row or return to the typed address');
