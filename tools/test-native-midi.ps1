#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Executable,
    [Parameter(Mandatory)][string]$ReportDirectory
)
$ErrorActionPreference = 'Stop'
if (!$IsWindows) { throw 'Windows is required.' }
$exe = (Get-Item -LiteralPath $Executable).FullName
$output = [IO.Path]::GetFullPath($ReportDirectory)
New-Item -ItemType Directory -Force -Path $output | Out-Null
if (Test-Path -LiteralPath (Join-Path $output 'native-input.txt')) {
    throw 'Select a fresh evidence directory.'
}
Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

public static class KjNativeMidi {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Startup {
        public int size;
        public string reserved, desktop, title;
        public int x, y, width, height, xCount, yCount, fill, flags;
        public short show, reservedBytes;
        public IntPtr reservedPtr, input, output, error;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct ProcessInfo {
        public IntPtr process, thread;
        public int pid, tid;
    }
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr CreateDesktop(string name, IntPtr device, IntPtr mode, uint flags, uint access, IntPtr attributes);
    [DllImport("user32.dll")]
    static extern bool CloseDesktop(IntPtr desktop);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CreateProcess(string app, StringBuilder cmd, IntPtr processAttributes,
        IntPtr threadAttributes, bool inherit, uint flags, IntPtr environment, string cwd,
        ref Startup startup, out ProcessInfo process);
    [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr handle, uint timeout);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetExitCodeProcess(IntPtr handle, out int exit);
    [DllImport("kernel32.dll")] static extern bool TerminateProcess(IntPtr handle, int code);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);

    public static int Run(string exe, string directory) {
        string name = "KJ-MIDI-" + Guid.NewGuid().ToString("N");
        IntPtr desktop = CreateDesktop(name, IntPtr.Zero, IntPtr.Zero, 0, 0x000F01FF, IntPtr.Zero);
        if (desktop == IntPtr.Zero) throw new Win32Exception();
        try {
            var startup = new Startup { size = Marshal.SizeOf<Startup>(), desktop = @"WinSta0\" + name };
            var command = new StringBuilder("\"" + exe + "\" --verify-native \"" + directory + "\"");
            ProcessInfo child;
            if (!CreateProcess(exe, command, IntPtr.Zero, IntPtr.Zero, false, 0, IntPtr.Zero,
                               System.IO.Path.GetDirectoryName(exe), ref startup, out child))
                throw new Win32Exception();
            try {
                CloseHandle(child.thread);
                if (WaitForSingleObject(child.process, 20000) != 0) {
                    TerminateProcess(child.process, 1);
                    WaitForSingleObject(child.process, 5000);
                    throw new TimeoutException("Isolated KJ window did not finish.");
                }
                int exit;
                if (!GetExitCodeProcess(child.process, out exit)) throw new Win32Exception();
                return exit;
            } finally { CloseHandle(child.process); }
        } finally { CloseDesktop(desktop); }
    }
}
'@
$status = [KjNativeMidi]::Run($exe, $output)
$log = Join-Path $output 'native-input.txt'
if (Test-Path -LiteralPath $log) { Get-Content -LiteralPath $log }
exit $status
