#include "system_info.h"

#include <freertos/task.h>
#include <esp_log.h>
#include <esp_flash.h>
#include <esp_mac.h>
#include <esp_system.h>
#include <esp_partition.h>
#include <esp_app_desc.h>
#include <esp_ota_ops.h>
#include <esp_pm.h>
#if CONFIG_IDF_TARGET_ESP32P4
#include "esp_wifi_remote.h"
#endif

#define TAG "SystemInfo"

size_t SystemInfo::GetFlashSize() {
    uint32_t flash_size;
    if (esp_flash_get_size(NULL, &flash_size) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get flash size");
        return 0;
    }
    return (size_t)flash_size;
}

size_t SystemInfo::GetMinimumFreeHeapSize() {
    return esp_get_minimum_free_heap_size();
}

size_t SystemInfo::GetFreeHeapSize() {
    return esp_get_free_heap_size();
}

std::string SystemInfo::GetMacAddress() {
    uint8_t mac[6];
#if CONFIG_IDF_TARGET_ESP32P4
    esp_wifi_get_mac(WIFI_IF_STA, mac);
#else
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
#endif
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return std::string(mac_str);
}

std::string SystemInfo::GetChipModelName() {
    return std::string(CONFIG_IDF_TARGET);
}

std::string SystemInfo::GetUserAgent() {
    auto app_desc = esp_app_get_description();
    auto user_agent = std::string(BOARD_NAME "/") + app_desc->version;
    return user_agent;
}

esp_err_t SystemInfo::PrintTaskCpuUsage(TickType_t xTicksToWait) {
    #define ARRAY_SIZE_OFFSET 5
    TaskStatus_t *start_array = NULL, *end_array = NULL;
    UBaseType_t start_array_size, end_array_size;
    configRUN_TIME_COUNTER_TYPE start_run_time, end_run_time;
    esp_err_t ret;
    uint32_t total_elapsed_time;

    start_array_size = uxTaskGetNumberOfTasks() + ARRAY_SIZE_OFFSET;
    start_array = (TaskStatus_t*)malloc(sizeof(TaskStatus_t) * start_array_size);
    if (start_array == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto exit;
    }
    start_array_size = uxTaskGetSystemState(start_array, start_array_size, &start_run_time);
    if (start_array_size == 0) {
        ret = ESP_ERR_INVALID_SIZE;
        goto exit;
    }

    vTaskDelay(xTicksToWait);

    end_array_size = uxTaskGetNumberOfTasks() + ARRAY_SIZE_OFFSET;
    end_array = (TaskStatus_t*)malloc(sizeof(TaskStatus_t) * end_array_size);
    if (end_array == NULL) {
        ret = ESP_ERR_NO_MEM;
        goto exit;
    }
    end_array_size = uxTaskGetSystemState(end_array, end_array_size, &end_run_time);
    if (end_array_size == 0) {
        ret = ESP_ERR_INVALID_SIZE;
        goto exit;
    }

    total_elapsed_time = (end_run_time - start_run_time);
    if (total_elapsed_time == 0) {
        ret = ESP_ERR_INVALID_STATE;
        goto exit;
    }

    {
        struct Row {
            char name[configMAX_TASK_NAME_LEN];
            uint32_t cpu_pct_x10;     // % * 10 across all cores
            int8_t   core_aff;        // 0, 1, or -1 (no affinity)
            uint8_t  prio;
            uint32_t stack_hwm_words;
        };
        const int max_rows = start_array_size;
        Row* rows = (Row*)malloc(sizeof(Row) * max_rows);
        if (rows == NULL) {
            ret = ESP_ERR_NO_MEM;
            goto exit;
        }
        int n_rows = 0;

        const uint32_t denom = total_elapsed_time * CONFIG_FREERTOS_NUMBER_OF_CORES;
        for (UBaseType_t i = 0; i < start_array_size; i++) {
            int k = -1;
            for (UBaseType_t j = 0; j < end_array_size; j++) {
                if (start_array[i].xHandle == end_array[j].xHandle) {
                    k = j;
                    start_array[i].xHandle = NULL;
                    end_array[j].xHandle = NULL;
                    break;
                }
            }
            if (k < 0) continue;
            Row& r = rows[n_rows++];
            strncpy(r.name, start_array[i].pcTaskName, sizeof(r.name) - 1);
            r.name[sizeof(r.name) - 1] = '\0';
            uint32_t delta = end_array[k].ulRunTimeCounter - start_array[i].ulRunTimeCounter;
            r.cpu_pct_x10 = denom ? (uint32_t)(((uint64_t)delta * 1000ULL) / denom) : 0;
            r.prio = (uint8_t)end_array[k].uxCurrentPriority;
            r.stack_hwm_words = end_array[k].usStackHighWaterMark;
#if CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID
            BaseType_t aff = end_array[k].xCoreID;
            r.core_aff = (aff == tskNO_AFFINITY) ? -1 : (int8_t)aff;
#else
            r.core_aff = -2;  // not available
#endif
        }

        // Sort by CPU% descending (simple insertion sort; <40 rows typical)
        for (int i = 1; i < n_rows; i++) {
            Row tmp = rows[i];
            int j = i;
            while (j > 0 && rows[j - 1].cpu_pct_x10 < tmp.cpu_pct_x10) {
                rows[j] = rows[j - 1];
                j--;
            }
            rows[j] = tmp;
        }

        printf("[Stats] === window=%lu units numCores=%d ===\n",
               (unsigned long)total_elapsed_time, (int)CONFIG_FREERTOS_NUMBER_OF_CORES);
        printf("[Stats] %-16s %4s %4s %7s %8s\n",
               "TaskName", "Aff", "Pri", "CPU%", "StkHWM");
        for (int i = 0; i < n_rows; i++) {
            const Row& r = rows[i];
            const char* aff_str;
            if (r.core_aff == -1) aff_str = "*";
            else if (r.core_aff == -2) aff_str = "?";
            else if (r.core_aff == 0) aff_str = "0";
            else if (r.core_aff == 1) aff_str = "1";
            else aff_str = "??";
            printf("[Stats] %-16s %4s %4u %5lu.%lu %8lu\n",
                   r.name, aff_str, (unsigned)r.prio,
                   (unsigned long)(r.cpu_pct_x10 / 10),
                   (unsigned long)(r.cpu_pct_x10 % 10),
                   (unsigned long)r.stack_hwm_words);
        }

        // Heap snapshot in same block for correlation
        int free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        int min_int = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        int free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        printf("[Stats] heap_int_free=%d heap_int_min=%d psram_free=%d\n",
               free_int, min_int, free_psram);

        free(rows);
    }

    for (UBaseType_t i = 0; i < start_array_size; i++) {
        if (start_array[i].xHandle != NULL) {
            printf("[Stats] %s | Deleted\n", start_array[i].pcTaskName);
        }
    }
    for (UBaseType_t i = 0; i < end_array_size; i++) {
        if (end_array[i].xHandle != NULL) {
            printf("[Stats] %s | Created\n", end_array[i].pcTaskName);
        }
    }
    ret = ESP_OK;

exit:
    free(start_array);
    free(end_array);
    return ret;
}

namespace {
struct StatsPrinterArgs {
    uint32_t period_ms;
};

void StatsPrinterTaskEntry(void* arg) {
    StatsPrinterArgs* a = static_cast<StatsPrinterArgs*>(arg);
    const uint32_t period_ms = a->period_ms;
    delete a;
    // Sample window slightly shorter than period so the printer wakes,
    // prints, then sleeps the remainder. Floor at 1 second.
    const uint32_t window_ms = period_ms > 1500 ? period_ms - 500 : 1000;
    for (;;) {
        SystemInfo::PrintTaskCpuUsage(pdMS_TO_TICKS(window_ms));
        if (period_ms > window_ms) {
            vTaskDelay(pdMS_TO_TICKS(period_ms - window_ms));
        }
    }
}
}  // namespace

void SystemInfo::StartStatsPrinter(uint32_t period_ms) {
    static bool started = false;
    if (started || period_ms == 0) return;
    started = true;
    StatsPrinterArgs* args = new StatsPrinterArgs{period_ms};
    BaseType_t ok = xTaskCreatePinnedToCore(
        StatsPrinterTaskEntry,
        "stats_printer",
        4096,
        args,
        1,             // very low priority so it never perturbs measurement
        nullptr,
        0);            // pin to Core 0 (network core); printf to UART lives there anyway
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "StartStatsPrinter: task create failed");
        delete args;
        started = false;
    } else {
        ESP_LOGI(TAG, "StatsPrinter started, period=%lu ms", (unsigned long)period_ms);
    }
}

void SystemInfo::PrintTaskList() {
    char buffer[1000];
    vTaskList(buffer);
    ESP_LOGI(TAG, "Task list: \n%s", buffer);
}

void SystemInfo::PrintHeapStats() {
    int free_sram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int min_free_sram = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    ESP_LOGI(TAG, "free sram: %u minimal sram: %u", free_sram, min_free_sram);
}

void SystemInfo::PrintPmLocks() {
    esp_pm_dump_locks(stdout);
}
