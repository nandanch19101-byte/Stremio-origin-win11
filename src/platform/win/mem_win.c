#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include "platform/mem.h"

int plat_mem_free_mb(void) {
  MEMORYSTATUSEX ms;
  ms.dwLength = sizeof ms;
  if (!GlobalMemoryStatusEx(&ms)) return -1;
  return (int)(ms.ullAvailPhys >> 20);
}

void plat_mem_self(int *rssMb, int *swapMb) {
  PROCESS_MEMORY_COUNTERS_EX pmc;
  if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc)) {
    if (rssMb) *rssMb = (int)(pmc.WorkingSetSize >> 20);
    if (swapMb) *swapMb = (int)(pmc.PrivateUsage >> 20);
  } else {
    if (rssMb) *rssMb = -1;
    if (swapMb) *swapMb = -1;
  }
}
