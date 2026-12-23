# Build w2lfix.exe (x64, static C++ runtime) with an MSYS2/MinGW-w64 g++.
# Usage: powershell -ExecutionPolicy Bypass -File .\build.ps1
#        powershell -ExecutionPolicy Bypass -File .\build.ps1 -Compiler C:\msys64\ucrt64\bin\g++.exe
param([string]$Compiler)

$ErrorActionPreference = "Stop"
Set-Location -LiteralPath $PSScriptRoot

if (-not $Compiler) {
    $found = Get-Command g++ -ErrorAction SilentlyContinue
    if ($found) {
        $Compiler = $found.Source
    } else {
        foreach ($candidate in @("D:\msys64\ucrt64\bin\g++.exe", "C:\msys64\ucrt64\bin\g++.exe")) {
            if (Test-Path -LiteralPath $candidate) {
                $Compiler = $candidate
                break
            }
        }
    }
}
if (-not $Compiler -or -not (Test-Path -LiteralPath $Compiler)) {
    Write-Error "g++ not found. Install MSYS2 UCRT64 and its mingw-w64-ucrt-x86_64-gcc package, then rerun this script."
    exit 1
}

# The compiler's sibling tools and DLLs must be found during linking.
$compilerDir = Split-Path -Parent (Resolve-Path -LiteralPath $Compiler).Path
$env:Path = $compilerDir + ";" + $env:Path

& $Compiler -std=c++17 -O2 -Wall -Wextra -Werror -municode `
    -static -static-libgcc -static-libstdc++ -Isrc `
    -o w2lfix.exe src/main.cpp src/fixer.cpp src/encoding.cpp
if ($LASTEXITCODE -ne 0) {
    Write-Error "Compilation failed (exit code $LASTEXITCODE)."
    exit $LASTEXITCODE
}
Write-Host "Built w2lfix.exe successfully: $PSScriptRoot\w2lfix.exe"
