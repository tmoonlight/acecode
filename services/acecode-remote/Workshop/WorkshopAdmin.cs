using System.Security.Claims;
using System.Security.Cryptography;
using System.Text;
using Microsoft.AspNetCore.Authentication;
using Microsoft.AspNetCore.Authentication.Cookies;

namespace Acecode.Workshop;

public sealed class WorkshopAdmin(WorkshopSettings settings)
{
    private readonly object attemptLock = new();
    private DateTime attemptWindow = DateTime.UtcNow;
    private int attempts;

    public static bool IsAuthenticated(HttpContext context) => context.User.Identity?.IsAuthenticated == true;
    public static void Require(HttpContext context)
    {
        if (!IsAuthenticated(context)) throw new WorkshopException(401, "admin_required", "请先登录管理员账户。");
    }
    public async Task LoginAsync(HttpContext context, string key)
    {
        lock (attemptLock)
        {
            if (DateTime.UtcNow - attemptWindow > TimeSpan.FromMinutes(1)) { attempts = 0; attemptWindow = DateTime.UtcNow; }
            if (++attempts > 20) throw new WorkshopException(429, "login_busy", "登录尝试过多，请一分钟后再试。");
        }
        if (!CryptographicOperations.FixedTimeEquals(Convert.FromHexString(settings.AdminKeyHash), SHA256.HashData(Encoding.UTF8.GetBytes(key ?? ""))))
            throw new WorkshopException(401, "invalid_credentials", "管理密钥不正确，请重新输入。");
        var identity = new ClaimsIdentity(new[] { new Claim(ClaimTypes.Name, "administrator"), new Claim("key_version", settings.AdminKeyHash) },
            CookieAuthenticationDefaults.AuthenticationScheme);
        await context.SignInAsync(CookieAuthenticationDefaults.AuthenticationScheme, new ClaimsPrincipal(identity),
            new AuthenticationProperties { IsPersistent = true, ExpiresUtc = DateTimeOffset.UtcNow.AddHours(8), AllowRefresh = false });
    }
    public static Task LogoutAsync(HttpContext context) => context.SignOutAsync(CookieAuthenticationDefaults.AuthenticationScheme);
}
