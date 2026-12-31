#requires -Version 7.2
# Offline, single-device DEBUG signing using only the public OpenHarmony example CA.
# Never pass a private production keystore or commit the generated profile/package.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$DeviceProfile,
    [string]$ToolHome = $env:HMDESK_TOOL_HOME,
    [string]$Jdk = $env:JAVA_HOME,
    [string]$BuildRoot = ''
)
$ErrorActionPreference = 'Stop'
if (!$Jdk) { $Jdk = 'E:\app\Android\Android Studio\jbr' }
$Jdk = (Resolve-Path -LiteralPath $Jdk).Path
$root = Split-Path -Parent $PSScriptRoot
if (!$ToolHome) { $ToolHome = Join-Path $root '.local' }
if (!$BuildRoot) { $BuildRoot = Join-Path $root '.build' }
$work = (Resolve-Path -LiteralPath $ToolHome).Path
$art = Join-Path ([IO.Path]::GetFullPath($BuildRoot)) 'artifacts'
$identity = (Get-Content -LiteralPath "$root\ohos\AppScope\app.json5" -Raw | ConvertFrom-Json).app
$lib = Join-Path $work 'sdk\23\toolchains\lib'
$jar = Join-Path $lib 'hap-sign-tool.jar'
$java = Join-Path $Jdk 'bin\java.exe'
$sign = Join-Path $work 'host-signing'
$tmp = Join-Path $sign ([guid]::NewGuid().ToString('N'))
$store = Join-Path $sign 'public-sdk-host.p12'
$alias = 'hmdesk-host-development'
$chain = Join-Path $sign 'hmdesk-host.cer'

# Read just the approved development device binding. Never reuse ACLs, certificate
# subjects, package IDs or other permissions from the source application.
$old = Get-Content -LiteralPath $DeviceProfile -Raw -Encoding UTF8 | ConvertFrom-Json
$ids = @($old.'debug-info'.'device-ids')
if ($old.type -cne 'debug' -or $old.'debug-info'.'device-id-type' -cne 'udid' -or
    $ids.Count -ne 1 -or $ids[0] -notmatch '^[0-9a-fA-F]{64}$') {
    throw 'Expected a local debug profile for one authorized KaihongOS device.'
}
$profile = Get-Content -LiteralPath "$lib\UnsgnedDebugProfileTemplate.json" -Raw | ConvertFrom-Json
$profile.'debug-info'.'device-ids' = $ids

. "$PSScriptRoot\App-Inputs.ps1"
Confirm-AppVersion $root $identity
$manifest = Join-Path ([IO.Path]::GetFullPath($BuildRoot)) 'app.json'
$record = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json -AsHashtable
$version = $record.version
if ($record.format -ne 2 -or $record.bundle -cne $identity.bundleName -or
    $version -notmatch '^\d+\.\d+\.\d+$' -or [version]$version -lt [version]$identity.versionName -or
    $record.versionCode -lt $identity.versionCode) {
    throw 'Invalid build version or bundle. Rebuild before signing.'
}
$identity.versionName = $version
$identity.versionCode = $record.versionCode
$hap = Join-Path $art "HMDesk-$version-api23-x86_64-unsigned.hap"
$result = Join-Path $art "HMDesk-$version-api23-x86_64-debug.hap"
if ($record.unsigned.file -cne [IO.Path]::GetFileName($hap) -or
    $record.unsigned.sha256 -ne (Get-FileHash -LiteralPath $hap).Hash) {
    throw 'Unsigned HAP differs from the unified build manifest. Rebuild before signing.'
}
if (@(Get-AppChanges $record.sources (Get-AppInputs $root)).Count) { throw 'Inputs have changed. Rebuild before signing.' }
Confirm-AppPackage $hap $identity $record.buildDate $record.buildCommit

[void][IO.Directory]::CreateDirectory($tmp)
$examplePassword = '123456' # Published in upstream developtools_hapsigner/README_ZH.md
$keystoreArgs = @('-keystoreFile',$store,'-keystorePwd',$examplePassword)
$keyArgs = @('-keyAlias',$alias,'-keyPwd',$examplePassword) + $keystoreArgs
$alg = @('-signAlg','SHA256withECDSA')
function Invoke-SdkSigning([string]$Action, [string[]]$Parameters) {
    $log = Join-Path $tmp "$Action.log"
    & $java '-Dfile.encoding=UTF-8' -jar $jar $Action @Parameters *> $log
    if ($LASTEXITCODE -ne 0) {
        # Signer diagnostics may contain profile data. Leave them in the local workspace.
        throw "SDK $Action failed. See $log"
    }
    Write-Host "OK  $Action"
}
Push-Location -LiteralPath $tmp
$buildLock = $null
try {
    if (!(Test-Path -LiteralPath $store)) {
        $init = Join-Path $tmp 'initial.p12'
        Copy-Item -LiteralPath "$lib\OpenHarmony.p12" -Destination $init
        Invoke-SdkSigning 'generate-keypair' @('-keyAlias',$alias,'-keyPwd',$examplePassword,'-keyAlg','ECC',
            '-keySize','NIST-P-256','-keystoreFile',$init,'-keystorePwd',$examplePassword)
        Copy-Item -LiteralPath $init -Destination $store
    }
    if (!(Test-Path -LiteralPath $chain)) {
        $publicChain = [regex]::Matches([IO.File]::ReadAllText("$lib\OpenHarmonyProfileDebug.pem"),
            '(?s)-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----')
        if ($publicChain.Count -ne 3) { throw 'SDK profile chain has changed' }
        foreach ($entry in $publicChain) {
            $cert = [Security.Cryptography.X509Certificates.X509Certificate2]::CreateFromPem($entry.Value)
            if ($cert.Subject.StartsWith('CN=OpenHarmony Application Root CA,')) {
                [IO.File]::WriteAllText("$tmp\root.cer",$entry.Value)
            } elseif ($cert.Subject.StartsWith('CN=OpenHarmony Application CA,')) {
                [IO.File]::WriteAllText("$tmp\issuer.cer",$entry.Value)
            }
            $cert.Dispose()
        }
        Invoke-SdkSigning 'generate-app-cert' ($keyArgs + $alg + @(
            '-issuer','C=CN,O=OpenHarmony,OU=OpenHarmony Team,CN=OpenHarmony Application CA',
            '-issuerKeyAlias','openharmony application ca','-issuerKeyPwd',$examplePassword,
            '-subject','C=CN,O=HMDesk Host,OU=Local Test,CN=HMDesk Host Debug','-validity','365',
            '-outForm','certChain','-rootCaCertFile',"$tmp\root.cer",'-subCaCertFile',"$tmp\issuer.cer",
            '-outFile',"$tmp\host.cer"))
        Copy-Item -LiteralPath "$tmp\host.cer" -Destination $chain
    }
    $certs = [regex]::Matches([IO.File]::ReadAllText($chain),'(?s)-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----')
    $leaf = $null
    foreach ($entry in $certs) {
        $cert = [Security.Cryptography.X509Certificates.X509Certificate2]::CreateFromPem($entry.Value)
        if ($cert.Subject.StartsWith('CN=HMDesk Host Debug,')) { $leaf = $entry.Value }
        $cert.Dispose()
    }
    if (!$leaf -or $certs.Count -ne 3) { throw 'Expected the local host application certificate and both issuers' }
    $now = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
    $profile.uuid = [guid]::NewGuid().ToString()
    $profile.validity.'not-before' = $now - 300
    $profile.validity.'not-after' = $now + 7*86400
    $profile.'bundle-info'.'developer-id' = 'HMDesk Host'
    # Match the SDK's required PEM form, including a newline after the end marker.
    $profile.'bundle-info'.'development-certificate' = $leaf.Replace("`r","") + "`n"
    $profile.'bundle-info'.'bundle-name' = 'org.hmdesk.host'
    $profile.'bundle-info'.apl = 'normal'
    $profile.'bundle-info'.'app-feature' = 'hos_normal_app'
    # Debug ACL eligibility only. Runtime consent is still required for every new user grant.
    $profile.acls.'allowed-acls' = @('ohos.permission.READ_PASTEBOARD','ohos.permission.CUSTOM_SCREEN_RECORDING')
    $profile.permissions.'restricted-permissions' = @()
    if ($profile.type -cne 'debug' -or $profile.'debug-info'.'device-id-type' -cne 'udid') {
        throw 'Expected a debug profile with UDID filtering'
    }
    $profile | ConvertTo-Json -Depth 15 | Set-Content -LiteralPath "$tmp\profile.json" -Encoding utf8NoBOM
    Invoke-SdkSigning 'sign-profile' ($keystoreArgs + $alg + @('-mode','localSign',
        '-keyAlias','openharmony application profile debug','-keyPwd',$examplePassword,
        '-profileCertFile',"$lib\OpenHarmonyProfileDebug.pem",'-inFile',"$tmp\profile.json",'-outFile',"$tmp\debug.p7b"))
    Invoke-SdkSigning 'verify-profile' @('-inFile',"$tmp\debug.p7b",'-outFile',"$tmp\verified.json")
    $check = Get-Content -LiteralPath "$tmp\verified.json" -Raw | ConvertFrom-Json
    if (!$check.verifiedPassed) { throw 'SDK refused the signed debug profile' }
    $verified = $check.content
    $acl = @($verified.acls.'allowed-acls')
    if ($verified.'bundle-info'.apl -cne 'normal' -or $acl.Count -ne 2 -or
        $acl -cnotcontains 'ohos.permission.READ_PASTEBOARD' -or
        $acl -cnotcontains 'ohos.permission.CUSTOM_SCREEN_RECORDING') { throw 'Unexpected debug ACL or APL' }
    Invoke-SdkSigning 'sign-app' ($keyArgs + $alg + @('-mode','localSign','-appCertFile',$chain,
        '-profileFile',"$tmp\debug.p7b",'-inFile',$hap,'-outFile',"$tmp\host.hap",'-compatibleVersion','23','-signCode','1'))
    Invoke-SdkSigning 'verify-app' @('-inFile',"$tmp\host.hap",'-outCertChain',"$tmp\verified.cer",'-outProfile',"$tmp\embedded.p7b")
    if ((Get-FileHash "$tmp\debug.p7b").Hash -ne (Get-FileHash "$tmp\embedded.p7b").Hash) {
        throw 'Embedded profile differs from the signed profile'
    }

    Confirm-AppPackage "$tmp\host.hap" $identity $record.buildDate $record.buildCommit
    if (@(Get-AppChanges $record.sources (Get-AppInputs $root)).Count) { throw 'Inputs changed while signing.' }
    $buildLock = [IO.File]::Open("$BuildRoot\build.lock", 'OpenOrCreate', 'ReadWrite', 'None')
    $current = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
    if ($current.version -cne $version -or $current.unsigned.sha256 -cne $record.unsigned.sha256) {
        throw 'A newer build was published during signing. Sign the current build again.'
    }
    Copy-Item -LiteralPath "$tmp\host.hap" -Destination $result
    $record.debug = [ordered]@{ file=[IO.Path]::GetFileName($result); bytes=(Get-Item -LiteralPath $result).Length
                                sha256=(Get-FileHash -LiteralPath $result).Hash.ToLowerInvariant() }
    $record | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $manifest -Encoding utf8NoBOM

    Write-Host 'Debug only. Valid for up to seven days on the configured device. No deployment performed.'
    Get-FileHash -LiteralPath $result
} finally {
    if ($buildLock) { $buildLock.Dispose() }
    Pop-Location
}
