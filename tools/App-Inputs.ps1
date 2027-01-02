#requires -Version 5.1
# SPDX-License-Identifier: AGPL-3.0-only
# Common checks for the one-entry app. All paths in the manifest are relative.
Add-Type -AssemblyName System.IO.Compression.FileSystem
function Get-AppInputs([string]$ProjectRoot) {
    $paths = @('core\Cargo.toml','core\Cargo.lock','core\build.rs','core\src','core\upstream',
               'tools\Build-App.ps1','tools\App-Inputs.ps1','tools\Sign-App.ps1','tools\build-vpx.sh',
               'tools\build-vpx-dec.sh','ohos\AppScope','ohos\hvigor','ohos\hvigorfile.ts',
               'ohos\oh-package.json5','ohos\build-profile.json5','ohos\entry\hvigorfile.ts',
               'ohos\entry\build-profile.json5','ohos\entry\oh-package.json5','ohos\entry\src\main')
    $hashes = [ordered]@{}
    foreach ($part in $paths) {
        $target = Join-Path $ProjectRoot $part
        if (!(Test-Path -LiteralPath $target)) { continue }
        foreach ($item in Get-ChildItem -LiteralPath $target -File -Recurse -Force | Sort-Object FullName) {
            $relative = $item.FullName.Substring($ProjectRoot.Length + 1).Replace('\','/')
            if ($relative -match '(^|/)(oh_modules|node_modules|\.hvigor|\.idea|build|target)(/|$)') { continue }
            if ($relative -match '(?i)\.(p12|pem|p7b|key|jks|hap|log|db)$|(^|/)(profile\.json|local\.properties)$') { continue }
            $hashes[$relative] = (Get-FileHash -LiteralPath $item.FullName).Hash.ToLowerInvariant()
        }
    }
    return $hashes
}

function Get-AppChanges($Previous, $Current) {
    $keys = @($Previous.Keys) + @($Current.Keys) | Sort-Object -Unique
    foreach ($name in $keys) {
        if ($Previous[$name] -ceq $Current[$name]) { continue }
        $area = switch -Regex ($name) {
            '^core/src/tests|^core/src/unattended/tests\.rs$' { 'Tests'; break }
            '/(ets|cpp)/controller/|^core/src/(controller|ctrl_ffi)\.rs$' { 'Controller'; break }
            '/(ets|cpp)/host/|^core/src/(host|ffi|input|network|protocol|unattended)\.rs$' { 'Host'; break }
            '^tools/' { 'Build'; break }
            default { 'Shared' }
        }
        $change = if (!$Previous[$name]) { 'Added' } elseif (!$Current[$name]) { 'Removed' } else { 'Modified' }
        [PSCustomObject]@{ Area=$area; Change=$change; Path=$name }
    }
}

function Confirm-AppVersion([string]$ProjectRoot, $Identity) {
    if ($Identity.bundleName -cne 'org.hmdesk.host' -or $Identity.versionCode -lt 10002 -or
        $Identity.versionName -notmatch '^\d+\.\d+\.\d+$') { throw 'Invalid unified app identity or version.' }
    foreach ($path in 'ohos\oh-package.json5','ohos\entry\oh-package.json5',
        'ohos\entry\src\main\cpp\types\libentry\oh-package.json5') {
        $package = Get-Content -LiteralPath (Join-Path $ProjectRoot $path) -Raw | ConvertFrom-Json
        if ($package.version -cne $Identity.versionName) { throw "Version mismatch in $path" }
    }
    $crate = Get-Content -LiteralPath (Join-Path $ProjectRoot 'core\Cargo.toml') -Raw
    if ($crate -notmatch ('(?m)^version\s*=\s*"' + [regex]::Escape($Identity.versionName) + '"\s*$')) {
        throw 'The Rust crate and the application must agree on version.'
    }
}

function Get-NextAppVersion($Base, [string]$Manifest) {
    $version = [version]$Base.versionName
    $code = [long]$Base.versionCode
    if (Test-Path -LiteralPath $Manifest -PathType Leaf) {
        $previous = Get-Content -LiteralPath $Manifest -Raw | ConvertFrom-Json
        if ($previous.format -ne 2 -or $previous.bundle -cne $Base.bundleName -or
            $previous.version -notmatch '^\d+\.\d+\.\d+$' -or $previous.versionCode -lt 10002) {
            throw "Invalid previous build manifest: $Manifest"
        }
        $last = [version]$previous.version
        if ($last -gt $version) { $version = $last }
        $code = [Math]::Max($code, [long]$previous.versionCode)
    }
    if ($code -ge [int]::MaxValue -or $version.Build -eq [int]::MaxValue) {
        throw 'App version limit reached.'
    }
    return [pscustomobject]@{
        bundleName = $Base.bundleName
        versionName = "$($version.Major).$($version.Minor).$($version.Build + 1)"
        versionCode = $code + 1
    }
}

function Confirm-AppPackage([string]$Path, $Identity, [string]$BuildDate, [string]$BuildCommit = '') {
    $zip = [IO.Compression.ZipFile]::OpenRead($Path)
    try {
        $reader = [IO.StreamReader]::new($zip.GetEntry('module.json').Open())
        try { $meta = $reader.ReadToEnd() | ConvertFrom-Json } finally { $reader.Dispose() }
        $libs = @($zip.Entries | Where-Object { $_.FullName -like 'libs/*.so' })
        $module = $meta.module
        $distributed = $module.requestPermissions | Where-Object { $_.name -ceq 'ohos.permission.DISTRIBUTED_DATASYNC' }
        if ($meta.app.bundleName -cne $Identity.bundleName -or $meta.app.versionName -cne $Identity.versionName -or
            $meta.app.versionCode -ne $Identity.versionCode -or $meta.app.debug -ne $true -or
            $meta.app.minAPIVersion -ne 23 -or $meta.app.targetAPIVersion -ne 23 -or
            $module.name -cne 'entry' -or $module.type -cne 'entry' -or $module.mainElement -cne 'EntryAbility' -or
            @($module.abilities).Count -ne 1 -or $module.abilities[0].name -cne 'EntryAbility' -or
            $module.abilities[0].launchType -cne 'singleton' -or $module.abilities[0].exported -ne $true -or
            @($module.requestPermissions).Count -ne 4 -or $module.extensionAbilities -or
            @($module.requestPermissions.name) -cnotcontains 'ohos.permission.INTERNET' -or
            !$distributed -or $distributed.reason -cne '$string:distributed_reason' -or
            $distributed.usedScene.when -cne 'inuse' -or @($distributed.usedScene.abilities).Count -ne 1 -or
            $distributed.usedScene.abilities[0] -cne 'EntryAbility' -or
            @($module.requestPermissions.name) -cnotcontains 'ohos.permission.CUSTOM_SCREEN_RECORDING' -or
            @($module.requestPermissions.name) -cnotcontains 'ohos.permission.READ_PASTEBOARD' -or
            $libs.Count -ne 1 -or $libs[0].FullName -cne 'libs/x86_64/libentry.so') {
            throw "Unexpected package identity, entry, architecture or permissions: $Path"
        }
        # Check the packaged UI and the build stamp before delivery.
        $abc = $zip.GetEntry('ets/modules.abc')
        if (!$abc -or $abc.Length -gt 32MB) { throw 'Invalid ArkTS bytecode entry.' }
        $reader = [IO.BinaryReader]::new($abc.Open())
        try { $text = [Text.Encoding]::ASCII.GetString($reader.ReadBytes([int]$abc.Length)) }
        finally { $reader.Dispose() }
        foreach ($component in 'ControllerPanel','HostPanel','AddressBookPanel','Unattended','SettingsPanel','AboutPanel','ClipboardSync','requestPermissionsFromUser','openPermissionOnSetting','InvitePicker','InviteReview','DisplayLoop') {
            if (!$text.Contains($component)) { throw "Missing ArkTS component $component" }
        }
        if ($BuildDate -and !$text.Contains($BuildDate)) { throw "Missing build date $BuildDate in ArkTS bytecode." }
        if ($BuildCommit -and !$text.Contains($BuildCommit)) { throw "Missing build commit $BuildCommit in ArkTS bytecode." }
        Write-Host 'OK  OHDesk: one entry, both roles, one x86_64 native library, API 23, INTERNET + READ_PASTEBOARD + manual CUSTOM_SCREEN_RECORDING + on-demand DISTRIBUTED_DATASYNC'
    } finally { $zip.Dispose() }
}
