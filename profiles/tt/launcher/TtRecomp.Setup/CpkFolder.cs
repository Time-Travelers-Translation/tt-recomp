using System.Buffers.Binary;
using System.Globalization;
using System.Security.Cryptography;
using System.Text;

namespace TtRecomp.Setup;

// Turns a CRI CPK archive (TT1_PSP.CPK, the decrypted TT1MEM.DNS and the chapter CPKs inside it) into a folder of the
// same name holding its files, for modding. TTNative serves such a folder to the game as the archive again: it builds the
// CPK header and TOC from the files it finds there (host/tt_cpk_folder.cpp). CRILAYLA-compressed entries are stored
// decompressed; a CPK inside the archive becomes a folder of its own.
//
// Each folder holds a manifest, _cpk.tsv, beside its psp/ tree: the archive's header values that are not derived from
// the files, and one row per TOC row in the archive's content order with its ID and path. TTNative keeps the IDs, the
// order and the repeated rows: the chapter CPKs list one path up to 15 times under different IDs, all on one copy of
// the data (vault entities/formats/cri-cpk).
//
// The CPK layout (vault entities/formats/cri-cpk): chunks "CPK " (header @UTF table at 0x10), "TOC " at TocOffset,
// optional "ETOC"; TOC rows DirName, FileName, FileSize, ExtractSize, FileOffset (from TocOffset), ID.
static class CpkFolder
{
    public const string ManifestName = "_cpk.tsv";
    const int FormatVersion = 1;

    public sealed record Result(int Files, int Archives, long Bytes);

    // Extracts <archive> into <folder> (which must not exist) and writes the manifests. sourceSha256 is recorded in the
    // top-level manifest so a later setup run can tell whether the folder came from the same disc file.
    public static Result Extract(string archive, string folder, string sourceSha256, Action<string>? progress = null)
    {
        using var input = File.OpenHandle(archive, FileMode.Open, FileAccess.Read, FileShare.Read, FileOptions.RandomAccess);
        long length = RandomAccess.GetLength(input);
        var counter = new Counter(progress);
        ExtractArchive(input, 0, length, folder, sourceSha256, counter);
        return new Result(counter.Files, counter.Archives, counter.Bytes);
    }

    // True when <folder> is a finished extraction of the archive whose bytes hash to sourceSha256.
    public static bool IsExtractedFrom(string folder, string sourceSha256)
    {
        string manifest = Path.Combine(folder, ManifestName);
        if (!File.Exists(manifest)) return false;
        foreach (string line in File.ReadLines(manifest))
        {
            string[] fields = line.Split('\t');
            if (fields.Length == 2 && fields[0] == "source-sha256")
                return fields[1].Equals(sourceSha256, StringComparison.OrdinalIgnoreCase);
        }
        return false;
    }

    public static bool IsFolder(string path) => File.Exists(Path.Combine(path, ManifestName));

    sealed class Counter(Action<string>? progress)
    {
        public int Files;
        public int Archives;
        public long Bytes;
        long _lastReport = Environment.TickCount64;

        public void Add(long bytes, string path)
        {
            Files++;
            Bytes += bytes;
            if (progress == null || Environment.TickCount64 - _lastReport < 200) return;
            _lastReport = Environment.TickCount64;
            progress($"{Files} files, {Bytes / (1024 * 1024)} MiB  {path}");
        }
    }

    sealed record Row(string DirName, string FileName, uint FileSize, uint ExtractSize, ulong FileOffset, uint Id)
    {
        public string Path => DirName.Length == 0 ? FileName : DirName + "/" + FileName;
    }

    static void ExtractArchive(Microsoft.Win32.SafeHandles.SafeFileHandle input, long baseOffset, long size, string folder,
                               string? sourceSha256, Counter counter)
    {
        var headerChunk = ReadChunk(input, baseOffset, size, "CPK ");
        var header = UtfTable.Parse(headerChunk, "CpkHeader");
        if (header.Rows.Count != 1) throw new InvalidDataException("The CPK header table has no row.");
        var values = header.Rows[0];
        ulong tocOffset = values.U64("TocOffset");
        if (tocOffset == 0 || (long)tocOffset >= size) throw new InvalidDataException("The CPK has no TOC.");
        var toc = UtfTable.Parse(ReadChunk(input, baseOffset + (long)tocOffset, size - (long)tocOffset, "TOC "), "CpkTocInfo");
        var rows = toc.Rows.Select(r => new Row(r.Str("DirName"), r.Str("FileName"), r.U32("FileSize"), r.U32("ExtractSize"),
                                                r.U64("FileOffset"), r.U32("ID"))).ToList();
        bool etoc = values.Has("EtocOffset") && values.U64("EtocOffset") != 0;

        string full = System.IO.Path.GetFullPath(folder);
        Directory.CreateDirectory(full);
        counter.Archives++;

        // Content order (rows on one copy of the data in TOC order).
        var ordered = rows.Select((row, index) => (row, index)).OrderBy(x => x.row.FileOffset).ThenBy(x => x.index).ToList();
        var written = new Dictionary<string, Row>(StringComparer.Ordinal);
        var manifest = new StringBuilder();
        manifest.Append("# Time Travelers: Recompilation - CPK folder. TTNative serves this folder to the game as the archive it\n");
        manifest.Append("# was extracted from: files may be replaced, resized, added or removed. Rows: file ID, path.\n");
        manifest.Append(CultureInfo.InvariantCulture, $"format\t{FormatVersion}\n");
        manifest.Append(CultureInfo.InvariantCulture, $"tvers\t{(values.Has("Tvers") ? values.Str("Tvers") : "")}\n");
        manifest.Append(CultureInfo.InvariantCulture, $"update-date-time\t{(values.Has("UpdateDateTime") ? values.U64("UpdateDateTime") : 0)}\n");
        manifest.Append(CultureInfo.InvariantCulture, $"etoc\t{(etoc ? 1 : 0)}\n");
        if (sourceSha256 != null) manifest.Append(CultureInfo.InvariantCulture, $"source-sha256\t{sourceSha256}\n");

        foreach (var (row, _) in ordered)
        {
            string relative = row.Path;
            if (relative.Length == 0 || relative.Split('/').Any(part => part is "" or "." or ".."))
                throw new InvalidDataException($"The CPK has an unusable path '{relative}'.");
            if (relative.Equals(ManifestName, StringComparison.OrdinalIgnoreCase))
                throw new InvalidDataException($"The CPK has a file named {ManifestName}.");
            string target = System.IO.Path.Combine(full, relative.Replace('/', System.IO.Path.DirectorySeparatorChar));
            if (!System.IO.Path.GetFullPath(target).StartsWith(full + System.IO.Path.DirectorySeparatorChar, StringComparison.Ordinal))
                throw new InvalidDataException($"The CPK path '{relative}' leaves its folder.");
            Directory.CreateDirectory(System.IO.Path.GetDirectoryName(target)!);

            long start = baseOffset + (long)tocOffset + (long)row.FileOffset;
            if ((long)tocOffset + (long)row.FileOffset + row.FileSize > size)
                throw new InvalidDataException($"The CPK entry '{relative}' runs past the end of the archive.");
            manifest.Append(CultureInfo.InvariantCulture, $"{row.Id}\t{relative}\n");
            if (written.TryGetValue(relative, out var first))
            {
                // A repeated row: one file serves all of them, so they must name the same data.
                if (first.FileOffset != row.FileOffset || first.FileSize != row.FileSize)
                    throw new InvalidDataException($"The CPK lists '{relative}' twice with different data.");
                continue;
            }
            written[relative] = row;
            if (row.FileName.EndsWith(".cpk", StringComparison.OrdinalIgnoreCase) && row.FileSize == row.ExtractSize
                && StartsWith(input, start, row.FileSize, "CPK "u8))
                ExtractArchive(input, start, row.FileSize, target, null, counter);   // a chapter CPK: a folder of its own
            else
                counter.Add(WriteEntry(input, start, row, target), relative);
        }
        // The manifest is written last: a folder without one is an unfinished extraction.
        File.WriteAllText(System.IO.Path.Combine(full, ManifestName), manifest.ToString(), new UTF8Encoding(false));
    }

    static long WriteEntry(Microsoft.Win32.SafeHandles.SafeFileHandle input, long start, Row row, string target)
    {
        if (row.FileSize < row.ExtractSize)
        {
            var packed = new byte[row.FileSize];
            RandomAccess.Read(input, packed, start);
            byte[] data = CriLayla.Decompress(packed);
            if (data.Length != row.ExtractSize)
                throw new InvalidDataException($"'{row.Path}' decompressed to {data.Length} bytes, the TOC says {row.ExtractSize}.");
            File.WriteAllBytes(target, data);
            return data.Length;
        }
        using var output = new FileStream(target, FileMode.Create, FileAccess.Write, FileShare.None, 1 << 16);
        var buffer = new byte[Math.Min(row.FileSize, 4u << 20)];
        long left = row.FileSize;
        long offset = start;
        while (left > 0)
        {
            int chunk = (int)Math.Min(buffer.Length, left);
            int read = RandomAccess.Read(input, buffer.AsSpan(0, chunk), offset);
            if (read <= 0) throw new EndOfStreamException($"The archive ends inside '{row.Path}'.");
            output.Write(buffer, 0, read);
            offset += read;
            left -= read;
        }
        return row.FileSize;
    }

    static bool StartsWith(Microsoft.Win32.SafeHandles.SafeFileHandle input, long offset, long size, ReadOnlySpan<byte> magic)
    {
        if (size < magic.Length) return false;
        Span<byte> head = stackalloc byte[magic.Length];
        return RandomAccess.Read(input, head, offset) == magic.Length && head.SequenceEqual(magic);
    }

    // A chunk: 4-byte magic, u32 flags, u64 little-endian size of the @UTF packet that follows at +0x10.
    static byte[] ReadChunk(Microsoft.Win32.SafeHandles.SafeFileHandle input, long offset, long available, string magic)
    {
        Span<byte> head = stackalloc byte[16];
        if (available < 16 || RandomAccess.Read(input, head, offset) != 16 || Encoding.ASCII.GetString(head[..4]) != magic)
            throw new InvalidDataException($"No '{magic}' chunk at offset {offset}.");
        ulong packet = BinaryPrimitives.ReadUInt64LittleEndian(head[8..]);
        if (packet < 0x20 || (long)packet > available - 16) throw new InvalidDataException($"The '{magic}' chunk is truncated.");
        var bytes = new byte[packet];
        RandomAccess.Read(input, bytes, offset + 16);
        return bytes;
    }

    // An @UTF table (big-endian; offsets in its header count from byte 8). Only what the CPK tables use.
    sealed class UtfTable
    {
        public List<UtfRow> Rows { get; } = [];

        public static UtfTable Parse(byte[] data, string expectedName)
        {
            if (data.Length < 0x20 || Encoding.ASCII.GetString(data, 0, 4) != "@UTF")
                throw new InvalidDataException($"The {expectedName} table is not an @UTF table.");
            const int b = 8;
            int rowsOffset = BinaryPrimitives.ReadUInt16BigEndian(data.AsSpan(0x0A));
            int stringsOffset = (int)BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(0x0C));
            int dataOffset = (int)BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(0x10));
            int nameOffset = (int)BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(0x14));
            int columnCount = BinaryPrimitives.ReadUInt16BigEndian(data.AsSpan(0x18));
            int rowWidth = BinaryPrimitives.ReadUInt16BigEndian(data.AsSpan(0x1A));
            int rowCount = (int)BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(0x1C));
            if (b + dataOffset > data.Length || stringsOffset > dataOffset || b + rowsOffset + (long)rowWidth * rowCount > b + stringsOffset)
                throw new InvalidDataException($"The {expectedName} table is truncated.");

            string String(uint offset)
            {
                int start = b + stringsOffset + (int)offset;
                int end = Array.IndexOf(data, (byte)0, start, b + dataOffset - start);
                if (end < 0) throw new InvalidDataException($"A string of the {expectedName} table is not terminated.");
                return Encoding.UTF8.GetString(data, start, end - start);
            }

            string name = String((uint)nameOffset);
            if (name != expectedName) throw new InvalidDataException($"Expected the {expectedName} table, found {name}.");

            var columns = new List<(string Name, int Storage, int Type, object? Constant)>();
            int p = 0x20;
            for (int i = 0; i < columnCount; i++)
            {
                byte flags = data[p];
                string columnName = String(BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(p + 1)));
                p += 5;
                int storage = flags & 0xF0, type = flags & 0x0F;
                object? constant = null;
                if (storage == 0x30)
                {
                    constant = ReadValue(data, p, type, String);
                    p += TypeSize(type);
                }
                else if (storage == 0x70)
                    throw new InvalidDataException($"The {expectedName} table has an unsupported column storage 0x70.");
                columns.Add((columnName, storage, type, constant));
            }
            var table = new UtfTable();
            for (int r = 0; r < rowCount; r++)
            {
                int q = b + rowsOffset + r * rowWidth;
                var row = new UtfRow();
                foreach (var column in columns)
                {
                    if (column.Storage == 0x50)
                    {
                        row.Values[column.Name] = ReadValue(data, q, column.Type, String);
                        q += TypeSize(column.Type);
                    }
                    else if (column.Storage == 0x30) row.Values[column.Name] = column.Constant;
                    else row.Values[column.Name] = null;
                }
                table.Rows.Add(row);
            }
            return table;
        }

        static int TypeSize(int type) => type switch
        {
            0 or 1 => 1, 2 or 3 => 2, 4 or 5 or 8 or 10 => 4, 6 or 7 or 9 or 11 => 8,
            _ => throw new InvalidDataException($"Unknown @UTF column type {type}."),
        };

        static object ReadValue(byte[] data, int offset, int type, Func<uint, string> text) => type switch
        {
            0 => (ulong)data[offset],
            1 => (ulong)(sbyte)data[offset],
            2 or 3 => (ulong)BinaryPrimitives.ReadUInt16BigEndian(data.AsSpan(offset)),
            4 or 5 => (ulong)BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(offset)),
            6 or 7 => BinaryPrimitives.ReadUInt64BigEndian(data.AsSpan(offset)),
            8 => (ulong)BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(offset)),
            9 => BinaryPrimitives.ReadUInt64BigEndian(data.AsSpan(offset)),
            10 => text(BinaryPrimitives.ReadUInt32BigEndian(data.AsSpan(offset))),
            11 => (ulong)0,
            _ => throw new InvalidDataException($"Unknown @UTF column type {type}."),
        };
    }

    sealed class UtfRow
    {
        public Dictionary<string, object?> Values { get; } = new(StringComparer.Ordinal);
        public bool Has(string name) => Values.TryGetValue(name, out var value) && value != null;
        public ulong U64(string name) => Values.TryGetValue(name, out var value) && value is ulong number
            ? number : throw new InvalidDataException($"The CPK table has no value for {name}.");
        public uint U32(string name) => checked((uint)U64(name));
        public string Str(string name) => Values.TryGetValue(name, out var value) && value is string text
            ? text : throw new InvalidDataException($"The CPK table has no string for {name}.");
    }
}

// CRI's CRILAYLA compression: "CRILAYLA", u32 decoded size (without the prefix), u32 stream size (little-endian), the
// stream, then the first 0x100 bytes of the output stored raw. The stream is read bit by bit (MSB first) from its last
// byte backwards and the output is written from its end backwards: flag 0 = literal byte (8 bits); flag 1 = copy
// 3 + lengths of 2, 3, 5, 8 bits (continuing while a field is all ones, then 8-bit fields while they are 255) from
// 13 bits + 3 bytes further on in the output.
static class CriLayla
{
    public static byte[] Decompress(ReadOnlySpan<byte> packed)
    {
        if (packed.Length < 0x110 || !packed[..8].SequenceEqual("CRILAYLA"u8))
            throw new InvalidDataException("Not a CRILAYLA stream.");
        int decoded = (int)BinaryPrimitives.ReadUInt32LittleEndian(packed[8..]);
        int stream = (int)BinaryPrimitives.ReadUInt32LittleEndian(packed[12..]);
        if (decoded < 0 || stream < 0 || 0x10L + stream + 0x100 > packed.Length)
            throw new InvalidDataException("The CRILAYLA header does not fit the entry.");
        var output = new byte[0x100 + (long)decoded];
        packed.Slice(0x10 + stream, 0x100).CopyTo(output);

        int input = 0x10 + stream - 1;
        int pool = 0, bitsLeft = 0;
        int Bits(int count, ReadOnlySpan<byte> source)
        {
            int value = 0;
            while (count > 0)
            {
                if (bitsLeft == 0)
                {
                    if (input < 0x10) throw new InvalidDataException("The CRILAYLA stream ends early.");
                    pool = source[input--];
                    bitsLeft = 8;
                }
                int take = Math.Min(bitsLeft, count);
                value = (value << take) | ((pool >> (bitsLeft - take)) & ((1 << take) - 1));
                bitsLeft -= take;
                count -= take;
            }
            return value;
        }

        ReadOnlySpan<int> levels = [2, 3, 5, 8];
        int end = output.Length - 1;
        int done = 0;
        while (done < decoded)
        {
            if (Bits(1, packed) == 0)
            {
                output[end - done++] = (byte)Bits(8, packed);
                continue;
            }
            int from = end - done + Bits(13, packed) + 3;
            int length = 3;
            int level;
            for (level = 0; level < levels.Length; level++)
            {
                int field = Bits(levels[level], packed);
                length += field;
                if (field != (1 << levels[level]) - 1) break;
            }
            if (level == levels.Length)
            {
                int field;
                do
                {
                    field = Bits(8, packed);
                    length += field;
                } while (field == 255);
            }
            if (length > decoded - done || from > end) throw new InvalidDataException("A CRILAYLA copy leaves the output.");
            for (int i = 0; i < length; i++) output[end - done++] = output[from--];
        }
        return output;
    }
}
