# run_tests.ps1 — op_test 运行器（解决 Windows CONSOLE gtest 在 Git Bash 下无 stdout 的问题）
# 用法: powershell -NoProfile -ExecutionPolicy Bypass -File run_tests.ps1 [-Filter "图案"] [-TimeoutSec 1800]
# 依赖: op_x64.dll / op_c_api_x64.dll 需在 build\libop\ 下（nmake 构建产物）
param(
    [string]$Filter = "*",
    [string]$BuildDir = "",                       # 留空则自动探测 build\nmake-x64-Release
    # 单次运行的上限。**全量约 10~12 分钟**（676 条，含 hook/dx 载体的等待），
    # 原先硬编码 180s 会让每次全量都在中段被 Kill，表现为"汇总行缺失 + 最后一条用例无结果"，
    # 极易被误读成"某条用例挂起"。默认放宽到 30 分钟；只想跑子集时可显式传小值。
    [int]$TimeoutSec = 2400
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot          # op/ 根（= op_test 的工作目录，资产按 cwd 查找）

# 自动探测构建目录
if (-not $BuildDir) {
    $candidates = @(
        Join-Path $root "build\nmake-x64-Release"
        Join-Path $root "build\nmake-x86-Release"
    )
    foreach ($c in $candidates) {
        if (Test-Path (Join-Path $c "tests\op_test.exe")) { $BuildDir = $c; break }
    }
    if (-not $BuildDir) { Write-Error "未找到 op_test.exe，请用 -BuildDir 指定"; exit 2 }
}

$exe = Join-Path $BuildDir "tests\op_test.exe"
$dllDir = Join-Path $BuildDir "libop"
if (-not (Test-Path $exe)) { Write-Error "op_test.exe 不存在: $exe"; exit 2 }

# 前置门禁：swig/python 绑定与 libop.h 同步检查（接口面漂移时缺 API 是静默的，必须在跑测试前拦下）
# python 探测要"能跑"才算数：PATH 里可能有失效的 shim（如指向已卸载运行时的别名）
function Find-UsablePython {
    # 返回可用 python 的调用 token 数组（首个为可执行文件，其余为前缀参数）
    $candidates = @()
    $pyLauncher = Get-Command py -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
    if ($pyLauncher) { $candidates += @( , @($pyLauncher, "-3") ) }
    $pythonCmd = Get-Command python -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
    if ($pythonCmd) { $candidates += @( , @($pythonCmd) ) }
    # PATH 找不到时兜底常见安装位置（本机 python 未注册进 py 也未进 PATH）
    foreach ($extra in @($env:PYTHON64_ROOT, "D:\Program Files\Python312", "C:\Program Files\Python312", "D:\Python312")) {
        if ($extra -and (Test-Path (Join-Path $extra "python.exe"))) {
            $candidates += @( , @( (Join-Path $extra "python.exe") ) )
        }
    }
    foreach ($c in $candidates) {
        # 前缀参数（Count=1 时为空；注意 $a[1..0] 在 PS 里是降序取值，会得到 $null+$a[0]）
        $prefix = @()
        if ($c.Count -gt 1) { $prefix = $c[1..($c.Count-1)] }
        # 探测必须容忍 stderr/非零退出：全局 Stop 偏好会让原生命令的 stderr 直接抛异常
        $prevPref = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            & $c[0] ($prefix + @("-c", "import sys; sys.exit(0)")) 2>$null
            $ok = ($LASTEXITCODE -eq 0)
        } catch {
            $ok = $false
        }
        $ErrorActionPreference = $prevPref
        if ($ok) { return , $c }
    }
    return $null
}
$pyExe = Find-UsablePython
if (-not $pyExe) {
    Write-Host "[WARN] 未找到可用的 python，跳过 swig 同步检查（漂移将无法被自动拦截）"
} else {
    Write-Host "绑定同步检查: python scripts\check_swig_sync.py"
    # 函数 return , $c 后 $pyExe 本身就是 token 数组（再取 [0] 会得到字符串首字符）
    $pyTokens = $pyExe
    $pyPrefix = @()
    if ($pyTokens.Count -gt 1) { $pyPrefix = $pyTokens[1..($pyTokens.Count-1)] }
    & $pyTokens[0] ($pyPrefix + @(Join-Path $root "scripts\check_swig_sync.py"))
    if ($LASTEXITCODE -ne 0) {
        Write-Error "swig/python 绑定与 libop.h 存在漂移（退出码 $LASTEXITCODE）。请重新生成：swig\genPythonWrap.bat，或见 docs\BUILD_GUIDE.md §3.1"
        exit 4
    }
    Write-Host "[OK] 绑定各层同步（swig + ctypes）"
}

# 把 DLL 目录加到 PATH（op_x64.dll / op_c_api_x64.dll 在 libop\）
$env:PATH = "$dllDir;$env:PATH"
$tempDir = Join-Path $root "workbench\tmp"
New-Item -ItemType Directory -Force -Path $tempDir | Out-Null
$env:TEMP = $tempDir
$env:TMP = $tempDir
$env:PYTHONIOENCODING = "utf-8"

# Windows searches the executable's directory before PATH.
$testDir = Split-Path -Parent $exe
Get-ChildItem -LiteralPath $dllDir -Filter "*.dll" | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination $testDir -Force
}

$outFile = Join-Path $BuildDir "optest_out.txt"
$errFile = Join-Path $BuildDir "optest_err.txt"

$xmlFile = Join-Path $BuildDir "optest_results.xml"
$args = @("--gtest_print_time=0", "--gtest_output=xml:$xmlFile")
if ($Filter) { $args += "--gtest_filter=$Filter" }

Write-Host "运行: $exe $($args -join ' ')"
$p = Start-Process -FilePath $exe -ArgumentList $args -NoNewWindow `
    -WorkingDirectory $root `
    -RedirectStandardOutput $outFile -RedirectStandardError $errFile -PassThru
$processHandle = $p.Handle
if (-not $p.WaitForExit($TimeoutSec * 1000)) {
    $p.Kill()
    Write-Error "op_test 超时(${TimeoutSec}s)被杀，输出见 $outFile（全量请留足 1800s 或用 -TimeoutSec 调大）"
    exit 3
}

# 输出末尾摘要（gtest 的 PASSED/FAILED 统计行）
Write-Host "=== 结果摘要 ==="
Get-Content $outFile -Tail 12
$code = $p.ExitCode
if ($null -eq $code -or -not (Test-Path -LiteralPath $xmlFile)) {
    Write-Error "Test process did not produce a complete GoogleTest result. See $errFile"
    exit 5
}
Write-Host "EXIT=$code  (0=全过, 1=有失败)"
exit $code
