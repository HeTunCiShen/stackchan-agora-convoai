#ifndef _SYSTEM_INFO_H_
#define _SYSTEM_INFO_H_

#include <string>

#include <esp_err.h>
#include <freertos/FreeRTOS.h>

class SystemInfo {
public:
    static size_t GetFlashSize();
    static size_t GetMinimumFreeHeapSize();
    static size_t GetFreeHeapSize();
    static std::string GetMacAddress();
    static std::string GetChipModelName();
    static std::string GetUserAgent();
    static esp_err_t PrintTaskCpuUsage(TickType_t xTicksToWait);
    static void PrintTaskList();
    static void PrintHeapStats();
    static void PrintPmLocks();
    // Spawns a background task that calls PrintTaskCpuUsage() every
    // period_ms. Safe to call once; subsequent calls are no-ops.
    // Pass 0 to disable. Intended for short-term performance triage
    // (Stack-chan demo CPU profiling); switch off after data collected.
    static void StartStatsPrinter(uint32_t period_ms);
};

#endif // _SYSTEM_INFO_H_
