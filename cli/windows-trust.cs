// Windows-only file security operations for the author CLI. No runtime or module loader.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using Microsoft.Win32.SafeHandles;

[assembly: DefaultDllImportSearchPaths(DllImportSearchPath.System32)]

public static class DomiroWindowsTrust {
    [StructLayout(LayoutKind.Sequential)]
    struct SecurityAttributes {
        public int Size;
        public IntPtr Descriptor;
        public int Inherit;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct FileInfo {
        public uint Attributes, CreationLow, CreationHigh, AccessLow, AccessHigh, WriteLow, WriteHigh;
        public uint Volume, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
    }
    [DllImport("userenv.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool GetUserProfileDirectory(IntPtr token, StringBuilder path, ref uint count);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr security, uint creation, uint flags, IntPtr template);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool CreateDirectory(string path, IntPtr security);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetFileInformationByHandle(SafeFileHandle file, out FileInfo info);
    [DllImport("kernel32.dll")]
    static extern uint GetFileType(SafeFileHandle file);
    [DllImport("advapi32.dll")]
    static extern uint GetSecurityInfo(SafeFileHandle handle, uint type, uint flags, out IntPtr owner, IntPtr group, out IntPtr acl, IntPtr sacl, out IntPtr sd);
    [DllImport("advapi32.dll")]
    static extern bool GetAce(IntPtr acl, uint index, out IntPtr ace);
    [DllImport("kernel32.dll")]
    static extern IntPtr LocalFree(IntPtr memory);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool ReadFile(SafeFileHandle file, byte[] bytes, uint length, out uint count, IntPtr overlapped);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool WriteFile(SafeFileHandle file, byte[] bytes, uint length, out uint count, IntPtr overlapped);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool FlushFileBuffers(SafeFileHandle file);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool SetFileInformationByHandle(SafeFileHandle file, int informationClass, ref byte delete, uint size);

    const uint Attributes = 0x80, ReadControl = 0x20000, Delete = 0x10000;
    const uint Read = 0x80000000, Write = 0x40000000, ShareRead = 1, ShareWrite = 2;
    static Exception Unsafe() { return new IOException("unsafe private event path"); }
    static bool Missing(Win32Exception e) { return e.NativeErrorCode == 2 || e.NativeErrorCode == 3; }
    static string DevicePath(string localPath) { return @"\\?\" + localPath; }

    static void RequireLocalPath(string path) {
        if (String.IsNullOrEmpty(path) || path.Length < 3 || !Char.IsLetter(path[0]) || path[1] != ':' || path[2] != '\\' ||
            !String.Equals(path, Path.GetFullPath(path), StringComparison.OrdinalIgnoreCase)) throw Unsafe();
    }
    static string Profile(WindowsIdentity identity) {
        var path = new StringBuilder(32768);
        uint count = (uint)path.Capacity;
        if (!GetUserProfileDirectory(identity.Token, path, ref count)) throw Unsafe();
        string result = path.ToString();
        RequireLocalPath(result);
        return result;
    }
    static SafeFileHandle Open(string path, uint access, uint share, IntPtr security, bool create) {
        // FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT
        SafeFileHandle handle = CreateFile(DevicePath(path), access, share, security, create ? 1u : 3u, 0x02200000, IntPtr.Zero);
        if (!handle.IsInvalid) return handle;
        var error = new Win32Exception(Marshal.GetLastWin32Error());
        handle.Dispose();
        throw error;
    }
    static FileInfo Inspect(SafeFileHandle handle, bool directory) {
        FileInfo info;
        if (GetFileType(handle) != 1 || !GetFileInformationByHandle(handle, out info) ||
            (info.Attributes & 0x410) != (directory ? 0x10u : 0u) || (!directory && info.Links != 1)) throw Unsafe();
        return info;
    }
    static void ValidateAcl(SafeFileHandle handle, SecurityIdentifier user, bool allowSystem) {
        IntPtr owner, acl, sd;
        if (GetSecurityInfo(handle, 1, 5, out owner, IntPtr.Zero, out acl, IntPtr.Zero, out sd) != 0) throw Unsafe();
        try {
            if (owner == IntPtr.Zero || acl == IntPtr.Zero || !user.Equals(new SecurityIdentifier(owner))) throw Unsafe();
            uint count = (ushort)Marshal.ReadInt16(acl, 4);
            if (count == 0 || count > 64) throw Unsafe();
            bool ownerGrant = false;
            for (uint index = 0; index < count; ++index) {
                IntPtr ace;
                if (!GetAce(acl, index, out ace) || Marshal.ReadByte(ace) != 0 || (ushort)Marshal.ReadInt16(ace, 2) < 16) throw Unsafe();
                var sid = new SecurityIdentifier(IntPtr.Add(ace, 8));
                if (user.Equals(sid)) ownerGrant = true;
                else if (!allowSystem || !(sid.IsWellKnown(WellKnownSidType.LocalSystemSid) ||
                    sid.IsWellKnown(WellKnownSidType.BuiltinAdministratorsSid))) throw Unsafe();
            }
            if (!ownerGrant) throw Unsafe();
        } finally { LocalFree(sd); }
    }
    static List<SafeFileHandle> PinDirectories(string path, SecurityIdentifier user, bool strict) {
        RequireLocalPath(path);
        string root = Path.GetPathRoot(path);
        string[] parts = path.Substring(root.Length).Split(new[] { '\\' }, StringSplitOptions.RemoveEmptyEntries);
        if (strict && parts.Length == 0) throw Unsafe();
        var held = new List<SafeFileHandle>();
        try {
            // No ancestor is opened with FILE_SHARE_DELETE. Inspect before the next name lookup.
            string current = root;
            for (int n = -1; n < parts.Length; ++n) {
                if (n >= 0) current = Path.Combine(current, parts[n]);
                bool secure = strict && n == parts.Length - 1;
                var dir = Open(current, Attributes | (secure ? ReadControl : 0), ShareRead | ShareWrite, IntPtr.Zero, false);
                held.Add(dir);
                Inspect(dir, true);
                if (secure) ValidateAcl(dir, user, true);
            }
            return held;
        } catch { Release(held); throw; }
    }
    static void Release(List<SafeFileHandle> held) {
        for (int n = held.Count - 1; n >= 0; --n) held[n].Dispose();
    }
    static void RemoveOpen(SafeFileHandle file) {
        byte delete = 1;
        if (!SetFileInformationByHandle(file, 4, ref delete, 1)) throw Unsafe();
    }
    static bool Remove(string path, SecurityIdentifier user) {
        try {
            using (var file = Open(path, Attributes | ReadControl | Delete, ShareRead, IntPtr.Zero, false)) {
                Inspect(file, false);
                ValidateAcl(file, user, false);
                RemoveOpen(file);
            }
            return true;
        } catch (Win32Exception error) { if (Missing(error)) return false; throw; }
    }
    static void WriteNew(string path, string data, IntPtr security) {
        byte[] bytes = Encoding.ASCII.GetBytes(data);
        using (var file = Open(path, Write | Delete, 0, security, true)) {
            bool done = false;
            try {
                uint count;
                if (!WriteFile(file, bytes, (uint)bytes.Length, out count, IntPtr.Zero) || count != bytes.Length || !FlushFileBuffers(file)) throw Unsafe();
                done = true;
            } finally { if (!done) RemoveOpen(file); }
        }
    }
    static string ReadTicket(string ticket, SecurityIdentifier user) {
        var held = PinDirectories(Path.GetDirectoryName(ticket), user, true);
        try {
            using (var file = Open(ticket, Read, ShareRead, IntPtr.Zero, false)) {
                FileInfo info = Inspect(file, false);
                ValidateAcl(file, user, false);
                if (info.SizeHigh != 0 || info.SizeLow > 65) throw Unsafe();
                byte[] data = new byte[66];
                uint count;
                if (!ReadFile(file, data, (uint)data.Length, out count, IntPtr.Zero) || count != info.SizeLow) throw Unsafe();
                return Encoding.GetEncoding(28591).GetString(data, 0, (int)count);
            }
        } finally { Release(held); }
    }
    static string Manage(string profile, SecurityIdentifier user, string run, string record, string ticket, string token, string grant) {
        bool create = !String.IsNullOrEmpty(ticket);
        var held = PinDirectories(profile, user, false);
        List<SafeFileHandle> output = null;
        if (!System.Text.RegularExpressions.Regex.IsMatch(run ?? "", @"\A[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\z") ||
            !System.Text.RegularExpressions.Regex.IsMatch(record ?? "", @"\A[0-9a-f]{32}\.json\z")) { Release(held); throw Unsafe(); }
        GCHandle pin = default(GCHandle);
        IntPtr attrs = IntPtr.Zero;
        try {
            if (create) {
                RequireLocalPath(ticket);
                output = PinDirectories(Path.GetDirectoryName(ticket), user, true);
                var descriptor = new RawSecurityDescriptor("O:" + user.Value + "D:P(A;;FA;;;" + user.Value + ")");
                var raw = new byte[descriptor.BinaryLength];
                descriptor.GetBinaryForm(raw, 0);
                pin = GCHandle.Alloc(raw, GCHandleType.Pinned);
                attrs = Marshal.AllocHGlobal(Marshal.SizeOf(typeof(SecurityAttributes)));
                Marshal.StructureToPtr(new SecurityAttributes {
                    Size = Marshal.SizeOf(typeof(SecurityAttributes)), Descriptor = pin.AddrOfPinnedObject()
                }, attrs, false);
            }
            string store = profile;
            foreach (string name in new[] { ".domiro", "event-read-v1", run }) {
                store = Path.Combine(store, name);
                if (create && !CreateDirectory(DevicePath(store), attrs) && Marshal.GetLastWin32Error() != 183) throw Unsafe();
                SafeFileHandle child;
                try { child = Open(store, Attributes | ReadControl, ShareRead | ShareWrite, IntPtr.Zero, false); }
                catch (Win32Exception error) { if (!create && Missing(error)) return "false"; throw; }
                held.Add(child);
                Inspect(child, true);
                ValidateAcl(child, user, true);
            }
            string path = Path.Combine(store, record);
            if (!create) return Remove(path, user) ? "true" : "false";
            WriteNew(path, grant, attrs);
            try { WriteNew(ticket, token, attrs); }
            catch { Remove(path, user); throw; }
            return "true";
        } finally {
            if (attrs != IntPtr.Zero) Marshal.FreeHGlobal(attrs);
            if (pin.IsAllocated) pin.Free();
            if (output != null) Release(output);
            Release(held);
        }
    }
    public static string Execute(string action, string run, string record, string ticket, string token, string grant) {
        using (var identity = WindowsIdentity.GetCurrent()) {
            if (action == "profile") return Profile(identity);
            if (action == "read") { RequireLocalPath(ticket); return ReadTicket(ticket, identity.User); }
            if (action == "check") { RequireLocalPath(ticket); Release(PinDirectories(Path.GetDirectoryName(ticket), identity.User, true)); return "true"; }
            if ((action == "grant" && !String.IsNullOrEmpty(ticket) && !String.IsNullOrEmpty(token) && !String.IsNullOrEmpty(grant)) ||
                (action == "revoke" && String.IsNullOrEmpty(ticket)))
                return Manage(Profile(identity), identity.User, run, record, ticket, token, grant);
            throw Unsafe();
        }
    }
}
