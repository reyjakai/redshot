# Builds optimized Windows GUI redshot.exe with embedded multi-resolution icon resource.
param(
    [string]$OutExe = "redshot.exe",
    [string]$IconPath = "assets\redshot.ico"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $IconPath)) {
    & (Join-Path $PSScriptRoot "generate-icon.ps1") -OutPath $IconPath
}

Write-Host "[1/3] Building release binary ($OutExe)..."
blood build redshot_app.main --release --opt=3 --lto=thin -o $OutExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[2/3] Patching PE subsystem to WINDOWS..."
$editbin = (Get-ChildItem "C:\Program Files\Microsoft Visual Studio\*\*\VC\Tools\MSVC\*\bin\Hostx64\x64\editbin.exe" -ErrorAction SilentlyContinue | Select-Object -First 1).FullName
if (-not $editbin) {
    throw "MSVC editbin.exe not found"
}
& $editbin /NOLOGO /SUBSYSTEM:WINDOWS $OutExe
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "[3/3] Embedding multi-resolution icon resource ($IconPath)..."
Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;

public static class PeIconEmbedder {
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr BeginUpdateResourceW(string pFileName, bool bDeleteExistingResources);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool UpdateResourceW(IntPtr hUpdate, IntPtr lpType, IntPtr lpName, ushort wLanguage, byte[] lpData, uint cbData);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool EndUpdateResourceW(IntPtr hUpdate, bool fDiscard);

    public static void EmbedIco(string exePath, string icoPath) {
        byte[] ico = File.ReadAllBytes(icoPath);
        if (ico.Length < 6) throw new InvalidDataException("ICO file too short");
        ushort reserved = BitConverter.ToUInt16(ico, 0);
        ushort type = BitConverter.ToUInt16(ico, 2);
        ushort count = BitConverter.ToUInt16(ico, 4);
        if (reserved != 0 || type != 1 || count == 0) throw new InvalidDataException("Invalid ICO header");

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
[PeIconEmbedder]::EmbedIco($fullExe, $fullIco)

$item = Get-Item $fullExe
$hash = (Get-FileHash -Algorithm SHA256 $fullExe).Hash.ToLower()
Write-Host "Built $fullExe ($($item.Length) bytes, SHA-256: $hash)"
