#include <3ds.h>
#include <3ds/allocator/mappable.h>
#include <3ds/os.h>

// Work around an old libctru heap-sizing bug that triggers svcBreak(USERBREAK_PANIC)
// during startup on New 3DS systems with the 178 MiB homebrew memory layout.
//
// Old libctru versions computed __ctru_heap_size = remaining - 32 MiB without
// capping it to OS_HEAP_AREA_SIZE (96 MiB). With ~177 MiB available, the first
// svcControlMemory(OS_HEAP_AREA_BEGIN, ...) request was larger than
// 0x08000000..0x0E000000 and failed, crashing inside __system_allocateHeaps()
// before main() (crash_dump_00000089: pc=svcBreak, lr=__system_allocateHeaps).
//
// Provide a strong override of libctru's weak __system_allocateHeaps() using
// the capped heap-split logic from current libctru.

#define HEAP_SPLIT_SIZE_CAP  (24 << 20) // 24MiB
#define LINEAR_HEAP_SIZE_CAP (32 << 20) // 32MiB
#define HEAP_AREA_SIZE       (OS_HEAP_AREA_END - OS_HEAP_AREA_BEGIN) // 96MiB

extern char* fake_heap_start;
extern char* fake_heap_end;

extern u32 __ctru_heap;
extern u32 __ctru_linear_heap;
extern u32 __ctru_heap_size;
extern u32 __ctru_linear_heap_size;

void __system_allocateHeaps(void)
{
    Result rc;

    Handle reslimit = 0;
    rc = svcGetResourceLimit(&reslimit, CUR_PROCESS_HANDLE);
    if (R_FAILED(rc))
        svcBreak(USERBREAK_PANIC);

    s64 maxCommit = 0, currentCommit = 0;
    ResourceLimitType reslimitType = RESLIMIT_COMMIT;
    svcGetResourceLimitLimitValues(&maxCommit, reslimit, &reslimitType, 1);
    svcGetResourceLimitCurrentValues(&currentCommit, reslimit, &reslimitType, 1);
    svcCloseHandle(reslimit);

    u32 remaining = (u32)(maxCommit - currentCommit) & ~0xFFF;

    if (__ctru_heap_size + __ctru_linear_heap_size > remaining)
        svcBreak(USERBREAK_PANIC);

    bool auto_app_sz    = __ctru_heap_size == 0;
    bool auto_linear_sz = __ctru_linear_heap_size == 0;

    if (auto_app_sz && auto_linear_sz) {
        __ctru_linear_heap_size = (remaining / 2) & ~0xFFF;
        __ctru_heap_size = remaining - __ctru_linear_heap_size;

        if (__ctru_heap_size > HEAP_SPLIT_SIZE_CAP) {
            __ctru_heap_size = HEAP_SPLIT_SIZE_CAP;
            __ctru_linear_heap_size = remaining - __ctru_heap_size;

            if (__ctru_linear_heap_size > LINEAR_HEAP_SIZE_CAP) {
                __ctru_linear_heap_size = LINEAR_HEAP_SIZE_CAP;
                __ctru_heap_size = remaining - __ctru_linear_heap_size;
            }
        }
    } else if (auto_app_sz) {
        __ctru_heap_size = remaining - __ctru_linear_heap_size;
    } else if (auto_linear_sz) {
        __ctru_linear_heap_size = remaining - __ctru_heap_size;
    }

    if (__ctru_heap_size > HEAP_AREA_SIZE) {
        if (auto_linear_sz)
            __ctru_linear_heap_size += __ctru_heap_size - HEAP_AREA_SIZE;
        __ctru_heap_size = HEAP_AREA_SIZE;
    }

    rc = svcControlMemory(&__ctru_heap, OS_HEAP_AREA_BEGIN, 0x0, __ctru_heap_size,
        MEMOP_ALLOC, MEMPERM_READ | MEMPERM_WRITE);
    if (R_FAILED(rc))
        svcBreak(USERBREAK_PANIC);

    rc = svcControlMemory(&__ctru_linear_heap, 0x0, 0x0, __ctru_linear_heap_size,
        MEMOP_ALLOC_LINEAR, MEMPERM_READ | MEMPERM_WRITE);
    if (R_FAILED(rc))
        svcBreak(USERBREAK_PANIC);

    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);

    fake_heap_start = (char*)__ctru_heap;
    fake_heap_end = fake_heap_start + __ctru_heap_size;
}
