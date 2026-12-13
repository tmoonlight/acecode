# Dependencies

- .NET / ASP.NET Core: Microsoft, MIT license. <https://github.com/dotnet/runtime/blob/main/LICENSE.TXT> and <https://github.com/dotnet/aspnetcore/blob/main/LICENSE.txt>.
- StbImageSharp 2.30.16: StbSharp contributors, MIT or Unlicense (public domain option). Distributed under its Unlicense option. <https://github.com/StbSharp/StbImageSharp>.

StbImageSharp is a managed C# port and requires no native image-library installation. Exact resolved package versions are in `packages.lock.json`.

# Bundled plugins (plugin market)

The archives in `bundled-plugins/` are redistributed unmodified, except that Claude Code's local `.in_use/` bookkeeping folder is left out. Each archive keeps its own license file.

- typesafe 0.5.7: TypeSafe AI, MIT license (`LICENSE`). <https://github.com/typesafe-ai/skills>.
- frontend-design 1.1.1: Anthropic, Apache License 2.0 (`LICENSE`, `skills/frontend-design/LICENSE.txt`). From the Claude Code official plugin directory.
- fireworks 1.0.0: ACECode example plugin, MIT license.
