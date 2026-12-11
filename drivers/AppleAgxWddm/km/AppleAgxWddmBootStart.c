/* SPDX-License-Identifier: MIT
 *
 * Boot-time start of the J813 unified adapter (FAILURE-MODES-boot-start.md).
 *
 * With AgxwBootStart = 'J13A' the first StartDevice of a boot writes the two
 * one-shot arms the arm script writes (AgxwUnifiedArm, Parameters\
 * DcpSessionArm) and the existing consuming start runs unchanged. The guard,
 * AgxwBootStartPending, is flushed before the arms and cleared only once the
 * start has proved itself: AGXW_BOOT_START_SETTLE after success, or an orderly
 * shutdown of the started adapter. A pending value at the next boot means that
 * start never settled: that boot does not start (B1), and two such boots in a
 * row stop boot start until AgxwBootStartStrikes is deleted (B2).
 */
#include "AppleAgxWddm.h"

#define AGXW_BOOT_START_ON 0x4a313341u   /* 'J13A' */
#define AGXW_BOOT_UNIFIED_ARM 0x4a313355u /* 'J13U', the arm script's value */
#define AGXW_BOOT_DCP_ARM 0x44313348u     /* 'D13H', the arm script's value */
#define AGXW_BOOT_STRIKE_LIMIT 2u
#define AGXW_BOOT_START_SETTLE (-200000000LL) /* 20 s, relative, 100 ns units */

#define AGXW_BOOT_START_NAME L"AgxwBootStart"
#define AGXW_BOOT_PENDING_NAME L"AgxwBootStartPending"
#define AGXW_BOOT_STRIKES_NAME L"AgxwBootStartStrikes"
#define AGXW_BOOT_LAST_NAME L"AgxwBootStartLast"
#define AGXW_BOOT_MARKER \
    L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Control\\AppleAgxWddmBootStart"

enum agxw_boot_start_last {
    AGXW_BOOT_LAST_ARMED = 1,
    AGXW_BOOT_LAST_SKIPPED = 2,
    AGXW_BOOT_LAST_SETTLED = 3,
    AGXW_BOOT_LAST_SHUTDOWN = 4,
    AGXW_BOOT_LAST_DISABLED = 5,
    AGXW_BOOT_LAST_WRITE_FAILED = 6,
};

/* 0 not armed by boot start, 1 armed, 2 started, 3 cleared. */
static volatile LONG AgxwBootStartState;
static KTIMER AgxwBootStartTimer;
static KDPC AgxwBootStartDpc;
static PIO_WORKITEM AgxwBootStartWork;
static PDEVICE_OBJECT AgxwBootStartPdo;

static BOOLEAN AgxwBootQueryDword(HANDLE Key, PCWSTR Name, ULONG *Value)
{
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buffer;
    UNICODE_STRING name;
    ULONG bytes = 0;

    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(ZwQueryValueKey(Key, &name, KeyValuePartialInformation, info,
                                    sizeof(buffer), &bytes)) ||
        info->Type != REG_DWORD || info->DataLength != sizeof(ULONG))
        return FALSE;
    *Value = *(UNALIGNED ULONG *)info->Data;
    return TRUE;
}

static BOOLEAN AgxwBootValueExists(HANDLE Key, PCWSTR Name)
{
    UCHAR buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    UNICODE_STRING name;
    ULONG bytes = 0;
    NTSTATUS status;

    RtlInitUnicodeString(&name, Name);
    status = ZwQueryValueKey(Key, &name, KeyValuePartialInformation, buffer, sizeof(buffer),
                             &bytes);
    return status != STATUS_OBJECT_NAME_NOT_FOUND;
}

static NTSTATUS AgxwBootSetDword(HANDLE Key, PCWSTR Name, ULONG Value)
{
    UNICODE_STRING name;

    RtlInitUnicodeString(&name, Name);
    return ZwSetValueKey(Key, &name, 0, REG_DWORD, &Value, sizeof(Value));
}

static VOID AgxwBootDelete(HANDLE Key, PCWSTR Name)
{
    UNICODE_STRING name;

    RtlInitUnicodeString(&name, Name);
    (VOID)ZwDeleteValueKey(Key, &name);
}

static NTSTATUS AgxwBootOpenParameters(HANDLE DriverKey, HANDLE *Parameters)
{
    OBJECT_ATTRIBUTES attributes;
    UNICODE_STRING subkey;

    RtlInitUnicodeString(&subkey, L"Parameters");
    InitializeObjectAttributes(&attributes, &subkey, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE,
                               DriverKey, NULL);
    return ZwCreateKey(Parameters, KEY_ALL_ACCESS, &attributes, 0, NULL,
                       REG_OPTION_NON_VOLATILE, NULL);
}

VOID AgxwBootStartPrepare(PAGXW_ADAPTER Adapter)
{
    HANDLE key = NULL, parameters = NULL;
    ULONG on = 0, strikes = 0;
    NTSTATUS status;

    if (Adapter == NULL || Adapter->PhysicalDeviceObject == NULL ||
        KeGetCurrentIrql() != PASSIVE_LEVEL)
        return;
    /* B11: off unless the exact switch is set. */
    if (!AgxwReadDriverKeyDword(Adapter->PhysicalDeviceObject, AGXW_BOOT_START_NAME, &on) ||
        on != AGXW_BOOT_START_ON)
        return;
    /* B6: only the first StartDevice of a boot. */
    if (AgxwClaimUptimeMarkerNamed(AGXW_BOOT_MARKER))
        return;
    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Adapter->PhysicalDeviceObject,
                                            PLUGPLAY_REGKEY_DRIVER, KEY_ALL_ACCESS, &key)))
        return;
    (VOID)AgxwBootQueryDword(key, AGXW_BOOT_STRIKES_NAME, &strikes);

    if (AgxwBootValueExists(key, AGXW_BOOT_PENDING_NAME)) {
        /* B1, B3, B4: the last start never settled. No start this boot, and
         * no arm left behind that a later start could consume. */
        (VOID)AgxwBootSetDword(key, AGXW_BOOT_STRIKES_NAME, strikes + 1u);
        AgxwBootDelete(key, AGXW_BOOT_PENDING_NAME);
        AgxwBootDelete(key, L"AgxwUnifiedArm");
        if (NT_SUCCESS(AgxwBootOpenParameters(key, &parameters))) {
            AgxwBootDelete(parameters, L"DcpSessionArm");
            (VOID)ZwFlushKey(parameters);
            ZwClose(parameters);
        }
        (VOID)AgxwBootSetDword(key, AGXW_BOOT_LAST_NAME, AGXW_BOOT_LAST_SKIPPED);
        (VOID)ZwFlushKey(key);
        ZwClose(key);
        return;
    }
    if (strikes >= AGXW_BOOT_STRIKE_LIMIT) {
        /* B2 */
        (VOID)AgxwBootSetDword(key, AGXW_BOOT_LAST_NAME, AGXW_BOOT_LAST_DISABLED);
        (VOID)ZwFlushKey(key);
        ZwClose(key);
        return;
    }

    /* The guard reaches the disk before any arm exists (B3). */
    status = AgxwBootSetDword(key, AGXW_BOOT_PENDING_NAME, 1u);
    if (NT_SUCCESS(status))
        status = ZwFlushKey(key);
    if (!NT_SUCCESS(status)) {
        /* B5: no arm without a flushed guard. */
        (VOID)AgxwBootSetDword(key, AGXW_BOOT_LAST_NAME, AGXW_BOOT_LAST_WRITE_FAILED);
        ZwClose(key);
        return;
    }
    status = AgxwBootOpenParameters(key, &parameters);
    if (NT_SUCCESS(status))
        status = AgxwBootSetDword(parameters, L"DcpSessionArm", AGXW_BOOT_DCP_ARM);
    if (NT_SUCCESS(status))
        status = ZwFlushKey(parameters);
    if (NT_SUCCESS(status))
        status = AgxwBootSetDword(key, L"AgxwUnifiedArm", AGXW_BOOT_UNIFIED_ARM);
    if (NT_SUCCESS(status))
        status = ZwFlushKey(key);
    if (!NT_SUCCESS(status)) {
        /* B5: both arms or neither; the pending value stays (next boot skips). */
        AgxwBootDelete(key, L"AgxwUnifiedArm");
        if (parameters != NULL) {
            AgxwBootDelete(parameters, L"DcpSessionArm");
            (VOID)ZwFlushKey(parameters);
        }
        (VOID)AgxwBootSetDword(key, AGXW_BOOT_LAST_NAME, AGXW_BOOT_LAST_WRITE_FAILED);
    } else {
        (VOID)InterlockedExchange(&AgxwBootStartState, 1);
        (VOID)AgxwBootSetDword(key, AGXW_BOOT_LAST_NAME, AGXW_BOOT_LAST_ARMED);
    }
    (VOID)ZwFlushKey(key);
    if (parameters != NULL)
        ZwClose(parameters);
    ZwClose(key);
}

static VOID AgxwBootStartClear(ULONG Last)
{
    HANDLE key = NULL;

    if (InterlockedCompareExchange(&AgxwBootStartState, 3, 2) != 2)
        return;
    if (AgxwBootStartPdo == NULL ||
        !NT_SUCCESS(IoOpenDeviceRegistryKey(AgxwBootStartPdo, PLUGPLAY_REGKEY_DRIVER,
                                            KEY_ALL_ACCESS, &key)))
        return;
    AgxwBootDelete(key, AGXW_BOOT_PENDING_NAME);
    AgxwBootDelete(key, AGXW_BOOT_STRIKES_NAME);
    (VOID)AgxwBootSetDword(key, AGXW_BOOT_LAST_NAME, Last);
    (VOID)ZwFlushKey(key);
    ZwClose(key);
}

static VOID AgxwBootStartSettleWorker(PDEVICE_OBJECT DeviceObject, PVOID Context)
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Context);
    AgxwBootStartClear(AGXW_BOOT_LAST_SETTLED);
}

static VOID AgxwBootStartSettleDpc(PKDPC Dpc, PVOID Context, PVOID Arg1, PVOID Arg2)
{
    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Arg1);
    UNREFERENCED_PARAMETER(Arg2);
    IoQueueWorkItem(AgxwBootStartWork, AgxwBootStartSettleWorker, DelayedWorkQueue, NULL);
}

VOID AgxwBootStartStarted(PAGXW_ADAPTER Adapter)
{
    LARGE_INTEGER due;

    if (Adapter == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
        InterlockedCompareExchange(&AgxwBootStartState, 2, 1) != 1)
        return;
    /* B10: the unified start pinned the image and the PDO until reboot. */
    AgxwBootStartPdo = Adapter->PhysicalDeviceObject;
    if (AgxwDriverObject == NULL)
        return;
    AgxwBootStartWork = IoAllocateWorkItem((PDEVICE_OBJECT)AgxwDriverObject);
    if (AgxwBootStartWork == NULL)
        return; /* the shutdown path still clears (B7) */
    KeInitializeTimer(&AgxwBootStartTimer);
    KeInitializeDpc(&AgxwBootStartDpc, AgxwBootStartSettleDpc, NULL);
    due.QuadPart = AGXW_BOOT_START_SETTLE;
    (VOID)KeSetTimer(&AgxwBootStartTimer, due, &AgxwBootStartDpc);
}

VOID AgxwBootStartShutdown(POWER_ACTION Action)
{
    /* B7, B8: only an orderly shutdown or restart proves the start held. */
    if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
        (Action != PowerActionShutdown && Action != PowerActionShutdownReset &&
         Action != PowerActionShutdownOff))
        return;
    AgxwBootStartClear(AGXW_BOOT_LAST_SHUTDOWN);
}
