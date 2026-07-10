# npu-usage

Minimal Windows CMake/C++ command-line tool for sampling NPU utilization using SetupAPI and PDH counters.

## Build

```powershell
cmake -S . -B build
cmake --build build --config Release
```

## Usage

```powershell
build\Release\npu-usage.exe --sample 100 --repeat 10
build\Release\npu-usage.exe --sample 100 --continuous --log npu-usage.log
build\Release\npu-usage.exe --sample 100 --runfor 5 --stdout --log npu-usage.log
```

Run `npu-usage.exe --help` for all options.
