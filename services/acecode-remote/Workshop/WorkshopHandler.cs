using System.Globalization;
using System.Text;
using System.Text.Json;

namespace Acecode.Workshop;

public sealed class WorkshopHandler(WorkshopStore store, WorkshopPluginStore plugins, WorkshopAdmin administrator, IWebHostEnvironment environment, ILogger<WorkshopHandler> logger)
{
    private readonly SemaphoreSlim uploadSlots = new(2, 2);
    private static readonly Dictionary<string, string> Assets = new(StringComparer.Ordinal) {
        { "", "text/html; charset=utf-8" }, { "index.html", "text/html; charset=utf-8" }, { "admin", "text/html; charset=utf-8" },
        { "workshop.css", "text/css; charset=utf-8" }, { "workshop.js", "text/javascript; charset=utf-8" },
        { "assets/acecode-logo.png", "image/png" }, { "assets/acecode-light.png", "image/png" }, { "assets/acecode-dark.png", "image/png" }
    };

    public async Task HandleAsync(HttpContext context)
    {
        context.Response.Headers.XContentTypeOptions = "nosniff";
        context.Response.Headers["Referrer-Policy"] = "same-origin";
        context.Response.Headers.CacheControl = "private, no-store";
        try { await DispatchAsync(context); }
        catch (WorkshopException exception) { await Json(context, exception.Status, new { error = exception.Code, message = exception.Message }); }
        catch (BadHttpRequestException exception) { await Json(context, exception.StatusCode, new { error = "invalid_request", message = "无法读取上传文件，请检查文件大小后重试。" }); }
        catch (OperationCanceledException) when (context.RequestAborted.IsCancellationRequested) { }
        catch (Exception exception)
        {
            logger.LogError(exception, "Workshop request failed");
            if (!context.Response.HasStarted) await Json(context, 500, new { error = "workshop_error", message = "工坊暂时不可用，请稍后重试。" });
            else context.Abort();
        }
    }

    private async Task DispatchAsync(HttpContext context)
    {
        string route = (context.Request.Path.Value ?? "/").TrimStart('/');
        bool reading = HttpMethods.IsGet(context.Request.Method) || HttpMethods.IsHead(context.Request.Method);
        bool admin = WorkshopAdmin.IsAuthenticated(context);
        if (HttpMethods.IsPost(context.Request.Method)) ValidateWrite(context);
        if (route == "health" && reading)
        { await Json(context, 200, new { status = "ok", service = "acecode-workshop", hosting = "self-hosted", requires_approval = store.RequireApproval }); return; }
        if (route == "api/admin/session" && reading)
        { await Json(context, 200, new { authenticated = admin, configured = true, requires_approval = store.RequireApproval }); return; }
        if (route == "api/admin/session" && HttpMethods.IsPost(context.Request.Method))
        {
            Dictionary<string, object> form;
            try { form = WorkshopPackage.Object(WorkshopPackage.Serializer().DeserializeObject(Encoding.UTF8.GetString(await ReadBoundedAsync(context.Request.Body, 4096, context.RequestAborted)))); }
            catch (JsonException) { throw new WorkshopException(400, "invalid_request", "登录信息格式无效。"); }
            await administrator.LoginAsync(context, WorkshopPackage.Text(form, "key"));
            await Json(context, 200, new { authenticated = true }); return;
        }
        if (route == "api/admin/logout" && HttpMethods.IsPost(context.Request.Method))
        { await WorkshopAdmin.LogoutAsync(context); await Json(context, 200, new { authenticated = false }); return; }
        if (route.StartsWith("api/admin/", StringComparison.Ordinal)) WorkshopAdmin.Require(context);
        if (reading && (route == "api/themes" || route == "api/admin/themes"))
        {
            string query = context.Request.Query["q"].ToString().Trim();
            string mode = context.Request.Query["mode"].FirstOrDefault() ?? "all";
            int page = int.TryParse(context.Request.Query["page"], out int parsedPage) ? Math.Clamp(parsedPage, 1, 100000) : 1;
            string status = context.Request.Query["status"].FirstOrDefault() ?? (store.RequireApproval ? "pending" : "approved");
            var items = store.List(route == "api/admin/themes").Where(item =>
                (route != "api/admin/themes" || status == "all" || (string)item["status"] == status) &&
                (mode == "all" || (string)item["mode"] == mode) &&
                (((string)item["name"]).Contains(query, StringComparison.OrdinalIgnoreCase) || ((string)item["id"]).Contains(query, StringComparison.OrdinalIgnoreCase)));
            items = context.Request.Query["sort"] == "name" ? items.OrderBy(item => (string)item["name"], StringComparer.OrdinalIgnoreCase) :
                items.OrderByDescending(item => (string)item["uploaded_at"], StringComparer.Ordinal);
            var all = items.ToList();
            await Json(context, 200, new { themes = all.Skip((page - 1) * 24).Take(24).Select(WithUrls).ToArray(), total = all.Count,
                page, page_size = 24, max_package_bytes = WorkshopPackage.MaxPackageBytes, requires_approval = store.RequireApproval });
            return;
        }
        if (HttpMethods.IsPost(context.Request.Method) && route.StartsWith("api/admin/themes/", StringComparison.Ordinal))
        {
            string[] parts = route.Split('/');
            if (parts.Length != 5 || (parts[4] != "approve" && parts[4] != "reject")) throw new WorkshopException(404, "not_found", "操作不存在。");
            await Json(context, 200, new { theme = WithUrls(store.Moderate(parts[3], parts[4] == "approve")) }); return;
        }
        if (reading && route == "api/plugins")
        {
            var items = plugins.Latest();
            await Json(context, 200, new { plugins = items.Select(PluginWithUrls).ToArray(), total = items.Count, requires_approval = plugins.RequireApproval }); return;
        }
        if (reading && route == "api/admin/plugins")
        {
            string status = context.Request.Query["status"].FirstOrDefault() ?? "approved";
            var items = plugins.List(true)
                .Where(item => status == "all" || (string)item["status"] == status)
                .OrderBy(item => (string)item["display_name"], StringComparer.CurrentCultureIgnoreCase)
                .ThenByDescending(item => (string)item["imported_at"], StringComparer.Ordinal).ToList();
            // 审核人要看得到:批准一份与已公开插件同名的包,它就成了这个名字在目录里的条目,
            // ACECode 会把它当作那个插件的新版本提供给已安装的用户。
            var current = plugins.Latest().ToDictionary(item => (string)item["name"], StringComparer.Ordinal);
            Dictionary<string, object> ForReview(Dictionary<string, object> item)
            {
                var result = PluginWithUrls(item);
                if (current.TryGetValue((string)item["name"], out var shown) && (string)shown["key"] != (string)item["key"])
                {
                    result["public_version"] = shown["version"];
                    // 目录按导入时间取每个名字最新的一份:这份比现在公开的那份新,批准后就由它顶上。
                    result["supersedes"] = string.CompareOrdinal((string)item["imported_at"], (string)shown["imported_at"]) > 0;
                }
                return result;
            }
            await Json(context, 200, new { plugins = items.Select(ForReview).ToArray(), total = items.Count, requires_approval = plugins.RequireApproval }); return;
        }
        if (HttpMethods.IsPost(context.Request.Method) && route.StartsWith("api/admin/plugins/", StringComparison.Ordinal))
        {
            string[] parts = route.Split('/');
            if (parts.Length != 5 || (parts[4] != "approve" && parts[4] != "reject")) throw new WorkshopException(404, "not_found", "操作不存在。");
            await Json(context, 200, new { plugin = PluginWithUrls(plugins.Moderate(parts[3], parts[4] == "approve")) }); return;
        }
        if (reading && route.StartsWith("api/plugins/", StringComparison.Ordinal))
        {
            string[] parts = route.Split('/');
            if (parts.Length != 4) throw new WorkshopException(404, "not_found", "资源不存在。");
            if (parts[3] == "icon")
            {
                var bytes = plugins.Icon(parts[2], admin);
                context.Response.ContentType = WorkshopPluginPackage.IconMime(bytes)
                    ?? throw new WorkshopException(404, "icon_not_found", "未找到插件图标。");
                context.Response.ContentLength = bytes.Length;
                if (!HttpMethods.IsHead(context.Request.Method)) await context.Response.Body.WriteAsync(bytes, context.RequestAborted);
                return;
            }
            if (parts[3] != "download") throw new WorkshopException(404, "not_found", "资源不存在。");
            string archive = plugins.Archive(parts[2], admin);
            var plugin = plugins.Read(parts[2], admin);
            string name = (string)plugin["name"], version = (string)plugin["version"];
            if (!WorkshopPluginPackage.ValidName(name) || !WorkshopPluginPackage.ValidVersion(version)) throw new WorkshopException(404, "not_found", "资源不存在。");
            context.Response.Headers.ContentDisposition = "attachment; filename=\"" + name + "-" + version + ".zip\"";
            await SendFile(context, archive, "application/zip"); return;
        }
        if (HttpMethods.IsPost(context.Request.Method) && (route == "api/plugins/preview" || route == "api/plugins"))
        {
            if (!await uploadSlots.WaitAsync(0, context.RequestAborted)) throw new WorkshopException(429, "upload_busy", "当前上传较多，请稍后重试。");
            try
            {
                var package = WorkshopPluginPackage.Parse(await ReadUploadAsync(context, "插件", "插件包超过大小限制。"));
                package.ValidateUpload();
                if (route == "api/plugins/preview") await Json(context, 200, new { plugin = package.Describe(DateTime.UtcNow) });
                else
                {
                    var plugin = plugins.Submit(package, out bool duplicate);
                    await Json(context, duplicate ? 200 : 201, new { status = plugin["status"], duplicate, name = plugin["display_name"], version = plugin["version"] });
                }
            }
            finally { uploadSlots.Release(); }
            return;
        }
        if (HttpMethods.IsPost(context.Request.Method) && (route == "api/preview" || route == "api/themes"))
        {
            if (!await uploadSlots.WaitAsync(0, context.RequestAborted)) throw new WorkshopException(429, "upload_busy", "当前上传较多，请稍后重试。");
            try
            {
                var package = WorkshopPackage.Parse(await ReadUploadAsync(context, "主题", "主题包或图片超过大小限制。"));
                if (route == "api/preview")
                {
                    var preview = package.Describe(DateTime.UtcNow);
                    preview["thumbnail_url"] = "data:image/png;base64," + Convert.ToBase64String(package.Thumbnail);
                    await Json(context, 200, new { theme = preview });
                }
                else
                {
                    var theme = store.Publish(package, out bool duplicate);
                    await Json(context, duplicate ? 200 : 201, new { status = theme["status"], duplicate, name = theme["name"] });
                }
            }
            finally { uploadSlots.Release(); }
            return;
        }
        if (reading && route.StartsWith("api/themes/", StringComparison.Ordinal))
        {
            string[] parts = route.Split('/');
            if (parts.Length != 4) throw new WorkshopException(404, "not_found", "资源不存在。");
            string resource = store.Resource(parts[2], parts[3], admin);
            if (parts[3] == "download")
            {
                var theme = store.Read(parts[2], admin);
                string filename = (string)theme["id"] + "-" + (string)theme["version"] + ".zip";
                context.Response.Headers.ContentDisposition = "attachment; filename=\"" + filename + "\"; filename*=UTF-8''" + Uri.EscapeDataString((string)theme["name"] + "-" + (string)theme["version"] + ".zip");
            }
            await SendFile(context, resource, parts[3] == "download" ? "application/zip" : "image/png"); return;
        }
        if (reading && Assets.TryGetValue(route, out string contentType))
        {
            if (contentType.StartsWith("text/html", StringComparison.Ordinal))
                context.Response.Headers.ContentSecurityPolicy = "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'";
            await SendFile(context, Path.Combine(environment.WebRootPath, route.Length == 0 || route == "admin" ? "index.html" : route), contentType);
            return;
        }
        throw new WorkshopException(reading ? 404 : 405, "not_found", "页面或操作不存在。");
    }

    private static void ValidateWrite(HttpContext context)
    {
        if (context.Request.Headers["X-Workshop-Request"] != "1") throw new WorkshopException(403, "invalid_request", "请从主题工坊页面操作。");
        string origin = context.Request.Headers.Origin;
        if (!string.IsNullOrEmpty(origin) && (!Uri.TryCreate(origin, UriKind.Absolute, out var source) ||
            source.GetLeftPart(UriPartial.Authority) != context.Request.Scheme + "://" + context.Request.Host))
            throw new WorkshopException(403, "invalid_origin", "请从当前工坊页面操作。");
    }

    private static Dictionary<string, object> WithUrls(Dictionary<string, object> item)
    {
        var result = new Dictionary<string, object>(item);
        string resource = "/workshop/api/themes/" + (string)item["key"] + "/";
        result["thumbnail_url"] = resource + "thumbnail";
        result["background_url"] = resource + "background";
        result["download_url"] = resource + "download";
        return result;
    }

    private Dictionary<string, object> PluginWithUrls(Dictionary<string, object> item)
    {
        string key = (string)item["key"], resource = "/workshop/api/plugins/" + key + "/";
        var result = new Dictionary<string, object>(item) { ["download_url"] = resource + "download" };
        if (plugins.HasIcon(key)) result["icon_url"] = resource + "icon";
        return result;
    }

    private static async Task SendFile(HttpContext context, string path, string contentType)
    {
        if (!File.Exists(path)) throw new WorkshopException(404, "not_found", "资源不存在。");
        context.Response.ContentType = contentType;
        context.Response.ContentLength = new FileInfo(path).Length;
        if (!HttpMethods.IsHead(context.Request.Method)) await context.Response.SendFileAsync(path, context.RequestAborted);
    }

    private static async Task Json(HttpContext context, int status, object value)
    {
        context.Response.StatusCode = status;
        context.Response.ContentType = "application/json; charset=utf-8";
        if (!HttpMethods.IsHead(context.Request.Method)) await JsonSerializer.SerializeAsync(context.Response.Body, value, cancellationToken: context.RequestAborted);
    }

    // 主题和插件的上传共用同一套表单读取;kind 只进提示文案。
    private static async Task<byte[]> ReadUploadAsync(HttpContext context, string kind, string tooLarge)
    {
        if (context.Request.ContentLength > WorkshopPackage.MaxPackageBytes + 65536) throw new WorkshopException(413, "package_too_large", "请选择不超过 16 MB 的" + kind + " ZIP。");
        if (!(context.Request.ContentType ?? "").StartsWith("multipart/form-data", StringComparison.OrdinalIgnoreCase))
            throw new WorkshopException(400, "file_required", "请选择一份" + kind + " ZIP。");
        IFormCollection form;
        try { form = await context.Request.ReadFormAsync(context.RequestAborted); }
        catch (InvalidDataException) { throw new WorkshopException(400, "invalid_request", "上传文件格式无效。"); }
        if (form.Files.Count != 1 || form.Files["file"] == null) throw new WorkshopException(400, "file_required", "请选择一份" + kind + " ZIP。");
        var file = form.Files["file"];
        if (!file.FileName.EndsWith(".zip", StringComparison.OrdinalIgnoreCase)) throw new WorkshopException(415, "zip_required", "仅支持完整" + kind + " ZIP。");
        using var input = file.OpenReadStream();
        return await ReadBoundedAsync(input, WorkshopPackage.MaxPackageBytes, context.RequestAborted, tooLarge);
    }

    private static async Task<byte[]> ReadBoundedAsync(Stream stream, int maximum, CancellationToken cancellation, string tooLarge = "主题包或图片超过大小限制。")
    {
        using var output = new MemoryStream();
        byte[] buffer = new byte[32768];
        int count;
        while ((count = await stream.ReadAsync(buffer, cancellation)) != 0)
        {
            if (output.Length + count > maximum) throw new WorkshopException(413, "package_too_large", tooLarge);
            output.Write(buffer, 0, count);
        }
        return output.ToArray();
    }
}
