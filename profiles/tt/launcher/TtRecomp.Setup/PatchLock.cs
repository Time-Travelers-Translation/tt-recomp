using System.Security.Cryptography;
using System.Text;

namespace TtRecomp.Setup;

static class PatchLock
{
    public static bool IsUnlocked(Layout layout)
    {
        try
        {
            string path = Path.Combine(layout.Root, Product.PatchLockFile);
            if (!File.Exists(path)) return false;
            string text = Encoding.UTF8.GetString(File.ReadAllBytes(path)).TrimStart('﻿').TrimEnd('\r', '\n');
            byte[] hash = Rfc2898DeriveBytes.Pbkdf2(Encoding.UTF8.GetBytes(text), Convert.FromHexString(Product.PatchLockSalt),
                                                   Product.PatchLockIterations, HashAlgorithmName.SHA256, 32);
            return CryptographicOperations.FixedTimeEquals(hash, Convert.FromHexString(Product.PatchLockHash));
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return false;
        }
    }
}
