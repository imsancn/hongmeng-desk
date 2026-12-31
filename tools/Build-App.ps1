#requires -Version 5.1
# Build the unified HMDesk entry HAP. No signing, device access, tests or deployment.
# Compatible with Windows PowerShell 5.1 and PowerShell 7.2+.
[CmdletBinding()]
param(
    [string]$Jdk = $env:JAVA_HOME,
    [string]$ToolHome = $env:HMDESK_TOOL_HOME,
    [string]$BuildRoot = "",
    [switch]$StatusOnly,
    [string]$Reference = "",
    [ValidateSet('AutoCpu','GlReadback','EncoderSurface','GpuBlit')][string]$CapturePath = 'AutoCpu',
    [ValidateSet('PixelMap','DecoderSurface')][string]$RenderPath = 'PixelMap',
    [switch]$DecLowLatency,
    [switch]$QueueAgePolicy,
    [switch]$AdaptBitrate,
    [ValidateSet(2000000,3000000,5000000,8000000,12000000)][int]$EncBitrateBps = 5000000,
    [ValidateSet(2000,5000)][int]$EncGopMs = 5000,
    [switch]$IdleThrottle,
    [ValidateSet(1,2,4)][int]$Nv12Ways = 4,
    [ValidateSet(1,2,3)][int]$EncWaitMs = 2,
    [ValidateSet(4,8,16,100)][int]$FenceTimeoutMs = 100,
    [switch]$DisablePerfObs,
    [switch]$GpuBlitSwapRb,
    [string]$CandidateTag = ""
)
$ErrorActionPreference = 'Stop'
if ($CandidateTag -and $CandidateTag -notmatch '^[A-Za-z0-9._-]{1,64}$') {
    throw "Invalid CandidateTag '$CandidateTag'. Allowed: ^[A-Za-z0-9._-]{1,64}$"
}
if (!$Jdk) { $Jdk = 'E:\app\Android\Android Studio\jbr' }
$root = Split-Path -Parent $PSScriptRoot
if (!$ToolHome) { $ToolHome = Join-Path $root '.local' }
if (!$BuildRoot) { $BuildRoot = Join-Path $root '.build' }

function ConvertTo-HashTableCompat($Obj) {
    $ht = @{}
    if ($null -eq $Obj) { return $ht }
    foreach ($p in $Obj.PSObject.Properties) {
        $ht[$p.Name] = $p.Value
    }
    return $ht
}

function Write-Utf8NoBom([string]$Path, [string]$Text) {
    [IO.File]::WriteAllText($Path, $Text, (New-Object Text.UTF8Encoding($false)))
}

$BuildRoot = [IO.Path]::GetFullPath($BuildRoot)
. "$PSScriptRoot\App-Inputs.ps1"
$manifest = Join-Path $BuildRoot 'app.json'
if ($StatusOnly) {
    $before = Get-AppInputs $root
    if (!$Reference) { $Reference = $manifest }
    if (!(Test-Path -LiteralPath $Reference -PathType Leaf)) { throw 'Supply -Reference or build the app first.' }
    $previousObj = Get-Content -LiteralPath $Reference -Raw | ConvertFrom-Json
    $prevSources = ConvertTo-HashTableCompat $previousObj.sources
    if ($previousObj.format -ne 2 -or !$prevSources.Count) { throw 'Expected a unified HMDesk source manifest.' }
    $changes = @(Get-AppChanges $prevSources $before)
    Write-Host "HMDesk $($previousObj.version). Changed files: $($changes.Count)"
    $changes
    return
}
if ($Reference) { throw 'Use -Reference only with -StatusOnly.' }

$capturePathMap = @{
    'AutoCpu' = 0
    'GlReadback' = 1
    'EncoderSurface' = 2
    'GpuBlit' = 3
}
$renderPathMap = @{
    'PixelMap' = 0
    'DecoderSurface' = 1
}
$capturePathInt = $capturePathMap[$CapturePath]
$renderPathInt = $renderPathMap[$RenderPath]
$decLowLatInt = if ($DecLowLatency) { 1 } else { 0 }
$adaptBitrateInt = if ($AdaptBitrate) { 1 } else { 0 }
$idleThrottleInt = if ($IdleThrottle) { 1 } else { 0 }
$perfObsInt = if ($DisablePerfObs) { 0 } else { 1 }
$gpuBlitSwapRbInt = if ($GpuBlitSwapRb) { 1 } else { 0 }

$rustFeatures = @('host','controller')
if ($QueueAgePolicy) { $rustFeatures += 'queue-age-policy' }
$rustFeaturesArg = ($rustFeatures -join ',')

$cppDefines = @(
    "-DHMDESK_CAPTURE_PATH=$capturePathInt",
    "-DHMDESK_RENDER_PATH=$renderPathInt",
    "-DHMDESK_DEC_LOW_LATENCY=$decLowLatInt",
    "-DHMDESK_ADAPT_BITRATE=$adaptBitrateInt",
    "-DHMDESK_ENC_BITRATE_BPS=${EncBitrateBps}LL",
    "-DHMDESK_ENC_GOP_MS=$EncGopMs",
    "-DHMDESK_IDLE_THROTTLE=$idleThrottleInt",
    "-DHMDESK_NV12_WAYS=$Nv12Ways",
    "-DHMDESK_ENC_WAIT_MS=$EncWaitMs",
    "-DHMDESK_FENCE_TIMEOUT_MS=$FenceTimeoutMs",
    "-DHMDESK_PERF_OBS=$perfObsInt",
    "-DHMDESK_GPUBLIT_SWAP_RB=$gpuBlitSwapRbInt"
)

$buildOptions = [ordered]@{
    candidateTag = $CandidateTag
    capturePath = $CapturePath
    renderPath = $RenderPath
    decLowLatency = [bool]$DecLowLatency
    queueAgePolicy = [bool]$QueueAgePolicy
    adaptBitrate = [bool]$AdaptBitrate
    encBitrateBps = $EncBitrateBps
    encGopMs = $EncGopMs
    idleThrottle = [bool]$IdleThrottle
    nv12Ways = $Nv12Ways
    encWaitMs = $EncWaitMs
    fenceTimeoutMs = $FenceTimeoutMs
    perfObs = !$DisablePerfObs
    gpuBlitSwapRb = [bool]$GpuBlitSwapRb
    rustFeatures = $rustFeatures
    cppDefines = $cppDefines
}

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
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $Program @Arguments 2>&1 | Out-File -LiteralPath $log -Encoding utf8
        $code = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    if ($code -ne 0) {
        Get-Content -LiteralPath $log -Tail 24 | ForEach-Object { $_.Substring(0,[Math]::Min(260,$_.Length)) }
        throw "$Name failed. See $log"
    }
    Write-Host "OK  $Name"
}
Push-Location -LiteralPath $root
$buildLock = $null
try {
    # Serialize version allocation and publication within a build directory.
    $buildLock = [IO.File]::Open("$BuildRoot\build.lock", 'OpenOrCreate', 'ReadWrite', 'None')
    $before = Get-AppInputs $root
    $identity = Get-NextAppVersion $identity $manifest
    $version = $identity.versionName
    Write-Host "Building HMDesk $version ($($identity.versionCode))"
    $env:JAVA_HOME = $Jdk
    $env:PATH = "$Jdk\bin;$work\msys\ucrt64\bin;$work\qemu;$rust\bin;$rust\lib\rustlib\x86_64-pc-windows-gnu\bin;$llvm;$env:PATH"
    $env:CARGO_HOME = "$work\cargo"
    $env:CARGO_TARGET_DIR = "$BuildRoot\cargo-target"
    $env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_OHOS_LINKER = "$llvm\clang.exe"
    $env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_OHOS_RUSTFLAGS = "-C link-arg=--target=x86_64-linux-ohos -C link-arg=--sysroot=$ndk\sysroot"
    Set-Location -LiteralPath $core
    Invoke-AppBuildTool 'core-ohos' $cargo @('build','--lib','--release','--target',$target,'--no-default-features','--features',$rustFeaturesArg,'--offline','--locked')
    $lib = "$art\x86_64\libentry.so"
    $rs = "$env:CARGO_TARGET_DIR\$target\release\libhongmeng_desk.a"
    $flags = @('--target=x86_64-linux-ohos',"--sysroot=$ndk\sysroot",'-fPIC','-D__MUSL__','-std=c++17',
        '-Wall','-Wextra','-Werror','-fvisibility=hidden','-shared','-Wl,--no-undefined','-Wl,--gc-sections',
        '-Wl,--exclude-libs,ALL','-Wl,-soname,libentry.so','-O2','-static-libstdc++') +
        $cppDefines +
        @("-I$vpx\include","$cpp\entry.cpp","$cpp\host\host_napi.cpp","$cpp\controller\controller_napi.cpp",$rs,"$vpx\lib\libvpx.a",'-lace_napi.z',
        '-lnative_avscreen_capture','-lnative_display_manager','-lnative_media_core','-lohinput','-lhilog_ndk.z',
        '-lnative_image','-lnative_window','-lEGL','-lGLESv3','-lm','-ldl','-o',$lib)
    Invoke-AppBuildTool 'native-link' "$llvm\clang++.exe" $flags
    # Both adapters, one Rust archive, one VP8 library and one N-API module.
    Invoke-AppBuildTool 'native-symbols' "$llvm\llvm-nm.exe" @('--defined-only',$lib)
    $defined = Get-Content -LiteralPath "$art\native-symbols.log" -Raw
    foreach ($symbol in 'hm_begin','hm_activate','hm_auth_snapshot','hm_frame_tagged','hm_set_tx_observer','ctrl_connect','ctrl_queue_age_enabled','vpx_codec_vp8_cx','vpx_codec_vp8_dx') {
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
    $appPath = Join-Path $project 'AppScope\app.json5'
    $appConfig = Get-Content -LiteralPath $appPath -Raw | ConvertFrom-Json
    $appConfig.app.versionName = $version
    $appConfig.app.versionCode = $identity.versionCode
    Write-Utf8NoBom $appPath ($appConfig | ConvertTo-Json -Depth 10)
    foreach ($path in 'oh-package.json5','entry\oh-package.json5','entry\src\main\cpp\types\libentry\oh-package.json5') {
        $packagePath = Join-Path $project $path
        $package = Get-Content -LiteralPath $packagePath -Raw | ConvertFrom-Json
        $package.version = $version
        Write-Utf8NoBom $packagePath ($package | ConvertTo-Json -Depth 10)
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
    Copy-Item -Path "$project\entry\src\main\cpp\types\libentry\*" -Destination $mod
    Set-Location -LiteralPath $project
    Write-Utf8NoBom (Join-Path $project 'local.properties') ("sdk.dir=" + $sdk.Replace('\','/'))
    $buildDate = [DateTimeOffset]::UtcNow.ToOffset([TimeSpan]::FromHours(8)).ToString('yyyy-MM-dd', [Globalization.CultureInfo]::InvariantCulture)
    $buildCommit = 'unknown'
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $safeRoot = $root.Replace('\', '/')
        $rev = (git -c "safe.directory=$safeRoot" -C $root rev-parse --short HEAD 2>$null | Out-String).Trim()
        if ($LASTEXITCODE -eq 0 -and $rev) {
            $dirty = (git -c "safe.directory=$safeRoot" -C $root status --porcelain 2>$null | Out-String).Trim()
            $buildCommit = if ($dirty) { "$rev-dirty" } else { $rev }
        }
    } finally {
        $ErrorActionPreference = $prevEap
    }
    $tasks = @($hvigor,'--mode','module','-p','product=default','-p','module=entry@default','-p','buildMode=debug',
        '-p',"hmdeskBuildDate=$buildDate",'-p',"hmdeskBuildCommit=$buildCommit",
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
    Confirm-AppPackage $unsigned $identity $buildDate $buildCommit
    $changed = @(Get-AppChanges $before (Get-AppInputs $root))
    if ($changed.Count) {
        $changed | Format-Table | Out-Host
        throw 'Concurrent source changes. Reconcile the listed files and build again.'
    }
    Copy-Item -LiteralPath $unsigned -Destination $final
    $report = [ordered]@{
        format=2; createdUtc=[DateTimeOffset]::UtcNow.ToString('o'); buildDate=$buildDate; buildCommit=$buildCommit; version=$version
        versionCode=$identity.versionCode; bundle=$identity.bundleName; api=23; abi='x86_64'
        features=@('host','controller'); buildOptions=$buildOptions; sources=$before
        unsigned=[ordered]@{ file=[IO.Path]::GetFileName($final); bytes=(Get-Item -LiteralPath $final).Length
                             sha256=(Get-FileHash -LiteralPath $final).Hash.ToLowerInvariant() }
    }
    Write-Utf8NoBom $manifest ($report | ConvertTo-Json -Depth 6)
    Write-Host "Unified source manifest $manifest ($($before.Count) inputs)"
    Write-Utf8NoBom "$art\ui-path.txt" $project
    Write-Host "Unsigned HAP $final ($((Get-Item -LiteralPath $final).Length) bytes, $([math]::Round($timer.Elapsed.TotalSeconds, 1)) s)"
    Get-FileHash -LiteralPath $final
} finally {
    if ($buildLock) { $buildLock.Dispose() }
    Pop-Location
    foreach ($v in $vars) { [Environment]::SetEnvironmentVariable($v,$saved[$v]) }
}
