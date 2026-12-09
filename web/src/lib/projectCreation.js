// 「新建项目」对话框的纯逻辑:目录名规范化、草稿、创建编排。组件只负责渲染。
// 草稿里的文件夹全部可移除:第一个是主文件夹(成为项目的 cwd),其余是附加文件夹;
// 一个都不选 = 在 ACECode 默认项目目录下按项目名建一个空目录。
import {
  DEFAULT_WORKSPACE_ICON_COLOR,
  DEFAULT_WORKSPACE_ICON_ID,
} from './workspaceIcons.js';
import {
  addWorkspaceFolder,
  removeWorkspaceFolder,
  workspaceFolderKey,
  workspaceFolderName,
  workspaceProfileSavePayload,
} from './workspaceProfile.js';

export const PROJECT_DIRECTORY_NAME_MAX_CODE_POINTS = 60;

function trimAsciiWhitespace(value) {
  return String(value || '').replace(/^[\t\n\v\f\r ]+|[\t\n\v\f\r ]+$/g, '');
}
function trimWindowsTrailingCharacters(value) {
  return value.replace(/[ .]+$/g, '');
}

function incompatibleProjectCharacter(character) {
  const code = character.codePointAt(0);
  return code < 32 || code === 127 || '<>:"/\\|?*'.includes(character);
}

function windowsReservedDeviceName(value) {
  const base = trimWindowsTrailingCharacters(value.split('.', 1)[0]).toUpperCase();
  if (['CON', 'PRN', 'AUX', 'NUL', 'CLOCK$'].includes(base)) return true;
  return /^(COM|LPT)[1-9]$/.test(base);
}

export function normalizeProjectDirectoryName(requestedName = '') {
  const requested = String(requestedName || '');
  const source = trimAsciiWhitespace(requested);
  let directoryName = '';

  for (const character of source) {
    if (incompatibleProjectCharacter(character)) {
      if (!directoryName.endsWith('-')) directoryName += '-';
    } else {
      directoryName += character;
    }
  }

  directoryName = trimWindowsTrailingCharacters(trimAsciiWhitespace(directoryName));
  if (!directoryName || directoryName === '.' || directoryName === '..') {
    directoryName = 'project';
  }
  directoryName = Array.from(directoryName)
    .slice(0, PROJECT_DIRECTORY_NAME_MAX_CODE_POINTS)
    .join('');
  directoryName = trimWindowsTrailingCharacters(directoryName) || 'project';
  if (windowsReservedDeviceName(directoryName)) directoryName += '-project';

  return {
    directoryName,
    changed: directoryName !== requested,
  };
}

export function projectPathPreview(parentDir = '', directoryName = '') {
  const parent = String(parentDir || '');
  const child = String(directoryName || '');
  if (!parent) return child;
  const separator = parent.includes('\\') && !parent.includes('/') ? '\\' : '/';
  const withoutTrailingSeparator = parent.replace(/[\\/]+$/g, '');
  if (!withoutTrailingSeparator) return `${separator}${child}`;
  return `${withoutTrailingSeparator}${separator}${child}`;
}

export function projectCreationErrorMessage(error) {
  return String(
    error?.body?.message
      || error?.message
      || '创建项目失败，请稍后重试',
  ).replace(/^HTTP\s+\d+:\s*/i, '');
}

export function createProjectDraft() {
  return {
    name: '',
    icon: { id: DEFAULT_WORKSPACE_ICON_ID, color: DEFAULT_WORKSPACE_ICON_COLOR },
    folders: [],
  };
}

// 添加一个源文件夹;重复的静默忽略(返回原草稿)。名称还空着时,第一个文件夹的
// 名字顺手填进去 —— 与「打开现有目录」按文件夹名给项目起名一致。
export function addProjectFolder(draft, path) {
  const folders = addWorkspaceFolder(draft.folders, '', path);
  if (folders === draft.folders) return draft;
  const fillName = draft.folders.length === 0 && !String(draft.name || '').trim();
  return {
    ...draft,
    name: fillName ? workspaceFolderName(folders[0]) : draft.name,
    folders,
  };
}

export function removeProjectFolder(draft, path) {
  return { ...draft, folders: removeWorkspaceFolder(draft.folders, path) };
}

export function canCreateProject(draft) {
  return !!String(draft?.name || '').trim();
}

// 没选文件夹时项目会落在哪:默认父目录 + 规范化后的目录名;名称还没填时只给父目录。
export function defaultProjectLocation(parentDir, name) {
  const parent = String(parentDir || '');
  if (!parent) return '';
  if (!String(name || '').trim()) return parent;
  return projectPathPreview(parent, normalizeProjectDirectoryName(name).directoryName);
}

export function projectCreationPlan(draft) {
  const folders = Array.isArray(draft?.folders) ? draft.folders : [];
  return {
    mainFolder: folders[0] || '',
    profile: workspaceProfileSavePayload({
      name: draft?.name,
      icon: draft?.icon,
      extraFolders: folders.slice(1),
    }),
  };
}

// 第一步:让项目存在。没选文件夹走 POST /api/projects(建目录并登记);选了就登记
// 主文件夹。主文件夹已经是列表里的项目时拒绝 —— 登记接口对已登记的目录只是原样返回,
// 接下来的保存会把那个项目的名称 / 图标 / 附加文件夹整份覆盖。是否同一个项目按登记
// 返回的 hash 判断(服务端算的),不比较路径写法。
async function startProject(api, plan) {
  if (!plan.mainFolder) {
    return { mainFolder: '', workspace: await api.createProject(plan.profile.name) };
  }
  const listed = await api.listWorkspaces();
  const workspace = await api.registerWorkspace(plan.mainFolder);
  const taken = (Array.isArray(listed) ? listed : [])
    .find((item) => item?.hash && item.hash === workspace?.hash);
  if (taken) {
    throw new Error(`该文件夹已是项目「${taken.name || workspaceFolderName(plan.mainFolder)}」`);
  }
  return { mainFolder: plan.mainFolder, workspace };
}

// 分两步:先让项目存在,再保存名称 / 图标 / 附加文件夹。第二步每次都做:登记接口
// 遇到以前移除过的同一目录会带回旧的图标和附加文件夹,要用这次填的盖掉。
// 第二步失败时抛出的错误带 pendingProject(第一步的结果);调用方原样传回 pending,
// 主文件夹没换的话重试只补第二步,不会再建一次目录(那样会报「目标目录已存在」)。
export async function createProjectFromDraft({ api, draft, pending = null }) {
  const plan = projectCreationPlan(draft);
  const reusable = pending?.workspace?.hash
    && workspaceFolderKey(pending.mainFolder) === workspaceFolderKey(plan.mainFolder);
  const started = reusable ? pending : await startProject(api, plan);
  if (!started.workspace?.hash) throw new Error('创建项目失败，请稍后重试');
  try {
    const saved = await api.updateWorkspace(started.workspace.hash, plan.profile);
    return { ...started.workspace, ...saved };
  } catch (error) {
    if (error && typeof error === 'object') error.pendingProject = started;
    throw error;
  }
}
