using System.Formats.Tar;
using System.IO.Compression;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace TtRecomp.Setup;

// The setup's payload: the toolchain, CMake, Ninja, the source tree, the prebuilt dependencies and the decryption
// helpers, as one tar archive compressed with Brotli (both built into .NET, so players need no tool to unpack it).
//
// Windows: appended to tt-recomp-setup.exe, found through a 24-byte trailer ("TTPAYLD1", u64 offset, u64 length).
// Linux and macOS: payload.tar.br beside the setup binary (inside the AppImage / the app bundle / after the .run's
// header). The payload carries no game data and no game code (generated/ is made on the player's machine).
static class Payload
{
    static readonly byte[] TrailerMagic = "TTPAYLD1"u8.ToArray();
    const int TrailerSize = 24;
    public const string FileName = "payload.tar.br";
    public const string ManifestName = "payload-manifest.json";

    public sealed record Manifest(string Version, string Platform, string Architecture, string CreatedUtc);

    // Finds the payload: appended to this executable, or payload.tar.br next to it.
    public static (string Path, long Offset, long Length)? Locate()
    {
        string? self = Environment.ProcessPath;
        if (self == null) return null;
        using (var stream = File.OpenRead(self))
        {
            if (stream.Length > TrailerSize)
            {
                stream.Position = stream.Length - TrailerSize;
                Span<byte> trailer = stackalloc byte[TrailerSize];
                stream.ReadExactly(trailer);
                if (trailer[..8].SequenceEqual(TrailerMagic))
                {
                    long offset = BitConverter.ToInt64(trailer[8..16]);
                    long length = BitConverter.ToInt64(trailer[16..24]);
                    if (offset > 0 && length > 0 && offset + length <= stream.Length - TrailerSize)
                        return (self, offset, length);
                }
            }
        }
        // Beside the binary: payload-<arch>.tar.br (the universal macOS app carries one per architecture), else
        // payload.tar.br; in a macOS bundle also Contents/Resources.
        string directory = Path.GetDirectoryName(self) ?? ".";
        foreach (string folder in new[] { directory, Path.Combine(directory, "..", "Resources") })
        {
            foreach (string name in new[] { $"payload-{Layout.Architecture}.tar.br", FileName })
            {
                string beside = Path.GetFullPath(Path.Combine(folder, name));
                if (File.Exists(beside)) return (beside, 0, new FileInfo(beside).Length);
            }
        }
        string? fromEnvironment = Environment.GetEnvironmentVariable("TT_RECOMP_PAYLOAD");
        if (fromEnvironment != null && File.Exists(fromEnvironment))
            return (fromEnvironment, 0, new FileInfo(fromEnvironment).Length);
        return null;
    }

    public static void Unpack(string destination, Action<string>? report = null)
    {
        var located = Locate() ?? throw new InvalidOperationException(
            "This setup carries no payload (no appended archive and no payload.tar.br beside it).");
        Directory.CreateDirectory(destination);
        using var file = File.OpenRead(located.Path);
        using var slice = new SubStream(file, located.Offset, located.Length);
        using var brotli = new BrotliStream(slice, CompressionMode.Decompress);
        using var tar = new TarReader(brotli);
        string root = Path.GetFullPath(destination);
        int files = 0;
        while (tar.GetNextEntry() is { } entry)
        {
            string target = Path.GetFullPath(Path.Combine(root, entry.Name));
            if (!target.StartsWith(root, StringComparison.Ordinal))
                throw new InvalidDataException($"Payload entry escapes the destination: {entry.Name}");
            switch (entry.EntryType)
            {
                case TarEntryType.Directory:
                    Directory.CreateDirectory(target);
                    break;
                case TarEntryType.SymbolicLink:
                    Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                    if (File.Exists(target) || Directory.Exists(target)) File.Delete(target);
                    File.CreateSymbolicLink(target, entry.LinkName);
                    break;
                case TarEntryType.RegularFile:
                case TarEntryType.V7RegularFile:
                    Directory.CreateDirectory(Path.GetDirectoryName(target)!);
                    entry.ExtractToFile(target, overwrite: true);
                    if (!OperatingSystem.IsWindows() && (entry.Mode & UnixFileMode.UserExecute) != 0)
                        File.SetUnixFileMode(target, entry.Mode);
                    if (++files % 500 == 0) report?.Invoke($"{files} files");
                    break;
            }
        }
        report?.Invoke($"{files} files");
    }

    public static Manifest? ReadManifest(string workspace)
    {
        string path = Path.Combine(workspace, ManifestName);
        if (!File.Exists(path)) return null;
        return JsonSerializer.Deserialize(File.ReadAllText(path), PayloadJson.Default.Manifest);
    }

    // Packaging: tar + Brotli of a staged directory (files in sorted order, so a rebuild gives the same bytes).
    public static void Pack(string sourceDirectory, string output, string platform, string architecture, int quality)
    {
        var manifest = new Manifest(Product.Version, platform, architecture, DateTime.UtcNow.ToString("O"));
        File.WriteAllText(Path.Combine(sourceDirectory, ManifestName),
                          JsonSerializer.Serialize(manifest, PayloadJson.Default.Manifest));
        using var file = File.Create(output);
        using var encoder = new BrotliCompressionStream(file, quality);
        using (var tar = new TarWriter(encoder, TarEntryFormat.Pax, leaveOpen: true))
        {
            string root = Path.GetFullPath(sourceDirectory);
            foreach (string path in Directory.EnumerateFileSystemEntries(root, "*", SearchOption.AllDirectories)
                         .OrderBy(p => p, StringComparer.Ordinal))
            {
                string name = Path.GetRelativePath(root, path).Replace('\\', '/');
                var info = new FileInfo(path);
                if (info.LinkTarget != null)
                {
                    tar.WriteEntry(new PaxTarEntry(TarEntryType.SymbolicLink, name) { LinkName = info.LinkTarget });
                    continue;
                }
                if (Directory.Exists(path))
                {
                    tar.WriteEntry(new PaxTarEntry(TarEntryType.Directory, name + "/"));
                    continue;
                }
                tar.WriteEntry(path, name);
            }
        }
    }

    public static void Append(string executable, string payload, string output)
    {
        File.Copy(executable, output, overwrite: true);
        using var stream = new FileStream(output, FileMode.Append, FileAccess.Write);
        long offset = stream.Position;
        using (var source = File.OpenRead(payload)) source.CopyTo(stream);
        long length = stream.Position - offset;
        stream.Write(TrailerMagic);
        stream.Write(BitConverter.GetBytes(offset));
        stream.Write(BitConverter.GetBytes(length));
    }
}

// Brotli at an explicit quality (BrotliStream only exposes Optimal/Fastest/SmallestSize).
sealed class BrotliCompressionStream : Stream
{
    readonly Stream _inner;
    BrotliEncoder _encoder;
    readonly byte[] _output = new byte[1 << 20];

    public BrotliCompressionStream(Stream inner, int quality)
    {
        _inner = inner;
        _encoder = new BrotliEncoder(Math.Clamp(quality, 0, 11), 24);
    }

    public override void Write(byte[] buffer, int offset, int count) => Write(buffer.AsSpan(offset, count));

    public override void Write(ReadOnlySpan<byte> buffer)
    {
        while (!buffer.IsEmpty)
        {
            var status = _encoder.Compress(buffer, _output, out int consumed, out int written, isFinalBlock: false);
            if (status == System.Buffers.OperationStatus.InvalidData) throw new IOException("Brotli compression failed");
            _inner.Write(_output, 0, written);
            buffer = buffer[consumed..];
        }
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            System.Buffers.OperationStatus status;
            do
            {
                status = _encoder.Compress(ReadOnlySpan<byte>.Empty, _output, out _, out int written, isFinalBlock: true);
                _inner.Write(_output, 0, written);
            } while (status == System.Buffers.OperationStatus.DestinationTooSmall);
            _encoder.Dispose();
        }
        base.Dispose(disposing);
    }

    public override void Flush() => _inner.Flush();
    public override bool CanRead => false;
    public override bool CanSeek => false;
    public override bool CanWrite => true;
    public override long Length => throw new NotSupportedException();
    public override long Position { get => throw new NotSupportedException(); set => throw new NotSupportedException(); }
    public override int Read(byte[] buffer, int offset, int count) => throw new NotSupportedException();
    public override long Seek(long offset, SeekOrigin origin) => throw new NotSupportedException();
    public override void SetLength(long value) => throw new NotSupportedException();
}

// A read-only window onto part of a stream (the payload appended to the executable).
sealed class SubStream(Stream inner, long offset, long length) : Stream
{
    long _position;

    public override int Read(byte[] buffer, int index, int count)
    {
        long left = length - _position;
        if (left <= 0) return 0;
        inner.Position = offset + _position;
        int read = inner.Read(buffer, index, (int)Math.Min(count, left));
        _position += read;
        return read;
    }

    public override bool CanRead => true;
    public override bool CanSeek => false;
    public override bool CanWrite => false;
    public override long Length => length;
    public override long Position { get => _position; set => throw new NotSupportedException(); }
    public override void Flush() { }
    public override long Seek(long o, SeekOrigin origin) => throw new NotSupportedException();
    public override void SetLength(long value) => throw new NotSupportedException();
    public override void Write(byte[] buffer, int index, int count) => throw new NotSupportedException();
}

[JsonSerializable(typeof(Payload.Manifest))]
[JsonSerializable(typeof(InstallState))]
[JsonSourceGenerationOptions(WriteIndented = true)]
partial class PayloadJson : JsonSerializerContext;
