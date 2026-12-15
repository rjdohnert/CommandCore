# escape=`
# CommandCore (cmdc) - Zero-Dependency Windows Container Image
# Multi-stage build: compiles cmdc.exe on Server Core and ships a minimal Nano Server image.

ARG BUILDER_IMAGE=mcr.microsoft.com/windows/servercore:ltsc2022
ARG RUNTIME_IMAGE=mcr.microsoft.com/windows/nanoserver:ltsc2022

FROM ${BUILDER_IMAGE} AS builder
SHELL ["powershell", "-Command", "$ErrorActionPreference = 'Stop';"]

WORKDIR C:\src
COPY . .

# Install VS Build Tools (C++ workload) if no compiler is present in the builder image
RUN if (-not (Get-Command cl -ErrorAction SilentlyContinue) -and -not (Get-Command clang -ErrorAction SilentlyContinue)) { `
      Invoke-WebRequest -Uri https://aka.ms/vs/17/release/vs_buildtools.exe -OutFile C:\vs_buildtools.exe; `
      Start-Process -Wait -FilePath C:\vs_buildtools.exe -ArgumentList '--quiet', '--wait', '--norestart', '--nocache', '--add', 'Microsoft.VisualStudio.Workload.VCTools', '--includeRecommended'; `
      Remove-Item C:\vs_buildtools.exe -Force; `
    }

RUN cmd /c 'if exist "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" && powershell -ExecutionPolicy Bypass -File .\build.ps1 -Target all -Config Release'
RUN .\bin\cmdc.exe --selftest

FROM ${RUNTIME_IMAGE}
COPY --from=builder C:\src\bin\cmdc.exe C:\Windows\System32\cmdc.exe
SHELL ["cmdc.exe", "/d", "/q", "/c"]
ENTRYPOINT ["cmdc.exe", "/d"]
