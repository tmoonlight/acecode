using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Acecode.Workshop;

public sealed record WorkshopSettings(string DataRoot, string StoragePath, string AdminKeyHash, bool RequireApproval)
{
    public static WorkshopSettings Load(IConfiguration configuration, string applicationRoot)
    {
        string Resolve(string path) => Path.GetFullPath(path, applicationRoot);
        string data = Resolve(configuration["Workshop:DataRoot"] ?? "data");
        string storage = configuration["Workshop:StoragePath"];
        storage = string.IsNullOrWhiteSpace(storage) ? Path.Combine(data, "themes") : Resolve(storage);
        foreach (var folder in new[] { "wwwroot", "themes" })
        {
            var publicRoot = Path.Combine(applicationRoot, folder);
            if (WorkshopStoragePolicy.IsPathWithinDirectory(data, publicRoot) ||
                WorkshopStoragePolicy.IsPathWithinDirectory(storage, publicRoot))
                throw new InvalidOperationException("Private data must be outside public folders.");
        }
        Directory.CreateDirectory(data);
        Directory.CreateDirectory(storage);
        Directory.CreateDirectory(Path.Combine(data, "keys"));
        string credentials = Path.Combine(data, "admin.json");
        string hash;
        if (File.Exists(credentials))
        {
            using var document = JsonDocument.Parse(File.ReadAllText(credentials));
            hash = document.RootElement.GetProperty("admin_key_hash").GetString();
        }
        else
        {
            string keyPath = configuration["Workshop:AdminKeyFile"];
            string key;
            if (!string.IsNullOrWhiteSpace(keyPath)) key = File.ReadAllText(Resolve(keyPath)).Trim();
            else
            {
                keyPath = Path.Combine(data, "admin-key.txt");
                // A partial first start must reuse its generated password.
                if (File.Exists(keyPath)) key = File.ReadAllText(keyPath).Trim();
                else
                {
                    key = Convert.ToBase64String(RandomNumberGenerator.GetBytes(32));
                    using var output = new FileStream(keyPath, FileMode.CreateNew, FileAccess.Write, FileShare.None);
                    output.Write(Encoding.UTF8.GetBytes(key));
                    RestrictFile(keyPath);
                }
            }
            if (string.IsNullOrWhiteSpace(key)) throw new InvalidOperationException("Administrator key is empty.");
            hash = WorkshopPackage.Hash(Encoding.UTF8.GetBytes(key));
            using var outputConfig = new FileStream(credentials, FileMode.CreateNew, FileAccess.Write, FileShare.None);
            JsonSerializer.Serialize(outputConfig, new { admin_key_hash = hash });
            RestrictFile(credentials);
        }
        if (!WorkshopPackage.Matches(hash, "[a-f0-9]{64}")) throw new InvalidOperationException("Invalid administrator key hash.");
        return new(data, storage, hash, RequireApproval: true);
    }

    private static void RestrictFile(string path)
    {
        if (!OperatingSystem.IsWindows()) File.SetUnixFileMode(path, UnixFileMode.UserRead | UnixFileMode.UserWrite);
    }
}
