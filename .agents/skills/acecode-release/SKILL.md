---
name: acecode-release
description: Use in the ACECode source repository to commit changes, integrate recent worktrees, push to master, or explicitly publish an ACECode release, Windows preview or update mirror. Commit and push requests do not publish releases.
---

# ACECode Release

Read [the bundled ACECode release guide](../../../assets/seed/skills/acecode/acecode-release/SKILL.md) in this checkout. Resolve all helper paths relative to that guide. For commit or push requests, use only its Git workflow and stop before any release steps.

## Deepin and versioned download gate

For every full stable release or sync of an existing stable release to aupdate, include the GitHub Release's Deepin/UOS x64 and ARM64 packages as manual downloads in addition to the updater ZIPs and macOS installers. Check both `acecode-linux-deepin-x64.tar.gz` and `acecode-linux-deepin-arm64.tar.gz`; missing or invalid required assets make the mirror incomplete. The bundled mirror helper may cover only the six updater ZIPs and two macOS PKGs: inspect the helper currently in use, and if it does not mirror Deepin, explicitly complete and verify the two Deepin downloads separately before reporting success.

Verify each Deepin package against the exact release's GitHub size, digest and `SHA256SUMS.txt`; atomically publish `acecode-<version>-linux-deepin-<arch>.tar.gz` and its existing unversioned compatibility alias. Download both names through the public aupdate URL and verify status, `application/gzip`, size and SHA-256. Preserve existing compatibility names and links. Ensure every published runtime package has a versioned filename on GitHub as well; retain legacy unversioned files for compatibility, and provide checksums for the versioned names. If a required asset or verification is unavailable, report the release as incomplete rather than silently omitting it.

Deepin tarballs are manual downloads, not updater ZIPs. Do not put them in `aceupdate.json` package entries or substitute the ordinary Linux ZIP. If Deepin auto-update is requested, first establish support and provide a compatible, verified Deepin updater ZIP; otherwise state clearly that Deepin requires manual installation. Windows-only quick validation retains its existing narrow scope.
