using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace TtRecomp.Setup;

// Desktop and menu entries for TTNative.
static class Shortcuts
{
    public static void Create(Layout layout)
    {
        if (OperatingSystem.IsWindows()) CreateWindows(layout);
        else if (OperatingSystem.IsLinux()) CreateLinux(layout);
        // macOS: the setup app itself starts the game (launch), so there is nothing to add.
    }

    public static void Remove()
    {
        foreach (string path in Paths())
            if (File.Exists(path)) File.Delete(path);
    }

    static IEnumerable<string> Paths()
    {
        if (OperatingSystem.IsWindows())
        {
            yield return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), Product.FolderName + ".lnk");
            yield return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Programs), Product.FolderName + ".lnk");
        }
        else if (OperatingSystem.IsLinux())
        {
            yield return Path.Combine(ApplicationsDirectory(), "time-travelers-recomp.desktop");
        }
    }

    static void CreateWindows(Layout layout)
    {
        // WScript.Shell through PowerShell: no COM interop in the AOT binary.
        var script = new StringBuilder("$s = New-Object -ComObject WScript.Shell;");
        foreach (string link in Paths())
        {
            script.Append($"$l = $s.CreateShortcut('{Escape(link)}');");
            script.Append($"$l.TargetPath = '{Escape(layout.GameExecutable)}';");
            script.Append($"$l.WorkingDirectory = '{Escape(layout.Game)}';");
            script.Append($"$l.IconLocation = '{Escape(layout.GameExecutable)},0';");
            script.Append($"$l.Description = '{Escape(Product.Name)}';");
            script.Append("$l.Save();");
        }
        var start = new ProcessStartInfo("powershell.exe")
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true,
        };
        foreach (string argument in new[] { "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command", script.ToString() })
            start.ArgumentList.Add(argument);
        using var process = Process.Start(start)!;
        string error = process.StandardError.ReadToEnd();
        process.WaitForExit();
        if (process.ExitCode != 0) throw new IOException(error.Trim());
        Log.Info("Added desktop and Start menu shortcuts");
    }

    static string Escape(string value) => value.Replace("'", "''");

    static string ApplicationsDirectory()
    {
        string data = Environment.GetEnvironmentVariable("XDG_DATA_HOME") is { Length: > 0 } xdg
            ? xdg : Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), ".local", "share");
        return Path.Combine(data, "applications");
    }

    static void CreateLinux(Layout layout)
    {
        string desktop = Paths().First();
        Directory.CreateDirectory(Path.GetDirectoryName(desktop)!);
        string icon = File.Exists(layout.Icon0) ? layout.Icon0 : "applications-games";
        File.WriteAllText(desktop,
            "[Desktop Entry]\n" +
            "Type=Application\n" +
            $"Name={Product.Name}\n" +
            $"Exec=\"{layout.GameExecutable}\"\n" +
            $"Path={layout.Game}\n" +
            $"Icon={icon}\n" +
            "Terminal=false\n" +
            "Categories=Game;\n");
        Log.Info($"Added {desktop}");
    }
}

// The Windows open-file dialog (comdlg32), for the guided install.
static partial class FileDialog
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct OpenFileName
    {
        public int lStructSize;
        public nint hwndOwner;
        public nint hInstance;
        public nint lpstrFilter;
        public nint lpstrCustomFilter;
        public int nMaxCustFilter;
        public int nFilterIndex;
        public nint lpstrFile;
        public int nMaxFile;
        public nint lpstrFileTitle;
        public int nMaxFileTitle;
        public nint lpstrInitialDir;
        public nint lpstrTitle;
        public int Flags;
        public short nFileOffset;
        public short nFileExtension;
        public nint lpstrDefExt;
        public nint lCustData;
        public nint lpfnHook;
        public nint lpTemplateName;
        public nint pvReserved;
        public int dwReserved;
        public int FlagsEx;
    }

    [LibraryImport("comdlg32.dll", EntryPoint = "GetOpenFileNameW", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static partial bool GetOpenFileName(ref OpenFileName ofn);

    [LibraryImport("kernel32.dll")]
    private static partial nint GetConsoleWindow();

    public static string? PickDiscImage()
    {
        if (!OperatingSystem.IsWindows()) return null;
        const int MaxPath = 32768;
        nint filter = Marshal.StringToHGlobalUni("PSP disc images (*.iso;*.cso;*.zso)\0*.iso;*.cso;*.zso\0All files (*.*)\0*.*\0\0");
        nint title = Marshal.StringToHGlobalUni("Select your Time Travelers disc image");
        nint file = Marshal.AllocHGlobal(MaxPath * 2);
        try
        {
            Marshal.WriteInt16(file, 0);
            var ofn = new OpenFileName
            {
                lStructSize = Marshal.SizeOf<OpenFileName>(),
                hwndOwner = GetConsoleWindow(),
                lpstrFilter = filter,
                lpstrFile = file,
                nMaxFile = MaxPath,
                lpstrTitle = title,
                // OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_EXPLORER
                Flags = 0x1000 | 0x800 | 0x4 | 0x80000,
            };
            return GetOpenFileName(ref ofn) ? Marshal.PtrToStringUni(file) : null;
        }
        finally
        {
            Marshal.FreeHGlobal(filter);
            Marshal.FreeHGlobal(title);
            Marshal.FreeHGlobal(file);
        }
    }
}
