using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;

/// <summary>Reads JC3 AVTX water textures and writes them as Graphics Options water pack DDS files.</summary>
public static class WaterTextures
{
    const int Bc1 = 71, Bc1Srgb = 72, Bc3 = 77, Bc3Srgb = 78;
    const int DxgiBc4 = 80, DxgiBc5 = 83, DxgiRgba8 = 28;

    sealed class Source
    {
        public string Name, Sha256;
        public Source(string name, string sha256) { Name = name; Sha256 = sha256; }
    }

    static readonly Source WaterBump = new Source("textures/water/water_bump.ddsc", "DCE2818BD94A3BE84959817C0017F70151533AA0D7C1FD0FA8BECC0E64935D42");
    static readonly Source FoamMerge = new Source("textures/water/foam_merge.ddsc", "D0023BCCCF1C298CB5144D928425EEE9016CC5AFFE41BC59BA1FF51C61195196");
    static readonly Source WaveDif = new Source("textures/water/wave_dif.ddsc", "53A7108C6A4E877708731CFEA619D19895C10C0629350DBBF1561C925D61C9D1");
    static readonly Source NoisePerlin = new Source("textures/noise/noise_perlin_dif.ddsc", "2829E7016693C6E4392148E3F5BEBC8DBD1E5A039D0AFA829EDBFB945C052B1B");
    static readonly Source WaveMask = new Source("textures/water/wave_mask.ddsc", "270D43B56528E239D3D4EA00B1EDB40EE6B50E09BD5CD2D4A01C00588EA2ED3E");
    static readonly Source WaveFoam = new Source("textures/water/wave_foam_dif.ddsc", "1268D69E3B5B0DEC6D7CB07236DF53544E7447F262BA97ADDDF918FB7B8EE3BE");
    static readonly Source Godrays = new Source("textures/water/water_godrays_dif.ddsc", "CBA2F485B19D0EF2EDE5EFD257B71BF4A014D39CEB8B295CED5F46E6C063BB6A");
    static readonly Source Ripple = new Source("textures/ripple_alpha_mpm.ddsc", "07AF125D6C64EA761737751E049F20BF25A56440C7AD8E06FC5FDB85FAA0A119");

    /// <summary>Number of files <see cref="Build"/> writes.</summary>
    public const int FileCount = 10;

    static int written;
    static Action<int, int> report;

    /// <summary>RGBA image with channels in 0..1, row-major.</summary>
    sealed class Image
    {
        public readonly int Width, Height;
        public readonly float[] Pixels;
        public Image(int width, int height) { Width = width; Height = height; Pixels = new float[width * height * 4]; }
    }

    /// <summary>Writes every contract texture JC3 has an equivalent for into <paramref name="output"/>.</summary>
    /// <param name="game">The Just Cause 3 folder.</param>
    /// <param name="output">The pack folder. It must exist.</param>
    /// <param name="log">Receives one line per source read and per file written.</param>
    /// <param name="progress">Receives the number of files written so far and <see cref="FileCount"/>.</param>
    public static void Build(string game, string output, Action<string> log, Action<int, int> progress)
    {
        Preview = null;
        written = 0;
        report = progress;
        var archive = new Archive(game);
        var bump = Load(archive, WaterBump, log);
        Write(Path.Combine(output, "normal_detail_a.dds"), DxgiBc5, Levels(bump, false), new[] { 0, 1 }, log);
        Write(Path.Combine(output, "caustics.dds"), DxgiBc4, Levels(bump, false), new[] { 3 }, log);
        var foam = Levels(Load(archive, FoamMerge, log), false);
        Write(Path.Combine(output, "foam.dds"), DxgiBc4, foam, new[] { 1 }, log);
        Write(Path.Combine(output, "foam_body.dds"), DxgiBc4, foam, new[] { 0 }, log);
        Preview = Swatch(Levels(bump, false), foam);
        Write(Path.Combine(output, "foam_shore.dds"), DxgiBc4, Levels(Load(archive, WaveDif, log), true), new[] { 0 }, log);
        Write(Path.Combine(output, "noise.dds"), DxgiBc4, Levels(Load(archive, NoisePerlin, log), true), new[] { 0 }, log);
        Write(Path.Combine(output, "shore_wave_mask.dds"), DxgiBc4, Levels(Load(archive, WaveMask, log), true), new[] { 0 }, log);
        Write(Path.Combine(output, "foam_detail.dds"), DxgiBc4, Levels(Load(archive, WaveFoam, log), true), new[] { 0 }, log);
        Write(Path.Combine(output, "underwater_rays.dds"), DxgiBc4, Levels(Load(archive, Godrays, log), true), new[] { 0 }, log);
        var ripple = Load(archive, Ripple, log);
        Write(Path.Combine(output, "rain_ripples.dds"), DxgiRgba8, Chain(RingRipples(Decode(ripple, 0))), new[] { 0, 1, 2, 3 }, log);
    }

    // Reads the TAB index of patch_win64 first, so patched entries win over archives_win64.
    sealed class Archive
    {
        readonly Dictionary<uint, (string Arc, uint Offset, uint Size)> entries = new Dictionary<uint, (string, uint, uint)>();

        public Archive(string game)
        {
            foreach (var folder in new[] { "patch_win64", "archives_win64" })
            {
                var dir = Path.Combine(game, folder);
                if (!Directory.Exists(dir)) continue;
                foreach (var tab in Directory.GetFiles(dir, "*.tab"))
                {
                    var bytes = File.ReadAllBytes(tab);
                    if (bytes.Length < 12 || Encoding.ASCII.GetString(bytes, 0, 3) != "TAB") continue;
                    var arc = Path.ChangeExtension(tab, ".arc");
                    for (int p = 12; p + 12 <= bytes.Length; p += 12)
                    {
                        var hash = BitConverter.ToUInt32(bytes, p);
                        if (!entries.ContainsKey(hash))
                            entries[hash] = (arc, BitConverter.ToUInt32(bytes, p + 4), BitConverter.ToUInt32(bytes, p + 8));
                    }
                }
            }
        }

        public byte[] Read(string name)
        {
            if (!entries.TryGetValue(Hash(Encoding.ASCII.GetBytes(name)), out var entry))
                throw new InvalidDataException($"Could not find {name} in the JC3 archives.");
            var data = new byte[entry.Size];
            using (var stream = File.OpenRead(entry.Arc))
            {
                stream.Seek(entry.Offset, SeekOrigin.Begin);
                stream.ReadExactly(data, 0, data.Length);
            }
            return data;
        }
    }

    sealed class Avtx
    {
        public int Format, Width, Height, Mips;
        public byte[] Data;
        public bool Srgb => Format == Bc1Srgb || Format == Bc3Srgb || (Flags & 8) != 0;
        public int Flags;
    }

    static Avtx Load(Archive archive, Source source, Action<string> log)
    {
        log($"Reading {source.Name}...");
        var data = archive.Read(source.Name);
        if (Convert.ToHexString(SHA256.HashData(data)) != source.Sha256)
            throw new InvalidDataException($"{source.Name} does not match the verified JC3 file.");
        // AVTX header: magic, version, dimension, then format, size, flags and mip counts at 8. Mips follow at 128.
        var avtx = new Avtx
        {
            Format = BitConverter.ToInt32(data, 8),
            Width = BitConverter.ToUInt16(data, 12),
            Height = BitConverter.ToUInt16(data, 14),
            Flags = BitConverter.ToUInt16(data, 18),
            Mips = data[20],
            Data = data,
        };
        if (avtx.Format != Bc1 && avtx.Format != Bc1Srgb && avtx.Format != Bc3 && avtx.Format != Bc3Srgb)
            throw new InvalidDataException($"{source.Name} has unsupported format {avtx.Format}.");
        if (!IsPowerOfTwo(avtx.Width) || !IsPowerOfTwo(avtx.Height))
            throw new InvalidDataException($"{source.Name} is not a power of two.");
        return avtx;
    }

    static bool IsPowerOfTwo(int value) => value > 0 && (value & (value - 1)) == 0;

    static int BlockBytes(Avtx avtx) => avtx.Format == Bc3 || avtx.Format == Bc3Srgb ? 16 : 8;

    static int LevelSize(Avtx avtx, int level) =>
        Math.Max(1, ((avtx.Width >> level) + 3) / 4) * Math.Max(1, ((avtx.Height >> level) + 3) / 4) * BlockBytes(avtx);

    static int FullChainLength(int width, int height) => 1 + (int)Math.Log2(Math.Max(width, height));

    // Returns the source's own mips when it has a full chain, otherwise box-filtered mips of level 0.
    /// <summary>Size of <see cref="Preview"/> in pixels on each side.</summary>
    public const int PreviewSize = 256;

    /// <summary>The last build's swatch: foam and caustics over deep water, <see cref="PreviewSize"/> square,
    /// 32-bit BGRA rows top to bottom.</summary>
    public static byte[] Preview { get; private set; }

    static byte[] Swatch(List<Image> bump, List<Image> foam)
    {
        var caustics = bump.Find(level => level.Width == PreviewSize);
        var cover = foam.Find(level => level.Width == PreviewSize);
        var pixels = new byte[PreviewSize * PreviewSize * 4];
        for (int y = 0; y < PreviewSize; ++y)
        {
            for (int x = 0; x < PreviewSize; ++x)
            {
                int i = y * PreviewSize + x;
                float light = caustics.Pixels[(y % caustics.Height * caustics.Width + x) * 4 + 3] * 0.5f;
                float white = cover.Pixels[(y % cover.Height * cover.Width + x) * 4 + 1];
                float[] water = { 0.05f + light * 0.6f, 0.27f + light * 0.8f, 0.36f + light * 0.8f };
                for (int c = 0; c < 3; ++c)
                    pixels[i * 4 + 2 - c] = ToByte(water[c] + (1f - water[c]) * white);
                pixels[i * 4 + 3] = 255;
            }
        }
        return pixels;
    }

    static List<Image> Levels(Avtx avtx, bool linearize)
    {
        List<Image> levels;
        if (avtx.Mips == FullChainLength(avtx.Width, avtx.Height))
        {
            levels = new List<Image>();
            for (int i = 0; i < avtx.Mips; ++i) levels.Add(Decode(avtx, i));
        }
        else
        {
            levels = Chain(Decode(avtx, 0));
        }
        if (linearize && avtx.Srgb)
            foreach (var level in levels) Linearize(level);
        return levels;
    }

    static Image Decode(Avtx avtx, int level)
    {
        int offset = 128;
        for (int i = 0; i < level; ++i) offset += LevelSize(avtx, i);
        int width = Math.Max(1, avtx.Width >> level), height = Math.Max(1, avtx.Height >> level);
        int blocksWide = Math.Max(1, (width + 3) / 4), blocksHigh = Math.Max(1, (height + 3) / 4);
        bool bc3 = BlockBytes(avtx) == 16;
        var image = new Image(width, height);
        var alpha = new float[16];
        var color = new float[16 * 3];
        var colorAlpha = new float[16];
        for (int by = 0; by < blocksHigh; ++by)
        {
            for (int bx = 0; bx < blocksWide; ++bx)
            {
                int block = offset + (by * blocksWide + bx) * BlockBytes(avtx);
                if (bc3)
                {
                    DecodeAlpha(avtx.Data, block, alpha);
                    DecodeColor(avtx.Data, block + 8, false, color, colorAlpha);
                }
                else
                {
                    DecodeColor(avtx.Data, block, true, color, alpha);
                }
                for (int i = 0; i < 16; ++i)
                {
                    int x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                    if (x >= width || y >= height) continue;
                    int p = (y * width + x) * 4;
                    image.Pixels[p] = color[i * 3];
                    image.Pixels[p + 1] = color[i * 3 + 1];
                    image.Pixels[p + 2] = color[i * 3 + 2];
                    image.Pixels[p + 3] = alpha[i];
                }
            }
        }
        return image;
    }

    static void DecodeAlpha(byte[] data, int offset, float[] output)
    {
        int a0 = data[offset], a1 = data[offset + 1];
        var palette = new float[8];
        palette[0] = a0; palette[1] = a1;
        if (a0 > a1)
            for (int i = 1; i <= 6; ++i) palette[i + 1] = ((7 - i) * a0 + i * a1) / 7f;
        else
        {
            for (int i = 1; i <= 4; ++i) palette[i + 1] = ((5 - i) * a0 + i * a1) / 5f;
            palette[6] = 0; palette[7] = 255;
        }
        ulong bits = 0;
        for (int i = 0; i < 6; ++i) bits |= (ulong)data[offset + 2 + i] << (8 * i);
        for (int i = 0; i < 16; ++i) output[i] = palette[(int)((bits >> (3 * i)) & 7)] / 255f;
    }

    static void DecodeColor(byte[] data, int offset, bool bc1, float[] output, float[] alpha)
    {
        int c0 = BitConverter.ToUInt16(data, offset), c1 = BitConverter.ToUInt16(data, offset + 2);
        var palette = new float[4, 3];
        Unpack565(c0, palette, 0);
        Unpack565(c1, palette, 1);
        bool four = c0 > c1 || !bc1;
        for (int c = 0; c < 3; ++c)
        {
            palette[2, c] = four ? (2 * palette[0, c] + palette[1, c]) / 3 : (palette[0, c] + palette[1, c]) / 2;
            palette[3, c] = four ? (palette[0, c] + 2 * palette[1, c]) / 3 : 0;
        }
        uint bits = BitConverter.ToUInt32(data, offset + 4);
        for (int i = 0; i < 16; ++i)
        {
            int index = (int)((bits >> (2 * i)) & 3);
            for (int c = 0; c < 3; ++c) output[i * 3 + c] = palette[index, c];
            alpha[i] = !four && index == 3 ? 0 : 1;
        }
    }

    static void Unpack565(int packed, float[,] palette, int row)
    {
        int r = (packed >> 11) & 31, g = (packed >> 5) & 63, b = packed & 31;
        palette[row, 0] = ((r << 3) | (r >> 2)) / 255f;
        palette[row, 1] = ((g << 2) | (g >> 4)) / 255f;
        palette[row, 2] = ((b << 3) | (b >> 2)) / 255f;
    }

    static void Linearize(Image image)
    {
        for (int i = 0; i < image.Pixels.Length; ++i)
        {
            if ((i & 3) == 3) continue;
            float c = image.Pixels[i];
            image.Pixels[i] = c <= 0.04045f ? c / 12.92f : MathF.Pow((c + 0.055f) / 1.055f, 2.4f);
        }
    }

    static List<Image> Chain(Image top)
    {
        var levels = new List<Image> { top };
        while (levels[^1].Width > 1 || levels[^1].Height > 1)
        {
            var source = levels[^1];
            int sx = source.Width > 1 ? 2 : 1, sy = source.Height > 1 ? 2 : 1;
            var level = new Image(source.Width / sx, source.Height / sy);
            for (int y = 0; y < level.Height; ++y)
                for (int x = 0; x < level.Width; ++x)
                    for (int c = 0; c < 4; ++c)
                    {
                        float sum = 0;
                        for (int dy = 0; dy < sy; ++dy)
                            for (int dx = 0; dx < sx; ++dx)
                                sum += source.Pixels[((y * sy + dy) * source.Width + x * sx + dx) * 4 + c];
                        level.Pixels[(y * level.Width + x) * 4 + c] = sum / (sx * sy);
                    }
            levels.Add(level);
        }
        return levels;
    }

    // Converts JC3's drop atlas (R falloff, G shading, B per-drop time, A noise) to the ring layout:
    // R, G direction from the drop centre, B per-drop time, A falloff 1 at the centre and 0 outside drops.
    static Image RingRipples(Image source)
    {
        int width = source.Width, height = source.Height, count = width * height;
        var output = new Image(width, height);
        var label = new int[count];
        var queue = new Queue<(int X, int Y)>();
        var members = new List<(int Index, int X, int Y)>();
        for (int i = 0; i < count; ++i) output.Pixels[i * 4] = output.Pixels[i * 4 + 1] = 0.5f;
        for (int i = 0; i < count; ++i)
        {
            if (label[i] != 0 || source.Pixels[i * 4 + 2] < 0.02f) continue;
            // Flood fill one drop: neighbours with the same time offset, tracking unwrapped coordinates so drops
            // crossing an edge stay whole and touching drops stay apart.
            members.Clear();
            label[i] = 1;
            queue.Enqueue((i % width, i / width));
            while (queue.Count > 0)
            {
                var (x, y) = queue.Dequeue();
                int index = Wrap(y, height) * width + Wrap(x, width);
                members.Add((index, x, y));
                foreach (var (nx, ny) in new[] { (x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1) })
                {
                    int n = Wrap(ny, height) * width + Wrap(nx, width);
                    if (label[n] != 0 || source.Pixels[n * 4 + 2] < 0.02f) continue;
                    if (Math.Abs(source.Pixels[n * 4 + 2] - source.Pixels[index * 4 + 2]) > 0.03f) continue;
                    label[n] = 1;
                    queue.Enqueue((nx, ny));
                }
            }
            double weight = 0, cx = 0, cy = 0;
            float peak = 0, time = 0;
            foreach (var m in members)
            {
                float r = source.Pixels[m.Index * 4];
                weight += r; cx += r * m.X; cy += r * m.Y;
                if (r > peak) { peak = r; time = source.Pixels[m.Index * 4 + 2]; }
            }
            // Fragments are BC1 noise where two drops overlap; they stay empty.
            if (members.Count < 16 || weight <= 0 || peak <= 0) continue;
            cx /= weight; cy /= weight;
            foreach (var m in members)
            {
                double dx = m.X - cx, dy = m.Y - cy, length = Math.Sqrt(dx * dx + dy * dy);
                int p = m.Index * 4;
                output.Pixels[p] = length > 1e-6 ? (float)(dx / length * 0.5 + 0.5) : 0.5f;
                output.Pixels[p + 1] = length > 1e-6 ? (float)(dy / length * 0.5 + 0.5) : 0.5f;
                output.Pixels[p + 2] = time;
                output.Pixels[p + 3] = Math.Min(1f, source.Pixels[p] / peak);
            }
        }
        return output;
    }

    static int Wrap(int value, int size) => ((value % size) + size) % size;

    static void Write(string path, int format, List<Image> levels, int[] channels, Action<string> log)
    {
        var top = levels[0];
        using (var stream = File.Create(path))
        using (var writer = new BinaryWriter(stream))
        {
            writer.Write(0x20534444u); // "DDS "
            writer.Write(124u);
            writer.Write(0x1u | 0x2 | 0x4 | 0x1000 | 0x20000);
            writer.Write((uint)top.Height);
            writer.Write((uint)top.Width);
            writer.Write(0u);
            writer.Write(0u);
            writer.Write((uint)levels.Count);
            for (int i = 0; i < 11; ++i) writer.Write(0u);
            writer.Write(32u);
            writer.Write(0x4u);
            writer.Write(0x30315844u); // "DX10"
            for (int i = 0; i < 5; ++i) writer.Write(0u);
            writer.Write(0x8u | 0x1000 | 0x400000);
            for (int i = 0; i < 4; ++i) writer.Write(0u);
            writer.Write((uint)format);
            writer.Write(3u); // Texture2D
            writer.Write(0u);
            writer.Write(1u);
            writer.Write(0u);
            for (int i = 0; i < levels.Count; ++i)
            {
                var level = levels[i];
                if (format == DxgiRgba8)
                {
                    foreach (var value in level.Pixels) writer.Write(ToByte(value));
                    continue;
                }
                for (int by = 0; by < Math.Max(1, level.Height / 4); ++by)
                    for (int bx = 0; bx < Math.Max(1, level.Width / 4); ++bx)
                        foreach (var channel in channels)
                            writer.Write(EncodeBc4Block(level, bx, by, channel));
            }
        }
        ++written;
        log($"[{written}/{FileCount}] {Path.GetFileName(path)} ({top.Width}x{top.Height}, {levels.Count} mips)");
        report?.Invoke(written, FileCount);
    }

    static byte ToByte(float value) => (byte)Math.Clamp((int)MathF.Round(value * 255f), 0, 255);

    // Encodes one 4x4 block of a channel in BC4's eight-value mode. Levels under 4 pixels repeat.
    static byte[] EncodeBc4Block(Image image, int bx, int by, int channel)
    {
        var values = new int[16];
        int min = 255, max = 0;
        for (int i = 0; i < 16; ++i)
        {
            int x = (bx * 4 + (i & 3)) % image.Width, y = (by * 4 + (i >> 2)) % image.Height;
            values[i] = ToByte(image.Pixels[(y * image.Width + x) * 4 + channel]);
            min = Math.Min(min, values[i]);
            max = Math.Max(max, values[i]);
        }
        var block = new byte[8];
        block[0] = (byte)max;
        block[1] = (byte)min;
        if (max == min) return block;
        // Palette order in this mode: 0 = max, 1 = min, 2..7 step from max to min.
        var order = new[] { 0, 2, 3, 4, 5, 6, 7, 1 };
        ulong bits = 0;
        for (int i = 0; i < 16; ++i)
        {
            int step = (int)Math.Round((max - values[i]) * 7.0 / (max - min));
            bits |= (ulong)order[step] << (3 * i);
        }
        for (int i = 0; i < 6; ++i) block[2 + i] = (byte)(bits >> (8 * i));
        return block;
    }

    /// <summary>Returns the Jenkins lookup3 hashlittle of <paramref name="data"/>, the JC3 archive name hash.</summary>
    public static uint Hash(byte[] data)
    {
        uint a, b, c;
        a = b = c = 0xDEADBEEF + (uint)data.Length;
        int i = 0, length = data.Length;
        while (length > 12)
        {
            a += BitConverter.ToUInt32(data, i);
            b += BitConverter.ToUInt32(data, i + 4);
            c += BitConverter.ToUInt32(data, i + 8);
            a -= c; a ^= Rot(c, 4); c += b;
            b -= a; b ^= Rot(a, 6); a += c;
            c -= b; c ^= Rot(b, 8); b += a;
            a -= c; a ^= Rot(c, 16); c += b;
            b -= a; b ^= Rot(a, 19); a += c;
            c -= b; c ^= Rot(b, 4); b += a;
            i += 12;
            length -= 12;
        }
        if (length == 0) return c;
        var tail = new byte[12];
        Array.Copy(data, i, tail, 0, length);
        a += BitConverter.ToUInt32(tail, 0);
        b += BitConverter.ToUInt32(tail, 4);
        c += BitConverter.ToUInt32(tail, 8);
        c ^= b; c -= Rot(b, 14);
        a ^= c; a -= Rot(c, 11);
        b ^= a; b -= Rot(a, 25);
        c ^= b; c -= Rot(b, 16);
        a ^= c; a -= Rot(c, 4);
        b ^= a; b -= Rot(a, 14);
        c ^= b; c -= Rot(b, 24);
        return c;
    }

    static uint Rot(uint x, int k) => (x << k) | (x >> (32 - k));
}
