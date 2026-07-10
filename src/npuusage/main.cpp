#include <windows.h>

#include <devpropdef.h>
#include <iomanip>
#include <iostream>
#include <fstream>
#include <pdh.h>
#include <pdhmsg.h>
#include <setupapi.h>
#include <string>
#include <string_view>
#include <vector>
#include <set>
#include <sstream>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <atomic>
#include <algorithm>
#include <cstdlib>
#include <cwchar>
#include <utility>

namespace
{
constexpr GUID kComputeAcceleratorClassGuid = {
    0xf01a9d53,
    0x3ff6,
    0x48d2,
    {0x9f, 0x97, 0xc8, 0xa7, 0x00, 0x4b, 0xe1, 0x0c}};

constexpr DEVPROPKEY kDevpkeyGpuPhysicalId = {
    {0x60b193cb,
     0x5276,
     0x4d0f,
     {0x96, 0xfc, 0xf1, 0x73, 0xab, 0xad, 0x3e, 0xc6}},
    3};

std::atomic_bool g_stopRequested = false;

BOOL WINAPI ConsoleCtrlHandler(DWORD signal)
{
    if (signal == CTRL_C_EVENT || signal == CTRL_BREAK_EVENT || signal == CTRL_CLOSE_EVENT)
    {
        g_stopRequested = true;
        return TRUE;
    }

    return FALSE;
}

std::wstring WindowsMessage(DWORD error)
{
    LPWSTR buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer),
        0,
        nullptr);

    std::wstring message = length == 0 ? L"unknown error" : std::wstring(buffer, length);
    if (buffer)
    {
        LocalFree(buffer);
    }

    while (!message.empty() && (message.back() == L'\r' || message.back() == L'\n' || message.back() == L' '))
    {
        message.pop_back();
    }

    return message;
}

std::string Narrow(std::wstring_view value)
{
    if (value.empty())
    {
        return {};
    }

    const int size = WideCharToMultiByte(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        nullptr,
        0,
        nullptr,
        nullptr);
    if (size <= 0)
    {
        throw std::runtime_error("WideCharToMultiByte failed");
    }

    std::string result(size, '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        result.data(),
        size,
        nullptr,
        nullptr);
    return result;
}

std::string PdhError(PDH_STATUS status)
{
    std::ostringstream stream;
    stream << "PDH error 0x" << std::hex << static_cast<unsigned long>(status);
    return stream.str();
}

struct DeviceInfoSet
{
    explicit DeviceInfoSet(HDEVINFO value) : handle(value) {}
    ~DeviceInfoSet()
    {
        if (handle != INVALID_HANDLE_VALUE)
        {
            SetupDiDestroyDeviceInfoList(handle);
        }
    }

    DeviceInfoSet(const DeviceInfoSet&) = delete;
    DeviceInfoSet& operator=(const DeviceInfoSet&) = delete;

    HDEVINFO handle = INVALID_HANDLE_VALUE;
};

struct PdhQuery
{
    PdhQuery() = default;

    ~PdhQuery()
    {
        if (handle)
        {
            PdhCloseQuery(handle);
        }
    }

    PdhQuery(const PdhQuery&) = delete;
    PdhQuery& operator=(const PdhQuery&) = delete;

    HQUERY handle = nullptr;
};

std::set<unsigned long> GetNpuPhysicalIds()
{
    DeviceInfoSet devices(SetupDiGetClassDevsW(
        &kComputeAcceleratorClassGuid,
        nullptr,
        nullptr,
        DIGCF_PROFILE | DIGCF_PRESENT));

    if (devices.handle == INVALID_HANDLE_VALUE)
    {
        throw std::runtime_error("SetupDiGetClassDevsW failed: " + Narrow(WindowsMessage(GetLastError())));
    }

    std::set<unsigned long> ids;
    for (DWORD index = 0;; ++index)
    {
        SP_DEVINFO_DATA data{};
        data.cbSize = sizeof(data);
        if (!SetupDiEnumDeviceInfo(devices.handle, index, &data))
        {
            const DWORD error = GetLastError();
            if (error == ERROR_NO_MORE_ITEMS)
            {
                break;
            }

            throw std::runtime_error("SetupDiEnumDeviceInfo failed: " + Narrow(WindowsMessage(error)));
        }

        DEVPROPTYPE propertyType = 0;
        unsigned long physicalId = 0;
        if (!SetupDiGetDevicePropertyW(
                devices.handle,
                &data,
                &kDevpkeyGpuPhysicalId,
                &propertyType,
                reinterpret_cast<PBYTE>(&physicalId),
                sizeof(physicalId),
                nullptr,
                0))
        {
            const DWORD error = GetLastError();
            if (error == ERROR_NOT_FOUND)
            {
                continue;
            }

            throw std::runtime_error("SetupDiGetDevicePropertyW(DEVPKEY_Gpu_PhyId) failed: " + Narrow(WindowsMessage(error)));
        }

        if (propertyType == DEVPROP_TYPE_UINT32)
        {
            ids.insert(physicalId);
        }
    }

    return ids;
}

std::vector<std::wstring> MultiSzToVector(const std::vector<wchar_t>& multiSz)
{
    std::vector<std::wstring> values;
    for (const wchar_t* current = multiSz.data(); current && *current; current += wcslen(current) + 1)
    {
        values.emplace_back(current);
    }

    return values;
}

bool InstanceMatchesPhysicalId(const std::wstring& instance, unsigned long physicalId)
{
    const std::wstring needle = L"phys_" + std::to_wstring(physicalId);
    const std::size_t pos = instance.find(needle);
    if (pos == std::wstring::npos)
    {
        return false;
    }

    const std::size_t after = pos + needle.size();
    const bool validBefore = pos == 0 || instance[pos - 1] == L'_';
    const bool validAfter = after == instance.size() || instance[after] == L'_';
    return validBefore && validAfter;
}

std::vector<std::wstring> GetNpuEngineCounterPaths(const std::set<unsigned long>& npuPhysicalIds)
{
    DWORD counterListSize = 0;
    DWORD instanceListSize = 0;
    const wchar_t* counterObject = L"GPU Engine";

    PDH_STATUS status = PdhEnumObjectItemsW(
        nullptr,
        nullptr,
        counterObject,
        nullptr,
        &counterListSize,
        nullptr,
        &instanceListSize,
        PERF_DETAIL_WIZARD,
        0);
    if (status != PDH_MORE_DATA)
    {
        throw std::runtime_error("PdhEnumObjectItemsW(GPU Engine) failed: " + PdhError(status));
    }

    std::vector<wchar_t> counters(counterListSize);
    std::vector<wchar_t> instances(instanceListSize);
    status = PdhEnumObjectItemsW(
        nullptr,
        nullptr,
        counterObject,
        counters.data(),
        &counterListSize,
        instances.data(),
        &instanceListSize,
        PERF_DETAIL_WIZARD,
        0);
    if (status != ERROR_SUCCESS)
    {
        throw std::runtime_error("PdhEnumObjectItemsW(GPU Engine) failed: " + PdhError(status));
    }

    std::vector<std::wstring> paths;
    for (const std::wstring& instance : MultiSzToVector(instances))
    {
        const bool matchesNpu = std::any_of(
            npuPhysicalIds.begin(),
            npuPhysicalIds.end(),
            [&](unsigned long physicalId) { return InstanceMatchesPhysicalId(instance, physicalId); });
        if (matchesNpu)
        {
            paths.push_back(L"\\GPU Engine(" + instance + L")\\Running time");
        }
    }

    return paths;
}

long long GetNpuRunningTime(const std::set<unsigned long>& npuPhysicalIds)
{
    const std::vector<std::wstring> paths = GetNpuEngineCounterPaths(npuPhysicalIds);
    if (paths.empty())
    {
        return 0;
    }

    PdhQuery query;
    PDH_STATUS status = PdhOpenQueryW(nullptr, 0, &query.handle);
    if (status != ERROR_SUCCESS)
    {
        throw std::runtime_error("PdhOpenQueryW failed: " + PdhError(status));
    }

    std::vector<HCOUNTER> counters;
    counters.reserve(paths.size());
    for (const std::wstring& path : paths)
    {
        HCOUNTER counter = nullptr;
        status = PdhAddCounterW(query.handle, path.c_str(), 0, &counter);
        if (status == ERROR_SUCCESS)
        {
            counters.push_back(counter);
        }
    }

    if (counters.empty())
    {
        return 0;
    }

    status = PdhCollectQueryData(query.handle);
    if (status != ERROR_SUCCESS)
    {
        throw std::runtime_error("PdhCollectQueryData failed: " + PdhError(status));
    }

    long long total = 0;
    for (HCOUNTER counter : counters)
    {
        PDH_FMT_COUNTERVALUE value{};
        status = PdhGetFormattedCounterValue(counter, PDH_FMT_LARGE, nullptr, &value);
        if (status == ERROR_SUCCESS && value.CStatus == ERROR_SUCCESS && value.largeValue > 0)
        {
            total += value.largeValue;
        }
    }

    return total;
}

class NpuUsageSampler
{
public:
    explicit NpuUsageSampler(std::set<unsigned long> npuPhysicalIds)
        : npuPhysicalIds_(std::move(npuPhysicalIds)),
          previousTime_(std::chrono::steady_clock::now()),
          previousRunningTime_(GetNpuRunningTime(npuPhysicalIds_))
    {
    }

    double Sample()
    {
        const auto now = std::chrono::steady_clock::now();
        const long long runningTime = GetNpuRunningTime(npuPhysicalIds_);
        const auto elapsedNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now - previousTime_).count();
        const long long runningDelta = runningTime - previousRunningTime_;

        previousTime_ = now;
        previousRunningTime_ = runningTime;

        if (elapsedNs <= 0 || runningDelta <= 0)
        {
            return 0.0;
        }

        const double percent = static_cast<double>(runningDelta) / static_cast<double>(elapsedNs) * 100.0;
        return std::clamp(percent, 0.0, 100.0);
    }

private:
    std::set<unsigned long> npuPhysicalIds_;
    std::chrono::steady_clock::time_point previousTime_;
    long long previousRunningTime_ = 0;
};

struct Options
{
    int sampleMs = 1000;
    int repeat = 1;
    bool repeatSpecified = false;
    double runForSeconds = 0.0;
    bool continuous = false;
    bool stdoutEnabled = true;
    std::wstring logPath;
};

[[noreturn]] void UsageError(const std::string& message)
{
    throw std::runtime_error(message + "\nUse --help for usage.");
}

int ParsePositiveInt(const std::string& value, const char* option)
{
    try
    {
        std::size_t consumed = 0;
        const int result = std::stoi(value, &consumed);
        if (consumed != value.size() || result <= 0)
        {
            UsageError(std::string(option) + " requires a positive integer");
        }

        return result;
    }
    catch (const std::exception&)
    {
        UsageError(std::string(option) + " requires a positive integer");
    }
}

double ParsePositiveDouble(const std::string& value, const char* option)
{
    try
    {
        std::size_t consumed = 0;
        const double result = std::stod(value, &consumed);
        if (consumed != value.size() || result <= 0.0)
        {
            UsageError(std::string(option) + " requires a positive number");
        }

        return result;
    }
    catch (const std::exception&)
    {
        UsageError(std::string(option) + " requires a positive number");
    }
}

std::wstring ToWide(std::string_view value)
{
    if (value.empty())
    {
        return {};
    }

    const int size = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0)
    {
        throw std::runtime_error("MultiByteToWideChar failed");
    }

    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

void PrintUsage()
{
    std::cout
        << "Usage: npu-usage [options]\n"
        << "\n"
        << "Options:\n"
        << "  --sample MS       Sample interval in milliseconds (default: 1000).\n"
        << "  --repeat N        Print N samples, then exit (default: 1).\n"
        << "  --runfor X        Print samples for X seconds.\n"
        << "  --continuous      Print samples until Ctrl-C or Ctrl-Break.\n"
        << "  --stdout          Write samples to stdout (default).\n"
        << "  --no-stdout       Do not write samples to stdout.\n"
        << "  --log FILE        Append samples to FILE. Can be used with stdout.\n"
        << "  --help            Show this help.\n";
}

Options ParseOptions(int argc, char** argv)
{
    Options options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h")
        {
            PrintUsage();
            std::exit(0);
        }
        if (arg == "--sample")
        {
            if (++i >= argc)
            {
                UsageError("--sample requires a value");
            }
            options.sampleMs = ParsePositiveInt(argv[i], "--sample");
        }
        else if (arg == "--repeat")
        {
            if (++i >= argc)
            {
                UsageError("--repeat requires a value");
            }
            options.repeat = ParsePositiveInt(argv[i], "--repeat");
            options.repeatSpecified = true;
        }
        else if (arg == "--runfor")
        {
            if (++i >= argc)
            {
                UsageError("--runfor requires a value");
            }
            options.runForSeconds = ParsePositiveDouble(argv[i], "--runfor");
        }
        else if (arg == "--continuous")
        {
            options.continuous = true;
        }
        else if (arg == "--stdout")
        {
            options.stdoutEnabled = true;
        }
        else if (arg == "--no-stdout")
        {
            options.stdoutEnabled = false;
        }
        else if (arg == "--log")
        {
            if (++i >= argc)
            {
                UsageError("--log requires a value");
            }
            options.logPath = ToWide(argv[i]);
        }
        else
        {
            UsageError("unknown option: " + arg);
        }
    }

    if (!options.stdoutEnabled && options.logPath.empty())
    {
        UsageError("select at least one output: --stdout or --log FILE");
    }

    const int runModes = (options.repeatSpecified ? 1 : 0) +
                         (options.runForSeconds > 0.0 ? 1 : 0) +
                         (options.continuous ? 1 : 0);
    if (runModes > 1)
    {
        UsageError("select only one run mode: --repeat, --runfor, or --continuous");
    }

    return options;
}

bool SleepUntilNextSample(std::chrono::milliseconds interval)
{
    const auto deadline = std::chrono::steady_clock::now() + interval;
    while (!g_stopRequested && std::chrono::steady_clock::now() < deadline)
    {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        std::this_thread::sleep_for(std::min(remaining, std::chrono::milliseconds(50)));
    }

    return !g_stopRequested;
}

std::string FormatSample(double usage)
{
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
    std::tm localTime{};
    localtime_s(&localTime, &time);

    std::ostringstream line;
    line << std::put_time(&localTime, "%Y-%m-%d %H:%M:%S")
         << '.' << std::setw(3) << std::setfill('0') << milliseconds << std::setfill(' ')
         << " npu_usage=" << std::fixed << std::setprecision(2) << usage << "%";
    return line.str();
}
}

int main(int argc, char** argv)
{
    try
    {
        const Options options = ParseOptions(argc, argv);
        if (!SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE))
        {
            throw std::runtime_error("SetConsoleCtrlHandler failed: " + Narrow(WindowsMessage(GetLastError())));
        }

        const std::set<unsigned long> npuPhysicalIds = GetNpuPhysicalIds();
        if (npuPhysicalIds.empty())
        {
            std::cerr << "No present NPU compute accelerator devices were found.\n";
            return 2;
        }

        std::ofstream log;
        if (!options.logPath.empty())
        {
            log.open(options.logPath, std::ios::out | std::ios::app);
            if (!log)
            {
                std::cerr << "Failed to open log file: " << Narrow(options.logPath) << "\n";
                return 1;
            }
        }

        NpuUsageSampler sampler(npuPhysicalIds);
        const auto started = std::chrono::steady_clock::now();
        const auto runUntil = started + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                            std::chrono::duration<double>(options.runForSeconds));
        int samples = 0;

        while (!g_stopRequested)
        {
            auto sleepTime = std::chrono::milliseconds(options.sampleMs);
            if (options.runForSeconds > 0.0)
            {
                const auto now = std::chrono::steady_clock::now();
                if (now >= runUntil)
                {
                    break;
                }

                const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(runUntil - now);
                sleepTime = std::min(sleepTime, std::max(remaining, std::chrono::milliseconds(1)));
            }

            if (!SleepUntilNextSample(sleepTime))
            {
                break;
            }

            const std::string line = FormatSample(sampler.Sample());
            if (options.stdoutEnabled)
            {
                std::cout << line << '\n';
            }
            if (log)
            {
                log << line << '\n';
                log.flush();
            }

            ++samples;
            if (options.repeatSpecified && samples >= options.repeat)
            {
                break;
            }
            if (!options.repeatSpecified && !options.continuous && options.runForSeconds <= 0.0)
            {
                break;
            }
        }

        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "error: " << error.what() << '\n';
        return 1;
    }
}
