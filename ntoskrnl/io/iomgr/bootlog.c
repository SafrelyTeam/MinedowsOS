/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS kernel
 * FILE:            ntoskrnl/io/iomgr/bootlog.c
 * PURPOSE:         Boot log file support
 *
 * PROGRAMMERS:     Eric Kohl
 */

/* INCLUDES *****************************************************************/

#include <ntoskrnl.h>
#define NDEBUG
#include <debug.h>

/* GLOBALS ******************************************************************/

static BOOLEAN IopBootLogCreate = FALSE;
static BOOLEAN IopBootLogEnabled = FALSE;
static ULONG IopLogEntryCount = 0;
static ERESOURCE IopBootLogResource;


/* FUNCTIONS ****************************************************************/

CODE_SEG("INIT")
VOID
IopInitBootLog(BOOLEAN StartBootLog)
{
    ExInitializeResourceLite(&IopBootLogResource);
    if (StartBootLog) IopStartBootLog();
}


CODE_SEG("INIT")
VOID
IopStartBootLog(VOID)
{
    IopBootLogCreate = TRUE;
    IopBootLogEnabled = TRUE;
}


VOID
IopStopBootLog(VOID)
{
    IopBootLogEnabled = FALSE;
}


VOID
IopBootLogMessage(PCWSTR Message)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    WCHAR ValueNameBuffer[8];
    UNICODE_STRING KeyName;
    UNICODE_STRING ValueName;
    HANDLE ControlSetKey;
    HANDLE BootLogKey;
    NTSTATUS Status;

    if (IopBootLogEnabled == FALSE || Message == NULL)
        return;

    ExAcquireResourceExclusiveLite(&IopBootLogResource, TRUE);

    _swprintf(ValueNameBuffer, L"%lu", IopLogEntryCount);

    RtlInitUnicodeString(&KeyName,
                         L"\\Registry\\Machine\\System\\CurrentControlSet");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    Status = ZwOpenKey(&ControlSetKey,
                       KEY_ALL_ACCESS,
                       &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwOpenKey() failed (Status %lx)\n", Status);
        ExReleaseResourceLite(&IopBootLogResource);
        return;
    }

    RtlInitUnicodeString(&KeyName, L"BootLog");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE | OBJ_OPENIF,
                               ControlSetKey,
                               NULL);
    Status = ZwCreateKey(&BootLogKey,
                         KEY_ALL_ACCESS,
                         &ObjectAttributes,
                         0,
                         NULL,
                         REG_OPTION_NON_VOLATILE,
                         NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwCreateKey() failed (Status %lx)\n", Status);
        ZwClose(ControlSetKey);
        ExReleaseResourceLite(&IopBootLogResource);
        return;
    }

    RtlInitUnicodeString(&ValueName, ValueNameBuffer);
    Status = ZwSetValueKey(BootLogKey,
                           &ValueName,
                           0,
                           REG_SZ,
                           (PVOID)Message,
                           (ULONG)(wcslen(Message) + 1) * sizeof(WCHAR));
    ZwClose(BootLogKey);
    ZwClose(ControlSetKey);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("NtSetValueKey() failed (Status %lx)\n", Status);
    }
    else
    {
        IopLogEntryCount++;
    }

    ExReleaseResourceLite(&IopBootLogResource);
}


VOID
IopBootLogDriverEvent(PCWSTR Event,
                      PUNICODE_STRING DriverName,
                      NTSTATUS Status)
{
    WCHAR Buffer[256];
    WCHAR NameBuffer[128];
    SIZE_T Length;

    if (IopBootLogEnabled == FALSE ||
        Event == NULL ||
        DriverName == NULL ||
        DriverName->Buffer == NULL)
    {
        return;
    }

    Length = DriverName->Length;
    if (Length > sizeof(NameBuffer) - sizeof(WCHAR))
        Length = sizeof(NameBuffer) - sizeof(WCHAR);

    RtlCopyMemory(NameBuffer, DriverName->Buffer, Length);
    NameBuffer[Length / sizeof(WCHAR)] = UNICODE_NULL;

    _swprintf(Buffer,
              L"%ws %ws (Status 0x%08lx)",
              Event,
              NameBuffer,
              Status);
    IopBootLogMessage(Buffer);
}


static
NTSTATUS
IopWriteLogFile(PWSTR FileNamePath,
                PWSTR LogText)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING FileName;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE FileHandle;
    PWSTR CrLf = L"\r\n";
    NTSTATUS Status;

    DPRINT("IopWriteLogFile() called\n");

    RtlInitUnicodeString(&FileName,
                         FileNamePath);
    InitializeObjectAttributes(&ObjectAttributes,
                               &FileName,
                               OBJ_CASE_INSENSITIVE | OBJ_OPENIF,
                               NULL,
                               NULL);

    Status = ZwCreateFile(&FileHandle,
                          FILE_APPEND_DATA | SYNCHRONIZE,
                          &ObjectAttributes,
                          &IoStatusBlock,
                          NULL,
                          0,
                          0,
                          FILE_OPEN,
                          FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL,
                          0);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwCreateFile() failed (Status %lx)\n", Status);
        return Status;
    }

    if (LogText != NULL)
    {
        Status = ZwWriteFile(FileHandle,
                             NULL,
                             NULL,
                             NULL,
                             &IoStatusBlock,
                             LogText,
                             (ULONG)wcslen(LogText) * sizeof(WCHAR),
                             NULL,
                             NULL);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("ZwWriteFile() failed (Status %lx)\n", Status);
            ZwClose(FileHandle);
            return Status;
        }
    }

    /* L"\r\n" */
    Status = ZwWriteFile(FileHandle,
                         NULL,
                         NULL,
                         NULL,
                         &IoStatusBlock,
                         (PVOID)CrLf,
                         2 * sizeof(WCHAR),
                         NULL,
                         NULL);

    ZwClose(FileHandle);

    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwWriteFile() failed (Status %lx)\n", Status);
    }

    return Status;
}


static
NTSTATUS
IopCreateLogFile(PWSTR FileNamePath)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING FileName;
    IO_STATUS_BLOCK IoStatusBlock;
    HANDLE FileHandle;
    LARGE_INTEGER ByteOffset;
    WCHAR Signature;
    NTSTATUS Status;

    DPRINT("IopSaveBootLogToFile() called\n");

    RtlInitUnicodeString(&FileName,
                         FileNamePath);
    InitializeObjectAttributes(&ObjectAttributes,
                               &FileName,
                               OBJ_CASE_INSENSITIVE | OBJ_OPENIF,
                               NULL,
                               NULL);

    Status = ZwCreateFile(&FileHandle,
                          FILE_ALL_ACCESS,
                          &ObjectAttributes,
                          &IoStatusBlock,
                          NULL,
                          0,
                          0,
                          FILE_SUPERSEDE,
                          FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL,
                          0);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwCreateFile() failed (Status %lx)\n", Status);
        return Status;
    }

    ByteOffset.QuadPart = (LONGLONG)0;

    Signature = 0xFEFF;
    Status = ZwWriteFile(FileHandle,
                         NULL,
                         NULL,
                         NULL,
                         &IoStatusBlock,
                         (PVOID)&Signature,
                         sizeof(WCHAR),
                         &ByteOffset,
                         NULL);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("ZwWriteKey() failed (Status %lx)\n", Status);
    }

    ZwClose(FileHandle);

    return Status;
}


VOID
IopSaveBootLogToFile(VOID)
{
    PKEY_VALUE_PARTIAL_INFORMATION KeyInfo;
    WCHAR ValueNameBuffer[8];
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING KeyName;
    UNICODE_STRING ValueName;
    HANDLE KeyHandle;
    ULONG BufferSize;
    ULONG ResultLength;
    ULONG i;
    ULONG EntryCount = 0;
    NTSTATUS Status;
    PWSTR FileNames[3];
    ULONG f;
    PWSTR *Entries;
    PCHAR DebugLogBuffer = NULL;
    PWSTR DebugLogText = NULL;
    ULONG DebugLogLength;
    ULONG DebugLogUnicodeLength;
    ULONG RolloverCount;
    ULONG MaxEntries = 4096;

    if (IopBootLogCreate == FALSE)
        return;

    DPRINT("IopSaveBootLogToFile() called\n");

    ExAcquireResourceExclusiveLite(&IopBootLogResource, TRUE);

    FileNames[0] = L"\\SystemRoot\\ntbtlog.txt";
    FileNames[1] = L"\\SystemRoot\\ntlog.txt";
    FileNames[2] = L"\\SystemRoot\\rosboot.log";

    Entries = ExAllocatePool(PagedPool, MaxEntries * sizeof(PWSTR));
    if (Entries == NULL)
    {
        ExReleaseResourceLite(&IopBootLogResource);
        return;
    }
    RtlZeroMemory(Entries, MaxEntries * sizeof(PWSTR));

    BufferSize = sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 256 * sizeof(WCHAR);
    KeyInfo = ExAllocatePool(PagedPool,
                             BufferSize);
    if (KeyInfo == NULL)
    {
        ExFreePool(Entries);
        ExReleaseResourceLite(&IopBootLogResource);
        return;
    }

    RtlInitUnicodeString(&KeyName,
                         L"\\Registry\\Machine\\System\\CurrentControlSet\\BootLog");
    InitializeObjectAttributes(&ObjectAttributes,
                               &KeyName,
                               OBJ_CASE_INSENSITIVE,
                               NULL,
                               NULL);
    Status = ZwOpenKey(&KeyHandle,
                       KEY_ALL_ACCESS,
                       &ObjectAttributes);
    if (!NT_SUCCESS(Status))
    {
        ExFreePool(KeyInfo);
        ExFreePool(Entries);
        ExReleaseResourceLite(&IopBootLogResource);
        return;
    }

    for (i = 0; i < MaxEntries; i++)
    {
        _swprintf(ValueNameBuffer, L"%lu", i);

        RtlInitUnicodeString(&ValueName,
                             ValueNameBuffer);

        Status = ZwQueryValueKey(KeyHandle,
                                 &ValueName,
                                 KeyValuePartialInformation,
                                 KeyInfo,
                                 BufferSize,
                                 &ResultLength);
        if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
        {
            break;
        }

        if (!NT_SUCCESS(Status))
        {
            ZwClose(KeyHandle);
            ExFreePool(KeyInfo);
            ExFreePool(Entries);
            ExReleaseResourceLite(&IopBootLogResource);
            return;
        }

        if (EntryCount < MaxEntries)
        {
            PWSTR copy = ExAllocatePool(PagedPool, KeyInfo->DataLength + sizeof(WCHAR));
            if (copy != NULL)
            {
                RtlCopyMemory(copy, &KeyInfo->Data, KeyInfo->DataLength);
                copy[KeyInfo->DataLength / sizeof(WCHAR)] = UNICODE_NULL;
                Entries[EntryCount++] = copy;
            }
        }

        if (!NT_SUCCESS(ZwDeleteValueKey(KeyHandle,
                                         &ValueName)))
        {
            break;
        }
    }

    ZwClose(KeyHandle);

    ExFreePool(KeyInfo);

    DebugLogBuffer = ExAllocatePool(PagedPool, KdPrintBufferSize);
    if (DebugLogBuffer != NULL)
    {
        DebugLogLength = KdpCopyPrintBuffer(DebugLogBuffer,
                                            KdPrintBufferSize,
                                            &RolloverCount);
        if (DebugLogLength != 0)
        {
            DebugLogText = ExAllocatePool(PagedPool,
                                          (DebugLogLength + 1) * sizeof(WCHAR));
            if (DebugLogText != NULL)
            {
                Status = RtlMultiByteToUnicodeN(DebugLogText,
                                                DebugLogLength * sizeof(WCHAR),
                                                &DebugLogUnicodeLength,
                                                DebugLogBuffer,
                                                DebugLogLength);
                if (NT_SUCCESS(Status))
                {
                    DebugLogText[DebugLogUnicodeLength / sizeof(WCHAR)] = UNICODE_NULL;
                }
                else
                {
                    ExFreePool(DebugLogText);
                    DebugLogText = NULL;
                }
            }
        }

        ExFreePool(DebugLogBuffer);
    }

    for (f = 0; f < 3; f++)
    {
        Status = IopCreateLogFile(FileNames[f]);
        if (!NT_SUCCESS(Status))
        {
            DPRINT1("IopCreateLogFile() failed (Status %lx)\n", Status);
            continue;
        }

        for (i = 0; i < EntryCount; i++)
        {
            Status = IopWriteLogFile(FileNames[f], Entries[i]);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("IopWriteLogFile() failed (Status %lx)\n", Status);
            }
        }

        if (DebugLogText != NULL)
        {
            Status = IopWriteLogFile(FileNames[f], DebugLogText);
            if (!NT_SUCCESS(Status))
            {
                DPRINT1("IopWriteLogFile() failed (Status %lx)\n", Status);
            }
        }

        IopWriteLogFile(FileNames[f], NULL);
    }

    for (i = 0; i < EntryCount; i++)
    {
        if (Entries[i] != NULL)
            ExFreePool(Entries[i]);
    }
    ExFreePool(Entries);

    if (DebugLogText != NULL)
        ExFreePool(DebugLogText);

    ExReleaseResourceLite(&IopBootLogResource);

    DPRINT("IopSaveBootLogToFile() done\n");
}

/* EOF */
