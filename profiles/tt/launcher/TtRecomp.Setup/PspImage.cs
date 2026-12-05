using System.IO.Compression;
using System.Text;

namespace TtRecomp.Setup;

// Reads a PSP UMD image: a plain ISO, or one compressed as CSO (CISO v1 deflate, v2 deflate + LZ4) or ZSO (LZ4).
// Exposes 2048-byte sectors and the ISO9660 file tree on top of them.
sealed class PspImage : IDisposable
{
    public const int SectorSize = 2048;

    readonly FileStream _file;
    // Compressed images: block index table (low 31 bits offset << align, top bit a per-format flag; see ReadBlock).
    readonly uint[]? _index;
    readonly int _blockSize;
    readonly int _align;
    readonly bool _zso;
    readonly bool _ciso2;
    readonly long _totalBytes;

    PspImage(FileStream file, uint[]? index, int blockSize, int align, bool zso, bool ciso2, long totalBytes)
    {
        _file = file;
        _index = index;
        _blockSize = blockSize;
        _align = align;
        _zso = zso;
        _ciso2 = ciso2;
        _totalBytes = totalBytes;
    }

    public long TotalBytes => _totalBytes;

    public static PspImage Open(string path)
    {
        var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16);
        Span<byte> header = stackalloc byte[24];
        if (file.Read(header) != header.Length)
        {
            file.Dispose();
            throw new InvalidDataException("The file is too small to be a disc image.");
        }
        string magic = Encoding.ASCII.GetString(header[..4]);
        if (magic is "CISO" or "ZISO")
        {
            uint headerSize = BitConverter.ToUInt32(header[4..8]);
            long total = (long)BitConverter.ToUInt64(header[8..16]);
            int blockSize = (int)BitConverter.ToUInt32(header[16..20]);
            int version = header[20];
            int align = header[21];
            if (blockSize <= 0 || blockSize % SectorSize != 0)
            {
                file.Dispose();
                throw new InvalidDataException($"Unsupported {magic} block size {blockSize}.");
            }
            long blocks = (total + blockSize - 1) / blockSize;
            var index = new uint[blocks + 1];
            // v2 writers use the header size field; v1 writers often put 0 there.
            file.Position = version >= 2 && headerSize >= 24 ? headerSize : 24;
            var raw = new byte[index.Length * 4];
            file.ReadExactly(raw);
            Buffer.BlockCopy(raw, 0, index, 0, raw.Length);
            return new PspImage(file, index, blockSize, align, magic == "ZISO", magic == "CISO" && version >= 2, total);
        }
        if (magic == "DAX\0")
        {
            file.Dispose();
            throw new InvalidDataException("DAX images are not supported; convert the image to ISO or CSO first.");
        }
        return new PspImage(file, null, SectorSize, 0, false, false, file.Length);
    }

    public void ReadSectors(long sector, Span<byte> destination)
    {
        long offset = sector * SectorSize;
        if (_index == null)
        {
            _file.Position = offset;
            _file.ReadExactly(destination);
            return;
        }
        int done = 0;
        var block = new byte[_blockSize];
        while (done < destination.Length)
        {
            long position = offset + done;
            long blockNumber = position / _blockSize;
            int within = (int)(position % _blockSize);
            ReadBlock(blockNumber, block);
            int take = Math.Min(_blockSize - within, destination.Length - done);
            block.AsSpan(within, take).CopyTo(destination[done..]);
            done += take;
        }
    }

    long _cachedBlock = -1;
    byte[]? _cachedData;

    void ReadBlock(long blockNumber, byte[] destination)
    {
        if (_cachedBlock == blockNumber && _cachedData != null)
        {
            _cachedData.CopyTo(destination, 0);
            return;
        }
        uint entry = _index![blockNumber];
        uint next = _index[blockNumber + 1];
        bool flag = (entry & 0x80000000u) != 0;
        long start = (long)(entry & 0x7FFFFFFFu) << _align;
        long end = (long)(next & 0x7FFFFFFFu) << _align;
        var data = new byte[(int)(end - start)];
        _file.Position = start;
        _file.ReadExactly(data);
        int want = (int)Math.Min(_blockSize, _totalBytes - blockNumber * _blockSize);
        Array.Clear(destination);
        // ZSO: high bit = stored, otherwise LZ4. CSO v2 (maxcso): a block as large as the block size is stored, the high
        // bit marks LZ4, otherwise raw deflate. CSO v1: high bit = stored, otherwise raw deflate.
        bool stored = _zso ? flag : _ciso2 ? data.Length >= _blockSize : flag;
        bool lz4 = !stored && (_zso || (_ciso2 && flag));
        if (stored)
            data.AsSpan(0, Math.Min(want, data.Length)).CopyTo(destination);
        else if (lz4)
            Lz4.DecodeBlock(data, destination.AsSpan(0, want));
        else
        {
            using var inflate = new DeflateStream(new MemoryStream(data), CompressionMode.Decompress);
            inflate.ReadExactly(destination, 0, want);
        }
        _cachedBlock = blockNumber;
        _cachedData = (byte[])destination.Clone();
    }

    // ---- ISO9660 ----------------------------------------------------------------------------------------------------

    public sealed record Entry(string Path, long Sector, long Size, bool IsDirectory, DateTime Modified);

    public List<Entry> ListFiles()
    {
        if (_totalBytes < 17L * SectorSize)
            throw new InvalidDataException("This file is not a disc image (too small for an ISO9660 volume).");
        var pvd = new byte[SectorSize];
        ReadSectors(16, pvd);
        if (pvd[0] != 1 || Encoding.ASCII.GetString(pvd, 1, 5) != "CD001")
            throw new InvalidDataException("Not an ISO9660 disc image (no primary volume descriptor).");
        var root = ParseRecord(pvd.AsSpan(156), "", isRoot: true);
        var result = new List<Entry>();
        Walk(root!, result, 0);
        return result;
    }

    void Walk(Entry directory, List<Entry> result, int depth)
    {
        if (depth > 32) throw new InvalidDataException("The disc's directory tree is too deep.");
        var data = new byte[(int)Math.Max(directory.Size, SectorSize)];
        ReadSectors(directory.Sector, data.AsSpan(0, (int)((directory.Size + SectorSize - 1) / SectorSize * SectorSize)));
        int position = 0;
        while (position < directory.Size)
        {
            int length = data[position];
            if (length == 0)
            {
                position = (position / SectorSize + 1) * SectorSize;
                continue;
            }
            var entry = ParseRecord(data.AsSpan(position, length), directory.Path);
            position += length;
            if (entry == null) continue;
            result.Add(entry);
            if (entry.IsDirectory) Walk(entry, result, depth + 1);
        }
    }

    static Entry? ParseRecord(ReadOnlySpan<byte> record, string parent, bool isRoot = false)
    {
        long sector = BitConverter.ToUInt32(record[2..6]);
        long size = BitConverter.ToUInt32(record[10..14]);
        var modified = new DateTime(1900 + record[18], Math.Max(1, (int)record[19]), Math.Max(1, (int)record[20]),
                                    record[21], record[22], record[23], DateTimeKind.Utc);
        bool directory = (record[25] & 2) != 0;
        int nameLength = record[32];
        var nameBytes = record[33..(33 + nameLength)];
        if (nameLength == 1 && (nameBytes[0] == 0 || nameBytes[0] == 1))
            return isRoot ? new Entry("", sector, size, true, modified) : null; // "." and ".."
        string name = Encoding.ASCII.GetString(nameBytes);
        int version = name.IndexOf(';');
        if (version >= 0) name = name[..version];
        string path = parent.Length == 0 ? name : parent + "/" + name;
        return new Entry(path, sector, size, directory, modified);
    }

    public void CopyFile(Entry entry, Stream destination, Action<long>? progress = null)
    {
        var buffer = new byte[SectorSize * 256];
        long remaining = entry.Size;
        long sector = entry.Sector;
        while (remaining > 0)
        {
            int sectors = (int)Math.Min(256, (remaining + SectorSize - 1) / SectorSize);
            var span = buffer.AsSpan(0, sectors * SectorSize);
            ReadSectors(sector, span);
            int take = (int)Math.Min(remaining, span.Length);
            destination.Write(buffer, 0, take);
            remaining -= take;
            sector += sectors;
            progress?.Invoke(take);
        }
    }

    // True when the file at path holds exactly the bytes of entry.
    public bool SameAs(Entry entry, string path)
    {
        if (!File.Exists(path) || new FileInfo(path).Length != entry.Size) return false;
        using var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16);
        var disc = new byte[SectorSize * 256];
        var local = new byte[disc.Length];
        long remaining = entry.Size;
        long sector = entry.Sector;
        while (remaining > 0)
        {
            int sectors = (int)Math.Min(256, (remaining + SectorSize - 1) / SectorSize);
            ReadSectors(sector, disc.AsSpan(0, sectors * SectorSize));
            int take = (int)Math.Min(remaining, sectors * SectorSize);
            file.ReadExactly(local, 0, take);
            if (!disc.AsSpan(0, take).SequenceEqual(local.AsSpan(0, take))) return false;
            remaining -= take;
            sector += sectors;
        }
        return true;
    }

    public string Sha256(Entry entry)
    {
        using var sha = System.Security.Cryptography.IncrementalHash.CreateHash(System.Security.Cryptography.HashAlgorithmName.SHA256);
        using (var sink = new HashSink(sha)) CopyFile(entry, sink);
        return Convert.ToHexStringLower(sha.GetHashAndReset());
    }

    public byte[] ReadFile(Entry entry)
    {
        using var memory = new MemoryStream();
        CopyFile(entry, memory);
        return memory.ToArray();
    }

    public void Dispose() => _file.Dispose();
}

// LZ4 block format decoder (no frame header), as ZSO and CISO v2 store blocks.
static class Lz4
{
    public static void DecodeBlock(ReadOnlySpan<byte> source, Span<byte> destination)
    {
        int s = 0, d = 0;
        while (s < source.Length)
        {
            int token = source[s++];
            int literals = token >> 4;
            if (literals == 15)
            {
                int add;
                do { add = source[s++]; literals += add; } while (add == 255);
            }
            source.Slice(s, literals).CopyTo(destination[d..]);
            s += literals;
            d += literals;
            if (s >= source.Length || d >= destination.Length) break;
            int offset = source[s] | (source[s + 1] << 8);
            s += 2;
            int match = (token & 15) + 4;
            if ((token & 15) == 15)
            {
                int add;
                do { add = source[s++]; match += add; } while (add == 255);
            }
            for (int i = 0; i < match; ++i, ++d) destination[d] = destination[d - offset];
        }
    }
}

// PARAM.SFO (PSF): the disc's title, id and version.
static class ParamSfo
{
    public static Dictionary<string, string> Parse(byte[] data)
    {
        if (data.Length < 20 || Encoding.ASCII.GetString(data, 0, 4) != "\0PSF")
            throw new InvalidDataException("PARAM.SFO is not a PSF file.");
        int keyTable = BitConverter.ToInt32(data, 8);
        int dataTable = BitConverter.ToInt32(data, 12);
        int count = BitConverter.ToInt32(data, 16);
        var result = new Dictionary<string, string>();
        for (int i = 0; i < count; ++i)
        {
            int entry = 20 + i * 16;
            int keyOffset = BitConverter.ToUInt16(data, entry);
            int format = BitConverter.ToUInt16(data, entry + 2);
            int length = BitConverter.ToInt32(data, entry + 4);
            int valueOffset = BitConverter.ToInt32(data, entry + 12);
            int keyStart = keyTable + keyOffset;
            int keyEnd = Array.IndexOf(data, (byte)0, keyStart);
            string key = Encoding.ASCII.GetString(data, keyStart, keyEnd - keyStart);
            int valueStart = dataTable + valueOffset;
            result[key] = format == 0x0404
                ? BitConverter.ToUInt32(data, valueStart).ToString()
                : Encoding.UTF8.GetString(data, valueStart, length).TrimEnd('\0');
        }
        return result;
    }
}
