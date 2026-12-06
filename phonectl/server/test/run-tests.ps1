#Requires -Version 5.1
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$testDir = $PSScriptRoot
$serverDir = Split-Path -Parent $testDir
$outDir = Join-Path $testDir 'build'
# Only the host-test output directory may be removed by this runner.
if ([IO.Path]::GetFullPath($outDir) -ne [IO.Path]::Combine([IO.Path]::GetFullPath($testDir), 'build')) {
    throw "Unexpected test output path: $outDir"
}
if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
New-Item -ItemType Directory -Force $outDir | Out-Null

try {
    $policyJava = Join-Path $serverDir 'src\main\java\com\genymobile\scrcpy\video\CongestionPolicy.java'
    $testJava = Join-Path $testDir 'CongestionPolicyTest.java'
    $feedbackJava = Join-Path $serverDir 'src\main\java\com\genymobile\scrcpy\video\VideoFeedback.java'
    $feedbackTestJava = Join-Path $testDir 'VideoFeedbackTest.java'
    $senderJava = Join-Path $serverDir 'src\main\java\com\genymobile\scrcpy\video\VideoSender.java'
    $backlogJava = Join-Path $serverDir 'src\main\java\com\genymobile\scrcpy\video\BacklogProbe.java'
    $senderTestJava = Join-Path $testDir 'VideoSenderTest.java'
    $hostLnJava = Join-Path $testDir 'support\com\genymobile\scrcpy\util\Ln.java'

    & javac -encoding UTF-8 -d $outDir $policyJava $testJava $feedbackJava $feedbackTestJava $senderJava $backlogJava $senderTestJava $hostLnJava
    if ($LASTEXITCODE -ne 0) { throw "javac failed (exit $LASTEXITCODE)" }

    & java -cp $outDir com.genymobile.scrcpy.video.CongestionPolicyTest
    if ($LASTEXITCODE -ne 0) { throw "CongestionPolicyTest failed (exit $LASTEXITCODE)" }
    & java -cp $outDir com.genymobile.scrcpy.video.VideoFeedbackTest
    if ($LASTEXITCODE -ne 0) { throw "VideoFeedbackTest failed (exit $LASTEXITCODE)" }
    & java -cp $outDir com.genymobile.scrcpy.video.VideoSenderTest
    if ($LASTEXITCODE -ne 0) { throw "VideoSenderTest failed (exit $LASTEXITCODE)" }
} finally {
    if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
}
