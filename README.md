# npu-usage

`npu-usage` is a minimal Windows CMake/C++ command-line tool for sampling NPU utilization. It has no third-party dependencies and uses Windows SetupAPI plus PDH performance counters.

The implementation follows the approach described in Microsoft Q&A:

- [How to read and output the NPU utilization](https://learn.microsoft.com/en-us/answers/questions/1700210/how-to-read-and-output-the-npu-utilization)
- [How to programatically get NPU utilization using C/C++?](https://learn.microsoft.com/en-us/answers/questions/1692325/how-to-programatically-get-npu-utilization-using-c)

## Requirements

- Windows 11 with a present NPU compute accelerator device
- CMake 3.15 or newer
- A C++17 compiler and Windows SDK, such as Visual Studio 2022 Build Tools

## Build

```powershell
cmake -S . -B build
cmake --build build --config Release
```

The executable is generated at:

```text
build\Release\npu-usage.exe
```

## Usage

Print one sample using the default one-second interval:

```powershell
build\Release\npu-usage.exe
```

Sample every 100 ms for 10 samples:

```powershell
build\Release\npu-usage.exe --sample 100 --repeat 10
```

Sample every 100 ms until Ctrl-C or Ctrl-Break:

```powershell
build\Release\npu-usage.exe --sample 100 --continuous
```

Sample for five seconds and write to both stdout and a log file:

```powershell
build\Release\npu-usage.exe --sample 100 --runfor 5 --stdout --log npu-usage.log
```

Write only to a log file:

```powershell
build\Release\npu-usage.exe --sample 100 --repeat 10 --no-stdout --log npu-usage.log
```

## Options

| Option | Description |
| --- | --- |
| `--sample MS` | Sample interval in milliseconds. Defaults to `1000`. |
| `--repeat N` | Print `N` samples, then exit. Defaults to one sample when no run mode is specified. |
| `--runfor X` | Print samples for `X` seconds. |
| `--continuous` | Print samples until Ctrl-C or Ctrl-Break. |
| `--stdout` | Write samples to stdout. Enabled by default. |
| `--no-stdout` | Disable stdout output. Use with `--log`. |
| `--log FILE` | Append samples to `FILE`. Can be used with stdout. |
| `--help` | Show command-line help. |

Only one run mode can be selected at a time: `--repeat`, `--runfor`, or `--continuous`.

## Output

Each sample includes a local timestamp with milliseconds and the NPU usage percentage:

```text
2026-07-09 10:51:01.853 npu_usage=0.01%
```

## Layout

```text
CMakeLists.txt
src\npuusage\main.cpp
```

## Notes

The tool enumerates present compute accelerator devices, reads their physical IDs, matches those IDs to `GPU Engine` PDH counter instances, and calculates utilization from `Running time` deltas over the sample interval.
