import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { PROVIDER_LOGO_ASSET_BY_ID } from './providerLogos.generated.js';
import { providerLogoAssetId, providerLogoPath } from './providerLogos.js';

const srcRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');

function source(relativePath) {
  return fs.readFileSync(path.join(srcRoot, relativePath), 'utf8');
}

function run(name, fn) {
  try {
    fn();
    console.log(`[pass] ${name}`);
  } catch (error) {
    console.error(`[fail] ${name}`);
    throw error;
  }
}

function layerIndex(text, pattern, label) {
  const match = text.match(pattern);
  assert.ok(match, `missing explicit ${label} layer`);
  return Number(match[1]);
}

const settingsPage = source('components/SettingsPage.jsx');
const section = source('components/model-settings/ModelSettingsSection.jsx');
const dialog = source('components/model-settings/ModelProfileDialog.jsx');
const picker = source('components/model-settings/ProviderCatalogPicker.jsx');
const probeDialog = source('components/model-settings/ModelProbeDialog.jsx');
const connection = source('components/model-settings/ModelConnectionCard.jsx');
const providerIcon = source('components/model-settings/ProviderIcon.jsx');
const capabilityIcons = source('components/model-settings/ModelCapabilityIcons.jsx');
const globals = source('styles/globals.css');
const providerGroups = source('lib/providerCatalogGroups.js');
const saved = source('components/model-settings/SavedModelList.jsx');
const helpers = source('lib/modelSettings.js');
const focusedComponents = [
  section,
  dialog,
  picker,
  probeDialog,
  connection,
  providerIcon,
  capabilityIcons,
  saved,
].join('\n');

run('model settings navigation delegates to focused list-first components', () => {
  assert.match(
    settingsPage,
    /import \{ ModelSettingsSection \} from '\.\/model-settings\/ModelSettingsSection\.jsx';/,
  );
  assert.match(settingsPage, /return <ModelSettingsSection onModelProfileUpdated=\{onModelProfileUpdated\} \/>;/);
  assert.doesNotMatch(settingsPage, /function draftFromModelProfile/);

  const savedIndex = section.indexOf('<SavedModelList');
  assert.ok(savedIndex >= 0);
  assert.doesNotMatch(section, /<ModelConnectionCard/);
  assert.doesNotMatch(section, /RecommendedModelList|recommendedModels|热门预置/);
  assert.doesNotMatch(section, /更新模型目录|refreshModelCatalog/);
});

run('saved model search uses concise placeholder copy', () => {
  assert.match(saved, /placeholder="搜索模型"/);
  assert.doesNotMatch(saved, /搜索名称、Provider 或模型 ID/);
});

run('one adaptive profile Modal owns add and edit flows without backdrop draft loss', () => {
  assert.match(section, /providerForSavedModel,/);
  assert.doesNotMatch(section, /function providerForSavedModel/);
  assert.match(section, /mode: 'add'/);
  assert.match(section, /mode: 'edit'/);
  assert.doesNotMatch(section, /mode: 'template'/);
  assert.equal((section.match(/<ModelProfileDialog/g) || []).length, 1);
  assert.match(dialog, /mode === 'edit'/);
  assert.doesNotMatch(dialog, /mode === 'template'|templateWarning|templateActive/);
  assert.match(dialog, /<ProviderCatalogPicker/);
  assert.match(dialog, /dismissOnBackdrop=\{false\}/);
  assert.match(dialog, /dismissOnEscape=\{!submitting\}/);
});

run('model dialogs stack above Settings and nested probe stacks above the profile dialog', () => {
  const settingsLayer = layerIndex(
    settingsPage,
    /data-settings-mask="true"[\s\S]*?fixed inset-0 z-\[(\d+)\]/,
    'Settings',
  );
  const profileLayer = layerIndex(
    dialog,
    /<Modal[\s\S]*?layerClassName="z-\[(\d+)\]"[\s\S]*?labelledBy="model-profile-dialog-title"/,
    'model profile dialog',
  );
  const deleteLayer = layerIndex(
    section,
    /\{deleteTarget && \([\s\S]*?<Modal[\s\S]*?layerClassName="z-\[(\d+)\]"[\s\S]*?labelledBy="delete-model-title"/,
    'model delete dialog',
  );
  const probeLayer = layerIndex(
    probeDialog,
    /<Modal[\s\S]*?layerClassName="z-\[(\d+)\]"[\s\S]*?labelledBy="model-probe-dialog-title"/,
    'model probe dialog',
  );

  assert.ok(profileLayer > settingsLayer, 'model profile dialog must render above Settings');
  assert.ok(deleteLayer > settingsLayer, 'model delete dialog must render above Settings');
  assert.ok(probeLayer > profileLayer, 'model probe dialog must render above profile dialog');
});

run('Copilot and Grok remain managed saved profiles without key or endpoint controls', () => {
  assert.match(dialog, /!policy\?\.managed/);
  assert.match(dialog, /policy\?\.show_api_key/);
  assert.match(picker, /runtime_provider === 'copilot'[\s\S]*?runtime_provider === 'grok'/);
  assert.match(picker, /<ModelConnectionCard \{\.\.\.managedConnection\} \/>/);
  assert.match(dialog, /managedConnections\?\.\[provider\?\.runtime_provider\]/);
  assert.match(section, /managedConnections=\{\{/);
  assert.match(section, /grok: \{/);
  assert.match(section, /api\.startGrokAuth\(\)/);
  assert.match(section, /api\.pollGrokAuth\(grokFlow\.device_code\)/);
  assert.match(section, /api\.logoutGrok\(\)/);
  assert.match(connection, /受管 Provider 在这里完成登录/);
  assert.match(connection, /flow\?\.device_code/);
  assert.match(connection, /onCopyCode\?\.\(flow\.user_code\)/);
  assert.match(connection, /onPoll/);
  assert.match(connection, /受管端点/);
  assert.doesNotMatch(connection, /base_url|Base URL|font-mono/);
  assert.match(section, /announceMutation\(added\)/);
});

run('API Key is prefilled behind a password mask with an accessible eye toggle', () => {
  assert.match(helpers, /api_key: model\.api_key/);
  assert.match(dialog, /const \[apiKeyVisible, setApiKeyVisible\] = useState\(false\)/);
  assert.match(dialog, /type=\{apiKeyVisible \? 'text' : 'password'\}/);
  assert.match(dialog, /aria-label=\{apiKeyVisible \? '隐藏 API Key' : '显示 API Key'\}/);
  assert.match(dialog, /aria-pressed=\{apiKeyVisible\}/);
  assert.match(dialog, /aria-controls="model-api-key"/);
  assert.match(dialog, /<VsIcon name="eye" size=\{14\} \/>/);
  assert.doesNotMatch(dialog, /已保存密钥不会读取到浏览器/);
});

run('catalog provider picker keeps queries bounded and supports docs manual fallback probe and multi-select', () => {
  assert.match(providerGroups, /first_party: '自营模型'/);
  assert.match(providerGroups, /custom: '自定义模型'/);
  assert.match(providerGroups, /popular: '热门模型'/);
  assert.match(providerGroups, /'custom',[\s\S]*?'first_party',[\s\S]*?'popular',[\s\S]*?'native',[\s\S]*?'local',[\s\S]*?'catalog'/);
  assert.match(picker, /groupCatalogProviders\(providers, providerQuery\)/);
  assert.match(
    section,
    /providers\.find\(\(provider\) => provider\.id === 'custom-openai'\)[\s\S]*?provider\.group === 'custom'[\s\S]*?provider\.id === 'acemodel'[\s\S]*?provider\.group === 'first_party'/,
  );
  assert.match(picker, /queryCatalogModels\(apiClient, provider\.id, modelQuery, currentId\)/);
  assert.match(picker, /modelMetadataSummary\(model\)/);
  assert.match(picker, /formatModelTokenLimit/);
  assert.match(picker, /provider\.doc/);
  assert.match(picker, /probeModels/);
  assert.match(picker, /allowMultiple/);
  assert.match(picker, /输入模型 ID，按 Enter 添加/);
  assert.match(picker, /role="listbox"/);
  assert.match(picker, /aria-selected=\{active\}/);
  assert.match(picker, /type=\{allowMultiple \? 'checkbox' : 'radio'\}/);
  assert.match(picker, /checked=\{selected\}/);
  assert.match(picker, /<ProviderIcon provider=\{item\} active=\{active\} \/>/);
  assert.match(picker, /flex h-9 w-full items-center gap-2/);
  assert.match(picker, /focus:ring-1 focus:ring-inset focus:ring-accent/);
  assert.doesNotMatch(picker, /item\.runtime_provider === 'copilot'[\s\S]*?item\.id/);
});

run('saved model capabilities stay beside the model name as accessible SVG icons', () => {
  const modelNameIndex = saved.indexOf('{model.name}');
  const capabilityIconsIndex = saved.indexOf('<ModelCapabilityIcons capabilities={model.capabilities} />');
  const defaultMarkerIndex = saved.indexOf('{isDefault && (');
  assert.ok(modelNameIndex >= 0);
  assert.ok(capabilityIconsIndex > modelNameIndex);
  assert.ok(defaultMarkerIndex > capabilityIconsIndex);
  assert.match(saved, /import \{ ModelCapabilityIcons \} from '\.\/ModelCapabilityIcons\.jsx';/);
  assert.doesNotMatch(saved, /model\.capabilities\.slice|2xl:flex|\{capability\}/);

  assert.match(capabilityIcons, /normalizeModelCapabilities\(capabilities\)/);
  assert.match(capabilityIcons, /modelCapabilityPresentation\(capability\)/);
  assert.match(capabilityIcons, /role="img"/);
  assert.match(capabilityIcons, /aria-label=\{accessibleLabel\}/);
  assert.match(capabilityIcons, /title=\{accessibleLabel\}/);
  assert.match(capabilityIcons, /<VsIcon name=\{presentation\.icon\} size=\{13\} \/>/);
  assert.match(capabilityIcons, /model-capability-icon[\s\S]*?rounded-sm border bg-transparent[\s\S]*?\$\{presentation\.colorClass\}/);
  assert.match(capabilityIcons, /presentation\.known[\s\S]*?`\$\{presentation\.label\}能力`[\s\S]*?`能力：\$\{presentation\.label\}`/);
  assert.doesNotMatch(capabilityIcons, /(?:hidden|2xl:)/);
  assert.doesNotMatch(capabilityIcons, /(?:bg-capability|text-capability-icon)/);
  assert.doesNotMatch(capabilityIcons, /#[0-9a-f]{3,8}/i);

  const capabilityTones = ['vision', 'web', 'reasoning', 'tool', 'rerank', 'embedding', 'unknown'];
  capabilityTones.forEach((tone) => {
    assert.match(globals, new RegExp(`--color-capability-${tone}:\\s+var\\(--ace-capability-${tone}\\);`));
  });
  assert.doesNotMatch(globals, /--(?:color|ace)-capability-icon:/);
  const darkTheme = globals.match(/\[data-theme="dark"\]\s*\{([\s\S]*?)\n\}/)?.[1] || '';
  capabilityTones.forEach((tone) => {
    assert.match(darkTheme, new RegExp(`--ace-capability-${tone}:\\s*#[0-9a-f]{6};`, 'i'));
  });
  const sharedIcon = source('components/Icon.jsx');
  assert.match(sharedIcon, /stroke="currentColor"/);
  assert.match(sharedIcon, /strokeWidth: iconStrokeWidth\(size, strong\)/);
  assert.match(globals, /\.ace-icon\.ace-icon-inline\s*\{[\s\S]*?background-color:\s*transparent;[\s\S]*?mask-image:\s*none;/);
  assert.doesNotMatch(globals, /ace-icon-fallback|drop-shadow\(13px 0 0 currentColor\)/);
});

run('latest successful provider probe owns the list and search until provider changes', () => {
  assert.match(picker, /const \[modelResultSource, setModelResultSource\] = useState\('catalog'\);/);
  assert.match(picker, /const modelResultSourceRef = useRef\('catalog'\);/);
  assert.match(picker, /const catalogRequestRevisionRef = useRef\(0\);/);
  assert.match(picker, /const probeRequestRevisionRef = useRef\(0\);/);
  assert.match(picker, /const providerIdRef = useRef\(provider\?\.id \|\| ''\);/);
  assert.match(picker, /providerIdRef\.current = provider\?\.id \|\| '';/);
  assert.match(
    picker,
    /modelResultSourceRef\.current = 'catalog';[\s\S]*?catalogRequestRevisionRef\.current \+= 1;[\s\S]*?probeRequestRevisionRef\.current \+= 1;[\s\S]*?setModelResultSource\('catalog'\);/,
  );
  assert.match(
    picker,
    /provider\.model_input !== 'catalog'[\s\S]*?modelResultSource === 'probe'\) return undefined;/,
  );
  assert.match(
    picker,
    /providerIdRef\.current !== requestProviderId[\s\S]*?modelResultSourceRef\.current !== 'catalog'[\s\S]*?requestRevision !== catalogRequestRevisionRef\.current/,
  );
  assert.match(
    picker,
    /modelResultSourceRef\.current = 'probe';[\s\S]*?catalogRequestRevisionRef\.current \+= 1;[\s\S]*?setCatalogModels\(models\);[\s\S]*?setModelResultSource\('probe'\);/,
  );
  assert.match(
    picker,
    /const displayedModels = modelResultSource === 'probe'[\s\S]*?filterProviderModels\(catalogModels, modelQuery\)[\s\S]*?: catalogModels;/,
  );
});

run('managed provider details use bounded desktop columns with independent scrolling', () => {
  assert.match(
    picker,
    /grid min-h-\[320px\][^\"]*md:h-\[420px\][^\"]*md:grid-cols-\[220px_minmax\(0,1fr\)\]/,
  );
  assert.match(
    picker,
    /bg-surface-alt p-2\.5[^\"]*md:flex[^\"]*md:min-h-0[^\"]*md:flex-col/,
  );
  assert.match(
    picker,
    /mt-2 max-h-\[210px\][^\"]*overflow-y-auto[^\"]*md:min-h-0[^\"]*md:max-h-none[^\"]*md:flex-1/,
  );
  assert.match(picker, /className="ace-provider-picker-details min-w-0 p-3 md:min-h-0 md:overflow-y-auto"/);
});

run('manual OpenAI-compatible provider keeps direct input and adds an explicit probe selector', () => {
  assert.match(picker, /const directModelIdInput = provider\?\.model_input === 'manual';/);
  // supportsProbe = OpenAI 兼容 / Anthropic(按 Base URL 探测)或受管 Provider。
  assert.match(picker, /const supportsProbe = httpProbeProvider \|\| managedProvider;/);
  assert.match(picker, /\{!directModelIdInput && supportsProbe && \(/);
  assert.match(
    picker,
    /\{directModelIdInput \? \([\s\S]*?htmlFor="custom-openai-model-id"[\s\S]*?id="custom-openai-model-id"[\s\S]*?value=\{draft\.model\}[\s\S]*?onDraftChange\(\{ \.\.\.draft, model: event\.target\.value \}\)/,
  );
  assert.match(
    picker,
    /htmlFor="custom-openai-model-id"[\s\S]*?onClick=\{openProbeDialog\}[\s\S]*?探测模型[\s\S]*?id="custom-openai-model-id"/,
  );
  assert.match(
    picker,
    /setProbeDialogOpen\(true\);[\s\S]*?modelResultSourceRef\.current !== 'probe'[\s\S]*?probeStatus !== 'ready'[\s\S]*?void probeModels\(\);/,
  );
  assert.match(picker, /<ModelProbeDialog[\s\S]*?allowMultiple=\{allowMultiple\}/);
  assert.match(picker, /replaceDraftModelsFromProbe\([\s\S]*?\{ allowMultiple \}/);
  assert.match(
    picker,
    /onDraftChange\(nextDraft\);[\s\S]*?setProbeDialogOpen\(false\);/,
  );
  assert.match(picker, /使用逗号分隔[\s\S]*?探测后多选/);
});

run('provider probe results restore from daemon cache and refresh only explicitly', () => {
  const cacheSetup = picker.slice(picker.indexOf('const requestRevision = ++probeCacheRequestRevisionRef.current'),
    picker.indexOf('apiClient.getModelProbeCache'));
  assert.ok(cacheSetup.includes('canReadProbeCache'));
  assert.doesNotMatch(cacheSetup, /catalogRequestRevisionRef/);
  assert.match(picker, /catalog_provider_id: provider\?\.id \|\| ''/);
  assert.match(picker, /apiClient\.getModelProbeCache\(parsedRequest\.value\)/);
  assert.match(picker, /response\?\.cached !== true/);
  assert.match(
    picker,
    /setCatalogModels\(models\);[\s\S]*?setModelResultSource\('probe'\);[\s\S]*?setProbeResultOrigin\('cache'\);/,
  );
  assert.match(picker, /modelResultSource === 'probe' \? '重新探测' : '探测模型'/);
  assert.match(picker, /'查看探测结果'/);
  assert.match(picker, /fromCache=\{probeResultOrigin === 'cache'\}/);
  assert.match(picker, /onRefresh=\{\(\) => \{ void probeModels\(\); \}\}/);
  assert.match(probeDialog, /仅点击“重新探测”才会访问 Provider/);
  assert.match(probeDialog, /onClick=\{onRefresh\}/);
  assert.match(probeDialog, />\s*重新探测\s*</);
});

run('custom model probe selector is multi-select and closes only through x or valid confirm', () => {
  assert.match(probeDialog, /dismissOnBackdrop=\{false\}/);
  assert.match(probeDialog, /dismissOnEscape=\{false\}/);
  assert.match(probeDialog, /layerClassName="z-\[330\]"/);
  assert.match(probeDialog, /onKeyDown=\{blockEscapeDismiss\}/);
  assert.match(probeDialog, /event\.nativeEvent\?\.stopImmediatePropagation\?\.\(\);/);
  assert.match(probeDialog, /aria-label="取消模型探测选择"/);
  assert.match(probeDialog, /type=\{allowMultiple \? 'checkbox' : 'radio'\}/);
  assert.match(probeDialog, /onChange=\{\(\) => toggleModel\(model\.id\)\}/);
  assert.match(probeDialog, /if \(status !== 'ready' \|\| selectedModelIds\.length === 0\) return;/);
  assert.match(probeDialog, /onConfirm\?\.\(selectedModelIds\);/);
  assert.match(
    probeDialog,
    /disabled=\{status !== 'ready' \|\| selectedModelIds\.length === 0\}/,
  );
  assert.match(probeDialog, /已选择 \{selectedModelIds\.length\} 个模型/);
  assert.match(probeDialog, /添加所选模型/);
  assert.doesNotMatch(probeDialog, />\s*取消\s*</);
});

run('Provider logos are local deduplicated assets within the package budget', () => {
  const logoDir = path.resolve(srcRoot, '../public/provider-logos');
  const manifest = JSON.parse(fs.readFileSync(path.join(logoDir, 'MANIFEST.json'), 'utf8'));
  const catalog = JSON.parse(fs.readFileSync(
    path.resolve(srcRoot, '../../assets/models_dev/api.json'),
    'utf8',
  ));
  const svgFiles = new Set(fs.readdirSync(logoDir).filter((name) => name.endsWith('.svg')));
  assert.equal(manifest.provider_count, Object.keys(catalog).length);
  assert.equal(manifest.provider_count, Object.keys(PROVIDER_LOGO_ASSET_BY_ID).length);
  assert.equal(manifest.unique_asset_count, svgFiles.size);
  assert.ok(manifest.bundled_svg_bytes <= manifest.max_bundled_svg_bytes);
  Object.values(PROVIDER_LOGO_ASSET_BY_ID).forEach((assetId) => {
    assert.ok(svgFiles.has(`${assetId}.svg`), `missing logo asset: ${assetId}`);
  });
  assert.equal(providerLogoAssetId({ id: 'copilot' }), PROVIDER_LOGO_ASSET_BY_ID['github-copilot']);
  assert.equal(providerLogoAssetId({ id: 'grok' }), PROVIDER_LOGO_ASSET_BY_ID.xai);
  assert.equal(providerLogoAssetId({ id: 'custom-openai' }), PROVIDER_LOGO_ASSET_BY_ID.openai);
  assert.equal(providerLogoAssetId({ id: 'acemodel' }), 'acemodel');
  assert.equal(providerLogoPath({ id: 'acemodel' }), '/acemodel.svg');
  assert.equal(
    providerLogoAssetId({ provider: 'openai', models_dev_provider_id: 'acemodel' }),
    'acemodel',
  );
  assert.ok(fs.existsSync(path.resolve(srcRoot, '../public/acemodel.svg')));
  assert.equal(
    providerLogoAssetId({ provider: 'openai', models_dev_provider_id: 'deepseek' }),
    PROVIDER_LOGO_ASSET_BY_ID.deepseek,
  );
  assert.equal(providerLogoAssetId({ provider: 'openai' }), PROVIDER_LOGO_ASSET_BY_ID.openai);
  assert.equal(
    providerLogoAssetId({ provider: 'copilot' }),
    PROVIDER_LOGO_ASSET_BY_ID['github-copilot'],
  );
  assert.equal(providerLogoPath({ id: 'future-provider' }), '');
  assert.doesNotMatch(providerIcon, /https:\/\/models\.dev/);
  assert.match(saved, /<ProviderIcon provider=\{model\} \/>/);
  assert.doesNotMatch(saved, /<VsIcon name="extension"/);
});

run('runtime mutation payloads compact reasoning, clear edits, and keep batch metadata per model', () => {
  assert.match(helpers, /export function serializeModelReasoningMutation/);
  assert.match(helpers, /else if \(options\.editing\) payload\.context_window = null/);
  assert.match(helpers, /payload\.request_headers = \{\}/);
  assert.match(helpers, /_catalog_model_metadata/);
  assert.match(helpers, /draftForSelectedModelMutation/);
  assert.match(picker, /toggleCatalogModelInDraft/);
  assert.match(picker, /addManualModelToDraft/);
  assert.match(dialog, /markModelMetadataOverrides/);
  assert.match(dialog, /toggleModelCapability/);
  assert.doesNotMatch(dialog, /next\.has\(capability\).*next\.delete/s);
  assert.match(helpers, /normalizedCapability === 'reasoning'/);
});

run('delete and name conflicts use shared guarded Modals with explicit choices', () => {
  assert.match(section, /<Modal[\s\S]*?labelledBy="delete-model-title"/);
  assert.match(section, /deleteTarget\.name === defaultName/);
  assert.match(section, /deleteTarget\.blocked/);
  assert.match(section, /error\?\.code === 'MODEL_IN_USE'/);
  assert.doesNotMatch(focusedComponents, /window\.confirm/);
  assert.match(dialog, /覆盖已有预设/);
  assert.match(dialog, /另存为/);
  assert.match(dialog, /setConflict\(null\)/);
  assert.match(dialog, /saveAsRef\.current\?\.focus/);
});

run('successful mutations use the existing model profile revision bridge only', () => {
  assert.match(section, /onModelProfileUpdated\?\.\(safe\)/);
  assert.match(section, /onModelProfileUpdated\?\.\(\{ type: 'default'/);
  assert.match(section, /onModelProfileUpdated\?\.\(\{ type: 'delete'/);
  assert.doesNotMatch(dialog, /setDefaultModel|switchModel/);
});

run('model settings use semantic theme tokens and reserve mono for request-header JSON', () => {
  assert.doesNotMatch(focusedComponents, /(?:bg|text|border)-gray-/);
  assert.doesNotMatch(focusedComponents, /#[0-9a-fA-F]{3,8}/);
  assert.doesNotMatch(connection, /font-mono/);
  assert.equal((focusedComponents.match(/font-mono/g) || []).length, 1);
  assert.match(dialog, /id="model-request-headers"[\s\S]*?font-mono/);
});

run('rows search controls dialogs and busy states expose keyboard and ARIA contracts', () => {
  assert.match(connection, /aria-labelledby=\{headingId\}/);
  assert.match(connection, /id=\{headingId\}/);
  assert.match(saved, /aria-labelledby="saved-models-title"/);
  assert.match(saved, /type="search"/);
  assert.match(saved, /aria-label=\{`编辑模型 \$\{model\.name\}`\}/);
  assert.match(dialog, /labelledBy="model-profile-dialog-title"/);
  assert.match(dialog, /role="alert"/);
  assert.match(picker, /event\.key === 'Enter'/);
  assert.match(picker, /role=\{allowMultiple \? 'group' : 'radiogroup'\}/);
  assert.match(section, /disabled=\{!!mutationBusy \|\| deleteTarget\.blocked\}/);
});

// 场景: 手机竖屏打开「新增 / 编辑模型」。
// 期望: 弹窗分 Provider / 模型 / 高级 三个页签(编辑直接从「模型」开始),选中 Provider 自动跳到「模型」;
//       Provider 列表与模型详情按页签只显示一边;窄屏样式把弹窗铺满全屏。宽屏仍是左右两栏(上一条用例守着)。
// 回归: 2026-11-08 手机上这个弹窗是一整页长滚动,框里还套着两层小滚动框,用户反馈体验很差。
run('narrow model dialog splits into provider / model / advanced tabs', () => {
  for (const snippet of [
    "['provider', 'Provider'],",
    "['model', '模型'],",
    "['advanced', '高级'],",
    "useState(editing ? 'model' : 'provider')",
    'role="tablist" aria-label="模型设置"',
    "if (narrow) setNarrowTab('model');",
    "narrowPane={narrow ? (narrowTab === 'provider' ? 'providers' : 'details') : null}",
  ]) assert.ok(dialog.includes(snippet), snippet);
  assert.ok(picker.includes('data-narrow-pane={narrowPane || undefined}'));
  assert.ok(globals.includes('.ace-provider-picker[data-narrow-pane="providers"] > .ace-provider-picker-details'));
  assert.ok(globals.includes('.ace-modal-dialog:has(> [data-model-profile-dialog])'));
});

// 场景: 安卓 App 里填 API key,系统对密码框弹出禁止粘贴的安全键盘。
// 期望: API key 输入框旁有「粘贴」按钮,粘进来后清掉「清除已保存密钥」标记;按钮只在 App 里出现时才给输入框留位置。
run('model api key input offers an in-app paste button', () => {
  assert.ok(dialog.includes('onPaste={(text) => onPatchDraft({ api_key: text, clear_api_key: false })}'));
  assert.ok(dialog.includes("inputClass(pasteAvailable ? 'pr-[140px]' : 'pr-24')"));
});
