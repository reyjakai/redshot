# Builds optimized Windows GUI redshot.exe with embedded icon, PE VS_VERSION_INFO, and DPI/asInvoker manifest.
param(
    [string]$OutExe = "redshot.exe",
    [string]$IconPath = "assets\redshot.ico",
    [string]$Version = "0.4.3"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $IconPath)) {
    & (Join-Path $PSScriptRoot "generate-icon.ps1") -OutPath $IconPath
}

Write-Host "[1/4] Building release binary ($OutExe)..."
blood build redshot_app.main --release --opt=3 --lto=thin -o $OutExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[2/4] Patching PE subsystem to WINDOWS..."
$editbin = (Get-ChildItem "C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x64\editbin.exe" -ErrorAction SilentlyContinue | Select-Object -First 1).FullName
if (-not $editbin) {
    throw "MSVC editbin.exe not found"
}
& $editbin /NOLOGO /SUBSYSTEM:WINDOWS $OutExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[3/4] Compiling Win32 VS_VERSION_INFO resource..."
$rcExe = (Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\x64\rc.exe" -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -First 1).FullName
if (-not $rcExe) {
    throw "Windows SDK rc.exe not found"
}
$vParts = $Version.Split(".")
$vMaj = [int]$vParts[0]
$vMin = [int]$vParts[1]
$vPat = [int]$vParts[2]

$tmpDir = Join-Path $env:TEMP ("redshot-rc-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
$rcFile = Join-Path $tmpDir "version.rc"
$resFile = Join-Path $tmpDir "version.res"

@"
1 VERSIONINFO
FILEVERSION $vMaj,$vMin,$vPat,0
PRODUCTVERSION $vMaj,$vMin,$vPat,0
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS 0x40004L
FILETYPE 0x1L
FILESUBTYPE 0x0L
BEGIN
    BLOCK "StringFileInfo"
    BEGIN
        BLOCK "040904b0"
        BEGIN
            VALUE "CompanyName", "reyjakai"
            VALUE "FileDescription", "Redshot - Native Blood + Vulkan Screenshot & Annotation Editor"
            VALUE "FileVersion", "$Version.0"
            VALUE "InternalName", "redshot"
            VALUE "LegalCopyright", "Copyright (c) 2026 reyjakai (MIT License)"
            VALUE "OriginalFilename", "redshot.exe"
            VALUE "ProductName", "Redshot"
            VALUE "ProductVersion", "$Version"
        END
    END
    BLOCK "VarFileInfo"
    BEGIN
        VALUE "Translation", 0x0409, 1200
    END
END
"@ | Set-Content -Encoding ASCII $rcFile

& $rcExe /nologo /fo $resFile $rcFile
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$manifestXml = @"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0" xmlns:asmv3="urn:schemas-microsoft-com:asm.v3">
  <assemblyIdentity version="$Version.0" processorArchitecture="amd64" name="reyjakai.Redshot" type="win32"/>
  <description>Redshot - Native Blood + Vulkan Screenshot and Annotation Editor</description>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security>
      <requestedPrivileges>
        <requestedExecutionLevel level="asInvoker" uiAccess="false"/>
      </requestedPrivileges>
    </security>
  </trustInfo>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application>
      <supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/>
    </application>
  </compatibility>
  <asmv3:application>
    <asmv3:windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2, PerMonitor</dpiAwareness>
    </asmv3:windowsSettings>
  </asmv3:application>
</assembly>
"@

Write-Host "[4/4] Embedding icon, VS_VERSION_INFO, and application manifest..."
Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Text;
using System.Runtime.InteropServices;

public static class PeResourceEmbedder {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr BeginUpdateResourceW(string pFileName, bool bDeleteExistingResources);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool UpdateResourceW(IntPtr hUpdate, IntPtr lpType, IntPtr lpName, ushort wLanguage, byte[] lpData, uint cbData);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool EndUpdateResourceW(IntPtr hUpdate, bool fDiscard);

    private static byte[] ExtractVersionResBlob(string resPath) {
        byte[] raw = File.ReadAllBytes(resPath);
        int off = 0;
        while (off + 8 <= raw.Length) {
            uint dataSize = BitConverter.ToUInt32(raw, off);
            uint hdrSize = BitConverter.ToUInt32(raw, off + 4);
            if (hdrSize < 8 || off + (long)hdrSize + (long)dataSize > raw.Length) break;
            // After dataSize (4) + hdrSize (4), Type is either 0xFFFF + uint16 id or UTF-16 string
            if (dataSize > 0 && off + 12 <= raw.Length) {
                ushort tMark = BitConverter.ToUInt16(raw, off + 8);
                ushort tId = BitConverter.ToUInt16(raw, off + 10);
                if (tMark == 0xFFFF && tId == 16) { // RT_VERSION
                    byte[] blob = new byte[dataSize];
                    Array.Copy(raw, off + (int)hdrSize, blob, 0, (int)dataSize);
                    return blob;
                }
            }
            long next = off + (long)hdrSize + (long)dataSize;
            next = (next + 3) & ~3L;
            if (next <= off) break;
            off = (int)next;
        }
        throw new InvalidDataException("RT_VERSION resource not found in compiled .res");
    }

    public static void EmbedAll(string exePath, string icoPath, string resPath, string manifestXml) {
        byte[] ico = File.ReadAllBytes(icoPath);
        if (ico.Length < 6) throw new InvalidDataException("ICO file too short");
        ushort reserved = BitConverter.ToUInt16(ico, 0);
        ushort type = BitConverter.ToUInt16(ico, 2);
        ushort count = BitConverter.ToUInt16(ico, 4);
        if (reserved != 0 || type != 1 || count == 0) throw new InvalidDataException("Invalid ICO header");

        byte[] verBlob = ExtractVersionResBlob(resPath);
        byte[] manBlob = Encoding.UTF8.GetBytes(manifestXml);

        IntPtr hUpd = BeginUpdateResourceW(exePath, false);
        if (hUpd == IntPtr.Zero) {
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "BeginUpdateResourceW failed");
        }

        bool ok = false;
        try {
            byte[] grp = new byte[6 + 14 * count];
            Array.Copy(ico, 0, grp, 0, 6);

            for (ushort i = 0; i < count; i++) {
                int srcOff = 6 + i * 16;
                int dstOff = 6 + i * 14;
                uint bytesInRes = BitConverter.ToUInt32(ico, srcOff + 8);
                uint imgOffset = BitConverter.ToUInt32(ico, srcOff + 12);
                ushort iconId = (ushort)(i + 1);

                Array.Copy(ico, srcOff, grp, dstOff, 12);
                grp[dstOff + 12] = (byte)(iconId & 0xFF);
                grp[dstOff + 13] = (byte)((iconId >> 8) & 0xFF);

                byte[] img = new byte[bytesInRes];
                Array.Copy(ico, (int)imgOffset, img, 0, (int)bytesInRes);

                if (!UpdateResourceW(hUpd, (IntPtr)3, (IntPtr)iconId, 0x0409, img, bytesInRes)) {
                    throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResourceW(RT_ICON) failed");
                }
            }

            if (!UpdateResourceW(hUpd, (IntPtr)14, (IntPtr)1, 0x0409, grp, (uint)grp.Length)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResourceW(RT_GROUP_ICON) failed");
            }
            if (!UpdateResourceW(hUpd, (IntPtr)16, (IntPtr)1, 0x0409, verBlob, (uint)verBlob.Length)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResourceW(RT_VERSION) failed");
            }
            if (!UpdateResourceW(hUpd, (IntPtr)24, (IntPtr)1, 0x0409, manBlob, (uint)manBlob.Length)) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "UpdateResourceW(RT_MANIFEST) failed");
            }
            ok = true;
        } finally {
            if (!EndUpdateResourceW(hUpd, !ok) && ok) {
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "EndUpdateResourceW failed");
            }
        }
    }
}
"@

$fullExe = (Resolve-Path $OutExe).Path
$fullIco = (Resolve-Path $IconPath).Path
[PeResourceEmbedder]::EmbedAll($fullExe, $fullIco, $resFile, $manifestXml)
Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue

$item = Get-Item $fullExe
$hash = (Get-FileHash -Algorithm SHA256 $fullExe).Hash.ToLower()
Write-Host "Built $fullExe ($($item.Length) bytes, SHA-256: $hash)"
