using System.Security.Cryptography;
using System.Text.Json;

namespace TtRecomp.Setup;

// The install: check the disc, unpack the payload, extract and decrypt the game files, unpack the game's CPK archives
// into folders, generate the game's C++, build TTNative, put it in place.
sealed class Installer(Layout layout, string image, InstallOptions options)
{
    const int Steps = 9;

    bool _unlocked;
    // SHA-256 of the disc's TT1_PSP.CPK and TT1MEM.DNS, recorded in the folders they are extracted to.
    readonly Dictionary<string, string> _archiveHashes = new(StringComparer.OrdinalIgnoreCase);
    public void Run()
    {
        using (var disc = PspImage.Open(image))
        {
            // Read the disc before anything is created, so a wrong file leaves no install folder behind.
            var files = disc.ListFiles();
            Directory.CreateDirectory(layout.Root);
            Log.Open(layout.LogFile);
            Log.File($"install {image} -> {layout.Root}");
            Log.Step(1, Steps, "Checking the disc image");
            _unlocked = PatchLock.IsUnlocked(layout);
            CheckDisc(disc, files);
            Log.Step(2, Steps, "Unpacking the build tools");
            UnpackPayload();
            Log.Step(3, Steps, "Copying the game files from the disc");
            ExtractGame(disc, files);
        }
        Log.Step(4, Steps, "Decrypting EBOOT.BIN");
        DecryptEboot();
        Log.Step(5, Steps, "Decrypting TT1MEM.DNS");
        DecryptInstallArchive();
        Log.Step(6, Steps, "Unpacking TT1_PSP.CPK and TT1MEM.DNS into folders");
        ExtractArchives();
        var build = new Build(layout, options.Jobs);
        Log.Step(7, Steps, "Translating the game's code to C++ (psp_recomp)");
        build.Configure();
        build.Generate();
        Log.Step(8, Steps, "Compiling and linking TTNative (this takes a while)");
        build.Configure();
        build.BuildGame();
        Log.Step(9, Steps, "Installing");
        InstallGame(build);
        Log.Info($"Installed to {layout.Game}");
    }

    void CheckDisc(PspImage disc, List<PspImage.Entry> files)
    {
        var sfoEntry = files.FirstOrDefault(f => f.Path.Equals("PSP_GAME/PARAM.SFO", StringComparison.OrdinalIgnoreCase))
                       ?? throw new SetupException("This image has no PSP_GAME/PARAM.SFO; it is not a PSP game disc.");
        var sfo = ParamSfo.Parse(disc.ReadFile(sfoEntry));
        string id = sfo.GetValueOrDefault("DISC_ID", "?");
        string version = sfo.GetValueOrDefault("DISC_VERSION", "?");
        string title = sfo.GetValueOrDefault("TITLE", "");
        Log.Info($"{id} v{version} {title}");
        if (id != Product.DiscId)
            throw new SetupException($"This is {id}, not Time Travelers ({Product.DiscId}).");
        if (_unlocked) return;
        if (version != Product.DiscVersion)
            throw new SetupException($"This is version {version} of the disc; the recompilation needs {Product.DiscVersion}.");
        var eboot = files.FirstOrDefault(f => f.Path.Equals(Product.EncryptedEbootPath, StringComparison.OrdinalIgnoreCase))
                    ?? throw new SetupException($"This image has no {Product.EncryptedEbootPath}.");
        string hash = disc.Sha256(eboot);
        if (hash != Product.EncryptedEbootSha256)
            throw new SetupException(
                $"This image's {Product.EncryptedEbootPath} is not the one on the {Product.DiscId} v{Product.DiscVersion} disc " +
                $"(SHA-256 {hash}, expected {Product.EncryptedEbootSha256}). The image was modified, for example by a " +
                "translation patch; use an unmodified dump of the disc.");
    }

    void UnpackPayload()
    {
        var located = Payload.Locate();
        var present = Payload.ReadManifest(layout.Workspace);
        if (located == null)
        {
            if (present == null)
                throw new SetupException("This setup carries no payload and the install folder has no workspace.");
            Log.Info($"Using the workspace already in {layout.Workspace}");
            return;
        }
        if (present != null && present.Version == Product.Version && Directory.Exists(layout.Source))
        {
            Log.Info("The workspace is already unpacked");
            return;
        }
        if (Directory.Exists(layout.Workspace)) Directory.Delete(layout.Workspace, recursive: true);
        Payload.Unpack(layout.Workspace, count => Log.Progress(count));
    }

    void ExtractGame(PspImage disc, List<PspImage.Entry> files)
    {
        var game = files.Where(f => f.Path.StartsWith("PSP_GAME/", StringComparison.OrdinalIgnoreCase)).ToList();
        long total = game.Where(f => !f.IsDirectory).Sum(f => f.Size);
        long done = 0;
        foreach (var entry in game)
        {
            string target = Path.Combine(layout.GameData, entry.Path.Replace('/', Path.DirectorySeparatorChar));
            if (entry.IsDirectory)
            {
                Directory.CreateDirectory(target);
                continue;
            }
            Directory.CreateDirectory(Path.GetDirectoryName(target)!);
            if (Layout.ExtractedArchives.Contains(entry.Path, StringComparer.OrdinalIgnoreCase))
            {
                // TT1_PSP.CPK and TT1MEM.DNS become folders of the same name (step 6). A folder from an earlier run is
                // kept when it was extracted from these bytes; anything else at that path is replaced.
                string hash = disc.Sha256(entry);
                _archiveHashes[entry.Path] = hash;
                if (Directory.Exists(target))
                {
                    if (CpkFolder.IsExtractedFrom(target, hash))
                    {
                        done += entry.Size;
                        continue;
                    }
                    Directory.Delete(target, recursive: true);
                }
            }
            // Keep a file from an earlier run only when its bytes are the disc's: a patched image of the same disc has
            // files of the same size with other content.
            if (disc.SameAs(entry, target))
            {
                done += entry.Size;
                continue;
            }
            string partial = target + ".part";
            using (var output = File.Create(partial))
                disc.CopyFile(entry, output, n =>
                {
                    done += n;
                    Log.Progress($"{done * 100 / Math.Max(1, total)}%  {entry.Path}");
                });
            File.Move(partial, target, overwrite: true);
            File.SetLastWriteTimeUtc(target, entry.Modified);
        }
        Log.Info($"{game.Count(f => !f.IsDirectory)} files, {total / (1024 * 1024)} MiB");
    }

    void DecryptEboot()
    {
        if (_unlocked)
        {
            if (StartsWith(layout.EncryptedEboot, [0x7F, (byte)'E', (byte)'L', (byte)'F']))
                File.Copy(layout.EncryptedEboot, layout.Eboot, overwrite: true);
            else
                Runner.Check("Decrypting EBOOT.BIN", layout.PrxDecrypt, [layout.EncryptedEboot, layout.Eboot]);
            return;
        }
        if (File.Exists(layout.Eboot) && Sha256(layout.Eboot) == Product.EbootSha256)
        {
            Log.Info("EBOOT.elf is already decrypted");
            return;
        }
        Runner.Check("Decrypting EBOOT.BIN", layout.PrxDecrypt, [layout.EncryptedEboot, layout.Eboot]);
        string hash = Sha256(layout.Eboot);
        if (hash != Product.EbootSha256)
            throw new SetupException($"The decrypted EBOOT does not match v{Product.DiscVersion} " +
                                     $"(SHA-256 {hash}, expected {Product.EbootSha256}).");
    }

    void DecryptInstallArchive()
    {
        if (Directory.Exists(layout.EncryptedInstallArchive))
        {
            Log.Info("TT1MEM.DNS is already unpacked");
            return;
        }
        if (_unlocked)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(layout.InstallArchive)!);
            if (StartsWith(layout.EncryptedInstallArchive, [0, (byte)'P', (byte)'G', (byte)'D']))
                Runner.Check("Decrypting TT1MEM.DNS", layout.PgdDecrypt, [layout.EncryptedInstallArchive, layout.InstallArchive]);
            else
                File.Copy(layout.EncryptedInstallArchive, layout.InstallArchive, overwrite: true);
            return;
        }
        if (File.Exists(layout.InstallArchive) && new FileInfo(layout.InstallArchive).Length == Product.InstallArchiveSize
            && Sha256(layout.InstallArchive) == Product.InstallArchiveSha256)
        {
            Log.Info("TT1MEM.DNS is already decrypted");
            return;
        }
        Directory.CreateDirectory(Path.GetDirectoryName(layout.InstallArchive)!);
        Runner.Check("Decrypting TT1MEM.DNS", layout.PgdDecrypt, [layout.EncryptedInstallArchive, layout.InstallArchive]);
        long size = new FileInfo(layout.InstallArchive).Length;
        string hash = Sha256(layout.InstallArchive);
        if (size != Product.InstallArchiveSize || hash != Product.InstallArchiveSha256)
            throw new SetupException($"The decrypted TT1MEM.DNS does not match (size {size}, SHA-256 {hash}).");
    }

    // TT1_PSP.CPK and the decrypted TT1MEM.DNS (with the chapter CPKs inside it) become folders of the same name in
    // PSP_DATA, for modding; TTNative serves each folder to the game as the archive. The archive files are removed.
    void ExtractArchives()
    {
        Unpack(layout.DiscArchive, layout.DiscArchive, Product.DiscArchivePath);
        Unpack(layout.InstallArchive, layout.EncryptedInstallArchive, Product.InstallArchivePath);
        TryDelete(layout.Pgd);
    }

    void Unpack(string source, string target, string discPath)
    {
        string name = Path.GetFileName(target);
        if (Directory.Exists(target))
        {
            Log.Info($"{name} is already unpacked");
            return;
        }
        if (!_archiveHashes.TryGetValue(discPath, out string? hash))
            throw new SetupException($"The disc image has no {discPath}.");
        string partial = target + ".unpacking";
        if (Directory.Exists(partial)) Directory.Delete(partial, recursive: true);
        var result = CpkFolder.Extract(source, partial, hash, text => Log.Progress(text));
        // The folder takes the archive's place: the disc file (encrypted, for TT1MEM.DNS) and the decrypted copy go.
        File.Delete(target);
        if (!source.Equals(target, StringComparison.Ordinal)) File.Delete(source);
        Directory.Move(partial, target);
        Log.Info($"{name}: {result.Files} files" + (result.Archives > 1 ? $" ({result.Archives - 1} CPKs inside unpacked too)" : "")
                 + $", {result.Bytes / (1024 * 1024)} MiB");
    }

    void InstallGame(Build build)
    {
        Directory.CreateDirectory(layout.Game);
        foreach (string file in Directory.EnumerateFiles(build.OutputDirectory))
        {
            string name = Path.GetFileName(file);
            if (!IsRuntimeFile(name)) continue;
            string target = Path.Combine(layout.Game, name);
            // Keep the player's settings on a reinstall.
            if (name.Equals("TTNative.ini", StringComparison.OrdinalIgnoreCase) && File.Exists(target)) continue;
            File.Copy(file, target, overwrite: true);
            if (!OperatingSystem.IsWindows())
                File.SetUnixFileMode(target, File.GetUnixFileMode(file));
        }
        if (!File.Exists(layout.GameExecutable))
            throw new SetupException($"The build produced no {Product.GameExecutable}.");

        Directory.CreateDirectory(layout.SetupDirectory);
        if (Environment.ProcessPath is { } self && Payload.Locate() is { } located && located.Path == self)
        {
            // A small copy of the setup (without the payload) for launch, repair and uninstall.
            CopyWithoutPayload(self, Path.Combine(layout.SetupDirectory, Path.GetFileName(self)), located.Offset);
        }
        else if (Environment.ProcessPath is { } plain && !plain.StartsWith(layout.Root, StringComparison.Ordinal))
            File.Copy(plain, Path.Combine(layout.SetupDirectory, Path.GetFileName(plain)), overwrite: true);

        var state = new InstallState(Product.Version, DateTime.UtcNow.ToString("O"), Path.GetFullPath(image), Product.DiscId,
                                     Product.DiscVersion, Layout.Platform, Layout.Architecture, options.KeepBuildFiles);
        File.WriteAllText(layout.StateFile, JsonSerializer.Serialize(state, PayloadJson.Default.InstallState));

        if (options.Shortcuts)
        {
            try { Shortcuts.Create(layout); }
            catch (Exception e) { Log.Info($"No shortcuts: {e.Message}"); }
        }
        if (!options.KeepBuildFiles)
        {
            Log.Info("Removing the build files");
            TryDelete(layout.Build);
            TryDelete(layout.Workspace);
        }
    }

    static bool IsRuntimeFile(string name)
    {
        string extension = Path.GetExtension(name).ToLowerInvariant();
        if (name.StartsWith(Path.GetFileNameWithoutExtension(Product.GameExecutable), StringComparison.Ordinal)
            && (extension is ".exe" or "" or ".ini")) return true;
        if (extension is ".dll" or ".dylib" or ".txt") return true;
        if (name.StartsWith("COPYING", StringComparison.Ordinal)) return true;   // FFmpeg's LGPL notice
        return name.Contains(".so", StringComparison.Ordinal);
    }

    static void CopyWithoutPayload(string source, string target, long length)
    {
        using var input = File.OpenRead(source);
        using var output = File.Create(target);
        var buffer = new byte[1 << 20];
        long left = length;
        while (left > 0)
        {
            int read = input.Read(buffer, 0, (int)Math.Min(buffer.Length, left));
            if (read <= 0) break;
            output.Write(buffer, 0, read);
            left -= read;
        }
    }

    public static void TryDelete(string directory)
    {
        try
        {
            if (Directory.Exists(directory)) Directory.Delete(directory, recursive: true);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            Log.Info($"Could not remove {directory}: {e.Message}");
        }
    }

    static bool StartsWith(string path, ReadOnlySpan<byte> magic)
    {
        using var stream = File.OpenRead(path);
        Span<byte> head = stackalloc byte[magic.Length];
        return stream.Read(head) == magic.Length && head.SequenceEqual(magic);
    }

    public static string Sha256(string path)
    {
        using var stream = File.OpenRead(path);
        return Convert.ToHexStringLower(SHA256.HashData(stream));
    }
}

sealed record InstallOptions(bool KeepBuildFiles, bool Shortcuts, int Jobs);

// The CMake build inside the workspace.
sealed class Build(Layout layout, int jobs)
{
    public string OutputDirectory => Path.Combine(layout.Build, "bin", "Release");

    public void Configure()
    {
        var (c, cxx) = layout.Compilers();
        var arguments = new List<string>
        {
            "-G", "Ninja", "-S", layout.Source, "-B", layout.Build,
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_MAKE_PROGRAM=" + Slash(layout.Ninja),
            "-DCMAKE_C_COMPILER=" + Slash(c),
            "-DCMAKE_CXX_COMPILER=" + Slash(cxx),
            "-DPSPRECOMP_PROFILE=tt",
            "-DPSPRECOMP_BUILD_TESTS=OFF",
            "-DPSPRECOMP_BUILD_PROFILE_TESTS=OFF",
            "-DFETCHCONTENT_FULLY_DISCONNECTED=ON",
            "-DFETCHCONTENT_SOURCE_DIR_TT_DAWN=" + Slash(layout.Dawn),
            "-DTT_EBOOT=" + Slash(layout.Eboot),
            "-DTT_ICON0=" + Slash(layout.Icon0),
            // The installed TTNative.ini: native internal resolution (1x) and the FPS counter shown.
            "-DTT_PLAYER_CONFIG=ON",
        };
        if (layout.BundledToolchain)
        {
            string bin = Path.Combine(layout.Toolchain, "bin");
            string Tool(string name) => Slash(Path.Combine(bin, OperatingSystem.IsWindows() ? name + ".exe" : name));
            arguments.Add("-DCMAKE_AR=" + Tool("llvm-ar"));
            arguments.Add("-DCMAKE_RANLIB=" + Tool("llvm-ranlib"));
            if (OperatingSystem.IsLinux())
            {
                arguments.Add("-DCMAKE_EXE_LINKER_FLAGS=-fuse-ld=lld");
                arguments.Add("-DCMAKE_SHARED_LINKER_FLAGS=-fuse-ld=lld");
            }
        }
        // SDL3: a source tree is built with the game, an installed prefix (Linux, macOS payloads) is found by CMake.
        if (File.Exists(Path.Combine(layout.Sdl3, "CMakeLists.txt")))
            arguments.Add("-DFETCHCONTENT_SOURCE_DIR_TT_SDL3=" + Slash(layout.Sdl3));
        else
        {
            arguments.Add("-DTT_SDL3_PROVIDER=system");
            arguments.Add("-DCMAKE_PREFIX_PATH=" + Slash(layout.Sdl3));
        }
        if (Directory.Exists(layout.FFmpeg))
            arguments.Add("-DTT_FFMPEG_DIR=" + Slash(layout.FFmpeg));
        if (OperatingSystem.IsMacOS())
            arguments.Add("-DCMAKE_OSX_ARCHITECTURES=" + Layout.Architecture);
        Runner.Check("Configuring the build", layout.Cmake, arguments, environment: Environment());
    }

    public void Generate() => BuildTarget("tt_generate", "psp_recomp");

    public void BuildGame() => BuildTarget("TTNative", "Building TTNative");

    public void BuildTarget(string target, string? what = null) =>
        Runner.Check(what ?? $"Building {target}", layout.Cmake,
                     ["--build", layout.Build, "--target", target, "--parallel", jobs.ToString()],
                     environment: Environment(), ninjaProgress: true);

    Dictionary<string, string> Environment()
    {
        // The bundled toolchain first on PATH (llvm-mingw's clang finds its own linker and libraries there).
        var environment = new Dictionary<string, string>();
        if (layout.BundledToolchain)
        {
            string path = System.Environment.GetEnvironmentVariable("PATH") ?? "";
            environment["PATH"] = Path.Combine(layout.Toolchain, "bin") + Path.PathSeparator + path;
        }
        return environment;
    }

    static string Slash(string path) => path.Replace('\\', '/');

    public static int DefaultJobs()
    {
        // The generated units are large: about 1.5 GiB of memory per compiler process at the peak.
        long memory = GC.GetGCMemoryInfo().TotalAvailableMemoryBytes;
        int byMemory = (int)Math.Max(1, memory / (1536L * 1024 * 1024));
        return Math.Max(1, Math.Min(System.Environment.ProcessorCount, byMemory));
    }
}
