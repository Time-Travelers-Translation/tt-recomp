using System.Diagnostics;
using System.Text.RegularExpressions;

namespace TtRecomp.Setup;

// The setup's log: everything goes to setup.log, the console gets the step lines and a one-line progress.
static class Log
{
    static StreamWriter? _file;
    static readonly Lock Gate = new();
    public static bool Verbose { get; set; }

    public static void Open(string path)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        _file = new StreamWriter(path, append: false) { AutoFlush = true };
        File($"{Product.Name} setup {Product.Version} ({Layout.Platform} {Layout.Architecture}) {DateTime.Now:O}");
    }

    public static void Close()
    {
        _file?.Dispose();
        _file = null;
    }

    public static void File(string line)
    {
        lock (Gate) _file?.WriteLine(line);
    }

    public static void Step(int number, int total, string text)
    {
        EndProgress();
        string line = $"[{number}/{total}] {text}";
        Console.WriteLine(line);
        File(line);
    }

    public static void Info(string text)
    {
        EndProgress();
        Console.WriteLine("      " + text);
        File("      " + text);
    }

    public static void Error(string text)
    {
        EndProgress();
        Console.Error.WriteLine("error: " + text);
        File("error: " + text);
    }

    static bool _progressShown;

    public static void Progress(string text)
    {
        if (Console.IsOutputRedirected) return;
        int width = Math.Max(20, SafeWindowWidth() - 1);
        string line = "      " + text;
        if (line.Length > width) line = line[..(width - 1)] + "~";
        Console.Write("\r" + line.PadRight(width));
        _progressShown = true;
    }

    public static void EndProgress()
    {
        if (!_progressShown) return;
        Console.Write("\r" + new string(' ', Math.Max(20, SafeWindowWidth() - 1)) + "\r");
        _progressShown = false;
    }

    static int SafeWindowWidth()
    {
        try { return Console.WindowWidth; } catch (IOException) { return 100; }
    }
}

// Runs a tool of the build and keeps its output in the log.
static partial class Runner
{
    [GeneratedRegex(@"^\[(\d+)/(\d+)\]\s*(.*)$")]
    private static partial Regex NinjaProgress();

    public sealed record Result(int ExitCode, List<string> Output);

    public static Result Run(string program, IEnumerable<string> arguments, string? workingDirectory = null,
                             IDictionary<string, string>? environment = null, bool ninjaProgress = false)
    {
        var start = new ProcessStartInfo(program)
        {
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
            WorkingDirectory = workingDirectory ?? Environment.CurrentDirectory,
        };
        foreach (string argument in arguments) start.ArgumentList.Add(argument);
        if (environment != null)
            foreach (var (key, value) in environment) start.Environment[key] = value;
        Log.File("$ " + Quote(program) + " " + string.Join(' ', start.ArgumentList.Select(Quote)));

        var output = new List<string>();
        var gate = new Lock();
        using var process = new Process { StartInfo = start };
        void OnLine(string? line)
        {
            if (line == null) return;
            lock (gate)
            {
                output.Add(line);
                if (output.Count > 4000) output.RemoveRange(0, 1000);
            }
            Log.File(line);
            var match = ninjaProgress ? NinjaProgress().Match(line) : Match.Empty;
            if (match.Success)
                Log.Progress($"{match.Groups[1].Value}/{match.Groups[2].Value} {match.Groups[3].Value}");
            else if (Log.Verbose)
            {
                Log.EndProgress();
                Console.WriteLine("      " + line);
            }
        }
        process.OutputDataReceived += (_, e) => OnLine(e.Data);
        process.ErrorDataReceived += (_, e) => OnLine(e.Data);
        process.Start();
        process.BeginOutputReadLine();
        process.BeginErrorReadLine();
        process.WaitForExit();
        Log.EndProgress();
        Log.File($"(exit {process.ExitCode})");
        return new Result(process.ExitCode, output);
    }

    // Runs it and throws with the end of its output when it fails.
    public static List<string> Check(string what, string program, IEnumerable<string> arguments,
                                     string? workingDirectory = null, IDictionary<string, string>? environment = null,
                                     bool ninjaProgress = false)
    {
        var result = Run(program, arguments, workingDirectory, environment, ninjaProgress);
        if (result.ExitCode == 0) return result.Output;
        var tail = result.Output.Where(l => !string.IsNullOrWhiteSpace(l)).TakeLast(30);
        throw new SetupException($"{what} failed (exit code {result.ExitCode}):\n" + string.Join('\n', tail));
    }

    static string Quote(string value) =>
        value.Length > 0 && value.IndexOfAny([' ', '"', '\t']) < 0 ? value : "\"" + value.Replace("\"", "\\\"") + "\"";
}

sealed class SetupException(string message) : Exception(message);
