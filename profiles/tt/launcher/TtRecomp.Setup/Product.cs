namespace TtRecomp.Setup;

// What the setup installs and the facts it checks the player's disc against. Game facts come from the workspace vault
// (entities/disc-layout, entities/formats/misc-disc-formats); the hashes were measured on NPJH50597 v1.04.
static class Product
{
    public const string Name = "Time Travelers: Recompilation";
    public const string FolderName = "Time Travelers Recompilation";
    public const string SetupName = "tt-recomp-setup";

    public const string DiscId = "NPJH50597";
    public const string DiscVersion = "1.04";

    // Decrypted PSP_GAME/SYSDIR/EBOOT.BIN (the PRX smp_rom).
    public const string EbootSha256 = "384d090309e3d58fcd1e56c1333ff19e27d0c02f0d8a990b303b596d0af62636";
    // Decrypted PSP_GAME/INSDIR/TT1MEM.DNS (a CRI CPK).
    public const long InstallArchiveSize = 582_436_942;
    public const string InstallArchiveSha256 = "a24fb3dc648e2e0963c67ccaefba173706f167baf1cf12c23771919326b77748";

    public static string Version =>
        typeof(Product).Assembly.GetName().Version is { } v ? $"{v.Major}.{v.Minor}.{v.Build}" : "0.0.0";

    public static string GameExecutable => OperatingSystem.IsWindows() ? "TTNative.exe" : "TTNative";
}
