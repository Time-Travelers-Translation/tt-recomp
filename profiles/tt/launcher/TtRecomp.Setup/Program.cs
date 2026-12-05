using System.Diagnostics;
using System.Formats.Tar;
using System.IO.Compression;

namespace TtRecomp.Setup;

static class Program
{
    const string Usage = """
        Usage: tt-recomp-setup [command] [options]

        With no command: install (asks for the disc image) or, when already installed, start the game.

        Commands:
          install --game <image>      Install from a Time Travelers disc image (NPJH50597 v1.04; ISO, CSO or ZSO)
              --install-dir <dir>     Install folder (default: the platform's per-user programs folder)
              --keep-build-files      Keep workspace/ and build/ (the source, the toolchain and the generated C++)
              --no-shortcuts          Do not add desktop / menu entries
              --jobs <n>              Parallel compiler processes (default: from the CPU and memory)
              --launch                Start the game when the install is done
              --verbose               Show the build tools' output
          launch [--install-dir <dir>]           Start the installed game
          uninstall [--install-dir <dir>] [--yes]  Remove the installation and its shortcuts
          check-image <image> [--sha256 <path>]  Print the disc's id, version and title [and a file's SHA-256]
          unpack-cpk <archive> <folder>          Unpack a CPK (TT1_PSP.CPK, a decrypted TT1MEM.DNS) into a folder
                                                 TTNative can use in its place, as the install does
          self-test                   Check the setup binary and its payload (CI)
          test-toolchain <dir>        Unpack the payload into <dir> and build psp_recomp with it (CI)

        Packaging (release builds):
          pack-payload <dir> <out.tar.br> [--platform p] [--arch a] [--quality 0-11]
          append-payload <setup-exe> <payload.tar.br> <output-exe>
          unpack-payload <dir>

          --version, --help
        """;

    static int Main(string[] args)
    {
        try
        {
            if (args.Length == 0) return Guided();
            var options = new Options(args.Skip(1));
            switch (args[0])
            {
                case "--version":
                case "version":
                    Console.WriteLine($"{Product.SetupName} {Product.Version}");
                    return 0;
                case "--help":
                case "-h":
                case "help":
                    Console.WriteLine(Usage);
                    return 0;
                case "install":
                    return Install(options.Value("--game") ?? options.Positional(0)
                                   ?? throw new SetupException("install needs --game <disc image>"), options);
                case "launch":
                    return Launch(new Layout(options.Value("--install-dir") ?? InstalledRoot() ?? Layout.DefaultInstallDirectory()));
                case "uninstall":
                    return Uninstall(new Layout(options.Value("--install-dir") ?? InstalledRoot() ?? Layout.DefaultInstallDirectory()),
                                     options.Flag("--yes"));
                case "check-image":
                    return CheckImage(options.Positional(0) ?? throw new SetupException("check-image needs a disc image"),
                                      options.Value("--sha256"));
                case "unpack-cpk":
                    return UnpackCpk(Required(options, 0), Required(options, 1));
                case "self-test":
                    return SelfTest();
                case "test-toolchain":
                    return TestToolchain(Required(options, 0), options);
                case "pack-payload":
                    Payload.Pack(Required(options, 0), Required(options, 1), options.Value("--platform") ?? Layout.Platform,
                                 options.Value("--arch") ?? Layout.Architecture, int.Parse(options.Value("--quality") ?? "9"));
                    return 0;
                case "append-payload":
                    Payload.Append(Required(options, 0), Required(options, 1), Required(options, 2));
                    return 0;
                case "unpack-payload":
                    Payload.Unpack(Required(options, 0), count => Console.WriteLine(count));
                    return 0;
                default:
                    Console.Error.WriteLine($"Unknown command {args[0]}.\n\n{Usage}");
                    return 2;
            }
        }
        catch (Exception e) when (e is SetupException or IOException or InvalidDataException or UnauthorizedAccessException
                                      or FileNotFoundException or InvalidOperationException)
        {
            Log.Error(e.Message);
            Log.Close();
            return 1;
        }
    }

    static int UnpackCpk(string archive, string folder)
    {
        if (Directory.Exists(folder) || File.Exists(folder))
            throw new SetupException($"{folder} already exists.");
        var result = CpkFolder.Extract(archive, folder, Installer.Sha256(archive), text => Log.Progress(text));
        Log.Info($"{result.Files} files in {result.Archives} archive(s), {result.Bytes / (1024 * 1024)} MiB -> {folder}");
        return 0;
    }

    static string Required(Options options, int index) =>
        options.Positional(index) ?? throw new SetupException("missing argument; see --help");

    // The install folder when this binary is the copy in <install>/setup/.
    static string? InstalledRoot()
    {
        string? directory = Path.GetDirectoryName(Environment.ProcessPath);
        if (directory == null || Path.GetFileName(directory) != "setup") return null;
        string root = Path.GetDirectoryName(directory)!;
        return File.Exists(new Layout(root).StateFile) ? root : null;
    }

    static int Guided()
    {
        Console.WriteLine($"{Product.Name} - setup {Product.Version}");
        Console.WriteLine();
        string? installed = InstalledRoot();
        if (installed == null && Payload.Locate() == null)
        {
            var fallback = new Layout(Layout.DefaultInstallDirectory());
            if (File.Exists(fallback.GameExecutable)) installed = fallback.Root;
        }
        if (installed != null)
        {
            var layout = new Layout(installed);
            if (File.Exists(layout.GameExecutable)) return Launch(layout);
        }

        string? image = FileDialog.PickDiscImage();
        if (image == null)
        {
            Console.Write("Path to your Time Travelers disc image (ISO, CSO or ZSO): ");
            image = Console.ReadLine()?.Trim().Trim('"', '\'');
        }
        if (string.IsNullOrEmpty(image))
        {
            Console.WriteLine("No disc image given.");
            return Pause(1);
        }
        string folder = Layout.DefaultInstallDirectory();
        Console.WriteLine($"Install folder: {folder}");
        Console.Write("Press Enter to install there, or type another folder: ");
        string? answer = Console.ReadLine()?.Trim().Trim('"', '\'');
        if (!string.IsNullOrEmpty(answer)) folder = answer;
        int result;
        try
        {
            result = Install(image, new Options(["--install-dir", folder]));
        }
        catch (Exception e) when (e is SetupException or IOException or InvalidDataException or UnauthorizedAccessException
                                      or FileNotFoundException or InvalidOperationException)
        {
            Log.Error(e.Message);
            Console.WriteLine($"The log is in {new Layout(folder).LogFile}");
            Log.Close();
            return Pause(1);
        }
        if (result != 0) return Pause(result);
        Console.Write("Start the game now? [Y/n] ");
        string? start = Console.ReadLine()?.Trim();
        if (string.IsNullOrEmpty(start) || start.StartsWith('y') || start.StartsWith('Y'))
            return Launch(new Layout(folder));
        return 0;
    }

    static int Pause(int code)
    {
        if (!Console.IsInputRedirected)
        {
            Console.WriteLine("Press Enter to close.");
            Console.ReadLine();
        }
        return code;
    }

    static int Install(string image, Options options)
    {
        if (!File.Exists(image)) throw new SetupException($"{image} does not exist.");
        Log.Verbose = options.Flag("--verbose");
        var layout = new Layout(options.Value("--install-dir") ?? Layout.DefaultInstallDirectory());
        int jobs = options.Value("--jobs") is { } j ? Math.Max(1, int.Parse(j)) : Build.DefaultJobs();
        var installOptions = new InstallOptions(options.Flag("--keep-build-files"), !options.Flag("--no-shortcuts"), jobs);
        var timer = Stopwatch.StartNew();
        new Installer(layout, image, installOptions).Run();
        Log.Info($"Done in {timer.Elapsed:h\\:mm\\:ss}");
        Log.Close();
        return options.Flag("--launch") ? Launch(layout) : 0;
    }

    static int Launch(Layout layout)
    {
        if (!File.Exists(layout.GameExecutable))
            throw new SetupException($"{Product.Name} is not installed in {layout.Root}.");
        var start = new ProcessStartInfo(layout.GameExecutable) { WorkingDirectory = layout.Game, UseShellExecute = false };
        Process.Start(start);
        return 0;
    }

    static int Uninstall(Layout layout, bool yes)
    {
        if (!File.Exists(layout.StateFile) && !File.Exists(layout.GameExecutable))
            throw new SetupException($"Nothing is installed in {layout.Root}.");
        if (!yes)
        {
            Console.Write($"Remove {layout.Root} (the game, its settings and saves there)? [y/N] ");
            string? answer = Console.ReadLine()?.Trim();
            if (answer is not ("y" or "Y" or "yes")) return 1;
        }
        Shortcuts.Remove();
        // A running copy in setup/ cannot delete itself on Windows: remove everything else, then the folder if it can.
        foreach (string entry in Directory.EnumerateFileSystemEntries(layout.Root))
        {
            if (entry == layout.SetupDirectory) continue;
            if (Directory.Exists(entry)) Installer.TryDelete(entry);
            else File.Delete(entry);
        }
        try { Directory.Delete(layout.Root, recursive: true); }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            Console.WriteLine($"Removed the game; delete {layout.SetupDirectory} by hand once the setup has closed.");
            return 0;
        }
        Console.WriteLine($"Removed {layout.Root}");
        return 0;
    }

    static int CheckImage(string image, string? hashPath)
    {
        using var disc = PspImage.Open(image);
        var files = disc.ListFiles();
        var entry = files.FirstOrDefault(f => f.Path.Equals("PSP_GAME/PARAM.SFO", StringComparison.OrdinalIgnoreCase))
                    ?? throw new SetupException("No PSP_GAME/PARAM.SFO in this image.");
        var sfo = ParamSfo.Parse(disc.ReadFile(entry));
        foreach (string key in new[] { "DISC_ID", "DISC_VERSION", "TITLE", "PSP_SYSTEM_VER" })
            Console.WriteLine($"{key}={sfo.GetValueOrDefault(key, "")}");
        Console.WriteLine($"files={files.Count(f => !f.IsDirectory)} bytes={disc.TotalBytes}");
        if (hashPath != null)
        {
            var hashed = files.FirstOrDefault(f => f.Path.Equals(hashPath, StringComparison.OrdinalIgnoreCase))
                         ?? throw new SetupException($"No {hashPath} in this image.");
            using var sha = System.Security.Cryptography.IncrementalHash.CreateHash(System.Security.Cryptography.HashAlgorithmName.SHA256);
            using (var sink = new HashSink(sha)) disc.CopyFile(hashed, sink);
            Console.WriteLine($"sha256={Convert.ToHexStringLower(sha.GetHashAndReset())} {hashed.Path}");
        }
        bool match = sfo.GetValueOrDefault("DISC_ID") == Product.DiscId && sfo.GetValueOrDefault("DISC_VERSION") == Product.DiscVersion;
        if (!match)
        {
            Console.WriteLine("RESULT status=wrong-disc");
            return 3;
        }
        var eboot = files.FirstOrDefault(f => f.Path.Equals(Product.EncryptedEbootPath, StringComparison.OrdinalIgnoreCase));
        bool unmodified = eboot != null && disc.Sha256(eboot) == Product.EncryptedEbootSha256;
        Console.WriteLine(unmodified ? "RESULT status=ok" : "RESULT status=modified-image");
        return unmodified ? 0 : 3;
    }

    // CI: the payload's toolchain configures the real source tree the way an install does (without a disc there is no
    // generated code, so TTNative is skipped) and builds psp_recomp, the step that turns the player's EBOOT into C++.
    static int TestToolchain(string directory, Options options)
    {
        Log.Verbose = options.Flag("--verbose");
        var layout = new Layout(directory);
        Log.Open(layout.LogFile);
        Log.Step(1, 3, "Unpacking the payload");
        if (Directory.Exists(layout.Workspace)) Directory.Delete(layout.Workspace, recursive: true);
        Payload.Unpack(layout.Workspace, count => Log.Progress(count));
        var build = new Build(layout, options.Value("--jobs") is { } j ? int.Parse(j) : Build.DefaultJobs());
        Log.Step(2, 3, "Configuring");
        build.Configure();
        Log.Step(3, 3, "Building psp_recomp");
        build.BuildTarget("psp_recomp");
        string name = OperatingSystem.IsWindows() ? "psp_recomp.exe" : "psp_recomp";
        if (!Directory.EnumerateFiles(layout.Build, name, SearchOption.AllDirectories).Any())
            throw new SetupException("psp_recomp was not built");
        Log.Info("RESULT status=ok");
        Log.Close();
        return 0;
    }

    // CI: the binary runs, LZ4 decodes, and the payload (if any) is a readable tar with the expected layout.
    static int SelfTest()
    {
        byte[] lz4 = [0x1E, (byte)'a', 0x01, 0x00, 0x50, (byte)'b', (byte)'c', (byte)'d', (byte)'e', (byte)'f'];
        var decoded = new byte[24];
        Lz4.DecodeBlock(lz4, decoded);
        if (System.Text.Encoding.ASCII.GetString(decoded) != new string('a', 19) + "bcdef")
            throw new SetupException("self-test: LZ4 decoder");
        Console.WriteLine($"{Product.SetupName} {Product.Version} {Layout.Platform} {Layout.Architecture}");
        var located = Payload.Locate();
        if (located == null)
        {
            Console.WriteLine("payload: none");
            Console.WriteLine("RESULT status=ok");
            return 0;
        }
        using var file = File.OpenRead(located.Value.Path);
        using var slice = new SubStream(file, located.Value.Offset, located.Value.Length);
        using var brotli = new BrotliStream(slice, CompressionMode.Decompress);
        using var tar = new TarReader(brotli);
        var tops = new SortedSet<string>(StringComparer.Ordinal);
        int entries = 0;
        bool prx = false, pgd = false, source = false;
        while (tar.GetNextEntry() is { } entry)
        {
            entries++;
            tops.Add(entry.Name.Split('/')[0]);
            string name = Path.GetFileNameWithoutExtension(entry.Name);
            prx |= entry.Name.StartsWith("gpl-tools/bin/", StringComparison.Ordinal) && name == "psp_prxdec";
            pgd |= entry.Name.StartsWith("gpl-tools/bin/", StringComparison.Ordinal) && name == "tt_pgd_decrypt";
            source |= entry.Name == "source/profiles/tt/CMakeLists.txt";
            if (entry.Name.StartsWith("source/profiles/tt/generated/", StringComparison.Ordinal) && entry.Name.EndsWith(".cpp"))
                throw new SetupException($"self-test: the payload carries generated game code ({entry.Name})");
        }
        Console.WriteLine($"payload: {located.Value.Length} bytes, {entries} entries, top: {string.Join(' ', tops)}");
        if (!prx || !pgd || !source)
            throw new SetupException($"self-test: payload incomplete (psp_prxdec={prx}, tt_pgd_decrypt={pgd}, source={source})");
        Console.WriteLine("RESULT status=ok");
        return 0;
    }
}

// --name value / --flag / positional arguments.
sealed class Options
{
    readonly Dictionary<string, string?> _named = new(StringComparer.Ordinal);
    readonly List<string> _positional = [];
    static readonly HashSet<string> Flags = ["--keep-build-files", "--no-shortcuts", "--launch", "--verbose", "--yes"];

    public Options(IEnumerable<string> arguments)
    {
        using var e = arguments.GetEnumerator();
        while (e.MoveNext())
        {
            string current = e.Current;
            if (current.StartsWith("--", StringComparison.Ordinal))
            {
                if (Flags.Contains(current)) _named[current] = null;
                else _named[current] = e.MoveNext() ? e.Current : throw new SetupException($"{current} needs a value");
            }
            else _positional.Add(current);
        }
    }

    public string? Value(string name) => _named.GetValueOrDefault(name);
    public bool Flag(string name) => _named.ContainsKey(name);
    public string? Positional(int index) => index < _positional.Count ? _positional[index] : null;
}

// Feeds written bytes into a hash (check-image --sha256).
sealed class HashSink(System.Security.Cryptography.IncrementalHash hash) : Stream
{
    public override void Write(byte[] buffer, int offset, int count) => hash.AppendData(buffer, offset, count);
    public override bool CanRead => false;
    public override bool CanSeek => false;
    public override bool CanWrite => true;
    public override long Length => throw new NotSupportedException();
    public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }
    public override void Flush() { }
    public override int Read(byte[] buffer, int offset, int count) => throw new NotSupportedException();
    public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
    public override void SetLength(long value) => throw new NotSupportedException();
}
