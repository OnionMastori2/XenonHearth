// The installer's window.
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Windows.Forms;

namespace XenonHearth
{
    static class Look
    {
        public static readonly Color Back = Color.FromArgb(24, 7, 12), Panel = Color.FromArgb(44, 13, 21), Raised = Color.FromArgb(96, 19, 36),
            Hot = Color.FromArgb(126, 27, 48), Line = Color.FromArgb(96, 58, 44), Gold = Color.FromArgb(240, 200, 104), Text = Color.FromArgb(246, 238, 230),
            Dim = Color.FromArgb(196, 176, 168), Bad = Color.FromArgb(255, 138, 124), Good = Color.FromArgb(150, 222, 150);
        public static float Scale = 1;
        public static int S(int v) { return (int)Math.Round(v * Scale); }
        public static Rectangle R(int x, int y, int w, int h) { return new Rectangle(S(x), S(y), S(w), S(h)); }
        public static Font F(float px, bool bold) { return new Font("Segoe UI", px * Scale, bold ? FontStyle.Bold : FontStyle.Regular, GraphicsUnit.Pixel); }
    }

    /// <summary>A button in the game's colours.</summary>
    class GoldButton : Button
    {
        bool hot; public bool Primary;
        public GoldButton() { SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true); Cursor = Cursors.Hand; }
        protected override void OnMouseEnter(EventArgs e) { hot = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hot = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnPaint(PaintEventArgs e)
        {
            Color back = !Enabled ? Look.Panel : Primary ? (hot ? Color.FromArgb(255, 220, 132) : Look.Gold) : hot ? Look.Hot : Look.Raised;
            Color fore = !Enabled ? Color.FromArgb(140, 116, 112) : Primary ? Look.Back : Look.Text;
            e.Graphics.Clear(back);
            Rectangle r = new Rectangle(0, 0, Width - 1, Height - 1);
            using (Pen p = new Pen(Enabled ? Look.Gold : Look.Line)) e.Graphics.DrawRectangle(p, r);
            if (Focused && ShowFocusCues) using (Pen p = new Pen(fore)) { p.DashStyle = DashStyle.Dot; r.Inflate(-Look.S(4), -Look.S(4)); e.Graphics.DrawRectangle(p, r); }
            TextRenderer.DrawText(e.Graphics, Text, Font, ClientRectangle, fore, TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter);
        }
    }

    /// <summary>One of the two ways to install: a radio button drawn as a card.</summary>
    class Card : RadioButton
    {
        public string Detail; bool hot;
        public Card() { SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true); Cursor = Cursors.Hand; }
        protected override void OnMouseEnter(EventArgs e) { hot = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hot = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnCheckedChanged(EventArgs e) { Invalidate(); base.OnCheckedChanged(e); }
        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Checked ? Look.Raised : hot && Enabled ? Color.FromArgb(62, 17, 28) : Look.Panel);
            int w = Look.S(Checked ? 2 : 1);
            using (Pen p = new Pen(Checked ? Look.Gold : Look.Line, w)) g.DrawRectangle(p, w / 2, w / 2, Width - w, Height - w);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using (Pen p = new Pen(Checked ? Look.Gold : Look.Dim, Look.Scale * 1.5f)) g.DrawEllipse(p, Look.S(13), Look.S(14), Look.S(14), Look.S(14));
            if (Checked) using (Brush b = new SolidBrush(Look.Gold)) g.FillEllipse(b, Look.S(17), Look.S(18), Look.S(6), Look.S(6));
            using (Font f = Look.F(15, true)) TextRenderer.DrawText(g, Text, f, new Point(Look.S(34), Look.S(10)), Checked ? Look.Gold : Look.Text, TextFormatFlags.NoPadding);
            TextRenderer.DrawText(g, Detail, Font, new Rectangle(Look.S(34), Look.S(33), Width - Look.S(44), Height - Look.S(36)), Checked ? Look.Text : Look.Dim, TextFormatFlags.WordBreak | TextFormatFlags.NoPadding);
            if (Focused && ShowFocusCues) using (Pen p = new Pen(Look.Text)) { p.DashStyle = DashStyle.Dot; g.SmoothingMode = SmoothingMode.None; g.DrawRectangle(p, Look.S(4), Look.S(4), Width - Look.S(9), Height - Look.S(9)); }
        }
    }

    class Bar : Control
    {
        double v;
        public Bar() { SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true); }
        public double Value { set { if (Math.Abs(v - value) > .001 || value == 0 || value == 1) { v = value; Invalidate(); } } }
        protected override void OnPaint(PaintEventArgs e)
        {
            e.Graphics.Clear(Look.Panel);
            int w = (int)(Width * v);
            if (w > 0) using (LinearGradientBrush b = new LinearGradientBrush(ClientRectangle, Color.FromArgb(200, 40, 50), Look.Gold, 0f)) e.Graphics.FillRectangle(b, 0, 0, w, Height);
            using (Pen p = new Pen(Look.Line)) e.Graphics.DrawRectangle(p, 0, 0, Width - 1, Height - 1);
        }
    }

    class MainWindow : Form
    {
        readonly Payload info = Payload.Info();
        readonly TextBox disc = new TextBox(), dest = new TextBox();
        readonly GoldButton pickDisc = new GoldButton(), pickDest = new GoldButton(), go = new GoldButton(), show = new GoldButton();
        readonly Card content = new Card(), plain = new Card();
        readonly Label discNote = new Label(), destNote = new Label(), status = new Label();
        readonly Bar bar = new Bar();
        readonly System.Windows.Forms.Timer settle = new System.Windows.Forms.Timer();
        readonly Image side, logo;
        Disc checkedDisc; Installer running; string result; bool closing;

        public MainWindow()
        {
            using (Stream s = Payload.Resource("side")) side = new Bitmap(s);
            using (Stream s = Payload.Resource("logo")) logo = new Bitmap(s);
            Text = "XenonHearth Setup";
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch (Exception) { }
            AutoScaleMode = AutoScaleMode.None; FormBorderStyle = FormBorderStyle.FixedSingle; MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen; ClientSize = new Size(Look.S(740), Look.S(560));
            BackColor = Look.Back; ForeColor = Look.Text; Font = Look.F(13, false); DoubleBuffered = true; AllowDrop = true;

            Heading("1   Your game disc", 124);
            PathRow(disc, pickDisc, 147, "Your disc's .cue file");
            Note(discNote, 180, 18);
            Heading("2   Install as", 206);
            Option(content, "Content Folder", "Shows under Arcade on the dashboard.", 192);
            Option(plain, "Plain XEX", "A folder with default.xex, for launchers like Aurora.", 460);
            content.Checked = true;
            Heading("3   Install to", 322);
            PathRow(dest, pickDest, 345, "Folder or drive to install to");
            Note(destNote, 378, 36);

            bar.Bounds = Look.R(194, 428, 522, 12); Controls.Add(bar);
            Note(status, 446, 54);
            Button(show, "Open Folder", 440, 508, 130, 36); show.Visible = false;
            Button(go, "Install", 582, 508, 134, 36); go.Primary = true; go.Font = Look.F(15, true);
            LinkLabel link = new LinkLabel();
            link.Text = "Version " + info.Version + "  ·  GitHub"; link.LinkArea = new LinkArea(link.Text.Length - 6, 6);
            link.Bounds = Look.R(192, 517, 230, 20); link.ForeColor = Look.Dim; link.LinkColor = Look.Gold; link.ActiveLinkColor = Look.Text; link.UseMnemonic = false;
            link.LinkClicked += delegate { Open(info.Repo); };
            Controls.Add(link);

            pickDisc.Click += delegate { PickDisc(); };
            pickDest.Click += delegate { string d = FolderPicker.Show(this, "Choose where to install", dest.Text); if (d != null) dest.Text = d; };
            settle.Interval = 250; settle.Tick += delegate { settle.Stop(); LookAtDisc(); LookAtDest(); };
            disc.TextChanged += delegate { Changed(); };
            dest.TextChanged += delegate { Changed(); };
            content.CheckedChanged += delegate { Changed(); };
            go.Click += delegate { if (running == null) Start(); else { running.Cancel = true; go.Enabled = false; status.Text = "Stopping…"; } };
            show.Click += delegate { Reveal(); };
            DragEnter += delegate(object o, DragEventArgs e) { if (running == null && e.Data.GetDataPresent(DataFormats.FileDrop)) e.Effect = DragDropEffects.Copy; };
            DragDrop += delegate(object o, DragEventArgs e)
            {
                string[] f = e.Data.GetData(DataFormats.FileDrop) as string[];
                if (f == null || f.Length == 0 || running != null) return;
                if (Directory.Exists(f[0])) dest.Text = f[0]; else disc.Text = f[0];
            };
            AcceptButton = go;
            LookAtDisc(); LookAtDest();
        }

        // ---- layout

        void Heading(string text, int y)
        {
            Label l = new Label(); l.Text = text; l.Font = Look.F(15, true); l.ForeColor = Look.Gold; l.Bounds = Look.R(192, y, 524, 21); l.Padding = Padding.Empty;
            Controls.Add(l);
        }
        void Note(Label l, int y, int h) { l.Bounds = Look.R(192, y, 524, h); l.ForeColor = Look.Dim; l.UseMnemonic = false; Controls.Add(l); }
        void PathRow(TextBox t, GoldButton b, int y, string name)
        {
            Panel p = new Panel(); p.Bounds = Look.R(194, y, 414, 29); p.BackColor = Look.Panel;
            p.Paint += delegate(object o, PaintEventArgs e) { using (Pen q = new Pen(Look.Line)) e.Graphics.DrawRectangle(q, 0, 0, p.Width - 1, p.Height - 1); };
            t.BorderStyle = BorderStyle.None; t.BackColor = Look.Panel; t.ForeColor = Look.Text; t.Font = Look.F(13, false); t.AccessibleName = name;
            t.Width = p.Width - Look.S(16); t.Location = new Point(Look.S(8), (p.Height - t.PreferredHeight) / 2);
            p.Controls.Add(t); Controls.Add(p);
            Button(b, "Browse…", 616, y, 100, 29); b.AccessibleName = "Browse: " + name;
        }
        void Option(Card c, string text, string detail, int x)
        {
            c.Text = text; c.Detail = detail; c.AccessibleDescription = detail; c.Bounds = Look.R(x == 192 ? 194 : 460, 230, x == 192 ? 258 : 256, 80); Controls.Add(c);
        }
        void Button(GoldButton b, string text, int x, int y, int w, int h) { b.Text = text; b.Bounds = Look.R(x, y, w, h); Controls.Add(b); }

        protected override void OnPaint(PaintEventArgs e)
        {
            e.Graphics.InterpolationMode = InterpolationMode.HighQualityBicubic;
            e.Graphics.DrawImage(side, Look.R(0, 0, 169, 560));
            e.Graphics.DrawImage(logo, Look.R(240, 10, 428, 107));
        }

        // ---- what the player chose

        void Changed() { result = null; show.Visible = false; bar.Value = 0; status.Text = ""; go.Text = "Install"; settle.Stop(); settle.Start(); go.Enabled = false; }

        void PickDisc()
        {
            using (OpenFileDialog d = new OpenFileDialog())
            {
                d.Title = "Choose your Magic Knight Rayearth (USA) disc"; d.Filter = "Disc image (*.cue;*.bin)|*.cue;*.bin|All files (*.*)|*.*";
                if (d.ShowDialog(this) == DialogResult.OK) disc.Text = d.FileName;
            }
        }

        static string Clean(TextBox t) { return t.Text.Trim().Trim(new char[] { '"' }); }

        void LookAtDisc()
        {
            checkedDisc = null;
            string f = Clean(disc);
            if (f == "") Say(discNote, "Choose the .cue file of your own Magic Knight Rayearth (USA) disc.", Look.Dim);
            else
                try { checkedDisc = new Disc(f, info); Say(discNote, "Magic Knight Rayearth (USA)", Look.Good); }
                catch (Exception e) { if (!Expected(e)) throw; Say(discNote, Explain(e), Look.Bad); }
            Ready();
        }

        bool destOk;
        void LookAtDest()
        {
            destOk = false;
            string d = Clean(dest);
            if (d == "") Say(destNote, content.Checked ? "A USB drive, or any folder to copy to your console later." : "Any folder: a new one named “" + info.Folder + "” is made in it.", Look.Dim);
            else
                try
                {
                    if (!Path.IsPathRooted(d)) throw new SetupError("Choose a folder with Browse, or type its full path.");
                    if (File.Exists(d)) throw new SetupError("That is a file. Choose a folder.");
                    string to = content.Checked ? Installer.ContentFolder(info, d) : Installer.PlainFolder(info, d);
                    string root = Path.GetPathRoot(to);
                    if (!Directory.Exists(root)) throw new SetupError("Drive " + root + " is not available.");
                    long free = Free(root);
                    if (free >= 0 && free < info.Need) throw new SetupError("Not enough room: " + Mb(info.Need) + " needed, " + Mb(free) + " free on " + root);
                    destOk = true;
                    Say(destNote, "Installs to " + to + "\r\n" + Mb(info.Need) + " needed" + (free >= 0 ? ", " + Mb(free) + " free" : ""), Look.Dim);
                }
                catch (Exception e) { if (!Expected(e)) throw; Say(destNote, Explain(e), Look.Bad); }
            Ready();
        }

        static long Free(string root) { try { return new DriveInfo(root).AvailableFreeSpace; } catch (ArgumentException) { return -1; } catch (IOException) { return -1; } }
        static string Mb(long b) { return b >= 10L << 30 ? (b >> 30) + " GB" : b >= 1L << 30 ? (b / 1073741824.0).ToString("0.0") + " GB" : (b >> 20) + " MB"; }
        static void Say(Label l, string s, Color c) { l.Text = s; l.ForeColor = c; }
        void Ready() { go.Enabled = checkedDisc != null && destOk && result == null; }

        static bool Expected(Exception e) { return e is SetupError || e is IOException || e is UnauthorizedAccessException || e is ArgumentException || e is NotSupportedException || e is System.Security.SecurityException; }
        static string Explain(Exception e)
        {
            if (e is SetupError) return e.Message;
            if (e is UnauthorizedAccessException || e is System.Security.SecurityException) return "Windows does not allow writing there. Choose another folder.";
            if (e is ArgumentException || e is NotSupportedException) return "That is not a valid path.";
            int code = Marshal.GetHRForException(e) & 0xFFFF;
            if (code == 0x70 || code == 0x27) return "The drive is full. Free some room and try again.";
            return e.Message;
        }

        // ---- installing

        void Start()
        {
            string to = Clean(dest); bool pack = content.Checked, replace = false; Disc d = checkedDisc;
            try
            {
                if (pack && Installer.OldPackages(info, to).Length > 0)
                {
                    DialogResult r = MessageBox.Show(this, "A version of Magic Knight Rayearth is already installed there.\n\nReplace it? Your saved games are kept.", Text, MessageBoxButtons.OKCancel, MessageBoxIcon.Question);
                    if (r != DialogResult.OK) return;
                    replace = true;
                }
            }
            catch (Exception e) { if (!Expected(e)) throw; Say(status, Explain(e), Look.Bad); return; }

            Busy(true);
            Say(status, "Starting…", Look.Text);
            int last = 0;
            running = new Installer(info, d, delegate(long done, long total, string what)
            {
                int now = Environment.TickCount;
                if (done != total && done != 0 && now - last < 60) return;
                last = now;
                Post(delegate { if (running == null || running.Cancel) return; bar.Value = (double)done / total; status.Text = what + (done > 0 && done < total ? "  " + done * 100 / total + "%" : ""); });
            });
            Installer job = running;
            Thread t = new Thread(delegate()
            {
                string made = null; Exception bad = null;
                try { made = pack ? job.Package(to, replace) : job.Plain(to); }
                catch (Exception e) { bad = e; }
                Post(delegate { Done(made, bad, pack, to); });
            });
            t.IsBackground = true; t.Start();
        }

        void Post(MethodInvoker m) { try { BeginInvoke(m); } catch (InvalidOperationException) { } }

        void Busy(bool on)
        {
            pickDisc.Enabled = pickDest.Enabled = content.Enabled = plain.Enabled = !on;
            disc.ReadOnly = dest.ReadOnly = on;
            go.Text = on ? "Cancel" : "Install"; go.Enabled = true;
        }

        void Done(string made, Exception bad, bool pack, string to)
        {
            running = null; Busy(false);
            if (closing) { Close(); return; }
            if (bad != null)
            {
                bar.Value = 0;
                if (bad is OperationCanceledException) Say(status, "Cancelled. Nothing was installed.", Look.Dim);
                else Say(status, Explain(bad), Look.Bad);
                return;
            }
            result = made; bar.Value = 1; show.Visible = true; go.Text = "Installed"; go.Enabled = false; show.Focus();
            bool usb = false;
            try { usb = new DriveInfo(Path.GetPathRoot(Path.GetFullPath(to))).DriveType == DriveType.Removable; } catch (ArgumentException) { }
            string root = Path.GetPathRoot(Path.GetFullPath(to));
            string c = Path.GetFullPath(to).TrimEnd('\\', '/');
            bool atRoot = c.Length <= root.Length || string.Equals(c, Path.Combine(root, "Content"), StringComparison.OrdinalIgnoreCase);
            Say(status, pack ? (usb && atRoot ? "Installed. Plug the drive into your console: the game is under Arcade."
                                    : "Installed. Copy the Content folder to the root of your console's hard disk or a USB drive. The game is under Arcade.")
                             : "Installed. Copy the “" + info.Folder + "” folder to your console and start default.xex in it.", Look.Good);
        }

        void Reveal()
        {
            if (result == null) return;
            // for a package, the Content folder itself is what gets copied
            string sel = result;
            if (File.Exists(result)) for (int i = 0; i < 4; i++) sel = Path.GetDirectoryName(sel);
            try { Process.Start("explorer.exe", "/select,\"" + sel + "\""); } catch (Exception) { Open(Path.GetDirectoryName(sel)); }
        }
        static void Open(string what) { try { Process.Start(what); } catch (Exception) { } }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            if (running != null)
            {
                e.Cancel = true;
                if (!closing && MessageBox.Show(this, "Stop installing?", Text, MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes)
                {
                    closing = true;
                    if (running == null) { e.Cancel = false; return; }
                    running.Cancel = true; go.Enabled = false; status.Text = "Stopping…";
                }
            }
            base.OnFormClosing(e);
        }
    }

    /// <summary>The modern folder window; the old one where it is missing.</summary>
    static class FolderPicker
    {
        public static string Show(IWin32Window owner, string title, string start)
        {
            try
            {
                IFileDialog d = (IFileDialog)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7"), true));
                try
                {
                    uint o; d.GetOptions(out o); d.SetOptions(o | 0x20 | 0x40);         // folders, real ones
                    d.SetTitle(title);
                    int hr = d.Show(owner.Handle);
                    if (hr == unchecked((int)0x800704C7)) return null;                  // cancelled
                    Marshal.ThrowExceptionForHR(hr);
                    IShellItem item; d.GetResult(out item);
                    IntPtr s; item.GetDisplayName(0x80058000, out s);
                    try { return Marshal.PtrToStringUni(s); } finally { Marshal.FreeCoTaskMem(s); }
                }
                finally { Marshal.ReleaseComObject(d); }
            }
            catch (Exception)
            {
                using (FolderBrowserDialog f = new FolderBrowserDialog())
                {
                    f.Description = title; f.SelectedPath = start;
                    return f.ShowDialog(owner) == DialogResult.OK ? f.SelectedPath : null;
                }
            }
        }

        [ComImport, Guid("42F85136-DB7E-439C-85F1-E4075D135FC8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IFileDialog
        {
            [PreserveSig] int Show(IntPtr owner);
            void SetFileTypes(uint n, IntPtr specs);
            void SetFileTypeIndex(uint i);
            void GetFileTypeIndex(out uint i);
            void Advise(IntPtr events, out uint cookie);
            void Unadvise(uint cookie);
            void SetOptions(uint o);
            void GetOptions(out uint o);
            void SetDefaultFolder(IShellItem i);
            void SetFolder(IShellItem i);
            void GetFolder(out IShellItem i);
            void GetCurrentSelection(out IShellItem i);
            void SetFileName([MarshalAs(UnmanagedType.LPWStr)] string s);
            void GetFileName(out IntPtr s);
            void SetTitle([MarshalAs(UnmanagedType.LPWStr)] string s);
            void SetOkButtonLabel([MarshalAs(UnmanagedType.LPWStr)] string s);
            void SetFileNameLabel([MarshalAs(UnmanagedType.LPWStr)] string s);
            void GetResult(out IShellItem i);
        }

        [ComImport, Guid("43826D1E-E718-42EE-BC55-A1E261C37BFE"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IShellItem
        {
            void BindToHandler(IntPtr bc, ref Guid h, ref Guid iid, out IntPtr o);
            void GetParent(out IShellItem i);
            void GetDisplayName(uint kind, out IntPtr s);
        }
    }

    static class Program
    {
        [STAThread]
        static int Main(string[] a)
        {
            // without a window: Setup.exe content|xex "disc.cue" "folder"  (0 = done, 1 = failed)
            if (a.Length == 3 && (a[0] == "content" || a[0] == "xex"))
                try
                {
                    Payload p = Payload.Info();
                    Installer i = new Installer(p, new Disc(a[1], p), delegate { });
                    Console.WriteLine(a[0] == "content" ? i.Package(a[2], false) : i.Plain(a[2]));
                    return 0;
                }
                catch (Exception e) { Console.WriteLine(e.Message); return 1; }

            using (Graphics g = Graphics.FromHwnd(IntPtr.Zero)) Look.Scale = g.DpiX / 96f;
            string s = Environment.GetEnvironmentVariable("XH_SETUP_SCALE");
            if (s != null) float.TryParse(s, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out Look.Scale);
            Rectangle room = Screen.PrimaryScreen.WorkingArea;          // never larger than the screen
            Look.Scale = Math.Max(.5f, Math.Min(Look.Scale, Math.Min(room.Width / 760f, room.Height / 610f)));
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            try { Application.Run(new MainWindow()); return 0; }
            catch (Exception e)
            {
                MessageBox.Show("Setup could not start. Please report this:\n\n" + e, "XenonHearth Setup", MessageBoxButtons.OK, MessageBoxIcon.Error);
                return 1;
            }
        }
    }
}
