# Apply only compiler-generated ordinal resources, before signing.
if(!('WinBloodResources' -as [type])){
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.ComponentModel;
using System.Runtime.InteropServices;
public static class WinBloodResources {
    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern IntPtr BeginUpdateResource(string path, bool clear);
    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool UpdateResource(IntPtr handle, IntPtr type, IntPtr name, ushort lang, byte[] data, uint size);
    [DllImport("kernel32", CharSet=CharSet.Unicode, SetLastError=true)]
    static extern bool EndUpdateResource(IntPtr handle, bool discard);
    public static void Apply(string target, string resources) {
        using var reader = new BinaryReader(File.OpenRead(resources));
        var stream = reader.BaseStream;
        var handle = BeginUpdateResource(target,false);
        if(handle == IntPtr.Zero) throw new Win32Exception();
        bool discard = true;
        try {
            while(stream.Position < stream.Length) {
                var start = stream.Position;
                int length = reader.ReadInt32();
                if(reader.ReadInt32()!=32 || reader.ReadUInt16()!=65535) throw new InvalidDataException();
                var type = reader.ReadUInt16();
                if(reader.ReadUInt16()!=65535) throw new InvalidDataException();
                var name = reader.ReadUInt16();
                stream.Position = start + 22;
                var lang = reader.ReadUInt16();
                stream.Position = start + 32;
                if(length==0) continue;
                if(length<0 || length>stream.Length-stream.Position || (type!=3 && type!=14 && type!=16))
                    throw new InvalidDataException();
                if(!UpdateResource(handle,(IntPtr)type,(IntPtr)name,lang,reader.ReadBytes(length),(uint)length))
                    throw new Win32Exception();
                stream.Position = (stream.Position+3) & ~3L;
            }
            discard = false;
        } finally {
            if(!EndUpdateResource(handle,discard)) throw new Win32Exception();
        }
    }
}
'@
}
function Set-WinBloodResources([string]$File,[string]$Version,[string]$IconDir,[string]$Scratch) {
    $name=[IO.Path]::GetFileName($File)
    $apps=@{
        'wb-login.exe'='Desktop Recovery'; 'wb-bar.exe'='Bar'; 'wb-files.exe'='Files'; 'wb-disk.exe'='Disk'
        'wb-setup.exe'='Personalization'; 'zrq-ui.exe'='Search'; 'zrq-gov-tray.exe'='Task Manager'
        'zrq-gov.exe'='Governor'; 'zrq-find.exe'='Search CLI'; 'zrq-find-svc.exe'='Search Service'
    }
    $label=$apps[$name]
    if(!$label){throw "Missing file description for $name"}
    $icon=Join-Path $IconDir ($label.ToLowerInvariant().Replace(' ','-')+'.ico')
    if(!(Test-Path -LiteralPath $icon)){$icon=Join-Path $IconDir 'winblood.ico'}
    $line=if(Test-Path -LiteralPath $icon){'1 ICON "'+$icon.Replace('\','/')+'"'}else{''}
    $numbers=$Version.Replace('.',',')+',0'
    @"
$line
1 VERSIONINFO
FILEVERSION $numbers
PRODUCTVERSION $numbers
FILEOS 0x40004
FILETYPE 1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "HumanDotPy\0"
      VALUE "FileDescription", "$label\0"
      VALUE "FileVersion", "$Version.0\0"
      VALUE "OriginalFilename", "$name\0"
      VALUE "ProductName", "WinBlood\0"
      VALUE "ProductVersion", "$Version.0\0"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"@ | Set-Content "$Scratch.rc" -Encoding utf8NoBOM
    & llvm-rc /no-preprocess /C 65001 /FO "$Scratch.res" "$Scratch.rc"
    if($LASTEXITCODE){throw "Resource compilation failed for $name"}
    [WinBloodResources]::Apply($File,"$Scratch.res")
    $info=[Diagnostics.FileVersionInfo]::GetVersionInfo($File)
    if($info.FileVersion -ne "$Version.0" -or $info.FileDescription -ne $label){throw 'Version resource verification failed'}
}
