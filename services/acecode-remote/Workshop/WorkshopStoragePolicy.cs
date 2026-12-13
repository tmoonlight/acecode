using System;
using System.IO;

namespace Acecode.Workshop
{
    public static class WorkshopStoragePolicy
    {
        public static bool IsPathWithinDirectory(string candidatePath, string directoryPath)
        {
            string candidate = Path.GetFullPath(candidatePath).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            string directory = Path.GetFullPath(directoryPath).TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            var comparison = OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
            return string.Equals(candidate, directory, comparison) ||
                candidate.StartsWith(directory + Path.DirectorySeparatorChar, comparison);
        }

        public static bool HasRequiredFreeSpace(string storageDirectory, long incomingBytes)
        {
            const long reserve = 2L * 1024 * 1024 * 1024;
            if (incomingBytes < 0 || incomingBytes > long.MaxValue - reserve) return false;
            string root = Path.GetPathRoot(Path.GetFullPath(storageDirectory));
            if (string.IsNullOrEmpty(root)) return false;
            DriveInfo drive = new DriveInfo(root);
            return drive.IsReady && drive.AvailableFreeSpace >= incomingBytes + reserve;
        }
    }
}
