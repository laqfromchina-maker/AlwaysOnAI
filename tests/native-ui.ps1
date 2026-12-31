[CmdletBinding()]
param([ValidateSet('XP','98')][string[]]$Variant = @('XP','98'))

# Development host only. Every case launches its own binary on a private desktop.
# Never attach to an existing process, enumerate the user's desktop, send keys,
# use the clipboard, read a saved profile or fall back to a public API.
$ErrorActionPreference = 'Stop'
if (!('AlwaysOnAI.NativeWindowTest' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

namespace AlwaysOnAI {
public sealed class NativeWindowTest {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Startup {
        public int size;
        public string reserved, desktop, title;
        public int x, y, width, height, xchars, ychars, fill, flags;
        public short show, reservedBytes;
        public IntPtr reservedPtr, stdin, stdout, stderr;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct ProcessInfo { public IntPtr process, thread; public uint pid, tid; }
    [StructLayout(LayoutKind.Sequential)]
    struct Memory {
        public uint size, faults;
        public UIntPtr peakWS, ws, peakPaged, paged, peakNonPaged, nonPaged, pageFile, peakPageFile, privateBytes;
    }
    delegate bool WindowCallback(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr CreateDesktop(string name, IntPtr device, IntPtr mode, uint flags, uint access, IntPtr attributes);
    [DllImport("user32.dll", SetLastError=true)] static extern bool SetThreadDesktop(IntPtr desktop);
    [DllImport("user32.dll")] static extern IntPtr GetThreadDesktop(uint tid);
    [DllImport("user32.dll")] static extern bool CloseDesktop(IntPtr desktop);
    [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
    [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool CreateProcess(string exe, IntPtr cmd, IntPtr ps, IntPtr ts, bool inherit,
        uint flags, IntPtr env, string workingDir, ref Startup start, out ProcessInfo pi);
    [DllImport("kernel32.dll", SetLastError=true)] static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll")] static extern bool TerminateProcess(IntPtr process, uint code);
    [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr process, uint ms);
    [DllImport("kernel32.dll")] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
    [DllImport("user32.dll")] static extern bool EnumThreadWindows(uint tid, WindowCallback cb, IntPtr param);
    [DllImport("user32.dll")] static extern IntPtr GetDlgItem(IntPtr dialog, int id);
    [DllImport("user32.dll")] static extern bool IsWindowEnabled(IntPtr hwnd);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", SetLastError=true)] static extern bool PostMessageW(IntPtr h, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll", EntryPoint="SendMessageTimeoutW", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr SetTextTimed(IntPtr h, uint msg, IntPtr wp, string lp, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", EntryPoint="SendMessageTimeoutW", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr GetTextTimed(IntPtr h, uint msg, IntPtr wp, StringBuilder lp, uint flags, uint timeout, out IntPtr result);
    [DllImport("user32.dll", EntryPoint="SendMessageTimeoutW", SetLastError=true)]
    static extern IntPtr ListTimed(IntPtr h, uint msg, IntPtr wp, IntPtr lp, uint flags, uint timeout, out IntPtr result);
    [DllImport("psapi.dll", SetLastError=true)] static extern bool GetProcessMemoryInfo(IntPtr p, out Memory mem, uint size);

    const double MiB = 1048576.0;
    const string FakeKey = "local-ui-test-only";
    const string Model = "native-loopback-test";
    readonly StringBuilder log = new StringBuilder();
    readonly TcpListener listener = new TcpListener(IPAddress.Loopback, 0);
    readonly ManualResetEvent stop = new ManualResetEvent(false);
    ProcessInfo pi;
    Process child;
    IntPtr main;
    ulong peakWS, peakPrivate;
    int samples;
    double largestGap;
    Exception sampleError;

    bool Owned(IntPtr hwnd) {
        uint pid;
        return hwnd != IntPtr.Zero && !child.HasExited &&
            GetWindowThreadProcessId(hwnd, out pid) == pi.tid && pid == pi.pid;
    }
    IntPtr Control(IntPtr parent, int id) {
        if (!Owned(parent)) throw new InvalidOperationException("Unexpected dialog owner.");
        IntPtr control = GetDlgItem(parent, id);
        if (!Owned(control)) throw new InvalidOperationException("Unexpected owner of control " + id);
        return control;
    }
    void WaitUntil(Func<bool> condition, string stage) {
        var watch = Stopwatch.StartNew();
        do {
            if (child.HasExited) throw new IOException("Test process exited during " + stage);
            if (condition()) return;
            Thread.Sleep(10);
        } while (watch.ElapsedMilliseconds < 15000);
        throw new TimeoutException("Timed out during " + stage);
    }
    IntPtr Dialog(int control) {
        IntPtr found = IntPtr.Zero;
        WaitUntil(delegate {
            EnumThreadWindows(pi.tid, delegate(IntPtr w, IntPtr ignored) {
                // A partly constructed dialog can already have its first controls.
                if (Owned(w) && IsWindowVisible(w) && Owned(GetDlgItem(w, control)) && IsWindowEnabled(w)) {
                    found = w;
                    return false;
                }
                return true;
            }, IntPtr.Zero);
            return found != IntPtr.Zero;
        }, "dialog with control " + control);
        return found;
    }
    void Fill(IntPtr w, int id, string value) {
        IntPtr ret;
        if (SetTextTimed(Control(w, id), 12, IntPtr.Zero, value, 2, 2000, out ret) == IntPtr.Zero ||
            ret == IntPtr.Zero) throw new IOException("Could not set control " + id);
    }
    string Text(IntPtr w, int id) {
        var buf = new StringBuilder(8192);
        IntPtr ret;
        if (GetTextTimed(Control(w, id), 13, new IntPtr(buf.Capacity), buf, 2, 2000, out ret) == IntPtr.Zero)
            throw new IOException("Could not read control " + id);
        return buf.ToString();
    }
    void Click(IntPtr w, int id) {
        IntPtr button = Control(w, id);
        if (!IsWindowEnabled(button) || !PostMessageW(button, 0x00f5, IntPtr.Zero, IntPtr.Zero))
            throw new IOException("Could not click control " + id);
    }
    void Configure(bool restart) {
        Click(main,11);
        IntPtr settings = Dialog(23);
        string url = "http://127.0.0.1:" + ((IPEndPoint)listener.LocalEndpoint).Port + "/v1/chat/completions";
        foreach (int id in new int[] {20,21,22,23,24,60,61,62,63,64,65,66}) Control(settings,id);
        if (restart && (Text(settings,21) != url || Text(settings,22) != Model))
            throw new IOException("The saved URL and model were not prefilled.");
        Fill(settings,21,url);
        Fill(settings,22,Model);
        Fill(settings,23,FakeKey);
        if (Text(settings,21) != url || Text(settings,22) != Model)
            throw new IOException("Local test settings did not stick. Refusing to send.");
        if (listener.Pending()) throw new IOException("Unexpected automatic request.");
        if (!restart) {
            Click(settings,63);
            WaitUntil(delegate { return listener.Pending(); }, "manual model lookup");
            using (var client = listener.AcceptTcpClient())
            using (var stream = client.GetStream()) {
                string head = RequestHeader(stream);
                if (!head.StartsWith("GET /v1/models HTTP/") ||
                    head.IndexOf("Authorization: Bearer " + FakeKey + "\r\n", StringComparison.OrdinalIgnoreCase) < 0)
                    throw new IOException("The model lookup did not use the local provider and test key.");
                string data = "{\"url\":\"https://invalid.invalid/\",\"data\":[{\"id\":\"example\"},{\"id\":\"" +
                    Model + "\",\"context_window\":262144},{\"id\":\"example\"}]}";
                byte[] response = Encoding.ASCII.GetBytes("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                    data.Length + "\r\n\r\n" + data);
                stream.Write(response,0,response.Length);
            }
            IntPtr combo = Control(settings,22);
            WaitUntil(delegate {
                IntPtr count;
                return IsWindowEnabled(Control(settings,1)) &&
                    ListTimed(combo,0x0146 /* CB_GETCOUNT */,IntPtr.Zero,IntPtr.Zero,2,2000,out count) != IntPtr.Zero &&
                    count.ToInt32() == 2;
            }, "retrieving distinct model IDs");
            IntPtr result;
            if (ListTimed(combo,0x014e /* CB_SETCURSEL */,new IntPtr(1),IntPtr.Zero,2,2000,out result)==IntPtr.Zero ||
                result.ToInt32()!=1 ||
                ListTimed(combo,0x014f /* CB_SHOWDROPDOWN */,IntPtr.Zero,IntPtr.Zero,2,2000,out result)==IntPtr.Zero ||
                Text(settings,21)!=url || Text(settings,22)!=Model)
                throw new IOException("Could not select the returned model on the original endpoint.");
            log.AppendLine("PASS  manual GET /v1/models, distinct IDs, editable model selection, unchanged endpoint.");
        }
        Click(settings,1);
        WaitUntil(delegate { return IsWindowEnabled(main) && Text(main,10).Contains(Model); }, "apply model");
        WaitUntil(delegate { return Text(main,32).Contains("256K"); }, "provider window and saved limit");
    }
    static bool HasHistory(string text) {
        foreach (int i in new int[] {1,2,3,5}) {
            if (!text.Contains("\u4f60\u597d native-prompt-" + i) ||
                !text.Contains("\u6d4b\u8bd5\u6210\u529f-" + i)) return false;
        }
        return !text.Contains("native-prompt-4");
    }
    void OpenLatest() {
        Click(main,25);
        IntPtr history = Dialog(40);
        IntPtr result;
        WaitUntil(delegate {
            IntPtr count;
            return ListTimed(Control(history,40), 0x018b /* LB_GETCOUNT */, IntPtr.Zero,
                 IntPtr.Zero, 2, 2000, out count) != IntPtr.Zero && count.ToInt32() > 0;
        }, "saved conversation list");
        if (ListTimed(Control(history,40), 0x0186 /* LB_SETCURSEL */, IntPtr.Zero,
                      IntPtr.Zero, 2, 2000, out result) == IntPtr.Zero || result != IntPtr.Zero)
            throw new IOException("Could not select the newest saved conversation.");
        Click(history,1);
        WaitUntil(delegate { return IsWindowEnabled(main) && HasHistory(Text(main,16)); }, "restoring four completed turns");
    }
    static string CheckArchive(string profile, string previous) {
        string chats = Path.Combine(profile, "AlwaysOnAI", "Chats");
        string[] files = Directory.GetFiles(chats, "*.aic");
        if (files.Length != 1 || (previous != null && previous != files[0]))
            throw new IOException("Expected a single conversation file under the private APPDATA.");
        string raw = new UTF8Encoding(false,true).GetString(File.ReadAllBytes(files[0]));
        string[] lines = raw.Split('\n');
        if (lines.Length != (previous == null ? 5 : 6) || lines[lines.Length-1].Length != 0)
            throw new IOException("Expected one complete encrypted line per successful turn.");
        if (raw.Contains(FakeKey) || raw.Contains("native-prompt-") || raw.Contains("\u6d4b\u8bd5\u6210\u529f-"))
            throw new IOException("Sensitive test data appeared in the chat file.");
        for (int i=0; i<lines.Length-1; ++i) {
            string line=lines[i].TrimEnd('\r');
            if (!line.StartsWith("A1.",StringComparison.Ordinal) || line.Length<=3 ||
                Convert.ToBase64String(Convert.FromBase64String(line.Substring(3))) != line.Substring(3))
                throw new IOException("Expected an A1 record with base64 data.");
        }
        string config = File.ReadAllText(Path.Combine(profile, "AlwaysOnAI", "model.cfg"));
        if (!config.Contains(Model) || config.Contains(FakeKey))
            throw new IOException("Model preferences are missing or contain the test API key.");
        return files[0];
    }
    string Idle() {
        var time = Stopwatch.StartNew();
        child.Refresh();
        TimeSpan start = child.TotalProcessorTime;
        Thread.Sleep(5000);
        child.Refresh();
        return string.Format("{0:F0} ms elapsed, CPU {1:F2} ms, working set {2:F2} MiB, private {3:F2} MiB",
            time.Elapsed.TotalMilliseconds, (child.TotalProcessorTime - start).TotalMilliseconds,
            child.WorkingSet64 / MiB, child.PrivateMemorySize64 / MiB);
    }
    void Sample() {
        try {
            uint size = (uint)Marshal.SizeOf(typeof(Memory));
            var t = Stopwatch.StartNew();
            double last = 0;
            do {
                Memory m;
                if (!GetProcessMemoryInfo(pi.process, out m, size)) throw new Win32Exception();
                peakWS = Math.Max(peakWS, m.ws.ToUInt64());
                peakPrivate = Math.Max(peakPrivate, m.privateBytes.ToUInt64());
                double now = t.Elapsed.TotalMilliseconds;
                largestGap = Math.Max(largestGap, now - last);
                last = now;
                samples++;
            } while (!stop.WaitOne(10));
            largestGap = Math.Max(largestGap, t.Elapsed.TotalMilliseconds - last);
        } catch (Exception ex) { sampleError = ex; }
    }

    static string RequestHeader(NetworkStream stream) {
        stream.ReadTimeout = stream.WriteTimeout = 5000;
        string headers = "";
        while (!headers.EndsWith("\r\n\r\n", StringComparison.Ordinal)) {
            int b = stream.ReadByte();
            if (b < 0 || headers.Length > 16384) throw new IOException("Invalid request header.");
            headers += (char)b;
        }
        return headers;
    }
    static void VerifyRequest(NetworkStream stream, string marker) {
        string headers = RequestHeader(stream);
        if (!headers.StartsWith("POST /v1/chat/completions HTTP/") ||
            headers.IndexOf("Authorization: Bearer " + FakeKey + "\r\n", StringComparison.OrdinalIgnoreCase) < 0)
            throw new IOException("The local URL or test authorization was not used.");
        int length = -1;
        foreach (string line in headers.Split('\n'))
            if (line.StartsWith("Content-Length:", StringComparison.OrdinalIgnoreCase)) length = int.Parse(line.Substring(15));
        if (length <= 0 || length > 524288) throw new IOException("Invalid request length.");
        byte[] data = new byte[length];
        for (int n = 0; n < length;) {
            int read = stream.Read(data,n,length-n);
            if (read == 0) throw new EndOfStreamException();
            n += read;
        }
        string json = new UTF8Encoding(false, true).GetString(data);
        bool chinese = json.Contains("\u4f60\u597d") ||
            json.IndexOf("\\u4f60\\u597d", StringComparison.OrdinalIgnoreCase) >= 0;
        if (!chinese || !json.Contains(marker) || !json.Contains(Model) || json.Contains(FakeKey))
            throw new IOException("Request body did not match the test prompt and model.");
        if (marker == "native-prompt-6" && !HasHistory(json))
            throw new IOException("The resumed request did not contain the restored user and assistant turns.");
    }
    void Turn(int index, bool cancel) {
        string marker = "native-prompt-" + index;
        string reply = "\u6d4b\u8bd5\u6210\u529f-" + index;
        Fill(main, 17, "\u4f60\u597d " + marker);
        Click(main, 1);
        WaitUntil(delegate { return listener.Pending(); }, "waiting for loopback request " + index);
        using (var client = listener.AcceptTcpClient())
        using (var stream = client.GetStream()) {
            VerifyRequest(stream, marker);
            if (cancel) {
                // Keep the socket open. The client must interrupt its own pending read.
                Click(main, 18);
                WaitUntil(delegate { return IsWindowEnabled(Control(main,1)) &&
                    Text(main,16).Contains("\u5df2\u505c\u6b62") && Text(main,17).Contains(marker); }, "Stop button");
                return;
            }
            byte[] body = Encoding.UTF8.GetBytes("{\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"" +
                reply + "\ud83e\uddea\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":450,\"completion_tokens\":21,\"total_tokens\":471}}");
            byte[] head = Encoding.ASCII.GetBytes("HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: " +
                body.Length + "\r\n\r\n");
            stream.Write(head,0,head.Length);
            stream.Write(body,0,body.Length);
        }
        WaitUntil(delegate { return IsWindowEnabled(Control(main,1)) && Text(main,16).Contains(reply); }, "Chinese reply " + index);
        WaitUntil(delegate { return Text(main,32).Contains("471 / 256K"); }, "reported total next to the input");
    }

    void Exercise(string exe, string desktopName, string profile, string previous) {
        var start = new Startup { size = Marshal.SizeOf(typeof(Startup)), desktop = desktopName };
        string windows = Environment.GetEnvironmentVariable("SystemRoot");
        // A process-local, double-NUL-terminated Unicode block. Do not change host variables.
        IntPtr env = Marshal.StringToHGlobalUni("ALWAYSONAI_HOME=" + profile + "\0APPDATA=" + profile + "\0LOCALAPPDATA=" + profile +
            "\0SystemRoot=" + windows + "\0TEMP=" + profile + "\0TMP=" + profile +
            "\0USERPROFILE=" + profile + "\0WINDIR=" + windows + "\0");
        child = null;
        var elapsed = Stopwatch.StartNew();
        try {
            if (!CreateProcess(exe, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, false, 0x404 /* suspended + Unicode environment */,
                               env, Path.GetDirectoryName(exe), ref start, out pi)) throw new Win32Exception();
        } finally { Marshal.FreeHGlobal(env); }
        try {
            child = Process.GetProcessById((int)pi.pid);
            long mask = child.ProcessorAffinity.ToInt64();
            IntPtr core = new IntPtr(unchecked(mask & -mask));
            child.ProcessorAffinity = core;
            if (ResumeThread(pi.thread) == 0xffffffff) throw new Win32Exception();
            main = Dialog(17);
            foreach (int id in new int[] {11,12,25,26,27,28,30,31}) Control(main,id);
            WaitUntil(delegate { return Text(main,16).Length > 0; }, "initial dialog text");
            elapsed.Stop();
            child.Refresh();
            if (child.ProcessorAffinity != core) throw new IOException("Single CPU affinity not applied.");
            if (previous != null) {
                OpenLatest();
                Configure(true);
                if (!HasHistory(Text(main,16))) throw new IOException("First connection discarded the recovered chat.");
                Turn(6,false);
                string stored = CheckArchive(profile, previous);
                Click(main,25);
                IntPtr list = Dialog(40);
                Click(list,41);
                Click(Dialog(6),7); // IDNO
                WaitUntil(delegate { return IsWindowEnabled(list); }, "declining deletion");
                CheckArchive(profile, stored);
                Click(list,41);
                Click(Dialog(6),6); // IDYES
                WaitUntil(delegate { return IsWindowEnabled(list) && !File.Exists(stored)
                    && !IsWindowEnabled(Control(list,41)); }, "deleting the temporary conversation");
                Click(list,2);
                WaitUntil(delegate { return IsWindowEnabled(main) && !Text(main,16).Contains("native-prompt-"); },
                    "clearing the deleted conversation");
                CloseApp();
                log.AppendLine("PASS  restart, restore four completed turns, send a follow-up with the restored context.");
                log.AppendLine("PASS  decline deletion, confirm deletion, clear open conversation.");
                return;
            }
            log.AppendFormat("{0}  CPU mask 0x{1:X}, launch to first text {2:F1} ms\n",
                Path.GetFileName(exe), core.ToInt64(), elapsed.Elapsed.TotalMilliseconds);
            log.AppendLine("Idle before  " + Idle());
            Thread sampler = new Thread(Sample);
            sampler.IsBackground = true;
            sampler.Start();
            try {
                elapsed.Restart();
                Configure(false);
                for (int i=1; i<=5; i++) Turn(i,i==4);
                elapsed.Stop();
            } finally { stop.Set(); sampler.Join(); }
            if (sampleError != null) throw sampleError;
            log.AppendFormat("4 Chinese replies + 1 cancel (including recovery)  {0:F1} ms, sampled peak working set {1:F2} MiB, private {2:F2} MiB\n",
                elapsed.Elapsed.TotalMilliseconds, peakWS / MiB, peakPrivate / MiB);
            log.AppendFormat("{0} samples, target interval 10 ms, largest gap {1:F1} ms\n", samples, largestGap);
            log.AppendLine("Idle after   " + Idle());
            // Keep history checks outside the original measured interval.
            Click(main,12);
            WaitUntil(delegate { return !Text(main,16).Contains("native-prompt-") &&
                !Text(main,16).Contains("\u6d4b\u8bd5\u6210\u529f-") && Text(main,17).Length == 0; }, "new chat");
            OpenLatest();
            CloseApp();
            log.AppendLine("PASS  local connection, Chinese text, cancellation, recovery, new chat, restore, close.");
        } finally {
            if (child == null || !child.HasExited) {
                TerminateProcess(pi.process, 1);
                WaitForSingleObject(pi.process, 5000);
            }
            if (child != null) child.Dispose();
            CloseHandle(pi.thread);
            CloseHandle(pi.process);
        }
    }
    void CloseApp() {
        uint exitCode;
        if (!Owned(main) || !PostMessageW(main, 0x10 /* WM_CLOSE */, IntPtr.Zero, IntPtr.Zero) ||
            WaitForSingleObject(pi.process, 5000) != 0 || !GetExitCodeProcess(pi.process, out exitCode) ||
            exitCode != 0) throw new IOException("Close failed.");
    }
    public static string Run(string exe) {
        var test = new NativeWindowTest();
        Exception failure = null;
        Thread isolated = new Thread(delegate() {
            IntPtr original = GetThreadDesktop(GetCurrentThreadId());
            string name = "AlwaysOnAITest" + Guid.NewGuid().ToString("N");
            IntPtr desktop = CreateDesktop(name,IntPtr.Zero,IntPtr.Zero,0,0x10000000,IntPtr.Zero);
            try {
                if (desktop == IntPtr.Zero || !SetThreadDesktop(desktop)) throw new Win32Exception();
                string temp = Path.GetFullPath(Path.GetTempPath());
                string profile = Path.Combine(temp, name);
                if (Directory.Exists(profile)) throw new IOException("Private profile already exists.");
                Directory.CreateDirectory(profile);
                try {
                    test.listener.Start();
                    test.Exercise(exe, name, profile, null);
                    string archive = CheckArchive(profile, null);
                    test.Exercise(exe, name, profile, archive);
                    test.log.AppendLine("PASS  A1 chat records, hidden prompts and replies, key-free model preferences.");
                } finally {
                    var dir = new DirectoryInfo(profile);
                    if (dir.Name != name || dir.Parent.FullName != temp.TrimEnd(Path.DirectorySeparatorChar) ||
                        (dir.Attributes & FileAttributes.ReparsePoint) != 0)
                        throw new IOException("Unexpected test profile path. Cleanup skipped.");
                    dir.Delete(true);
                }
            } catch (Exception ex) { failure = ex; }
            finally {
                test.listener.Stop();
                test.stop.Close();
                if (desktop != IntPtr.Zero) { SetThreadDesktop(original); CloseDesktop(desktop); }
            }
        });
        isolated.Start();
        isolated.Join();
        if (failure != null) throw new IOException(Path.GetFileName(exe) + " failed. " + failure.Message, failure);
        return test.log.ToString();
    }
}
}
'@
}
$root = Split-Path -Parent $PSScriptRoot
foreach ($target in $Variant) {
    $path = (Get-Item -LiteralPath "$root\build\native\AlwaysOnAI-$target.exe" -ErrorAction Stop).FullName
    [AlwaysOnAI.NativeWindowTest]::Run($path)
}
'Only the launched process is sampled. Short peaks can be missed. CPU time is quantized.'
'One logical CPU, no memory cap. This is not an emulation of legacy Windows or a 1 GiB machine.'
