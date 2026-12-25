using System.Diagnostics;
using System.Globalization;
using System.IO.Compression;
using System.Text;

namespace Acecode.Workshop;

// 官方站导入已审核的 bundled-plugins/*.zip，网站投稿统一进入待审核队列。
// 这里校验市场展示所需的字段和资源上限，ACECode 安装时另行判断组件兼容性。
public sealed class WorkshopPluginPackage
{
    public const int MaxPackageBytes = 16 * 1024 * 1024;
    public const int MaxIconBytes = 1024 * 1024;
    private const long MaxExpandedBytes = 64L * 1024 * 1024;
    private const int MaxEntries = 2000;
    private const int MaxManifestBytes = 256 * 1024;
    private static readonly string[] ManifestPaths = { ".acecode-plugin/plugin.json", ".claude-plugin/plugin.json" };

    public byte[] Archive;
    public byte[] Icon;
    public string Key;
    public string Name;
    public string Version;
    public Dictionary<string, object> Manifest;
    public Dictionary<string, object> Components;
    public string License;

    public static bool ValidName(string value) => WorkshopPackage.Matches(value, "[a-z0-9][a-z0-9._-]{0,63}");
    public static bool ValidVersion(string value) => WorkshopPackage.Matches(value, "[0-9A-Za-z][0-9A-Za-z.+-]{0,31}");

    private static void Invalid(string message) => throw new WorkshopException(422, "invalid_plugin", message);

    public static WorkshopPluginPackage Parse(byte[] archive)
    {
        if (archive == null || archive.Length == 0 || archive.Length > MaxPackageBytes) Invalid("插件包为空或超过 16 MB。");
        var files = new Dictionary<string, ZipArchiveEntry>(StringComparer.Ordinal);
        try
        {
            using var input = new MemoryStream(archive, false);
            using var zip = new ZipArchive(input, ZipArchiveMode.Read);
            if (zip.Entries.Count == 0 || zip.Entries.Count > MaxEntries) Invalid("插件包里的文件数不合理。");
            long expanded = 0;
            foreach (var entry in zip.Entries)
            {
                string name = entry.FullName.Replace('\\', '/');
                if (name.StartsWith("/", StringComparison.Ordinal) || name.Contains(':') ||
                    name.Split('/').Any(part => part == ".." || part == "."))
                    Invalid("插件包里有不安全的路径。");
                expanded += entry.Length;
                if (expanded > MaxExpandedBytes) Invalid("插件包解压后超过 64 MB。");
                if (!name.EndsWith("/", StringComparison.Ordinal)) files[name] = entry;
            }
            string root = FindRoot(files.Keys);
            if (root == null) Invalid("插件包里没有 .acecode-plugin/plugin.json 或 .claude-plugin/plugin.json。");
            string manifestPath = ManifestPaths.Select(path => root + path).First(files.ContainsKey);
            var manifest = WorkshopPackage.Object(WorkshopPackage.Serializer().DeserializeObject(ReadText(files[manifestPath], MaxManifestBytes)));
            string pluginName = Text(manifest, "name");
            string version = Text(manifest, "version");
            if (!ValidName(pluginName)) Invalid("插件名无效。");
            if (!ValidVersion(version)) Invalid("插件版本无效。");
            return new WorkshopPluginPackage {
                Archive = archive, Key = WorkshopPackage.Hash(archive), Name = pluginName, Version = version,
                Manifest = manifest, Components = Summarize(files, root, manifest), License = DetectLicense(files, root, manifest),
                Icon = ReadIcon(files, root)
            };
        }
        catch (InvalidDataException) { Invalid("插件包不是有效的 ZIP。"); }
        catch (System.Text.Json.JsonException) { Invalid("插件说明文件不是有效的 JSON。"); }
        return null;
    }

    // 和客户端的插件图标规则一致。扩展名只用于定位文件，响应类型由文件内容决定。
    public static string IconMime(ReadOnlySpan<byte> bytes)
    {
        if (bytes.StartsWith<byte>([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a])) return "image/png";
        if (bytes.StartsWith<byte>([0xff, 0xd8, 0xff])) return "image/jpeg";
        if (bytes.StartsWith("GIF87a"u8) || bytes.StartsWith("GIF89a"u8)) return "image/gif";
        if (bytes.Length >= 12 && bytes.StartsWith("RIFF"u8) && bytes[8..].StartsWith("WEBP"u8)) return "image/webp";
        return null;
    }

    private static byte[] ReadIcon(Dictionary<string, ZipArchiveEntry> files, string root)
    {
        foreach (var name in new[] { "icon.png", "icon.webp", "icon.jpg" })
        {
            if (!files.TryGetValue(root + name, out var entry) || entry.Length is <= 0 or > MaxIconBytes) continue;
            try
            {
                using var stream = entry.Open();
                var bytes = WorkshopPackage.ReadBounded(stream, MaxIconBytes);
                if (bytes.Length == entry.Length && IconMime(bytes) != null) return bytes;
            }
            catch (Exception e) when (e is InvalidDataException or IOException or WorkshopException)
            { /* 损坏的可选图标不影响上架。 */ }
        }
        return [];
    }

    // 网站上传的包来自陌生人:展示用的文字和组件清单要限长。记录文件有读取上限(见 WorkshopPluginStore.Read),
    // 不限长的话一份说明超长的包会存成一条读不回来的记录——管理员看不见、审不了,也不计入待审核上限。
    public void ValidateUpload()
    {
        static void Limit(string value, int maximum, string label)
        { if (value.Length > maximum) Invalid(label + "过长，请控制在 " + maximum + " 个字符以内。"); }
        Limit(Text(Manifest, "displayName"), 80, "插件显示名称");
        Limit(Text(Manifest, "description"), 2000, "插件描述");
        Limit(Author(Manifest), 120, "作者名");
        Limit(License, 80, "许可证名称");
        Limit(Text(Manifest, "homepage"), 300, "主页地址");
        Limit(Text(Manifest, "repository"), 300, "仓库地址");
        // ACECode 读这份目录时比工坊严:插件名要以小写字母开头、只含小写字母数字和连字符、不以连字符结尾,
        // 否则整条目录项被丢掉;组件清单超过 4096 字节就不显示。上传的包按 ACECode 的标准收,
        // 免得出现「网站上已公开、ACECode 的官方插件里看不到」。内置包由管理员把关,不受这两条限制。
        if (!WorkshopPackage.Matches(Name, "[a-z](?:[a-z0-9-]{0,62}[a-z0-9])?") || ReservedNames.Contains(Name))
            Invalid("插件名需以小写字母开头，只含小写字母、数字和连字符，且不能与 ACECode 内置命令同名。");
        if (Encoding.UTF8.GetByteCount(WorkshopPackage.Serializer().Serialize(Components)) > 4000)
            Invalid("插件里的技能、命令等组件过多或名称过长。");
    }
    private static readonly string[] ReservedNames = { "btw", "side", "turn", "acecode", "inline" };

    // 说明文件可以在包的根目录,也可以在唯一的顶层文件夹里。
    private static string FindRoot(IEnumerable<string> names)
    {
        var list = names.ToList();
        foreach (string manifest in ManifestPaths)
            if (list.Contains(manifest)) return "";
        var tops = list.Select(name => name.Split('/')[0]).Distinct(StringComparer.Ordinal).ToList();
        if (tops.Count != 1) return null;
        string prefix = tops[0] + "/";
        return ManifestPaths.Any(path => list.Contains(prefix + path)) ? prefix : null;
    }

    private static string ReadText(ZipArchiveEntry entry, int maximum)
    {
        if (entry.Length > maximum) Invalid("插件里的文本文件过大。");
        using var stream = entry.Open();
        return Encoding.UTF8.GetString(WorkshopPackage.ReadBounded(stream, maximum)).TrimStart('﻿');
    }

    private static string Text(Dictionary<string, object> source, string key) =>
        source.TryGetValue(key, out object value) && value is string text ? text.Trim() : "";

    private static Dictionary<string, object> Summarize(Dictionary<string, ZipArchiveEntry> files, string root, Dictionary<string, object> manifest)
    {
        List<string> Children(string folder, Func<string, string> pick) => files.Keys
            .Where(name => name.StartsWith(root + folder, StringComparison.Ordinal))
            .Select(name => pick(name.Substring(root.Length + folder.Length)))
            .Where(name => !string.IsNullOrEmpty(name)).Distinct(StringComparer.Ordinal).OrderBy(name => name, StringComparer.Ordinal).ToList();
        var skills = Children("skills/", rest => rest.EndsWith("/SKILL.md", StringComparison.Ordinal) && rest.Count(c => c == '/') == 1 ? rest.Split('/')[0] : null);
        var commands = Children("commands/", rest => rest.EndsWith(".md", StringComparison.Ordinal) && !rest.Contains('/') ? rest[..^3] : null);
        var agents = Children("agents/", rest => rest.EndsWith(".md", StringComparison.Ordinal) && !rest.Contains('/') ? rest[..^3] : null);
        var hooks = new List<string>();
        if (files.TryGetValue(root + "hooks/hooks.json", out var hookFile))
        {
            var parsed = WorkshopPackage.Object(WorkshopPackage.Serializer().DeserializeObject(ReadText(hookFile, MaxManifestBytes)));
            if (parsed.TryGetValue("hooks", out object events) && events is Dictionary<string, object> map) hooks.AddRange(map.Keys.OrderBy(k => k, StringComparer.Ordinal));
        }
        var mcp = new List<string>();
        if (files.TryGetValue(root + ".mcp.json", out var mcpFile))
        {
            var parsed = WorkshopPackage.Object(WorkshopPackage.Serializer().DeserializeObject(ReadText(mcpFile, MaxManifestBytes)));
            var servers = parsed.TryGetValue("mcpServers", out object inner) && inner is Dictionary<string, object> wrapped ? wrapped : parsed;
            mcp.AddRange(servers.Keys.OrderBy(k => k, StringComparer.Ordinal));
        }
        var effects = new List<string>();
        if (manifest.TryGetValue("effects", out object effectList) && effectList is object[] items)
            foreach (var item in items.OfType<Dictionary<string, object>>()) { string name = Text(item, "name"); if (name.Length > 0) effects.Add(name); }
        return new Dictionary<string, object> {
            { "skills", skills }, { "commands", commands }, { "hooks", hooks }, { "mcp", mcp }, { "effects", effects }, { "agents", agents }
        };
    }

    // 说明文件没写 license 时,从包根目录的许可证文件认出最常见的两种。
    private static string DetectLicense(Dictionary<string, ZipArchiveEntry> files, string root, Dictionary<string, object> manifest)
    {
        string declared = Text(manifest, "license");
        if (declared.Length > 0) return declared;
        foreach (string name in new[] { "LICENSE", "LICENSE.txt", "LICENSE.md" })
        {
            if (!files.TryGetValue(root + name, out var entry)) continue;
            string text = ReadText(entry, MaxManifestBytes);
            if (text.Contains("Apache License", StringComparison.Ordinal) && text.Contains("Version 2.0", StringComparison.Ordinal)) return "Apache-2.0";
            if (text.TrimStart().StartsWith("MIT License", StringComparison.Ordinal)) return "MIT";
            return name;
        }
        return "";
    }

    private static string Author(Dictionary<string, object> manifest)
    {
        if (!manifest.TryGetValue("author", out object value)) return "";
        if (value is string text) return text.Trim();
        return value is Dictionary<string, object> author ? Text(author, "name") : "";
    }

    private static string Homepage(Dictionary<string, object> manifest)
    {
        string url = Text(manifest, "homepage");
        if (url.Length == 0) url = Text(manifest, "repository");
        return Uri.TryCreate(url, UriKind.Absolute, out var uri) && (uri.Scheme == Uri.UriSchemeHttps || uri.Scheme == Uri.UriSchemeHttp) ? uri.AbsoluteUri : "";
    }

    public Dictionary<string, object> Describe(DateTime importedAt)
    {
        string display = Text(Manifest, "displayName");
        return new Dictionary<string, object> {
            { "key", Key }, { "sha256", Key }, { "name", Name }, { "display_name", display.Length > 0 ? display : Name },
            { "version", Version }, { "description", Text(Manifest, "description") }, { "author", Author(Manifest) },
            { "license", License }, { "homepage", Homepage(Manifest) }, { "bytes", Archive.LongLength },
            { "components", Components }, { "imported_at", importedAt.ToString("o", CultureInfo.InvariantCulture) }
        };
    }
}

public sealed class WorkshopPluginStore
{
    // 开启审核时任何人都能往队列里放包,所以待审核的数量要有上界:每份最多 16 MB,50 份封顶约 800 MB。
    public const int MaxPendingUploads = 50;
    // record.json 的读取上限。写入时留出余量(审核会再往记录里加字段),保证写下去的记录一定读得回来。
    private const int MaxRecordBytes = 128 * 1024;
    private readonly string root;
    public bool RequireApproval { get; }
    public WorkshopPluginStore(string path, bool requireApproval = false)
    {
        RequireApproval = requireApproval;
        root = Path.GetFullPath(path);
        for (var current = new DirectoryInfo(root); current != null && WorkshopStoragePolicy.IsPathWithinDirectory(current.FullName, root); current = current.Parent)
            if (current.Exists && (current.Attributes & FileAttributes.ReparsePoint) != 0)
                throw new WorkshopException(500, "unsafe_storage", "插件存储目录不可用。");
    }

    // 启动时导入站点自带的插件包。单个包有问题只记日志、跳过,不能让服务起不来;
    // 管理员下架过的版本不会被重新上架。
    public void ImportBundled(string directory)
    {
        if (!Directory.Exists(directory)) return;
        foreach (string file in Directory.EnumerateFiles(directory, "*.zip").OrderBy(path => path, StringComparer.Ordinal))
        {
            try
            {
                if (new FileInfo(file).Length > WorkshopPluginPackage.MaxPackageBytes) throw new WorkshopException(422, "invalid_plugin", "插件包超过 16 MB。");
                Import(WorkshopPluginPackage.Parse(File.ReadAllBytes(file)));
            }
            catch (Exception exception)
            { Trace.TraceWarning("Workshop skipped bundled plugin {0}: {1}", Path.GetFileName(file), exception.Message); }
        }
    }

    private static bool Is(Dictionary<string, object> record, string status) => (string)record["status"] == status;

    // 旧包只补一次。空文件表示包内没有可用图标，不修改原 ZIP、记录和审核状态。
    public void BackfillIcons()
    {
        foreach (var record in List(true))
        {
            string key = (string)record["key"];
            try
            {
                string target = Path.Combine(PackageDirectory(key), "icon.bin");
                if (File.Exists(target)) continue;
                string archive = Archive(key, true);
                if (new FileInfo(archive).Length > WorkshopPluginPackage.MaxPackageBytes) continue;
                var package = WorkshopPluginPackage.Parse(File.ReadAllBytes(archive));
                if (package.Key != key) continue;
                string temp = target + "." + Guid.NewGuid().ToString("N");
                try { File.WriteAllBytes(temp, package.Icon); File.Move(temp, target); }
                finally { if (File.Exists(temp)) File.Delete(temp); }
            }
            catch (Exception exception)
            { Trace.TraceWarning("Workshop skipped plugin icon {0}: {1}", key, exception.Message); }
        }
    }

    // 旧记录没有 source 字段,它们都是内置包导入的。
    private static bool Uploaded(Dictionary<string, object> record) =>
        record.TryGetValue("source", out object source) && source as string == "upload";

    // 同名同版本、内容不同的其它记录。同名同版本最多只能有一份公开。
    private List<Dictionary<string, object>> Rivals(string name, string version, string key) => List(true)
        .Where(item => (string)item["name"] == name && (string)item["version"] == version && (string)item["key"] != key).ToList();

    // 内置包由站点管理员放进 bundled-plugins,导入即公开。同名同版本时:
    // - 另一份内容已公开,或另一份内置包占着这个版本(哪怕已下架) → 冲突,跳过;
    // - 网站上传的待审核 / 已拒绝记录不算冲突,否则任何人都能抢先占住版本号,让内置包在启动时被跳过。
    public Dictionary<string, object> Import(WorkshopPluginPackage package)
    {
        Directory.CreateDirectory(root);
        using var publicationLock = new FileStream(Path.Combine(root, ".publish.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        bool exists = Directory.Exists(Path.Combine(root, package.Key));
        var existing = exists ? Read(package.Key, true) : null;
        // 已公开的保持公开,管理员下架过的保持下架。
        if (exists && !Is(existing, "pending")) return existing;
        if (Rivals(package.Name, package.Version, package.Key).Any(item => Is(item, "approved") || !Uploaded(item)))
            throw new WorkshopException(409, "version_conflict", "同名同版本的插件已存在且内容不同。");
        if (!exists) return Write(package, "bundled", "approved");
        // 同一份内容此前被人上传、还在待审核:管理员把它放进内置目录,就是认可了它。
        existing["status"] = "approved"; existing["source"] = "bundled";
        existing["reviewed_at"] = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
        Save(package.Key, existing);
        return existing;
    }

    // 网站上传:免审核时直接公开,开启审核时先待审核。
    // 同一份内容重复提交只返回现状,不会把已拒绝 / 已下架的包重新公开或排进队列;
    // 免审核时,以前排在队列里的同一份包再提交一次就公开(与主题相同)。
    public Dictionary<string, object> Submit(WorkshopPluginPackage package, out bool duplicate)
    {
        duplicate = false;
        package.ValidateUpload();
        Directory.CreateDirectory(root);
        if (!WorkshopStoragePolicy.HasRequiredFreeSpace(root, package.Archive.LongLength))
            throw new WorkshopException(507, "storage_full", "服务器空间不足，请稍后再试。");
        FileStream publicationLock;
        try { publicationLock = new FileStream(Path.Combine(root, ".publish.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None); }
        catch (IOException) { throw new WorkshopException(409, "upload_busy", "另一份插件正在提交，请稍后重试。"); }
        using (publicationLock)
        {
            if (Directory.Exists(Path.Combine(root, package.Key)))
            {
                duplicate = true;
                var existing = Read(package.Key, true);
                if (!RequireApproval && Is(existing, "pending")) PublishIfFree(package.Key, existing);
                return existing;
            }
            if (Rivals(package.Name, package.Version, package.Key).Any(item => Is(item, "approved")))
                throw new WorkshopException(409, "version_conflict", "此插件版本已公开且内容不同，请增加版本号后重新上传。");
            if (RequireApproval && List(true).Count(item => Is(item, "pending")) >= MaxPendingUploads)
                throw new WorkshopException(429, "review_queue_full", "待审核的插件较多，请稍后再试。");
            return Write(package, "upload", RequireApproval ? "pending" : "approved");
        }
    }

    // 关掉审核后,以前排在队列里的上传在启动时公开(与主题相同)。必须在 ImportBundled 之后调用:
    // 先公开上传的包,同名同版本的内置包就会因冲突被跳过,等于让上传者抢占了版本号。
    // 同名同版本已有一份公开的保持待审核,管理员仍可下架那一份后再处理它。
    public void PublishPending()
    {
        if (RequireApproval || !Directory.Exists(root)) return;
        using var publicationLock = new FileStream(Path.Combine(root, ".publish.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        foreach (var record in List(true).Where(item => Is(item, "pending")).OrderBy(item => (string)item["imported_at"], StringComparer.Ordinal))
            PublishIfFree((string)record["key"], record);
    }

    // 调用方持有 .publish.lock。Rivals 每次重新读盘,同一轮里先公开的那份会挡住后面同名同版本的。
    private void PublishIfFree(string key, Dictionary<string, object> record)
    {
        if (Rivals((string)record["name"], (string)record["version"], key).Any(item => Is(item, "approved"))) return;
        record["status"] = "approved";
        record["reviewed_at"] = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
        Save(key, record);
    }

    private Dictionary<string, object> Write(WorkshopPluginPackage package, string source, string status)
    {
        var record = package.Describe(DateTime.UtcNow);
        record["status"] = status; record["source"] = source;
        string json = WorkshopPackage.Serializer().Serialize(record);
        if (Encoding.UTF8.GetByteCount(json) > MaxRecordBytes - 4096)
            throw new WorkshopException(422, "invalid_plugin", "插件的说明信息过长。");
        string staging = Path.Combine(root, ".import-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(staging);
        try
        {
            File.WriteAllBytes(Path.Combine(staging, "plugin.zip"), package.Archive);
            File.WriteAllBytes(Path.Combine(staging, "icon.bin"), package.Icon);
            File.WriteAllText(Path.Combine(staging, "record.json"), json, new UTF8Encoding(false));
            Directory.Move(staging, Path.Combine(root, package.Key));
            return record;
        }
        finally { if (Directory.Exists(staging)) Directory.Delete(staging, true); }
    }

    public List<Dictionary<string, object>> List(bool includeUnpublished = false)
    {
        var result = new List<Dictionary<string, object>>();
        if (!Directory.Exists(root)) return result;
        foreach (string directory in Directory.EnumerateDirectories(root))
        {
            string key = Path.GetFileName(directory);
            if (!WorkshopPackage.Matches(key, "[a-f0-9]{64}")) continue;
            try
            {
                var record = Read(key, true);
                if (includeUnpublished || (string)record["status"] == "approved") result.Add(record);
            }
            catch (Exception exception) { Trace.TraceWarning("Workshop skipped incomplete plugin record: {0}", exception.Message); }
        }
        return result;
    }

    // 公开列表每个插件只给最新导入的公开版本。
    public List<Dictionary<string, object>> Latest() => List()
        .GroupBy(item => (string)item["name"], StringComparer.Ordinal)
        .Select(group => group.OrderByDescending(item => (string)item["imported_at"], StringComparer.Ordinal).First())
        .OrderBy(item => (string)item["display_name"], StringComparer.CurrentCultureIgnoreCase).ToList();

    public Dictionary<string, object> Read(string key, bool includeUnpublished = false)
    {
        string directory = PackageDirectory(key);
        string record = Path.Combine(directory, "record.json");
        if (!File.Exists(record) || new FileInfo(record).Length > MaxRecordBytes || !File.Exists(Path.Combine(directory, "plugin.zip")))
            throw new WorkshopException(404, "plugin_not_found", "插件已不存在，请刷新列表。");
        var result = WorkshopPackage.Object(WorkshopPackage.Serializer().DeserializeObject(File.ReadAllText(record, Encoding.UTF8)));
        if (!includeUnpublished && (string)result["status"] != "approved")
            throw new WorkshopException(404, "plugin_not_found", "未找到公开插件。");
        return result;
    }

    public bool HasIcon(string key)
    {
        var file = new FileInfo(Path.Combine(PackageDirectory(key), "icon.bin"));
        return file.Exists && (file.Attributes & FileAttributes.ReparsePoint) == 0 &&
            file.Length is > 0 and <= WorkshopPluginPackage.MaxIconBytes;
    }

    public byte[] Icon(string key, bool includeUnpublished = false)
    {
        Read(key, includeUnpublished);
        if (!HasIcon(key)) throw new WorkshopException(404, "icon_not_found", "未找到插件图标。");
        using var stream = File.OpenRead(Path.Combine(PackageDirectory(key), "icon.bin"));
        return WorkshopPackage.ReadBounded(stream, WorkshopPluginPackage.MaxIconBytes);
    }

    public string Archive(string key, bool includeUnpublished = false)
    {
        Read(key, includeUnpublished);
        string path = Path.Combine(PackageDirectory(key), "plugin.zip");
        if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0) throw new WorkshopException(404, "resource_not_found", "插件文件不可用。");
        return path;
    }

    public Dictionary<string, object> Moderate(string key, bool approved)
    {
        Directory.CreateDirectory(root);
        FileStream publicationLock;
        try { publicationLock = new FileStream(Path.Combine(root, ".publish.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None); }
        catch (IOException) { throw new WorkshopException(409, "review_busy", "另一项操作正在保存，请稍后重试。"); }
        using (publicationLock)
        {
            var record = Read(key, true);
            if (approved && !Is(record, "approved") &&
                Rivals((string)record["name"], (string)record["version"], key).Any(item => Is(item, "approved")))
                throw new WorkshopException(409, "version_conflict", "同名同版本的另一份插件已公开，请先下架它。");
            record["status"] = approved ? "approved" : "rejected";
            record["reviewed_at"] = DateTime.UtcNow.ToString("o", CultureInfo.InvariantCulture);
            Save(key, record);
            return record;
        }
    }

    private void Save(string key, Dictionary<string, object> record)
    {
        string target = Path.Combine(PackageDirectory(key), "record.json");
        string temporary = target + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllText(temporary, WorkshopPackage.Serializer().Serialize(record), new UTF8Encoding(false));
            File.Replace(temporary, target, null);
        }
        finally { if (File.Exists(temporary)) File.Delete(temporary); }
    }

    private string PackageDirectory(string key)
    {
        if (!WorkshopPackage.Matches(key, "[a-f0-9]{64}")) throw new WorkshopException(404, "plugin_not_found", "未找到插件。");
        string directory = Path.Combine(root, key);
        if (Directory.Exists(directory) && (new DirectoryInfo(directory).Attributes & FileAttributes.ReparsePoint) != 0)
            throw new WorkshopException(404, "plugin_not_found", "插件存储不可用。");
        return directory;
    }
}
