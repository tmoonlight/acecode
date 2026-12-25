using Acecode.Remote;
using Acecode.Workshop;
using Microsoft.AspNetCore.Authentication.Cookies;
using Microsoft.AspNetCore.DataProtection;
using Microsoft.AspNetCore.Http.Features;
using Microsoft.AspNetCore.HttpOverrides;
using Microsoft.AspNetCore.RateLimiting;
using Microsoft.Extensions.FileProviders;
using System.Threading.RateLimiting;

var root = AppContext.BaseDirectory;
var builder = WebApplication.CreateBuilder(new WebApplicationOptions {
    Args = args, ContentRootPath = root, WebRootPath = Path.Combine(root, "wwwroot")
});
builder.WebHost.UseUrls(builder.Configuration["urls"] ?? "http://127.0.0.1:17777");
builder.Logging.AddFilter("Microsoft.AspNetCore", LogLevel.Warning);
builder.WebHost.ConfigureKestrel(options => {
    options.AddServerHeader = false;
    options.Limits.MaxRequestBodySize = WorkshopPackage.MaxPackageBytes + 65536;
});
builder.Services.Configure<FormOptions>(options => {
    options.ValueLengthLimit = 4096;
    options.ValueCountLimit = 16;
});
var settings = WorkshopSettings.Load(builder.Configuration, root);
builder.Services.AddSingleton(settings);
builder.Services.AddSingleton<FeedbackInbox>();
builder.Services.AddRateLimiter(options => {
    options.RejectionStatusCode = StatusCodes.Status429TooManyRequests;
    options.AddPolicy("feedback", context => RateLimitPartition.GetFixedWindowLimiter(
        context.Connection.RemoteIpAddress, _ => new FixedWindowRateLimiterOptions {
            PermitLimit = 20, Window = TimeSpan.FromMinutes(1)
        }));
});
var store = new WorkshopStore(settings.StoragePath, settings.RequireApproval);
store.ImportBundledThemes(Path.Combine(root, "bundled-themes"));
builder.Services.AddSingleton(store);
var plugins = new WorkshopPluginStore(Path.Combine(settings.DataRoot, "plugins"), settings.RequireApproval);
plugins.ImportBundled(Path.Combine(root, "bundled-plugins"));
plugins.BackfillIcons();
builder.Services.AddSingleton(plugins);
builder.Services.AddSingleton<WorkshopAdmin>();
builder.Services.AddSingleton<WorkshopHandler>();
builder.Services.AddDataProtection().SetApplicationName("ACECode.Remote")
    .PersistKeysToFileSystem(new DirectoryInfo(Path.Combine(settings.DataRoot, "keys")));
builder.Services.AddAuthentication(CookieAuthenticationDefaults.AuthenticationScheme).AddCookie(options => {
    options.Cookie.Name = "acecode_remote_admin";
    options.Cookie.HttpOnly = true;
    options.Cookie.SameSite = SameSiteMode.Strict;
    options.Cookie.SecurePolicy = CookieSecurePolicy.SameAsRequest;
    options.Cookie.Path = "/workshop/";
    options.ExpireTimeSpan = TimeSpan.FromHours(8);
    options.SlidingExpiration = false;
    options.Events.OnValidatePrincipal = context => {
        if (context.Principal?.FindFirst("key_version")?.Value != settings.AdminKeyHash) context.RejectPrincipal();
        return Task.CompletedTask;
    };
});
var app = builder.Build();
// Only trust the immediate loopback reverse proxy. Preserve the browser's HTTPS origin.
app.UseForwardedHeaders(new ForwardedHeadersOptions {
    ForwardedHeaders = ForwardedHeaders.XForwardedProto | ForwardedHeaders.XForwardedFor,
    ForwardLimit = 1
});
app.UseRateLimiter();
app.MapPost("/feedback/", (HttpContext context, FeedbackInbox inbox) => inbox.ReceiveAsync(context))
    .RequireRateLimiting("feedback");
app.Map("/workshop", workshop => {
    workshop.UseAuthentication();
    workshop.Run(context => context.RequestServices.GetRequiredService<WorkshopHandler>().HandleAsync(context));
});

var themeRoot = Path.Combine(root, "themes");
if (Directory.Exists(themeRoot))
{
    app.UseStaticFiles(new StaticFileOptions {
        FileProvider = new PhysicalFileProvider(themeRoot),
        RequestPath = "/themes",
        OnPrepareResponse = context => context.Context.Response.Headers.XContentTypeOptions = "nosniff"
    });
}
await app.RunAsync();
