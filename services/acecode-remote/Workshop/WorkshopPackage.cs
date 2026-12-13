using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Text.Json;
using StbImageSharp;

namespace Acecode.Workshop
{
    public sealed class WorkshopException : Exception
    {
        public readonly int Status;
        public readonly string Code;
        public WorkshopException(int status, string code, string message) : base(message)
        { Status = status; Code = code; }
    }

    public sealed class WorkshopPackage
    {
        public const int MaxPackageBytes = 16 * 1024 * 1024;
        public const int MaxThumbnailBytes = 256 * 1024;
        public const int MaxSoundBytes = 512 * 1024;
        // 与 ACECode 的主题音效事件一致;包内文件名为 sound-<事件>.ogg(Ogg Opus)。
        public static readonly string[] SoundNames = {
            "click", "select", "toggle", "send", "queue", "stop",
            "complete", "alert", "error", "boot", "switch"
        };
        private static readonly Dictionary<string, string> OptionalImages = new Dictionary<string, string> {
            { "session_background", "session-background.png" },
            { "user_message_background", "user-message-background.png" }
        };
        public static readonly string[] ColorKeys = {
            "bg", "surface", "surface-alt", "surface-hi", "shell-hi", "shell-bg",
            "border", "border-soft", "fg", "fg-2", "fg-mute", "accent", "accent-bg",
            "accent-soft", "ok", "ok-bg", "ok-border", "warn", "warn-bg", "danger",
            "danger-bg", "code-bg", "code-fg", "code-line", "selection", "on-selection",
            "send-bg", "send-fg"
        };
        public Dictionary<string, object> Definition;
        public byte[] Archive;
        public byte[] Background;
        public byte[] Thumbnail;
        public string Key;

        public static WorkshopJson Serializer()
        { return new WorkshopJson(); }

        public static bool Matches(string value, string pattern)
        { return value != null && Regex.IsMatch(value, "\\A(?:" + pattern + ")\\z", RegexOptions.CultureInvariant); }

        public static string Hash(byte[] bytes)
        {
            using (SHA256 hash = SHA256.Create())
                return BitConverter.ToString(hash.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant();
        }

        public static byte[] ReadBounded(Stream stream, int maximum)
        {
            using (MemoryStream output = new MemoryStream())
            {
                byte[] buffer = new byte[32768];
                int count;
                while ((count = stream.Read(buffer, 0, buffer.Length)) != 0)
                {
                    if (output.Length + count > maximum)
                        throw new WorkshopException(413, "package_too_large", "主题包或图片超过大小限制。");
                    output.Write(buffer, 0, count);
                }
                return output.ToArray();
            }
        }

        public static Dictionary<string, object> Object(object value)
        {
            Dictionary<string, object> result = value as Dictionary<string, object>;
            if (result == null) Invalid("主题配置中的对象格式无效。");
            return result;
        }

        public static object Required(Dictionary<string, object> source, string key)
        {
            object value;
            if (!source.TryGetValue(key, out value)) Invalid("主题配置缺少 " + key + "。");
            return value;
        }

        public static string Text(Dictionary<string, object> source, string key)
        {
            string value = Required(source, key) as string;
            if (value == null) Invalid("主题配置的 " + key + " 必须是文本。");
            return value;
        }

        public static long Number(object value)
        {
            if (!(value is int) && !(value is long)) Invalid("主题配置中的大小或版本格式无效。");
            return Convert.ToInt64(value, CultureInfo.InvariantCulture);
        }

        private static void Invalid(string message)
        { throw new WorkshopException(422, "invalid_theme", message); }

        public static WorkshopPackage Parse(byte[] archiveBytes)
        {
            if (archiveBytes == null || archiveBytes.Length == 0 || archiveBytes.Length > MaxPackageBytes)
                throw new WorkshopException(413, "package_too_large", "请选择不超过 16 MB 的主题 ZIP。");
            try
            {
                Dictionary<string, byte[]> files = new Dictionary<string, byte[]>(StringComparer.Ordinal);
                using (MemoryStream input = new MemoryStream(archiveBytes, false))
                using (ZipArchive zip = new ZipArchive(input, ZipArchiveMode.Read))
                {
                    if (zip.Entries.Count < 3 || zip.Entries.Count > 5 + SoundNames.Length)
                        Invalid("主题 ZIP 只能包含基础资源及配置声明的可选背景与音效。");
                    long totalBytes = 0;
                    foreach (ZipArchiveEntry entry in zip.Entries)
                    {
                        string name = entry.FullName;
                        bool sound = SoundName(name) != null;
                        if (name != "theme.json" && name != "background.png" && name != "thumbnail.png" && !OptionalImages.ContainsValue(name) && !sound)
                            Invalid("主题包包含不允许的文件或路径。");
                        int unixType = (entry.ExternalAttributes >> 16) & 0xf000;
                        if ((unixType != 0 && unixType != 0x8000) || (entry.ExternalAttributes & 0x10) != 0 || files.ContainsKey(name))
                            Invalid("主题包包含链接、目录或重复文件。");
                        int limit = name == "theme.json" ? 32 * 1024 : name == "thumbnail.png" ? MaxThumbnailBytes : sound ? MaxSoundBytes : MaxPackageBytes;
                        if (entry.Length <= 0 || entry.Length > limit) Invalid("主题包内文件大小不符合要求。");
                        totalBytes += entry.Length;
                        if (totalBytes > MaxPackageBytes) Invalid("主题包解压后的资源超过 16 MB。");
                        using (Stream stream = entry.Open()) files.Add(name, ReadBounded(stream, limit));
                        if (files[name].LongLength != entry.Length) Invalid("主题包内文件不完整。");
                    }
                }
                string json = new UTF8Encoding(false, true).GetString(files["theme.json"]).TrimStart('\uFEFF');
                Dictionary<string, object> definition = Object(Serializer().DeserializeObject(json));
                ValidateDefinition(definition);
                ValidateImage(files["background.png"], Object(Required(definition, "background")));
                ValidateImage(files["thumbnail.png"], Object(Required(definition, "thumbnail")));
                foreach (KeyValuePair<string, string> entry in OptionalImages)
                {
                    if (definition.ContainsKey(entry.Key) != files.ContainsKey(entry.Value))
                        Invalid("可选背景文件必须与主题配置中的声明一致。");
                    if (files.ContainsKey(entry.Value)) ValidateImage(files[entry.Value], Object(definition[entry.Key]));
                }
                Dictionary<string, object> sounds = DeclaredSounds(definition);
                foreach (string name in files.Keys)
                {
                    string sound = SoundName(name);
                    if (sound != null && (sounds == null || !sounds.ContainsKey(sound))) Invalid("音效文件必须与主题配置中的声明一致。");
                }
                if (sounds != null)
                {
                    foreach (KeyValuePair<string, object> entry in sounds)
                    {
                        string name = "sound-" + entry.Key + ".ogg";
                        if (!files.ContainsKey(name)) Invalid("音效文件必须与主题配置中的声明一致。");
                        ValidateSound(files[name], Object(entry.Value));
                    }
                }
                return new WorkshopPackage {
                    Archive = archiveBytes, Definition = definition, Background = files["background.png"],
                    Thumbnail = files["thumbnail.png"], Key = Hash(archiveBytes)
                };
            }
            catch (WorkshopException) { throw; }
            catch (Exception exception)
            {
                if (!(exception is InvalidDataException) && !(exception is ArgumentException) &&
                    !(exception is IOException) && !(exception is KeyNotFoundException) &&
                    !(exception is InvalidOperationException) && !(exception is JsonException)) throw;
                throw new WorkshopException(422, "invalid_theme", "无法读取主题包，请重新从 ACECode 导出完整主题 ZIP。");
            }
        }

        private static void ValidateDefinition(Dictionary<string, object> definition)
        {
            if (Number(Required(definition, "schema_version")) != 1) Invalid("暂不支持这个主题协议版本。");
            string id = Text(definition, "id");
            if (id.Length > 64 || !Matches(id, "ai-[a-z0-9]+(?:-[a-z0-9]+)*"))
                Invalid("仅支持 ACECode 自定义主题包，内置主题不能上传。");
            string version = Text(definition, "version");
            if (version.Length > 40 || !Matches(version, "[0-9][0-9a-z.-]*") || version.Contains("..")) Invalid("主题版本格式无效。");
            string name = Text(definition, "name");
            if (string.IsNullOrWhiteSpace(name) || Encoding.UTF8.GetByteCount(name) > 256 || name.Any(c => c < 32 || c == 127)) Invalid("主题名称无效或过长。");
            string mode = Text(definition, "mode");
            if (mode != "light" && mode != "dark") Invalid("主题色系必须是 light 或 dark。");
            Dictionary<string, object> colors = Object(Required(definition, "colors"));
            if (colors.Count != ColorKeys.Length || ColorKeys.Any(key => !colors.ContainsKey(key) || !Matches(colors[key] as string, "#[0-9a-fA-F]{6}")))
                Invalid("主题需要包含完整的 28 项十六进制配色。");
            object appearanceValue;
            if (definition.TryGetValue("appearance", out appearanceValue))
            {
                foreach (KeyValuePair<string, object> item in Object(appearanceValue))
                {
                    if (item.Key == "logo_color" || item.Key == "home_title_color" ||
                        item.Key == "home_background_color" || item.Key == "session_background_color" || item.Key == "user_message_background_color")
                    { if (!Matches(item.Value as string, "#[0-9a-fA-F]{6}")) Invalid("主题外观颜色无效。"); }
                    else if (item.Key == "home_composer_opacity" || item.Key == "home_background_opacity" ||
                             item.Key == "session_background_opacity" || item.Key == "user_message_background_opacity")
                    {
                        if (!(item.Value is int) && !(item.Value is long) && !(item.Value is double) && !(item.Value is decimal))
                            Invalid("主题透明度必须是 0 到 1 的数值。");
                        double opacity = Convert.ToDouble(item.Value, CultureInfo.InvariantCulture);
                        if (Double.IsNaN(opacity) || Double.IsInfinity(opacity) || opacity < 0 || opacity > 1)
                            Invalid("主题透明度必须是 0 到 1 的数值。");
                    }
                    else if (item.Key != "extend_to_titlebar" || !(item.Value is bool)) Invalid("主题包含不支持的外观参数。");
                }
            }
            object soundsValue;
            if (definition.TryGetValue("sounds", out soundsValue))
            {
                Dictionary<string, object> sounds = Object(soundsValue);
                object filesValue;
                if (sounds.TryGetValue("files", out filesValue))
                {
                    Dictionary<string, object> files = Object(filesValue);
                    if (files.Count == 0) Invalid("主题音效声明为空。");
                    foreach (KeyValuePair<string, object> item in files)
                    {
                        if (Array.IndexOf(SoundNames, item.Key) < 0) Invalid("主题包含不支持的音效事件。");
                        Dictionary<string, object> asset = Object(item.Value);
                        long bytes = Number(Required(asset, "bytes"));
                        if (bytes < 1 || bytes > MaxSoundBytes || !Matches(Text(asset, "sha256"), "[0-9a-fA-F]{64}"))
                            Invalid("主题音效的大小或 SHA-256 声明无效。");
                    }
                }
            }
        }

        // sound-<事件>.ogg 里的事件名;不是音效文件名时返回 null。
        private static string SoundName(string fileName)
        {
            if (!fileName.StartsWith("sound-", StringComparison.Ordinal) || !fileName.EndsWith(".ogg", StringComparison.Ordinal) || fileName.Length <= 10)
                return null;
            string name = fileName.Substring(6, fileName.Length - 10);
            return Array.IndexOf(SoundNames, name) >= 0 ? name : null;
        }

        private static Dictionary<string, object> DeclaredSounds(Dictionary<string, object> definition)
        {
            object soundsValue, filesValue;
            if (!definition.TryGetValue("sounds", out soundsValue)) return null;
            return Object(soundsValue).TryGetValue("files", out filesValue) ? Object(filesValue) : null;
        }

        private static void ValidateSound(byte[] bytes, Dictionary<string, object> expected)
        {
            if (Number(Required(expected, "bytes")) != bytes.Length || Text(expected, "sha256") != Hash(bytes))
                Invalid("音效大小或 SHA-256 与主题配置不一致。");
            if (bytes.Length < 47 || Encoding.ASCII.GetString(bytes, 0, 4) != "OggS" || Encoding.ASCII.GetString(bytes, 28, 8) != "OpusHead")
                Invalid("主题音效必须是 Ogg Opus 文件。");
        }

        private static void ValidateImage(byte[] bytes, Dictionary<string, object> expected)
        {
            if (Number(Required(expected, "bytes")) != bytes.Length || Text(expected, "sha256") != Hash(bytes))
                Invalid("图片大小或 SHA-256 与主题配置不一致。");
            byte[] signature = { 137, 80, 78, 71, 13, 10, 26, 10 };
            if (bytes.Length < 33 || !bytes.Take(8).SequenceEqual(signature) || Encoding.ASCII.GetString(bytes, 12, 4) != "IHDR") Invalid("主题图片必须是有效 PNG。");
            long width = ReadBigEndian(bytes, 16), height = ReadBigEndian(bytes, 20);
            if (width < 1 || height < 1 || width > 16384 || height > 16384 || width * height > 32000000) Invalid("主题图片分辨率超出限制。");
            try
            {
                var image = ImageResult.FromMemory(bytes, ColorComponents.RedGreenBlueAlpha);
                if (image.Width != width || image.Height != height) Invalid("主题图片损坏。");
            }
            catch (WorkshopException) { throw; }
            catch (Exception exception) when (exception is InvalidOperationException || exception is InvalidDataException || exception.GetType() == typeof(Exception))
            { Invalid("主题图片损坏。"); }
        }

        private static long ReadBigEndian(byte[] bytes, int offset)
        { return ((long)bytes[offset] << 24) | ((long)bytes[offset + 1] << 16) | ((long)bytes[offset + 2] << 8) | bytes[offset + 3]; }

        public Dictionary<string, object> Describe(DateTime uploadedAt)
        {
            Dictionary<string, object> colors = Object(Definition["colors"]);
            return new Dictionary<string, object> {
                { "key", Key }, { "id", Definition["id"] }, { "name", Definition["name"] },
                { "version", Definition["version"] }, { "mode", Definition["mode"] },
                { "colors", colors }, { "appearance", Definition.ContainsKey("appearance") ? Definition["appearance"] : new Dictionary<string, object>() },
                { "swatches", new[] { colors["accent"], colors["bg"], colors["send-bg"] } },
                { "bytes", Archive.Length }, { "sha256", Key }, { "uploaded_at", uploadedAt.ToUniversalTime().ToString("o", CultureInfo.InvariantCulture) }
            };
        }
    }
}
