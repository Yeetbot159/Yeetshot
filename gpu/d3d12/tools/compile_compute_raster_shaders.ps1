$ErrorActionPreference = 'Stop'

$repo = Resolve-Path (Join-Path $PSScriptRoot '..\..\..')
$glsl = if ($env:GLSLANG_VALIDATOR -and $env:GLSLANG_VALIDATOR.Length -gt 0) {
    $env:GLSLANG_VALIDATOR
} else {
    'C:\VulkanSDK\1.4.363.0\Bin\glslangValidator.exe'
}
if (-not (Test-Path $glsl)) {
    throw "glslangValidator not found at $glsl"
}

$shaders = @(
    @{
        Src = Join-Path $repo 'gpu\d3d12\shaders\fragment_raster_test.comp'
        Out = Join-Path $repo 'gpu\d3d12\shaders\fragment_raster_test_comp_spv.h'
        Var = 'RASTER_TEST_COMP_SPV'
    },
    @{
        Src = Join-Path $repo 'gpu\d3d12\shaders\fragment_bin_test.comp'
        Out = Join-Path $repo 'gpu\d3d12\shaders\fragment_bin_test_comp_spv.h'
        Var = 'FRAGMENT_BIN_TEST_COMP_SPV'
    },
    @{
        Src = Join-Path $repo 'gpu\d3d12\shaders\fragment_resolve_2d_array_overwrite_test.comp'
        Out = Join-Path $repo 'gpu\d3d12\shaders\fragment_resolve_2d_array_overwrite_test_comp_spv.h'
        Var = 'RESOLVE_2D_ARRAY_OVERWRITE_TEST_COMP_SPV'
    }
)

foreach ($s in $shaders) {
    & $glsl -V --target-env vulkan1.1 --vn $s.Var -o $s.Out $s.Src
    if ($LASTEXITCODE -ne 0) {
        throw "glslangValidator failed ($LASTEXITCODE) for $($s.Src)"
    }
    $head = (Get-Content $s.Out -TotalCount 10) -join "`n"
    if ($head -notmatch '0x07230203,0x00010300') {
        throw "Generated header $($s.Out) is not SPIR-V 1.3 (Vulkan 1.1)!"
    }
    Write-Output "Compiled $($s.Var) (Vulkan 1.1) -> $($s.Out)"
}
