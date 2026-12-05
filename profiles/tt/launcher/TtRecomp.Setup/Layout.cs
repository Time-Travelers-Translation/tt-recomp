using System.Runtime.InteropServices;

namespace TtRecomp.Setup;

// Where things live in an installation. <install>/ holds:
//   workspace/   the unpacked payload (source/, toolchain/, tools/, deps/, gpl-tools/) - removed after the build unless
//                --keep-build-files
//   build/       the CMake build directory (removed with the workspace)
//   game/        TTNative and its libraries and PSP_DATA/ (the player's extracted disc, EBOOT.elf decrypted, TT1_PSP.CPK and
//                TT1MEM.DNS unpacked into folders of the same name). Everything the game needs at run time. pgd/ holds
//                the decrypted TT1MEM.DNS only while the setup runs.
//   setup/       a copy of this setup (launch, repair, uninstall) and install-state.json
//   setup.log    the log of the last install
sealed class Layout(string installDirectory)
{
    public string Root { get; } = Path.GetFullPath(installDirectory);
    public string Workspace => Path.Combine(Root, "workspace");
    public string Build => Path.Combine(Root, "build");
    public string Game => Path.Combine(Root, "game");
    public string GameData => Path.Combine(Game, "PSP_DATA");
    public string Pgd => Path.Combine(Game, "pgd");
    public string SetupDirectory => Path.Combine(Root, "setup");
    public string StateFile => Path.Combine(SetupDirectory, "install-state.json");
    public string LogFile => Path.Combine(Root, "setup.log");
    public string GameExecutable => Path.Combine(Game, Product.GameExecutable);
    public string Eboot => Path.Combine(GameData, "PSP_GAME", "SYSDIR", "EBOOT.elf");
    public string EncryptedEboot => Path.Combine(GameData, "PSP_GAME", "SYSDIR", "EBOOT.BIN");
    public string EncryptedInstallArchive => Path.Combine(GameData, "PSP_GAME", "INSDIR", "TT1MEM.DNS");
    public string InstallArchive => Path.Combine(Pgd, "PSP_GAME", "INSDIR", "TT1MEM.DNS");
    public string DiscArchive => Path.Combine(GameData, "PSP_GAME", "USRDIR", "TT1_PSP.CPK");
    // Disc files the setup unpacks into folders of the same name (CpkFolder).
    public static readonly string[] ExtractedArchives = [Product.DiscArchivePath, Product.InstallArchivePath];
    public string Icon0 => Path.Combine(GameData, "PSP_GAME", "ICON0.PNG");

    // Payload layout (see the packaging scripts).
    public string Source => Path.Combine(Workspace, "source");
    public string Toolchain => Path.Combine(Workspace, "toolchain");
    public string Dawn => Path.Combine(Workspace, "deps", "dawn");
    public string Sdl3 => Path.Combine(Workspace, "deps", "sdl3");
    public string FFmpeg => Path.Combine(Workspace, "deps", "ffmpeg");
    public string GplTools => Path.Combine(Workspace, "gpl-tools");

    static string Exe(string name) => OperatingSystem.IsWindows() ? name + ".exe" : name;

    public string Cmake => FirstExisting(Path.Combine(Workspace, "tools", "cmake", "bin", Exe("cmake")),
                                         Path.Combine(Workspace, "tools", "cmake", "CMake.app", "Contents", "bin", "cmake"))
                           ?? FindOnPath("cmake") ?? throw new FileNotFoundException("CMake is missing from the payload.");
    public string Ninja => FirstExisting(Path.Combine(Workspace, "tools", "ninja", Exe("ninja")))
                           ?? FindOnPath("ninja") ?? throw new FileNotFoundException("Ninja is missing from the payload.");
    public string PrxDecrypt => Path.Combine(GplTools, "bin", Exe("psp_prxdec"));
    public string PgdDecrypt => Path.Combine(GplTools, "bin", Exe("tt_pgd_decrypt"));

    // The C and C++ compilers: the bundled LLVM (Windows: llvm-mingw, Linux: the slim LLVM), else the system's clang
    // (macOS: the Command Line Tools).
    public (string C, string Cxx) Compilers()
    {
        string bin = Path.Combine(Toolchain, "bin");
        string? c = FirstExisting(Path.Combine(bin, Exe("clang")));
        string? cxx = FirstExisting(Path.Combine(bin, Exe("clang++")));
        if (c != null && cxx != null) return (c, cxx);
        c = FindOnPath("clang") ?? FindOnPath("cc");
        cxx = FindOnPath("clang++") ?? FindOnPath("c++");
        if (c == null || cxx == null)
            throw new FileNotFoundException(OperatingSystem.IsMacOS()
                ? "No C++ compiler found. Install the Xcode Command Line Tools (xcode-select --install) and run the setup again."
                : "No C++ compiler found in the payload or on PATH.");
        return (c, cxx);
    }

    public bool BundledToolchain => Directory.Exists(Path.Combine(Toolchain, "bin"));

    public static string DefaultInstallDirectory()
    {
        if (OperatingSystem.IsWindows())
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Programs",
                                Product.FolderName);
        string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        if (OperatingSystem.IsMacOS())
            return Path.Combine(home, "Applications", Product.FolderName);
        string data = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } xdg
            ? xdg : Path.Combine(home, ".local", "share");
        return Path.Combine(data, "time-travelers-recomp");
    }

    public static string? FirstExisting(params string[] paths) => paths.FirstOrDefault(File.Exists);

    public static string? FindOnPath(string name)
    {
        string? path = Environment.GetEnvironmentVariable("PATH");
        if (path == null) return null;
        foreach (string directory in path.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries))
        {
            string candidate = Path.Combine(directory, Exe(name));
            if (File.Exists(candidate)) return candidate;
        }
        return null;
    }

    // The architecture this binary runs as (a universal macOS binary picks its payload and target by it).
    public static string Architecture => RuntimeInformation.ProcessArchitecture switch
    {
        System.Runtime.InteropServices.Architecture.X64 => "x86_64",
        System.Runtime.InteropServices.Architecture.Arm64 => OperatingSystem.IsMacOS() ? "arm64" : "aarch64",
        var other => other.ToString().ToLowerInvariant(),
    };

    public static string Platform => OperatingSystem.IsWindows() ? "windows" : OperatingSystem.IsMacOS() ? "macos" : "linux";
}

// What install-state.json records about an installation.
sealed record InstallState(string Version, string InstalledUtc, string DiscImage, string DiscId, string DiscVersion,
                           string Platform, string Architecture, bool KeptBuildFiles);
