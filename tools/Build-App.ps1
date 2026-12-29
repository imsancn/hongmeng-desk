#requires -Version 7.2
# Build the unified HMDesk entry HAP. No signing, device access, tests or deployment.
[CmdletBinding()]
param(
    [string]$Jdk = $env:JAVA_HOME,
    [string]$ToolHome = $env:HMDESK_TOOL_HOME,
    [string]$BuildRoot = "",
    [switch]$StatusOnly,
    [string]$Reference = ""
)
$ErrorActionPreference = 'Stop'
if (!$Jdk) { $Jdk = 'E:\app\Android\Android Studio\jbr' }
$root = Split-Path -Parent $PSScriptRoot
if (!$ToolHome) { $ToolHome = Join-Path $root '.local' }
if (!$BuildRoot) { $BuildRoot = Join-Path $root '.build' }

$BuildRoot = [IO.Path]::GetFullPath($BuildRoot)
. "$PSScriptRoot\App-Inputs.ps1"
$manifest = Join-Path $BuildRoot 'app.json'
$before = Get-AppInputs $root
if ($StatusOnly) {
    if (!$Reference) { $Reference = $manifest }
    if (!(Test-Path -LiteralPath $Reference -PathType Leaf)) { throw 'Supply -Reference or build the app first.' }
    $previous = Get-Content -LiteralPath $Reference -Raw | ConvertFrom-Json -AsHashtable
    if ($previous.format -ne 2 -or !$previous.sources.Count) { throw 'Expected a unified HMDesk source manifest.' }
    $changes = @(Get-AppChanges $previous.sources $before)
    Write-Host "HMDesk $($previous.version). Changed files: $($changes.Count)"
    $changes
    return
}
if ($Reference) { throw 'Use -Reference only with -StatusOnly.' }
$work = (Resolve-Path -LiteralPath $ToolHome).Path
$Jdk = (Resolve-Path -LiteralPath $Jdk).Path
$timer = [Diagnostics.Stopwatch]::StartNew()
$art = Join-Path $BuildRoot 'artifacts'
$sdk = Join-Path $work 'sdk'
$ndk = Join-Path $sdk '23\native'
$tc = Join-Path $sdk '23\toolchains'
$llvm = Join-Path $ndk 'llvm\bin'
$rust = Join-Path $work 'rust'
$target = 'x86_64-unknown-linux-ohos'
$src = Join-Path $root 'ohos'
$identity = (Get-Content -LiteralPath "$src\AppScope\app.json5" -Raw | ConvertFrom-Json).app
$version = $identity.versionName
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid HAP version' }
Confirm-AppVersion $root $identity
$cpp = Join-Path $src 'entry\src\main\cpp'
$core = Join-Path $root 'core'
$vpx = Join-Path $work 'vpx-ohos-dec'
$nodePath = Join-Path $work 'oh-build\node_modules'
$hvigor = Join-Path $nodePath '@ohos\hvigor\bin\hvigor.js'
$project = Join-Path $BuildRoot ('stage\app-' + [guid]::NewGuid().ToString('N'))
$java = Join-Path $Jdk 'bin\java.exe'
$cargo = Join-Path $rust 'bin\cargo.exe'
$nodeCmd = Get-Command node.exe -CommandType Application -ErrorAction SilentlyContinue
$node = if ($nodeCmd) { $nodeCmd.Source } else { 'E:\dev\Huawei\DevEco Studio\tools\node\node.exe' }
foreach ($file in @($java,$cargo,$hvigor,$node,"$tc\lib\app_packing_tool.jar",
                     "$llvm\clang++.exe","$vpx\lib\libvpx.a","$cpp\entry.cpp","$cpp\host\host_napi.cpp","$cpp\controller\controller_napi.cpp",
                     "$core\Cargo.lock","$src\entry\oh-package.json5")) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing dependency $file" }
}
if ($root -match '[,\r\n"]') { throw 'Unsupported project path' }
[void][IO.Directory]::CreateDirectory("$art\x86_64")
[void][IO.Directory]::CreateDirectory($project)
$vars = 'JAVA_HOME','PATH','OHOS_BASE_SDK_HOME','OHOS_SDK_HOME','DEVECO_SDK_HOME','HVIGOR_USER_HOME',
        'HOME','USERPROFILE','NODE_PATH','CARGO_HOME','CARGO_TARGET_DIR','CARGO_TARGET_X86_64_UNKNOWN_LINUX_OHOS_LINKER',
        'CARGO_TARGET_X86_64_UNKNOWN_LINUX_OHOS_RUSTFLAGS'
$saved = @{}
foreach ($v in $vars) { $saved[$v] = [Environment]::GetEnvironmentVariable($v) }

function Invoke-AppBuildTool([string]$Name, [string]$Program, [string[]]$Arguments) {
    $log = Join-Path $art "$Name.log"
    & $Program @Arguments *> $log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $log -Tail 24 | ForEach-Object { $_.Substring(0,[Math]::Min(260,$_.Length)) }
        throw "$Name failed. See $log"
    }
    Write-Host "OK  $Name"
}
Push-Location -LiteralPath $root
try {
    $env:JAVA_HOME = $Jdk
    $env:PATH = "$Jdk\bin;$work\msys\ucrt64\bin;$work\qemu;$rust\bin;$rust\lib\rustlib\x86_64-pc-windows-gnu\bin;$llvm;$env:PATH"
    $env:CARGO_HOME = "$work\cargo"
    $env:CARGO_TARGET_DIR = "$BuildRoot\cargo-target"
    $env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_OHOS_LINKER = "$llvm\clang.exe"
    $env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_OHOS_RUSTFLAGS = "-C link-arg=--target=x86_64-linux-ohos -C link-arg=--sysroot=$ndk\sysroot"
    Set-Location -LiteralPath $core
    Invoke-AppBuildTool 'core-ohos' $cargo @('build','--lib','--release','--target',$target,'--no-default-features','--features','host,controller','--offline','--locked')
    $lib = "$art\x86_64\libentry.so"
    $rs = "$env:CARGO_TARGET_DIR\$target\release\libhongmeng_desk.a"
    $flags = @('--target=x86_64-linux-ohos',"--sysroot=$ndk\sysroot",'-fPIC','-D__MUSL__','-std=c++17',
        '-Wall','-Wextra','-Werror','-fvisibility=hidden','-shared','-Wl,--no-undefined','-Wl,--gc-sections',
        '-Wl,--exclude-libs,ALL','-Wl,-soname,libentry.so','-O2','-static-libstdc++',
        "-I$vpx\include","$cpp\entry.cpp","$cpp\host\host_napi.cpp","$cpp\controller\controller_napi.cpp",$rs,"$vpx\lib\libvpx.a",'-lace_napi.z',
        '-lnative_avscreen_capture','-lnative_display_manager','-lnative_media_core','-lohinput','-lhilog_ndk.z',
        '-lnative_image','-lnative_window','-lEGL','-lGLESv3','-lm','-ldl','-o',$lib)
    Invoke-AppBuildTool 'native-link' "$llvm\clang++.exe" $flags
    # Both adapters, one Rust archive, one VP8 library and one N-API module.
    Invoke-AppBuildTool 'native-symbols' "$llvm\llvm-nm.exe" @('--defined-only',$lib)
    $defined = Get-Content -LiteralPath "$art\native-symbols.log" -Raw
    foreach ($symbol in 'hm_begin','hm_activate','ctrl_connect','vpx_codec_vp8_cx','vpx_codec_vp8_dx') {
        if ($defined -notmatch ('(?m)\s' + $symbol + '\s*$')) { throw "Missing linked symbol $symbol" }
    }
    Invoke-AppBuildTool 'native-strip' "$llvm\llvm-strip.exe" @('--strip-unneeded',$lib)
    Invoke-AppBuildTool 'native-elf' "$llvm\llvm-readelf.exe" @('-h','-d',$lib)

    # The packer must never run in the source tree. Keep both its cwd and all
    # generated files in separate, fresh directories, even after a failed build.
    foreach ($child in 'AppScope','hvigor','hvigorfile.ts','oh-package.json5','build-profile.json5',
        'entry\hvigorfile.ts','entry\oh-package.json5','entry\build-profile.json5',
        'entry\src\main\ets','entry\src\main\resources','entry\src\main\module.json5',
        'entry\src\main\cpp\types\libentry') {
        $dest = Join-Path $project $child
        [void][IO.Directory]::CreateDirectory((Split-Path -Parent $dest))
        Copy-Item -LiteralPath (Join-Path $src $child) -Destination $dest -Recurse
    }
    $env:PATH = "$Jdk\bin;$($saved['PATH'])"
    $env:OHOS_SDK_HOME = $sdk
    $env:OHOS_BASE_SDK_HOME = $sdk
    $env:DEVECO_SDK_HOME = $null
    $env:NODE_PATH = $nodePath
    $env:HVIGOR_USER_HOME = "$BuildRoot\hvigor-user"
    $env:HOME = $env:HVIGOR_USER_HOME
    $env:USERPROFILE = $env:HOME
    $libs = Join-Path $project 'entry\libs\x86_64'
    $mod = Join-Path $project 'entry\oh_modules\libentry.so'
    foreach ($dir in $env:HOME,$libs,$mod) { [void][IO.Directory]::CreateDirectory($dir) }
    Copy-Item -LiteralPath $lib -Destination $libs
    Copy-Item -Path "$cpp\types\libentry\*" -Destination $mod
    Set-Location -LiteralPath $project
    Set-Content -LiteralPath local.properties -Value ("sdk.dir=" + $sdk.Replace('\','/')) -Encoding utf8NoBOM
    $tasks = @($hvigor,'--mode','module','-p','product=default','-p','module=entry@default','-p','buildMode=debug',
        'default@GeneratePkgModuleJson','default@ProcessCompiledResources','default@DoNativeStrip',
        'default@BuildJS','default@CompileArkTS','default@MakePackInfo','default@SyscapTransform',
        'default@GeneratePkgSdkInfo','--no-daemon','--no-parallel')
    Invoke-AppBuildTool 'hv-compile' $node $tasks
    $build = Join-Path $project 'entry\build\default'
    $mid = Join-Path $build 'intermediates'
    $out = Join-Path $build 'outputs\default'
    $unsigned = Join-Path $project 'entry-default-unsigned.hap'
    $empty = Join-Path $project 'packer-cwd'
    [void][IO.Directory]::CreateDirectory($empty)
    $pack = @('-Dfile.encoding=UTF-8','-jar',"$tc\lib\app_packing_tool.jar",'--mode','hap','--force','true',
        '--lib-path',"$mid\stripped_native_libs\default",'--json-path',"$mid\package\default\module.json",
        '--resources-path',"$mid\res\default\resources",'--index-path',"$mid\res\default\resources.index",
        '--pack-info-path',"$out\pack.info",'--out-path',$unsigned,'--rpcid-path',"$mid\syscap\default\rpcid.sc",
        '--ets-path',"$mid\loader_out\default\ets",'--pkg-sdk-info-path',"$mid\loader\default\pkgSdkInfo.json")
    foreach ($file in $pack) {
        if ([IO.Path]::IsPathRooted($file) -and $file -ne $unsigned -and !(Test-Path -LiteralPath $file)) {
            throw "Missing pack input $file"
        }
    }
    Set-Location -LiteralPath $empty
    Invoke-AppBuildTool 'pack-hap' $java $pack
    Set-Location -LiteralPath $root
    $stripped = "$mid\stripped_native_libs\default\x86_64\libentry.so"
    if ((Get-FileHash "$mid\libs\default\x86_64\libentry.so").Hash -ne (Get-FileHash $lib).Hash) {
        throw 'Hvigor did not receive the freshly linked library'
    }

    Copy-Item -LiteralPath $stripped -Destination $lib
    $final = Join-Path $art "HMDesk-$version-api23-x86_64-unsigned.hap"
    Confirm-AppPackage $unsigned $identity
    $changed = @(Get-AppChanges $before (Get-AppInputs $root))
    if ($changed.Count) {
        $changed | Format-Table | Out-Host
        throw 'Concurrent source changes. Reconcile the listed files and build again.'
    }
    Copy-Item -LiteralPath $unsigned -Destination $final
    $report = [ordered]@{
        format=2; createdUtc=[DateTimeOffset]::UtcNow.ToString('o'); version=$version
        versionCode=$identity.versionCode; bundle=$identity.bundleName; api=23; abi='x86_64'
        features=@('host','controller'); sources=$before
        unsigned=[ordered]@{ file=[IO.Path]::GetFileName($final); bytes=(Get-Item -LiteralPath $final).Length
                             sha256=(Get-FileHash -LiteralPath $final).Hash.ToLowerInvariant() }
    }
    $report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifest -Encoding utf8NoBOM
    Write-Host "Unified source manifest $manifest ($($before.Count) inputs)"
    Set-Content -LiteralPath "$art\ui-path.txt" -Value $project -Encoding utf8NoBOM
    Write-Host "Unsigned HAP $final ($((Get-Item -LiteralPath $final).Length) bytes, $([math]::Round($timer.Elapsed.TotalSeconds, 1)) s)"
    Get-FileHash -LiteralPath $final
} finally {
    Pop-Location
    foreach ($v in $vars) { [Environment]::SetEnvironmentVariable($v,$saved[$v]) }
}
