import assert from 'node:assert/strict';
import {
  addProjectFolder,
  canCreateProject,
  createProjectDraft,
  createProjectFromDraft,
  defaultProjectLocation,
  normalizeProjectDirectoryName,
  projectCreationErrorMessage,
  projectCreationPlan,
  projectPathPreview,
  removeProjectFolder,
} from './projectCreation.js';

function test(name, fn) {
  try {
    fn();
    console.log(`  ✓ ${name}`);
  } catch (error) {
    console.error(`  ✗ ${name}`);
    throw error;
  }
}

async function asyncTest(name, fn) {
  try {
    await fn();
    console.log(`  ✓ ${name}`);
  } catch (error) {
    console.error(`  ✗ ${name}`);
    throw error;
  }
}

// 记录调用顺序的假 api。listed = 调用前项目列表里已有的项目;各方法可按用例覆盖。
function fakeApi({ listed = [], overrides = {} } = {}) {
  const calls = [];
  const api = {
    calls,
    listWorkspaces: async () => { calls.push(['listWorkspaces']); return listed; },
    createProject: async (name) => {
      calls.push(['createProject', name]);
      return {
        hash: 'h-default', cwd: `C:/data/workspaces/${name}`, name,
        directory_name: name, sanitized: false, icon: null, extra_folders: [],
      };
    },
    registerWorkspace: async (cwd) => {
      calls.push(['registerWorkspace', cwd]);
      return { hash: 'h-folder', cwd, name: 'repo', icon: null, extra_folders: [] };
    },
    updateWorkspace: async (hash, profile) => {
      calls.push(['updateWorkspace', hash, profile]);
      return { hash, name: profile.name, icon: profile.icon, extra_folders: profile.extra_folders };
    },
    ...overrides,
  };
  return api;
}

test('normalizes cross-platform incompatible characters like the daemon', () => {
  assert.deepEqual(normalizeProjectDirectoryName('  my/api:test?  '), {
    directoryName: 'my-api-test-',
    changed: true,
  });
});
test('adjusts Windows reserved names including extension variants', () => {
  assert.equal(normalizeProjectDirectoryName('CON').directoryName, 'CON-project');
  assert.equal(normalizeProjectDirectoryName('lpt9.txt').directoryName, 'lpt9.txt-project');
  assert.equal(normalizeProjectDirectoryName('COM0').directoryName, 'COM0');
});

test('trims trailing dots and falls back for dot-only names', () => {
  assert.equal(normalizeProjectDirectoryName('demo...  ').directoryName, 'demo');
  assert.equal(normalizeProjectDirectoryName('...').directoryName, 'project');
});

test('truncates at 60 Unicode code points without splitting characters', () => {
  assert.equal(
    normalizeProjectDirectoryName('项'.repeat(61)).directoryName,
    '项'.repeat(60),
  );
});

test('previews Windows and POSIX project paths', () => {
  assert.equal(projectPathPreview('C:\\Users\\me\\ACECode', 'demo'),
    'C:\\Users\\me\\ACECode\\demo');
  assert.equal(projectPathPreview('/home/me/acecode/', 'demo'), '/home/me/acecode/demo');
});

test('prefers structured API error messages', () => {
  assert.equal(projectCreationErrorMessage({
    message: 'HTTP 409: fallback',
    body: { message: '目标目录已存在' },
  }), '目标目录已存在');
});

// 场景:刚打开「新建项目」。期望:草稿是空名称、默认文件夹图标、没有源文件夹;
// 名称为空(或只有空白)时不能创建。
test('新建项目的初始草稿为空且不能提交', () => {
  const draft = createProjectDraft();
  assert.deepEqual(draft, { name: '', icon: { id: 'folder', color: 'default' }, folders: [] });
  assert.equal(canCreateProject(draft), false);
  assert.equal(canCreateProject({ ...draft, name: '   ' }), false);
  assert.equal(canCreateProject({ ...draft, name: 'demo' }), true);
});

// 场景:名称还空着就先选了文件夹。期望:第一个文件夹的名字填进名称(与「打开现有
// 目录」按文件夹名起名一致);之后再加文件夹、或名称已填时都不动名称。
test('第一个源文件夹在名称为空时带出项目名', () => {
  const first = addProjectFolder(createProjectDraft(), 'D:\\work\\acecode\\');
  assert.equal(first.name, 'acecode');
  assert.deepEqual(first.folders, ['D:\\work\\acecode\\']);
  const second = addProjectFolder(first, 'E:/shared/lib');
  assert.equal(second.name, 'acecode');
  assert.deepEqual(second.folders, ['D:\\work\\acecode\\', 'E:/shared/lib']);
  const named = addProjectFolder({ ...createProjectDraft(), name: '我的项目' }, 'D:/work/acecode');
  assert.equal(named.name, '我的项目');
});

// 场景:同一个目录选了两次(Windows 下大小写 / 斜杠写法不同),以及移除文件夹。
// 期望:重复的静默忽略、返回原草稿对象;移除后剩下的顺序不变(第一个仍是主文件夹)。
test('源文件夹去重并可逐个移除', () => {
  const draft = addProjectFolder(addProjectFolder(createProjectDraft(), 'D:/Work/Repo'), 'E:/docs');
  assert.equal(addProjectFolder(draft, 'd:\\work\\repo\\'), draft);
  assert.deepEqual(removeProjectFolder(draft, 'D:/work/repo').folders, ['E:/docs']);
});

// 场景:没选源文件夹时,对话框要告诉用户项目会建在哪。期望:默认父目录 + 规范化后的
// 目录名;名称没填只给父目录;默认父目录还没取到时不显示任何内容。
test('没选源文件夹时给出默认创建位置', () => {
  assert.equal(defaultProjectLocation('C:/data/workspaces', ''), 'C:/data/workspaces');
  assert.equal(defaultProjectLocation('C:/data/workspaces', ' a:b '), 'C:/data/workspaces/a-b');
  assert.equal(defaultProjectLocation('', 'demo'), '');
});

// 场景:选了三个文件夹并换了图标。期望:第一个是主文件夹,后两个进 extra_folders,
// 名称去掉首尾空白;默认图标发 null(等价于未设置)。
test('创建计划把第一个文件夹当主文件夹', () => {
  const plan = projectCreationPlan({
    name: '  demo  ',
    icon: { id: 'music', color: 'blue' },
    folders: ['D:/a', 'D:/b', 'D:/c'],
  });
  assert.equal(plan.mainFolder, 'D:/a');
  assert.deepEqual(plan.profile, {
    name: 'demo',
    icon: { id: 'music', color: 'blue' },
    extra_folders: ['D:/b', 'D:/c'],
  });
  assert.equal(projectCreationPlan({ ...createProjectDraft(), name: 'x' }).profile.icon, null);
});

// 场景:不选源文件夹直接创建,名称含目录名不允许的字符(后端把目录建成 a-b)。
// 期望:先 createProject 建目录,再保存资料把显示名改回用户输入的 a:b;返回值同时带
// 目录信息(directory_name / sanitized)与保存后的名称,不去查项目列表、不登记文件夹。
await asyncTest('不选源文件夹时在默认位置建目录再保存资料', async () => {
  const api = fakeApi({
    overrides: {
      createProject: async (name) => {
        api.calls.push(['createProject', name]);
        return { hash: 'h1', cwd: 'C:/data/workspaces/a-b', name: 'a-b', directory_name: 'a-b', sanitized: true };
      },
    },
  });
  const workspace = await createProjectFromDraft({ api, draft: { ...createProjectDraft(), name: 'a:b' } });
  assert.deepEqual(api.calls.map((call) => call[0]), ['createProject', 'updateWorkspace']);
  assert.deepEqual(api.calls[1], ['updateWorkspace', 'h1', { name: 'a:b', icon: null, extra_folders: [] }]);
  assert.equal(workspace.name, 'a:b');
  assert.equal(workspace.cwd, 'C:/data/workspaces/a-b');
  assert.equal(workspace.directory_name, 'a-b');
  assert.equal(workspace.sanitized, true);
});

// 场景:选了两个文件夹创建。期望:不建新目录;第一个文件夹登记成项目,第二个作为
// 附加文件夹随名称 / 图标一起保存;返回的 cwd 就是所选的第一个文件夹。
await asyncTest('选了源文件夹时登记主文件夹并保存附加文件夹', async () => {
  const api = fakeApi({ listed: [{ hash: 'other', name: 'other', cwd: 'D:/other' }] });
  const workspace = await createProjectFromDraft({
    api,
    draft: { name: '我的项目', icon: { id: 'music', color: 'blue' }, folders: ['D:/work/repo', 'E:/docs'] },
  });
  assert.deepEqual(api.calls.map((call) => call[0]),
    ['listWorkspaces', 'registerWorkspace', 'updateWorkspace']);
  assert.deepEqual(api.calls[1], ['registerWorkspace', 'D:/work/repo']);
  assert.deepEqual(api.calls[2], ['updateWorkspace', 'h-folder', {
    name: '我的项目', icon: { id: 'music', color: 'blue' }, extra_folders: ['E:/docs'],
  }]);
  assert.equal(workspace.cwd, 'D:/work/repo');
  assert.equal(workspace.name, '我的项目');
});

// 回归防护:登记接口对已经在项目列表里的目录只是原样返回,如果接着保存资料,那个
// 已有项目的名称 / 图标 / 附加文件夹会被整份覆盖。期望:按登记返回的 hash 认出它
// (路径写法可以不同),报错并且不发保存请求。
await asyncTest('主文件夹已是项目时拒绝且不覆盖它', async () => {
  const api = fakeApi({ listed: [{ hash: 'h-folder', name: 'acecode', cwd: 'N:/Users/me/repo' }] });
  await assert.rejects(
    createProjectFromDraft({ api, draft: { ...createProjectDraft(), name: 'new', folders: ['C:/Users/me/repo'] } }),
    (error) => {
      assert.equal(projectCreationErrorMessage(error), '该文件夹已是项目「acecode」');
      assert.equal(error.pendingProject, undefined);
      return true;
    },
  );
  assert.equal(api.calls.some((call) => call[0] === 'updateWorkspace'), false);
});

// 回归防护:目录已经建好、保存资料失败(例如附加文件夹被删了)后用户再点「创建项目」。
// 如果重新走第一步,默认位置那条路会报「目标目录已存在」,永远创建不成。
// 期望:错误带回第一步的结果;把它作为 pending 传回去,重试只补保存,不再建目录。
await asyncTest('保存资料失败后重试不会再建一次目录', async () => {
  let failSave = true;
  const api = fakeApi({
    overrides: {
      updateWorkspace: async (hash, profile) => {
        api.calls.push(['updateWorkspace', hash, profile]);
        if (failSave) throw new Error('HTTP 400: additional folder does not exist');
        return { hash, name: profile.name, icon: profile.icon, extra_folders: profile.extra_folders };
      },
    },
  });
  const draft = { ...createProjectDraft(), name: 'demo' };
  let pending = null;
  await assert.rejects(createProjectFromDraft({ api, draft }), (error) => {
    pending = error.pendingProject;
    return true;
  });
  assert.equal(pending.workspace.hash, 'h-default');
  failSave = false;
  const workspace = await createProjectFromDraft({ api, draft, pending });
  assert.deepEqual(api.calls.map((call) => call[0]),
    ['createProject', 'updateWorkspace', 'updateWorkspace']);
  assert.equal(workspace.hash, 'h-default');
});

// 场景:保存资料失败后,用户改成选一个文件夹再创建。期望:之前的 pending 属于另一个
// 位置,不能拿来用 —— 按新选的主文件夹重新登记。
await asyncTest('换了主文件夹后不复用上一次的结果', async () => {
  const api = fakeApi();
  const pending = { mainFolder: '', workspace: { hash: 'h-default', cwd: 'C:/data/workspaces/demo' } };
  const workspace = await createProjectFromDraft({
    api, draft: { ...createProjectDraft(), name: 'demo', folders: ['D:/work/repo'] }, pending,
  });
  assert.deepEqual(api.calls.map((call) => call[0]),
    ['listWorkspaces', 'registerWorkspace', 'updateWorkspace']);
  assert.equal(workspace.hash, 'h-folder');
});
