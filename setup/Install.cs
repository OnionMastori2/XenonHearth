// The work behind the installer: reads the player's disc and writes the game in either form.
// Kept to C# 5 so the compiler that comes with Windows can build it.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;

namespace XenonHearth
{
    /// <summary>A problem to show the player as it is.</summary>
    class SetupError : Exception { public SetupError(string m) : base(m) { } }

    /// <summary>What tools/make_setup.py packed into the program.</summary>
    class Payload
    {
        public string Version, Folder, TitleId, Product, DataSha1, AudioSha1, Repo;
        public long DataSize, AudioSize, Need;
        public byte[] Stamp, Header;
        public readonly List<KeyValuePair<string, byte[]>> Files = new List<KeyValuePair<string, byte[]>>();

        public static Stream Resource(string name)
        {
            Stream s = Assembly.GetExecutingAssembly().GetManifestResourceStream(name);
            if (s == null) throw new SetupError("Setup is incomplete. Download it again.");
            return s;
        }

        /// <summary>Only the facts, without unpacking the game program.</summary>
        public static Payload Info()
        {
            Payload p = new Payload();
            using (StreamReader r = new StreamReader(Resource("info"), Encoding.UTF8))
            {
                Dictionary<string, string> d = new Dictionary<string, string>();
                for (string l; (l = r.ReadLine()) != null; )
                {
                    int i = l.IndexOf('=');
                    if (i > 0) d[l.Substring(0, i)] = l.Substring(i + 1);
                }
                p.Version = d["version"]; p.Folder = d["folder"]; p.TitleId = d["title_id"]; p.Product = d["product"]; p.Repo = d["repo"];
                p.DataSha1 = d["data_sha1"]; p.AudioSha1 = d["audio_sha1"];
                p.DataSize = long.Parse(d["data_size"]); p.AudioSize = long.Parse(d["audio_size"]); p.Need = long.Parse(d["need"]);
            }
            return p;
        }

        public void Unpack()
        {
            if (Files.Count > 0) return;
            using (BinaryReader r = new BinaryReader(new GZipStream(Resource("payload"), CompressionMode.Decompress), Encoding.UTF8))
            {
                Stamp = Exactly(r, 4);
                Header = Exactly(r, r.ReadInt32());
                for (int n = r.ReadInt32(); n > 0; n--)
                {
                    string name = r.ReadString();
                    Files.Add(new KeyValuePair<string, byte[]>(name, Exactly(r, r.ReadInt32())));
                }
            }
        }

        static byte[] Exactly(BinaryReader r, int n)
        {
            byte[] b = new byte[n];
            if (Disc.Fill(r.BaseStream, b, 0, n) != n) throw new SetupError("Setup is damaged. Download it again.");
            return b;
        }
    }

    /// <summary>The two tracks of the player's dump, whatever way it is split into files.</summary>
    class Disc
    {
        string dataPath, audioPath;
        long audioAt;
        int raw = 2352, skip = 16;
        readonly Payload want;

        public static int Fill(Stream s, byte[] b, int at, int n)
        {
            int got = 0;
            while (got < n)
            {
                int k = s.Read(b, at + got, n - got);
                if (k <= 0) break;
                got += k;
            }
            return got;
        }

        class Track { public string File; public bool Audio; }

        static List<Track> ReadCue(string cue)
        {
            List<Track> list = new List<Track>();
            string dir = Path.GetDirectoryName(Path.GetFullPath(cue)), file = null;
            if (new FileInfo(cue).Length > 1 << 20) throw new SetupError("That .cue file is not a cue sheet.");
            string text = File.ReadAllText(cue, Encoding.UTF8);
            if (text.IndexOf('\uFFFD') >= 0) text = File.ReadAllText(cue, Encoding.Default);
            foreach (string l in text.Split('\r', '\n'))
            {
                Match m = Regex.Match(l, "^\\s*FILE\\s+(?:\"(.+)\"|(\\S+))", RegexOptions.IgnoreCase);
                if (m.Success)
                {
                    string n = m.Groups[1].Success ? m.Groups[1].Value : m.Groups[2].Value;
                    try { file = Path.Combine(dir, n); }
                    catch (ArgumentException) { throw new SetupError("The .cue file names a file that cannot exist: " + n); }
                    if (!File.Exists(file))
                    {   // a cue often keeps a full path from another PC
                        string near = Path.Combine(dir, n.Substring(n.LastIndexOfAny(new char[] { '/', '\\' }) + 1));
                        if (File.Exists(near)) file = near;
                    }
                }
                m = Regex.Match(l, "^\\s*TRACK\\s+\\d+\\s+(\\S+)", RegexOptions.IgnoreCase);
                if (m.Success && file != null) list.Add(new Track { File = file, Audio = m.Groups[1].Value.ToUpperInvariant() == "AUDIO" });
            }
            return list;
        }

        public Disc(string path, Payload want)
        {
            this.want = want;
            if (!File.Exists(path)) throw new SetupError("That file does not exist.");
            string ext = Path.GetExtension(path).ToLowerInvariant();
            if (ext == ".chd" || ext == ".zip" || ext == ".7z" || ext == ".rar")
                throw new SetupError("Extract the disc to .cue and .bin files first.");
            List<Track> tracks = null;
            if (ext == ".cue") tracks = ReadCue(path);
            else
                foreach (string cue in Directory.GetFiles(Path.GetDirectoryName(Path.GetFullPath(path)), "*.cue"))
                {   // a .bin was picked: find the sheet that goes with it
                    List<Track> t = ReadCue(cue);
                    if (t.Exists(delegate(Track x) { return string.Equals(Path.GetFullPath(x.File), Path.GetFullPath(path), StringComparison.OrdinalIgnoreCase); })) { tracks = t; break; }
                }
            if (tracks == null) throw new SetupError("Choose the .cue file of your disc, with its .bin files beside it.");
            if (tracks.Count < 2 || tracks[0].Audio || !tracks[1].Audio) throw new SetupError("This is not Magic Knight Rayearth (USA).");
            dataPath = tracks[0].File; audioPath = tracks[1].File;
            foreach (Track t in tracks)
                if (!File.Exists(t.File)) throw new SetupError("Missing file: " + Path.GetFileName(t.File));

            byte[] b = new byte[2352];
            using (FileStream f = File.OpenRead(dataPath)) Fill(f, b, 0, b.Length);
            bool sync = b[0] == 0 && b[11] == 0;
            for (int i = 1; i < 11; i++) sync &= b[i] == 0xFF;
            if (!sync) { raw = 2048; skip = 0; }
            string id = Encoding.ASCII.GetString(b, skip, 256);
            if (!id.StartsWith("SEGA SEGASATURN")) throw new SetupError("This is not a Sega Saturn disc.");
            if (id.Substring(32, 16) != want.Product) throw new SetupError("This is not the USA version of Magic Knight Rayearth.");
            long sectors = want.DataSize / 2048;
            if (new FileInfo(dataPath).Length < sectors * raw) throw new SetupError("The disc's data track is incomplete.");
            // in one file, the audio track follows the data track; else it has a file of its own
            audioAt = string.Equals(dataPath, audioPath, StringComparison.OrdinalIgnoreCase) ? sectors * raw : 0;
            if (new FileInfo(audioPath).Length <= audioAt) throw new SetupError("The disc's audio track is missing.");
        }

        public bool IsSource(string p)
        {
            p = Path.GetFullPath(p);
            return string.Equals(p, Path.GetFullPath(dataPath), StringComparison.OrdinalIgnoreCase) || string.Equals(p, Path.GetFullPath(audioPath), StringComparison.OrdinalIgnoreCase);
        }

        public Stream Data() { return new Source(dataPath, 0, raw, skip, 2048, want.DataSize, want.DataSha1); }
        public Stream Audio() { return new Source(audioPath, audioAt, 2352, 0, 2352, want.AudioSize, null); }

        /// <summary>The wanted bytes of each sector, checked against the known disc once all of it is read.</summary>
        class Source : Stream
        {
            readonly FileStream f; readonly int raw, skip, keep; readonly long size; readonly string sha;
            readonly HashAlgorithm h = SHA1.Create();
            readonly byte[] buf, cut; int have, at; long done;

            public Source(string path, long start, int raw, int skip, int keep, long size, string sha)
            {
                f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16);
                f.Position = start;
                this.raw = raw; this.skip = skip; this.keep = keep; this.size = size; this.sha = sha;
                buf = new byte[raw * 512]; cut = new byte[keep * 512];
            }

            public override int Read(byte[] b, int o, int n)
            {
                if (done == size) return 0;
                if (at == have)
                {
                    int s = Fill(f, buf, 0, buf.Length) / raw;
                    if (s == 0)
                    {
                        if (sha != null) throw new SetupError("The disc's data track is incomplete.");
                        s = 512; Array.Clear(buf, 0, buf.Length);           // a shorter audio track ends in silence
                    }
                    for (int i = 0; i < s; i++) Buffer.BlockCopy(buf, i * raw + skip, cut, i * keep, keep);
                    have = (int)Math.Min(s * keep, size - done); at = 0;
                    h.TransformBlock(cut, 0, have, null, 0);
                }
                n = Math.Min(n, have - at);
                Buffer.BlockCopy(cut, at, b, o, n);
                at += n; done += n;
                if (done == size)
                {
                    h.TransformFinalBlock(cut, 0, 0);
                    if (sha != null && Hex(h.Hash) != sha)
                        throw new SetupError("Your disc files are not an exact copy of the USA disc: they are damaged, changed or another revision. Make a new copy of the disc and try again.");
                }
                return n;
            }

            protected override void Dispose(bool d) { if (d) { f.Dispose(); h.Clear(); } base.Dispose(d); }
            public override long Length { get { return size; } }
            public override bool CanRead { get { return true; } }
            public override bool CanSeek { get { return false; } }
            public override bool CanWrite { get { return false; } }
            public override long Position { get { return done; } set { throw new NotSupportedException(); } }
            public override void Flush() { }
            public override long Seek(long o, SeekOrigin s) { throw new NotSupportedException(); }
            public override void SetLength(long v) { throw new NotSupportedException(); }
            public override void Write(byte[] b, int o, int n) { throw new NotSupportedException(); }
        }

        public static string Hex(byte[] b) { return BitConverter.ToString(b).Replace("-", ""); }
    }

    class Installer
    {
        readonly Payload p; readonly Disc disc;
        readonly Action<long, long, string> report;     // done, total, what
        public volatile bool Cancel;

        public Installer(Payload p, Disc disc, Action<long, long, string> report) { this.p = p; this.disc = disc; this.report = report; }

        // ---- where things go

        /// <summary>Folder of the package, given the folder the player chose.</summary>
        public static string ContentFolder(Payload p, string to)
        {
            string root = Path.GetFullPath(to);
            if (!string.Equals(Path.GetFileName(root.TrimEnd('\\', '/')), "Content", StringComparison.OrdinalIgnoreCase)) root = Path.Combine(root, "Content");
            return Path.Combine(root, "0000000000000000", p.TitleId, "000D0000");
        }

        public static string PlainFolder(Payload p, string to)
        {
            string root = Path.GetFullPath(to);
            return string.Equals(Path.GetFileName(root.TrimEnd('\\', '/')), p.Folder, StringComparison.OrdinalIgnoreCase) ? root : Path.Combine(root, p.Folder);
        }

        /// <summary>Packages of this game already there: each version is a new file, so the console would show both.</summary>
        public static string[] OldPackages(Payload p, string to)
        {
            string d = ContentFolder(p, to);
            return Directory.Exists(d) ? Directory.GetFiles(d) : new string[0];
        }

        void Check() { if (Cancel) throw new OperationCanceledException(); }

        // ---- plain XEX

        static readonly string[] PlainFiles = { "default.xex", "media/border.jpg", "media/logo.png", "disc/rayearth.cue" };

        public string Plain(string to)
        {
            string root = PlainFolder(p, to), first = null;
            for (string d = root; !Directory.Exists(d); d = Path.GetDirectoryName(d)) first = d;
            List<string> parts = new List<string>();
            try
            {
                report(0, 1, "Unpacking the game program…");
                p.Unpack();
                long done = 0, total = p.DataSize + p.AudioSize;
                Action<string, Stream> put = delegate(string name, Stream s)
                {
                    string f = Path.Combine(root, name.Replace('/', Path.DirectorySeparatorChar));
                    if (disc.IsSource(f)) throw new SetupError("Your disc files are in that folder. Choose another place.");
                    Directory.CreateDirectory(Path.GetDirectoryName(f));
                    parts.Add(f);
                    byte[] b = new byte[1 << 20];
                    using (s) using (FileStream o = new FileStream(f + ".part", FileMode.Create, FileAccess.Write, FileShare.None, 1 << 16))
                    {
                        for (int n; (n = s.Read(b, 0, b.Length)) > 0; )
                        {
                            Check();
                            o.Write(b, 0, n);
                            if (s is MemoryStream) continue;
                            done += n; report(done, total, "Copying the game from your disc…");
                        }
                        o.Flush(true);
                    }
                };
                foreach (KeyValuePair<string, byte[]> f in p.Files)
                    if (Array.IndexOf(PlainFiles, f.Key) >= 0) put(f.Key, new MemoryStream(f.Value));
                put("disc/track01.iso", disc.Data());
                put("disc/track02.bin", disc.Audio());
                Check();
                report(1, 1, "Finishing…");
                foreach (string f in parts) Replace(f);
                return root;
            }
            catch
            {
                foreach (string f in parts) Remove(f + ".part");
                Prune(first);
                throw;
            }
        }

        // ---- package

        const int B = 0x1000, H1 = 170, H2 = H1 * H1, H3 = H2 * H1, DATA = 0xB000;

        // Position of block n: one table of hashes per 170 blocks, one per 170 of those, and one over all.
        static long Place(long n)
        {
            long r = n + n / H1 + 1;
            if (n >= H1) r += n / H2 + 1;
            if (n >= H2) r += n / H3 + 1;
            return r;
        }
        static long L0(long n) { return Place(n - n % H1) - 1; }
        static long L1(long n) { return n < H2 ? Place(H1) - 2 : Place(n - n % H2) - 2; }
        static long L2() { return Place(H2) - 3; }

        static void BE(byte[] b, int at, long v, int n) { for (int i = 0; i < n; i++) b[at + i] = (byte)(v >> 8 * (n - 1 - i)); }
        static void LE24(byte[] b, int at, int v) { b[at] = (byte)v; b[at + 1] = (byte)(v >> 8); b[at + 2] = (byte)(v >> 16); }

        class Entry { public string Name; public int Parent, Start, Blocks; public long Size; public Func<Stream> Open; }

        /// <summary>One table: a hash, a state and the next block for each of 170 blocks, then the total.</summary>
        class Table
        {
            readonly byte[] b = new byte[B]; int n;
            public void Add(byte[] hash, int off, int state, int next) { Buffer.BlockCopy(hash, off, b, n * 24, 20); BE(b, n * 24 + 20, (long)state << 24 | (uint)next, 4); n++; }
            public byte[] Take(int total) { byte[] r = (byte[])b.Clone(); BE(r, 0xFF0, total, 4); Array.Clear(b, 0, B); n = 0; return r; }
        }

        public string Package(string to, bool replaceOld)
        {
            string dir = ContentFolder(p, to), first = null, tmp = Path.Combine(dir, "XenonHearth.part");
            for (string d = dir; !Directory.Exists(d); d = Path.GetDirectoryName(d)) first = d;
            try
            {
                report(0, 1, "Unpacking the game program…");
                p.Unpack();
                Directory.CreateDirectory(dir);
                string name;
                using (FileStream f = new FileStream(tmp, FileMode.Create, FileAccess.ReadWrite, FileShare.None, 1 << 16)) { name = Write(f); f.Flush(true); }
                Check();
                report(1, 1, "Finishing…");
                string final = Path.Combine(dir, name);
                Replace(final, tmp);
                if (replaceOld)
                    foreach (string old in Directory.GetFiles(dir))
                        if (!string.Equals(Path.GetFileName(old), name, StringComparison.OrdinalIgnoreCase)) Remove(old);
                return final;
            }
            catch { Remove(tmp); Prune(first); throw; }
        }

        string Write(FileStream f)
        {
            // the list of files, folders first
            List<Entry> list = new List<Entry>();
            List<Entry> files = new List<Entry>();
            Dictionary<string, int> dirs = new Dictionary<string, int>(); dirs[""] = 0xFFFF;
            Action<string, long, Func<Stream>> add = delegate(string n, long size, Func<Stream> open)
            {
                int cut = n.IndexOf('/');
                string d = cut < 0 ? "" : n.Substring(0, cut);
                if (!dirs.ContainsKey(d)) { dirs[d] = list.Count; list.Add(new Entry { Name = d, Parent = 0xFFFF }); }
                files.Add(new Entry { Name = n.Substring(cut + 1), Parent = dirs[d], Size = size, Open = open });
            };
            foreach (KeyValuePair<string, byte[]> x in p.Files) { byte[] v = x.Value; add(x.Key, v.Length, delegate { return new MemoryStream(v); }); }
            add("disc/track01.iso", p.DataSize, disc.Data);
            add("disc/track02.bin", p.AudioSize, disc.Audio);
            list.AddRange(files);

            int ntable = (list.Count * 64 + B - 1) / B, at = ntable;
            byte[] listing = new byte[ntable * B];
            HashSet<int> last = new HashSet<int>(); last.Add(ntable - 1);
            for (int i = 0; i < list.Count; i++)
            {
                Entry e = list[i]; int o = i * 64;
                byte[] n = Encoding.ASCII.GetBytes(e.Name);
                Buffer.BlockCopy(n, 0, listing, o, n.Length);
                listing[o + 40] = (byte)(n.Length | (e.Open == null ? 0x80 : 0x40));
                if (e.Open != null) { e.Start = at; e.Blocks = (int)((e.Size + B - 1) / B); at += e.Blocks; last.Add(at - 1); }
                LE24(listing, o + 41, e.Blocks); LE24(listing, o + 44, e.Blocks); LE24(listing, o + 47, e.Start);
                BE(listing, o + 50, e.Parent, 2); BE(listing, o + 52, e.Size, 4);
                Buffer.BlockCopy(p.Stamp, 0, listing, o + 56, 4); Buffer.BlockCopy(p.Stamp, 0, listing, o + 60, 4);
            }
            int total = at;
            files.Insert(0, new Entry { Size = listing.Length, Open = delegate { return new MemoryStream(listing); } });

            // the blocks, 170 at a time with the table of their hashes in front
            byte[] group = new byte[B * (H1 + 1)], top = null;
            Table t0 = new Table(), t1 = new Table(), t2 = new Table();
            int k = 0;
            Action<long, byte[]> put = delegate(long pos, byte[] b) { f.Position = DATA + pos * B; f.Write(b, 0, b.Length); };
            using (HashAlgorithm sha = SHA1.Create())
            {
                foreach (Entry e in files)
                    using (Stream s = e.Open())
                        for (long left = e.Size; left > 0; left -= B)
                        {
                            int g = k % H1, o = (g + 1) * B, want = (int)Math.Min(B, left);
                            if (Disc.Fill(s, group, o, want) != want) throw new SetupError("Setup is damaged. Download it again.");
                            Array.Clear(group, o + want, B - want);
                            t0.Add(sha.ComputeHash(group, o, B), 0, 0x80, last.Contains(k) ? 0xFFFFFF : k + 1);
                            k++;
                            if (k % H1 != 0 && k != total) continue;
                            top = t0.Take(total);
                            Buffer.BlockCopy(top, 0, group, 0, B);
                            f.Position = DATA + L0(k - 1) * B; f.Write(group, 0, (g + 2) * B);
                            t1.Add(sha.ComputeHash(top), 0, 0, 0);
                            Check();
                            report(k, total, "Building the game from your disc…");
                            if (total <= H1 || (k % H2 != 0 && k != total)) continue;
                            top = t1.Take(total); put(L1(k - 1), top);
                            t2.Add(sha.ComputeHash(top), 0, 0, 0);
                        }
                if (total > H2) { top = t2.Take(total); put(L2(), top); }

                byte[] h = (byte[])p.Header.Clone();
                BE(h, 0x34C, f.Length - DATA, 8);
                h[0x37C] = (byte)ntable; h[0x37D] = (byte)(ntable >> 8);
                Buffer.BlockCopy(sha.ComputeHash(top), 0, h, 0x381, 20);
                BE(h, 0x395, total, 4);
                byte[] id = sha.ComputeHash(h, 0x344, DATA - 0x344);
                Buffer.BlockCopy(id, 0, h, 0x32C, 20);
                f.Position = 0; f.Write(h, 0, h.Length);
                return Disc.Hex(id) + "58";
            }
        }

        // ---- files

        static void Replace(string f) { Replace(f, f + ".part"); }
        static void Replace(string f, string from) { if (File.Exists(f)) { File.SetAttributes(f, FileAttributes.Normal); File.Delete(f); } File.Move(from, f); }
        static void Remove(string f)
        {
            try { if (File.Exists(f)) { File.SetAttributes(f, FileAttributes.Normal); File.Delete(f); } }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }

        /// <summary>After a failure, removes the empty folders this run made.</summary>
        static void Prune(string first)
        {
            if (first == null || !Directory.Exists(first)) return;
            try
            {
                foreach (string d in Directory.GetDirectories(first)) Prune(d);
                if (Directory.GetFileSystemEntries(first).Length == 0) Directory.Delete(first);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }
}
