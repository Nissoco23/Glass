/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * AppleSmcButtons KMDF plumbing: DriverEntry, PnP/power, and the empty-_CRS
 * contract check.  The VHF child, the poll thread and the SMC link live in
 * AppleSmcButtonsHw.c; the decode and the HID collection are the host-tested
 * cores next door.
 *
 * The device STARTS EVEN WHEN THE SMC TRANSPORT IS ABSENT.  The owning SMC
 * driver may not have published its interface yet (normal early in boot), so
 * the poll thread opens the link lazily and retries; a start failure here would
 * only cost a yellow bang and the diagnostic context that explains it.  The one
 * thing that DOES fail the start is a non-empty _CRS, which would mean the ACPI
 * table and this driver disagree about what this devnode is.
 */

#include "AppleSmcButtons.h"

#ifndef APPLE_SMC_BUTTONS_ENABLE_DIAGNOSTICS
#define APPLE_SMC_BUTTONS_ENABLE_DIAGNOSTICS 1
#endif

#if APPLE_SMC_BUTTONS_ENABLE_DIAGNOSTICS
#define BTN_LOG(_level, _format, ...)                                       \
    KdPrintEx((DPFLTR_IHVDRIVER_ID, (_level),                               \
               "AppleSmcButtons: " _format, __VA_ARGS__))
#else
#define BTN_LOG(_level, _format, ...) do { } while (0)
#endif

NTSTATUS
DriverEntry(
    PDRIVER_OBJECT DriverObject,
    PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;

    WDF_DRIVER_CONFIG_INIT(&config, AppleSmcButtonsEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                           &config, WDF_NO_HANDLE);
}

NTSTATUS
AppleSmcButtonsEvtDeviceAdd(
    WDFDRIVER Driver,
    PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    PAPPLE_SMC_BUTTONS_CONTEXT context;
    WDFDEVICE device;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    PAGED_CODE();

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDevicePrepareHardware = AppleSmcButtonsEvtPrepareHardware;
    callbacks.EvtDeviceD0Entry = AppleSmcButtonsEvtD0Entry;
    callbacks.EvtDeviceD0Exit = AppleSmcButtonsEvtD0Exit;
    callbacks.EvtDeviceSelfManagedIoCleanup =
        AppleSmcButtonsEvtSelfManagedIoCleanup;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &callbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes,
                                            APPLE_SMC_BUTTONS_CONTEXT);
    /* Every callback path may join the poll thread, which blocks on a bounded
     * SMC mailbox poll in another driver, so none may run above PASSIVE_LEVEL. */
    attributes.ExecutionLevel = WdfExecutionLevelPassive;
    status = WdfDeviceCreate(&DeviceInit, &attributes, &device);
    if (!NT_SUCCESS(status))
        return status;

    context = AppleSmcButtonsGetContext(device);
    RtlZeroMemory(context, sizeof(*context));
    context->Device = device;
    KeInitializeEvent(&context->PollStop, NotificationEvent, FALSE);
    AppleSmcButtonsLinkInit(&context->Link);

    BTN_LOG(DPFLTR_INFO_LEVEL, "device added\n");
    return STATUS_SUCCESS;
}

NTSTATUS
AppleSmcButtonsEvtPrepareHardware(
    WDFDEVICE Device,
    WDFCMRESLIST ResourcesRaw,
    WDFCMRESLIST ResourcesTranslated
    )
{
    ULONG count;

    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(ResourcesRaw);

    PAGED_CODE();

    /*
     * NTAS0054's _CRS is an empty resource template and this driver depends on
     * that: the ASC and SRAM windows belong exclusively to the SMC transport
     * owner.  Anything at all in the translated list means the ACPI table and
     * this driver disagree about what this devnode is.  Fail closed.
     */
    count = WdfCmResourceListGetCount(ResourcesTranslated);
    if (count != 0) {
        BTN_LOG(DPFLTR_ERROR_LEVEL,
                "unexpected _CRS: %u resource(s); NTAS0054 must be empty\n",
                (unsigned)count);
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

/*
 * Read a DWORD from the devnode's Device parameters key, returning Default when
 * the value is absent or unreadable.  Used only for the optional long-press
 * action, which is off unless explicitly enabled.
 */
static ULONG
AppleSmcButtonsReadParameter(
    WDFDEVICE Device,
    PCWSTR Name,
    ULONG Default
    )
{
    WDFKEY key;
    UNICODE_STRING name;
    ULONG value = Default;
    NTSTATUS status;

    status = WdfDeviceOpenRegistryKey(Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                      WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(status))
        return Default;

    RtlInitUnicodeString(&name, Name);
    if (!NT_SUCCESS(WdfRegistryQueryULong(key, &name, &value)))
        value = Default;

    WdfRegistryClose(key);
    return value;
}

NTSTATUS
AppleSmcButtonsEvtD0Entry(
    WDFDEVICE Device,
    WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PAPPLE_SMC_BUTTONS_CONTEXT context = AppleSmcButtonsGetContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);

    /*
     * The hold -> Ctrl+Alt+Del action is OFF by default: the Secure Attention
     * Sequence switches desktops between the chord's key-down and key-up, which
     * can strand the modifiers "held" in the user's session and freeze input.
     * The safe short-tap -> Win+L lock always runs; a caller opts the long
     * press in with EnableLongPress=1 under the device's Device parameters key.
     */
    context->LongPressEnabled =
        AppleSmcButtonsReadParameter(Device, L"EnableLongPress", 0) != 0;
    context->LockOnLidClose =
        AppleSmcButtonsReadParameter(Device, L"LockOnLidClose", 0) != 0;
    context->PowerButtonMode = AppleSmcButtonsReadParameter(Device, L"PowerButtonMode", 0);
    context->TelemetryDirty = TRUE;

    /*
     * Create the HID child once, then start the poll thread.  VHF creation
     * failing is not fatal to D0: the device stays up so its diagnostics remain
     * readable, it simply never publishes a button.  The poll thread starting
     * IS required -- without it nothing is ever read -- but its inability to
     * find the SMC interface yet is expected and handled inside the thread.
     */
    status = AppleSmcButtonsCreateVhf(context);
    if (!NT_SUCCESS(status)) {
        BTN_LOG(DPFLTR_ERROR_LEVEL, "VHF child not created (%08lX)\n",
                (ULONG)status);
        /* fall through: still start polling so state is observable */
    }

    status = AppleSmcButtonsStartPolling(context);
    if (!NT_SUCCESS(status)) {
        BTN_LOG(DPFLTR_ERROR_LEVEL, "poll thread not started (%08lX)\n",
                (ULONG)status);
        return status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
AppleSmcButtonsEvtD0Exit(
    WDFDEVICE Device,
    WDF_POWER_DEVICE_STATE TargetState
    )
{
    PAPPLE_SMC_BUTTONS_CONTEXT context = AppleSmcButtonsGetContext(Device);

    UNREFERENCED_PARAMETER(TargetState);

    /* Join the poll thread before returning: it owns the only SMC link. */
    AppleSmcButtonsStopPolling(context);
    return STATUS_SUCCESS;
}

VOID
AppleSmcButtonsEvtSelfManagedIoCleanup(
    WDFDEVICE Device
    )
{
    PAPPLE_SMC_BUTTONS_CONTEXT context = AppleSmcButtonsGetContext(Device);

    PAGED_CODE();

    AppleSmcButtonsStopPolling(context);
    AppleSmcButtonsDeleteVhf(context);
    AppleSmcButtonsLinkClose(&context->Link);
}
