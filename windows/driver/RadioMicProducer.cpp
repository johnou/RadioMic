#include <ntifs.h>
#include <wdmsec.h>

#include "RadioMicHistory.h"
#include "RadioMicProducer.h"

namespace {

constexpr GUID controlClass = {
    0x8ae40bc6, 0xf8bc, 0x492b, {0x9f, 0x91, 0xa8, 0xbb, 0x74, 0xdb, 0x29, 0xb7}
};
constexpr ULONG noSession = MAXULONG;

static_assert(RADIOMIC_IOCTL_CLEAR == CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA));
static_assert(RADIOMIC_IOCTL_STATUS == CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA));
static_assert(sizeof(RadioMicProducerStatus) == 12);

KSPIN_LOCK lock;
RadioMicHistory history;
LIST_ENTRY captureBuffers;
LARGE_INTEGER clockFrequency;
PDEVICE_OBJECT control;
PDEVICE_OBJECT adapterDevice;
PFILE_OBJECT writer;
ULONG writerSession = noSession;
bool adapterReady;
PVOID sessionRegistration;
PDRIVER_DISPATCH previousDispatch[IRP_MJ_MAXIMUM_FUNCTION + 1];

void ClearCapture()
{
    history.Clear();
    for (auto entry = captureBuffers.Flink; entry != &captureBuffers; entry = entry->Flink) {
        const auto buffer = CONTAINING_RECORD(entry, RadioMicDmaBuffer, link);
        RtlZeroMemory(buffer->address, buffer->bytes);
    }
}

void RevokeWriter()
{
    writer = nullptr;
    writerSession = noSession;
    ClearCapture();
}

NTSTATUS Complete(PIRP irp, NTSTATUS status, ULONG_PTR bytes = 0)
{
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = bytes;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return status;
}

IO_SESSION_NOTIFICATION_FUNCTION SessionChanged;
_Use_decl_annotations_
NTSTATUS SessionChanged(PVOID sessionObject, PVOID, ULONG, PVOID, PVOID, ULONG)
{
    IO_SESSION_STATE_INFORMATION session{};
    const auto status = IoGetContainerInformation(
        IoSessionStateInformation, sessionObject, &session, sizeof(session));
    if (!NT_SUCCESS(status)) {
        return status;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    if (session.SessionId == writerSession) {
        RevokeWriter();
    }
    KeReleaseSpinLock(&lock, oldIrql);
    return STATUS_SUCCESS;
}

bool IsActiveConsole(ULONG session)
{
    return session != 0 && session != noSession && session == RtlGetActiveConsoleId();
}

NTSTATUS OpenWriter(PIO_STACK_LOCATION stack, PIRP irp)
{
    if (stack->FileObject->FileName.Length != 0 ||
        !stack->Parameters.Create.SecurityContext ||
        !(stack->Parameters.Create.SecurityContext->DesiredAccess & FILE_WRITE_DATA)) {
        return STATUS_ACCESS_DENIED;
    }

    ULONG session;
    if (!NT_SUCCESS(IoGetRequestorSessionId(irp, &session)) || !IsActiveConsole(session)) {
        return STATUS_ACCESS_DENIED;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    NTSTATUS status = STATUS_SUCCESS;
    if (!adapterReady) {
        status = STATUS_DEVICE_NOT_READY;
    } else if (writer && writerSession == session) {
        status = STATUS_SHARING_VIOLATION;
    } else {
        RevokeWriter();
        writer = stack->FileObject;
        writerSession = session;
    }
    KeReleaseSpinLock(&lock, oldIrql);

    if (NT_SUCCESS(status) && !IsActiveConsole(session)) {
        KeAcquireSpinLock(&lock, &oldIrql);
        if (writer == stack->FileObject) {
            RevokeWriter();
        }
        KeReleaseSpinLock(&lock, oldIrql);
        return STATUS_ACCESS_DENIED;
    }

    return status;
}

NTSTATUS HandleProducerRequest(PIO_STACK_LOCATION stack, PIRP irp)
{
    const auto operation = stack->MajorFunction;
    const auto code = operation == IRP_MJ_DEVICE_CONTROL ?
        stack->Parameters.DeviceIoControl.IoControlCode : 0;
    ULONG length = 0;
    const void* source = nullptr;

    if (operation == IRP_MJ_WRITE) {
        length = stack->Parameters.Write.Length;
        if (length == 0 || length % sizeof(int16_t) != 0 ||
            length > RADIOMIC_MAX_WRITE_FRAMES * sizeof(int16_t) ||
            !irp->MdlAddress || MmGetMdlByteCount(irp->MdlAddress) < length) {
            return Complete(irp, STATUS_INVALID_PARAMETER);
        }

        source = MmGetSystemAddressForMdlSafe(irp->MdlAddress,
            NormalPagePriority | MdlMappingNoExecute | MdlMappingNoWrite);
        if (!source) {
            return Complete(irp, STATUS_INSUFFICIENT_RESOURCES);
        }
    } else if (code != RADIOMIC_IOCTL_CLEAR && code != RADIOMIC_IOCTL_STATUS) {
        return Complete(irp, STATUS_INVALID_DEVICE_REQUEST);
    } else {
        const auto required = code == RADIOMIC_IOCTL_STATUS ? sizeof(RadioMicProducerStatus) : 0;
        if (stack->Parameters.DeviceIoControl.InputBufferLength != 0) {
            return Complete(irp, STATUS_INVALID_PARAMETER);
        }
        if (stack->Parameters.DeviceIoControl.OutputBufferLength < required) {
            return Complete(irp, STATUS_BUFFER_TOO_SMALL);
        }
    }

    ULONG session;
    if (!NT_SUCCESS(IoGetRequestorSessionId(irp, &session)) || !IsActiveConsole(session)) {
        return Complete(irp, STATUS_ACCESS_DENIED);
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    if (writer != stack->FileObject || writerSession != session) {
        KeReleaseSpinLock(&lock, oldIrql);
        return Complete(irp, STATUS_FILE_CLOSED);
    }

    const auto now = RadioMicClockFrame(KeQueryPerformanceCounter(nullptr));
    if (source) {
        history.Write(now, source, length / sizeof(int16_t));
    } else if (code == RADIOMIC_IOCTL_CLEAR) {
        ClearCapture();
    } else {
        *static_cast<RadioMicProducerStatus*>(irp->AssociatedIrp.SystemBuffer) = history.Status(now);
        length = sizeof(RadioMicProducerStatus);
    }
    KeReleaseSpinLock(&lock, oldIrql);
    return Complete(irp, STATUS_SUCCESS, length);
}

DRIVER_DISPATCH ProducerDispatch;
_Use_decl_annotations_
NTSTATUS ProducerDispatch(PDEVICE_OBJECT device, PIRP irp)
{
    const auto stack = IoGetCurrentIrpStackLocation(irp);
    if (device != control) {
        return previousDispatch[stack->MajorFunction](device, irp);
    }

    switch (stack->MajorFunction) {
    case IRP_MJ_CREATE:
        return Complete(irp, OpenWriter(stack, irp));
    case IRP_MJ_CLEANUP: {
        KIRQL oldIrql;
        KeAcquireSpinLock(&lock, &oldIrql);
        if (writer == stack->FileObject) {
            RevokeWriter();
        }
        KeReleaseSpinLock(&lock, oldIrql);
        return Complete(irp, STATUS_SUCCESS);
    }
    case IRP_MJ_CLOSE:
        return Complete(irp, STATUS_SUCCESS);
    case IRP_MJ_WRITE:
    case IRP_MJ_DEVICE_CONTROL:
        return HandleProducerRequest(stack, irp);
    default:
        return Complete(irp, STATUS_INVALID_DEVICE_REQUEST);
    }
}

UNICODE_STRING link = RTL_CONSTANT_STRING(L"\\DosDevices\\Global\\RadioMicProducer");

} // namespace

NTSTATUS RadioMicCreateProducer(PDRIVER_OBJECT driver)
{
    KeInitializeSpinLock(&lock);
    InitializeListHead(&captureBuffers);
    KeQueryPerformanceCounter(&clockFrequency);

    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\RadioMicProducer");
    UNICODE_STRING security = RTL_CONSTANT_STRING(L"D:P(A;;GA;;;SY)(A;;GW;;;IU)");
    auto status = IoCreateDeviceSecure(driver, 0, &name, FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN, FALSE, &security, &controlClass, &control);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    IO_SESSION_STATE_NOTIFICATION notification{};
    notification.Size = sizeof(notification);
    notification.IoObject = control;
    notification.EventMask = IO_SESSION_STATE_DISCONNECT_EVENT |
        IO_SESSION_STATE_LOGOFF_EVENT | IO_SESSION_STATE_TERMINATION_EVENT;

    status = IoRegisterContainerNotification(IoSessionStateNotification,
        reinterpret_cast<PIO_CONTAINER_NOTIFICATION_FUNCTION>(SessionChanged),
        &notification, sizeof(notification), &sessionRegistration);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(control);
        return status;
    }

    status = IoCreateSymbolicLink(&link, &name);
    if (!NT_SUCCESS(status)) {
        IoUnregisterContainerNotification(sessionRegistration);
        IoDeleteDevice(control);
        return status;
    }

    for (ULONG major = 0; major <= IRP_MJ_MAXIMUM_FUNCTION; ++major) {
        previousDispatch[major] = driver->MajorFunction[major];
        driver->MajorFunction[major] = ProducerDispatch;
    }

    control->Flags |= DO_DIRECT_IO;
    control->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

void RadioMicDeleteProducer()
{
    IoDeleteSymbolicLink(&link);
    IoUnregisterContainerNotification(sessionRegistration);
    IoDeleteDevice(control);
}

NTSTATUS RadioMicClaimAdapter(PDEVICE_OBJECT adapter)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    const bool claimed = !adapterDevice || adapterDevice == adapter;
    if (claimed) {
        adapterDevice = adapter;
    }
    KeReleaseSpinLock(&lock, oldIrql);
    return claimed ? STATUS_SUCCESS : STATUS_DEVICE_BUSY;
}

void RadioMicSetAdapterReady(PDEVICE_OBJECT adapter, bool ready)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    if (adapterDevice == adapter) {
        adapterReady = ready;
        if (!ready) {
            RevokeWriter();
        }
    }
    KeReleaseSpinLock(&lock, oldIrql);
}

void RadioMicRemoveAdapter(PDEVICE_OBJECT adapter)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    if (adapterDevice == adapter) {
        adapterReady = false;
        adapterDevice = nullptr;
        RevokeWriter();
    }
    KeReleaseSpinLock(&lock, oldIrql);
}

void RadioMicClearProducer()
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    ClearCapture();
    KeReleaseSpinLock(&lock, oldIrql);
}

void RadioMicAttachCaptureBuffer(RadioMicDmaBuffer* buffer, void* address, ULONG bytes)
{
    buffer->address = address;
    buffer->bytes = bytes;

    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    InsertTailList(&captureBuffers, &buffer->link);
    KeReleaseSpinLock(&lock, oldIrql);
}

void RadioMicDetachCaptureBuffer(RadioMicDmaBuffer* buffer)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    RemoveEntryList(&buffer->link);
    KeReleaseSpinLock(&lock, oldIrql);
}

uint64_t RadioMicClockFrame(LARGE_INTEGER qpc)
{
    const auto ticks = static_cast<uint64_t>(qpc.QuadPart);
    const auto frequency = static_cast<uint64_t>(clockFrequency.QuadPart);
    return (ticks / frequency) * RADIOMIC_SAMPLE_RATE +
        ((ticks % frequency) * RADIOMIC_SAMPLE_RATE) / frequency;
}

void RadioMicSetReaderRunning(bool running)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);
    if (running) {
        history.AddReader();
    } else {
        history.RemoveReader();
    }
    KeReleaseSpinLock(&lock, oldIrql);
}

void RadioMicFillCapture(uint64_t frame, void* dma, ULONG size, uint64_t linear, uint64_t bytes)
{
    if (bytes > size) {
        const auto skipped = bytes - size;
        frame += skipped / sizeof(int16_t);
        linear += skipped;
        bytes = size;
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&lock, &oldIrql);

    auto* dest = static_cast<unsigned char*>(dma);
    auto offset = static_cast<ULONG>(linear % size);

    while (bytes != 0) {
        const auto contiguous = size - offset;
        const auto length = bytes < contiguous ? static_cast<ULONG>(bytes) : contiguous;
        const auto frames = static_cast<ULONG>(length / sizeof(int16_t));
        history.Read(frame, dest + offset, frames);
        bytes -= length;
        frame += frames;
        offset = 0;
    }

    KeReleaseSpinLock(&lock, oldIrql);
}
