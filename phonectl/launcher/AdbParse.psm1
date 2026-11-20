Set-StrictMode -Version 2.0

function ConvertFrom-AdbDevices {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Text)

    foreach ($line in ($Text -split '\r?\n')) {
        if ($line -match '^\s*(?<id>\S+)\s+(?<state>device|offline|unauthorized|recovery|sideload|bootloader|no permissions)(?:\s|$)') {
            [pscustomobject]@{ Id = $Matches.id; State = $Matches.state }
        }
    }
}

function ConvertFrom-AdbMdnsServices {
    [CmdletBinding()]
    param(
        [AllowEmptyString()][string]$Text,
        [ValidateSet('connect', 'pairing')][string]$Service = 'connect'
    )

    $seen = @{}
    foreach ($line in ($Text -split '\r?\n')) {
        if ($line -notmatch ('^\s*(?<name>\S+)\s+_adb-tls-' + $Service + '\._tcp(?:\.local)?\.?\s+(?<address>\S+)\s*$')) { continue }
        $name = $Matches.name.TrimEnd('.')
        $address = $Matches.address.TrimEnd('.')
        if (-not (Test-AdbEndpoint $address)) { continue }
        if ($seen.ContainsKey($address)) { continue }
        $serial = $null
        # The random suffix belongs to the service instance, not ro.serialno.
        if ($name -match '^adb-(?<serial>.+)-[^-]+$') { $serial = $Matches.serial }
        $seen[$address] = $true
        [pscustomobject]@{ Name = $name; Serial = $serial; Address = $address }
    }
}

function Test-AdbEndpoint {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Address)
    if ($Address -notmatch '^(?<host>\[[0-9a-fA-F:%._-]+\]|[0-9.]+):(?<port>\d+)$') { return $false }
    $port = 0
    $parsedAddress = $null
    return ([int]::TryParse($Matches.port, [ref]$port) -and $port -ge 1 -and $port -le 65535 -and
        [System.Net.IPAddress]::TryParse($Matches.host.Trim('[', ']'), [ref]$parsedAddress))
}

function Merge-PhoneCtlConfig {
    [CmdletBinding()]
    param($Config, [string]$Serial)

    # Return a copy; saving a serial must preserve scrcpyArgs and future settings.
    $merged = [ordered]@{}
    if ($null -ne $Config) {
        # In PS 5.1, ConvertFrom-Json wraps even scalars/arrays in PSObject, making
        # '-is [pscustomobject]' too permissive. Check the underlying CLR type.
        if ($Config.GetType() -ne [System.Management.Automation.PSCustomObject]) { throw 'Expected a JSON object.' }
        foreach ($property in $Config.PSObject.Properties) { $merged[$property.Name] = $property.Value }
    }
    if ($PSBoundParameters.ContainsKey('Serial')) { $merged['serial'] = $Serial }
    if ($merged.Contains('serial')) {
        if ($merged['serial'] -isnot [string] -or [string]::IsNullOrWhiteSpace($merged['serial'])) {
            throw 'Expected a non-empty string property: serial'
        }
        $merged['serial'] = $merged['serial'].Trim()
    }
    if ($merged.Contains('scrcpyArgs')) {
        if ($merged['scrcpyArgs'] -isnot [array]) { throw 'Expected an array property: scrcpyArgs' }
        foreach ($argument in $merged['scrcpyArgs']) {
            if ($argument -isnot [string]) { throw 'scrcpyArgs must contain only strings.' }
        }
    }
    if (-not $merged.Contains('transport')) {
        $merged['transport'] = 'lan'
    } elseif ($merged['transport'] -isnot [string] -or $merged['transport'] -cnotin @('lan', 'adb')) {
        throw 'Expected transport to be "lan" or "adb".'
    }
    if (-not $merged.Contains('client')) {
        $merged['client'] = 'scrcpy'
    } elseif ($merged['client'] -isnot [string] -or $merged['client'] -cnotin @('scrcpy', 'phonectl')) {
        throw 'Expected client to be "scrcpy" or "phonectl".'
    }
    return [pscustomobject]$merged
}

function ConvertTo-PhoneCtlClientOptions {
    [CmdletBinding()]
    param([string[]]$ScrcpyArgs = @())

    # These names are server Options.java keys, not scrcpy CLI spellings.
    $options = [ordered]@{ tunnel_forward = 'true'; stay_awake = 'true' }
    $clientArgs = @('--turn-screen-off') # Same defaults as the scrcpy launcher (-S -w).
    # Playback/window options of the scrcpy client have no meaning here (phonectl-client has its own adaptive audio
    # buffer and window handling): skip them, so one config works with both clients.
    $scrcpyClientOnly = @('--audio-buffer', '--video-buffer', '--display-buffer', '--render-driver', '--print-fps',
        '--no-mipmaps', '--always-on-top', '--fullscreen', '-f', '--window-title', '--window-x', '--window-y',
        '--window-width', '--window-height', '--window-borderless')
    $ignored = @()
    $names = @{ '--video-codec' = 'video_codec'; '--video-bit-rate' = 'video_bit_rate';
        '--audio-bit-rate' = 'audio_bit_rate'; '--max-size' = 'max_size'; '--max-fps' = 'max_fps' }
    for ($i = 0; $i -lt $ScrcpyArgs.Count; $i++) {
        $parts = $ScrcpyArgs[$i] -split '=', 2
        $name = $parts[0]
        if ($name -cin @('-S', '--turn-screen-off', '-w', '--stay-awake', '--no-audio', '--no-control')) {
            if ($parts.Count -ne 1) { throw "Flag does not take a value: $name" }
            switch -CaseSensitive ($name) {
                '--no-audio' { $options['audio'] = 'false'; if ($clientArgs -cnotcontains '--no-audio') { $clientArgs += '--no-audio' } }
                '--no-control' { $options['control'] = 'false'; if ($clientArgs -cnotcontains '--no-control') { $clientArgs += '--no-control' } }
                # Screen power is a client control message; there is no turn_screen_off server option.
            }
            continue
        }
        if ($name -cin $scrcpyClientOnly) {
            $ignored += $name
            # A value given as a separate argument belongs to the skipped option.
            if ($parts.Count -eq 1 -and $name -cnotin @('--print-fps', '--no-mipmaps', '--always-on-top', '--fullscreen', '-f',
                    '--window-borderless') -and $i + 1 -lt $ScrcpyArgs.Count) { $i++ }
            continue
        }
        if (-not $names.ContainsKey($name) -or $name -cnotin @($names.Keys)) {
            throw "Unsupported scrcpyArgs option for client=phonectl: $name"
        }
        if ($parts.Count -eq 2) { $value = $parts[1] }
        else {
            $i++
            if ($i -ge $ScrcpyArgs.Count) { throw "Missing value for $name" }
            $value = $ScrcpyArgs[$i]
        }
        switch ($name) {
            '--video-codec' {
                if ($value -cnotin @('h264', 'h265')) { throw 'phonectl supports video codecs h264 and h265.' }
            }
            { $_ -in @('--video-bit-rate', '--audio-bit-rate') } {
                if ($value -notmatch '^(\d+)([kKmM]?)$') { throw "Invalid bitrate: $value" }
                $multiplier = switch ($Matches[2].ToUpperInvariant()) { 'K' { 1000L }; 'M' { 1000000L }; default { 1L } }
                $rate = [decimal]$Matches[1] * $multiplier
                if ($rate -le 0 -or $rate -gt [int]::MaxValue) { throw "Bitrate out of range: $value" }
                $value = ([int]$rate).ToString([Globalization.CultureInfo]::InvariantCulture)
            }
            '--max-size' {
                $size = 0
                if ($value -notmatch '^\d+$' -or -not [int]::TryParse($value, [ref]$size)) { throw "Invalid max-size: $value" }
                $value = $size.ToString([Globalization.CultureInfo]::InvariantCulture)
            }
            '--max-fps' {
                $fps = 0.0
                if ($value -notmatch '^\d+(\.\d+)?$' -or -not [double]::TryParse($value,
                    [Globalization.NumberStyles]::AllowDecimalPoint, [Globalization.CultureInfo]::InvariantCulture, [ref]$fps) -or
                    $fps -gt [float]::MaxValue) { throw "Invalid max-fps: $value" }
            }
        }
        $options[$names[$name]] = $value
    }
    if ($options.Contains('control') -and $options['control'] -eq 'false') {
        $clientArgs = @($clientArgs | Where-Object { $_ -cne '--turn-screen-off' })
    }
    [pscustomobject]@{ ServerArgs = @($options.GetEnumerator() | ForEach-Object { "$($_.Key)=$($_.Value)" }); ClientArgs = $clientArgs;
        Ignored = $ignored }
}

function Get-PhoneCtlTransport {
    [CmdletBinding()]
    param($Config)
    $validated = Merge-PhoneCtlConfig -Config $Config
    return $validated.transport
}

function ConvertFrom-AdbWlanAddress {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Text)

    foreach ($line in ($Text -split '\r?\n')) {
        if ($line -notmatch '^\s*inet\s+(?<ip>\d{1,3}(?:\.\d{1,3}){3})(?:/\d+)?(?:\s|$)') { continue }
        $parsed = $null
        if ([System.Net.IPAddress]::TryParse($Matches.ip, [ref]$parsed) -and
            $parsed.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork -and
            -not [System.Net.IPAddress]::IsLoopback($parsed) -and
            $parsed.ToString() -ne '0.0.0.0') {
            return $parsed.ToString()
        }
    }
    return $null
}

function ConvertFrom-ScrcpyVersion {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Text)

    foreach ($line in ($Text -split '\r?\n')) {
        if ($line -match '^\s*scrcpy\s+v?(?<version>\S+)(?:\s|$)') {
            return $Matches.version
        }
    }
    return $null
}

function Test-ScrcpyForkCompatible {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Text, [string]$RequiredVersion = '5.0.1')

    return ((ConvertFrom-ScrcpyVersion $Text) -ceq $RequiredVersion)
}

function ConvertFrom-RelayReadyLine {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Line)

    if ($Line -notmatch '^\s*READY\s+(?<port>\d+)\s*$') { return $null }
    $port = 0
    if ([int]::TryParse($Matches.port, [ref]$port) -and $port -ge 1 -and $port -le 65535) {
        return $port
    }
    return $null
}

function Merge-PhoneCtlScrcpyArgs {
    [CmdletBinding()]
    param($Config, [string[]]$ScrcpyArgs = @())
    $validated = Merge-PhoneCtlConfig -Config $Config
    if (@($validated.PSObject.Properties | Where-Object Name -eq 'scrcpyArgs').Count -gt 0) { $validated.scrcpyArgs }
    $ScrcpyArgs
}

function Select-AdbMdnsCandidates {
    [CmdletBinding()]
    param([object[]]$Services = @(), [AllowEmptyString()][string]$Serial)

    if (-not [string]::IsNullOrWhiteSpace($Serial)) {
        $matching = @($Services | Where-Object { $_.Serial -ceq $Serial })
        if ($matching.Count -gt 0) { return $matching }
    }
    # A sole unknown service is safe to probe: getprop still verifies identity.
    if ($Services.Count -eq 1) { return $Services[0] }
}

function Get-UniqueAdbPhones {
    [CmdletBinding()]
    param([object[]]$Phones = @())

    $seen = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    foreach ($phone in $Phones) {
        if (-not [string]::IsNullOrWhiteSpace($phone.Serial) -and $seen.Add($phone.Serial)) { $phone }
    }
}

function Test-AdbServerPushRequired {
    [CmdletBinding()]
    param([Parameter(Mandatory)][string]$LocalHash, [AllowEmptyString()][string]$RemoteOutput)

    if ($RemoteOutput -match '^\s*(?<hash>[a-fA-F0-9]{64})(?:\s|$)') {
        return -not [string]::Equals($LocalHash, $Matches.hash, [System.StringComparison]::OrdinalIgnoreCase)
    }
    return $true
}

function ConvertTo-WindowsCommandLineArgument {
    [CmdletBinding()]
    param([AllowEmptyString()][string]$Value)

    # CommandLineToArgvW / C runtime quoting, including trailing backslashes.
    if ($Value.Length -gt 0 -and $Value -notmatch '[\s"]') { return $Value }
    $escaped = [regex]::Replace($Value, '(\\*)"', '$1$1\"')
    $escaped = [regex]::Replace($escaped, '(\\+)$', '$1$1')
    return '"' + $escaped + '"'
}

Export-ModuleMember -Function ConvertFrom-AdbDevices, ConvertFrom-AdbMdnsServices, Select-AdbMdnsCandidates, Get-UniqueAdbPhones, Test-AdbServerPushRequired, ConvertTo-WindowsCommandLineArgument, Test-AdbEndpoint, Merge-PhoneCtlConfig, Merge-PhoneCtlScrcpyArgs, Get-PhoneCtlTransport, ConvertFrom-AdbWlanAddress, ConvertFrom-ScrcpyVersion, Test-ScrcpyForkCompatible, ConvertFrom-RelayReadyLine, ConvertTo-PhoneCtlClientOptions
