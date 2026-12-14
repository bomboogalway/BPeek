param(
    [string]$ToolchainBin = "",
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$dist = Join-Path $root "dist"
$obj  = Join-Path $root "build_obj"
New-Item -ItemType Directory -Force -Path $dist, $obj | Out-Null

function Find-Gpp {
    if ($ToolchainBin -and (Test-Path (Join-Path $ToolchainBin "g++.exe"))) {
        return $ToolchainBin
    }
    $cmd = Get-Command g++ -ErrorAction SilentlyContinue
    if ($cmd) { return Split-Path -Parent $cmd.Source }
    return $null
}

function Find-Msvc {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($inst -and (Test-Path "$inst\VC\Auxiliary\Build\vcvars64.bat")) {
            return "$inst\VC\Auxiliary\Build\vcvars64.bat"
        }
    }
    return $null
}

$gppBin = Find-Gpp
$vcvars = if (-not $gppBin) { Find-Msvc } else { $null }

if ($gppBin) {
    Write-Host "[BPeek] Building with MinGW-w64 g++ from $gppBin"
    $env:PATH = "$gppBin;$env:PATH"
    $gpp = "g++.exe"
    $windres = "windres.exe"

    $commonSrc = @(
        "src/common/inflate.cpp",
        "src/common/xmp_preview.cpp",
        "src/common/psd_decoder.cpp",
        "src/common/tiff_decoder.cpp",
        "src/common/creative_decoders.cpp",
        "src/common/svg_decoder.cpp",
        "src/common/image_decoder.cpp",
        "src/common/registry_helper.cpp"
    ) | ForEach-Object { Join-Path $root $_ }

    $dllSrc = $commonSrc + @(
        (Join-Path $root "src/handler/preview_window.cpp"),
        (Join-Path $root "src/handler/thumbnail_provider.cpp"),
        (Join-Path $root "src/handler/preview_handler.cpp"),
        (Join-Path $root "src/handler/dllmain.cpp")
    )

    Push-Location $root
    try {
        $handlerRes = "build_obj/handler.res.o"
        & $windres --preprocessor="gcc -E -xc -DRC_INVOKED" -I src/common src/handler/handler.rc -O coff -o $handlerRes
        if ($LASTEXITCODE -ne 0) { throw "windres failed for handler.rc" }

        $dllOut = "dist/PSDThumbnailHandler.dll"
        Write-Host "[BPeek] Compiling PSDThumbnailHandler.dll..."
        & $gpp -std=c++20 -O2 -s -Wall -Wextra -DUNICODE -D_UNICODE -DNOMINMAX -shared `
            $dllSrc $handlerRes "src/handler/handler.def" `
            -static -static-libgcc -static-libstdc++ `
            "-Wl,--enable-stdcall-fixup" `
            -lgdiplus -lole32 -lshell32 -lshlwapi -lgdi32 -luser32 -ladvapi32 -lmsimg32 -ldwmapi -lwindowscodecs -luuid `
            -o $dllOut
        if ($LASTEXITCODE -ne 0) { throw "Failed to build PSDThumbnailHandler.dll" }

        $setupRes = "build_obj/setup.res.o"
        & $windres --preprocessor="gcc -E -xc -DRC_INVOKED" -I src/common -I src/setup `
            '-DBPEEK_EMBEDDED_DLL_PATH="dist/PSDThumbnailHandler.dll"' `
            src/setup/setup.rc -O coff -o $setupRes
        if ($LASTEXITCODE -ne 0) { throw "windres failed for setup.rc" }

        $exeSrc = $commonSrc + @(
            (Join-Path $root "src/handler/preview_window.cpp"),
            (Join-Path $root "src/setup/main.cpp")
        )
        $exeOut = "dist/BPeek.exe"
        Write-Host "[BPeek] Compiling BPeek.exe (embedding PSDThumbnailHandler.dll)..."
        & $gpp -std=c++20 -O2 -s -Wall -Wextra -DUNICODE -D_UNICODE -DNOMINMAX -mwindows -municode `
            $exeSrc $setupRes `
            -static -static-libgcc -static-libstdc++ `
            -lcomctl32 -lcomdlg32 -lgdiplus -lole32 -lshell32 -lshlwapi -lgdi32 -luser32 -ladvapi32 -lmsimg32 -ldwmapi -lwindowscodecs -luuid `
            -o $exeOut
        if ($LASTEXITCODE -ne 0) { throw "Failed to build BPeek.exe" }

        if (-not $SkipTests) {
            $testOut = "build_obj/bpeek_tests.exe"
            Write-Host "[BPeek] Compiling & running decoder tests..."
            & $gpp -std=c++20 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -DNOMINMAX `
                src/common/inflate.cpp src/common/xmp_preview.cpp src/common/psd_decoder.cpp src/common/tiff_decoder.cpp src/common/creative_decoders.cpp src/common/svg_decoder.cpp src/common/image_decoder.cpp `
                tests/test_decoders.cpp `
                -static -static-libgcc -static-libstdc++ `
                -lgdiplus -lole32 -lwindowscodecs -luuid `
                -o $testOut
            if ($LASTEXITCODE -ne 0) { throw "Failed to build bpeek_tests.exe" }
            & ".\$testOut"
            if ($LASTEXITCODE -ne 0) { throw "Decoder tests failed!" }
        }

        Write-Host "[BPeek] Build complete!"
        Get-Item $dllOut, $exeOut | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
    } finally {
        Pop-Location
    }
}
elseif ($vcvars) {
    Write-Host "[BPeek] Building with MSVC via CMake / cl.exe ($vcvars)"
    $cmd = "`"$vcvars`" && cmake -S `"$root`" -B `"$obj`" -DCMAKE_BUILD_TYPE=Release && cmake --build `"$obj`" --config Release"
    cmd /c $cmd
    if ($LASTEXITCODE -ne 0) { throw "MSVC build failed" }
}
else {
    throw "No C++ compiler found (neither g++ nor MSVC). Pass -ToolchainBin <path-to-mingw-bin> or install Visual Studio C++ Build Tools / MinGW-w64."
}
