using System.Buffers.Binary;
using System.IO.Compression;
using System.Text.RegularExpressions;
using Acecode.Workshop;
using Microsoft.AspNetCore.Http.Features;

namespace Acecode.Remote;

public sealed class FeedbackInbox
{
    private const int MaxBytes = 64 * 1024 * 1024;
    private const int RequestLimit = MaxBytes + 65536;
    private const long Capacity = 512L * 1024 * 1024;
    private static readonly Regex Name = new(
        @"\Aacecode(?:_feedback_|-feedback-)[A-Za-z0-9_.-]+\.zip\z", RegexOptions.CultureInvariant);
    private readonly SemaphoreSlim slots = new(2, 2);
    private readonly object commitLock = new();
    private readonly DirectoryInfo directory;
    private readonly ILogger<FeedbackInbox> logger;

    public FeedbackInbox(WorkshopSettings settings, ILogger<FeedbackInbox> logger)
    {
        this.logger = logger;
        directory = Directory.CreateDirectory(Path.Combine(settings.DataRoot, "feedback"));
    }

    private static IResult Reject(int status, string error) =>
        Results.Json(new { success = false, error }, statusCode: status);

    public async Task<IResult> ReceiveAsync(HttpContext context)
    {
        context.Response.Headers.CacheControl = "no-store";
        var request = context.Request;
        if (!string.Equals(request.Headers.UserAgent, "acecode-feedback", StringComparison.OrdinalIgnoreCase))
            return Reject(403, "invalid_client");
        if (request.ContentLength > RequestLimit) return Reject(413, "too_large");
        if (!request.HasFormContentType ||
            !request.ContentType.StartsWith("multipart/form-data", StringComparison.OrdinalIgnoreCase))
            return Reject(415, "multipart_required");

        var cancellation = context.RequestAborted;
        if (!await slots.WaitAsync(0, cancellation)) return Reject(429, "busy");
        try
        {
            var limit = context.Features.Get<IHttpMaxRequestBodySizeFeature>();
            if (limit is { IsReadOnly: false }) limit.MaxRequestBodySize = RequestLimit;
            // Form buffering may use a second file before the atomic commit.
            if (!WorkshopStoragePolicy.HasRequiredFreeSpace(directory.FullName, 4L * RequestLimit))
                return Reject(507, "storage_full");
            var form = await request.ReadFormAsync(cancellation);
            var file = form.Files["file"];
            if (file == null || form.Files.Count != 1 || form.Count != 1 ||
                form["filename"].Count != 1 || file.FileName != form["filename"][0] ||
                file.FileName.Length > 384 || !Name.IsMatch(file.FileName))
                return Reject(400, "invalid_filename");
            if (file.Length > MaxBytes) return Reject(413, "too_large");
            return await StoreAsync(file, cancellation);
        }
        catch (BadHttpRequestException ex) { return Reject(ex.StatusCode, "invalid_request"); }
        catch (InvalidDataException) { return Reject(400, "invalid_archive_or_form"); }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
        {
            logger.LogWarning("Feedback storage failed ({ErrorType})", ex.GetType().Name);
            return Reject(503, "storage_unavailable");
        }
        finally { slots.Release(); }
    }

    private async Task<IResult> StoreAsync(IFormFile file, CancellationToken cancellation)
    {
        string id = Guid.NewGuid().ToString("N");
        string temporary = Path.Combine(directory.FullName, id + ".part");
        // Keep a searchable prefix while bounding the on-disk component length.
        string stem = Path.GetFileNameWithoutExtension(file.FileName);
        string filename = stem[..Math.Min(180, stem.Length)] + "_" + id + ".zip";
        try
        {
            await using (var output = new FileStream(temporary, FileMode.CreateNew, FileAccess.ReadWrite,
                                                    FileShare.None, 65536, FileOptions.Asynchronous))
            {
                await file.CopyToAsync(output, cancellation);
                if (output.Length != file.Length || !IsArchive(output)) return Reject(400, "invalid_zip");
            }
            lock (commitLock)
            {
                cancellation.ThrowIfCancellationRequested();
                long used = 0;
                int count = 0;
                foreach (var item in directory.EnumerateFiles("*.zip"))
                {
                    used += item.Length;
                    ++count;
                }
                if (count >= 4096 || used + file.Length > Capacity ||
                    !WorkshopStoragePolicy.HasRequiredFreeSpace(directory.FullName, 0))
                    return Reject(507, "storage_full");
                File.Move(temporary, Path.Combine(directory.FullName, filename));
            }
            return Results.Json(new { success = true, filename, size = file.Length }, statusCode: 201);
        }
        finally { File.Delete(temporary); }
    }

    // ACECode emits small entry counts and no ZIP comment. Bound the central directory
    // before asking ZipArchive to allocate entry metadata. Never inflate user content.
    private static bool IsArchive(Stream stream)
    {
        if (stream.Length < 52) return false;
        Span<byte> end = stackalloc byte[22];
        stream.Position = 0;
        stream.ReadExactly(end[..4]);
        if (!end[..4].SequenceEqual("PK\x03\x04"u8)) return false;
        stream.Seek(-22, SeekOrigin.End);
        stream.ReadExactly(end);
        int count = BinaryPrimitives.ReadUInt16LittleEndian(end[10..]);
        long size = BinaryPrimitives.ReadUInt32LittleEndian(end[12..]);
        long offset = BinaryPrimitives.ReadUInt32LittleEndian(end[16..]);
        if (!end[..4].SequenceEqual("PK\x05\x06"u8) || count is < 1 or > 256 ||
            size > 256 * 1024 || offset + size != stream.Length - 22) return false;
        stream.Position = 0;
        using var zip = new ZipArchive(stream, ZipArchiveMode.Read, leaveOpen: true);
        return zip.Entries.Count == count;
    }
}
