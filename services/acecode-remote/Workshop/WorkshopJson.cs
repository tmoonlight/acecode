using System.Text.Encodings.Web;
using System.Text.Json;

namespace Acecode.Workshop;

public sealed class WorkshopJson
{
    private static readonly JsonSerializerOptions Options = new() { MaxDepth = 16, Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping };
    public string Serialize(object value) => JsonSerializer.Serialize(value, Options);
    public object DeserializeObject(string json)
    {
        if (json.Length > 256 * 1024) throw new InvalidDataException("JSON limit exceeded.");
        using var document = JsonDocument.Parse(json, new JsonDocumentOptions { MaxDepth = 16 });
        return ConvertValue(document.RootElement);
    }
    private static object ConvertValue(JsonElement value) => value.ValueKind switch {
        JsonValueKind.Object => value.EnumerateObject().ToDictionary(property => property.Name, property => ConvertValue(property.Value), StringComparer.Ordinal),
        JsonValueKind.Array => value.EnumerateArray().Select(ConvertValue).ToArray(),
        JsonValueKind.String => value.GetString(),
        JsonValueKind.Number => value.TryGetInt64(out long integer) ? (object)integer : value.GetDouble(),
        JsonValueKind.True => true, JsonValueKind.False => false, _ => null
    };
}
