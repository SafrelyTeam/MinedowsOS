/*
 * PROJECT:     LiberNT Boot Configuration Data editor
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Enumerates and edits common BCD boot options
 * COPYRIGHT:   Copyright 2026 Ahmed Arif
 */

#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <objbase.h>
#include <strsafe.h>
#include "../bcdutil.h"

#define BCD_KEY_ROOT L"Objects\\"
#define BCD_ELEMENT_HEADER_SIZE 16
#define BCD_BOOT_DEVICE_TYPE 5
#define BCD_DEBUG_SETTINGS_OBJECT L"{4636856e-540f-4170-a130-a84776f4c654}"
#define BCD_BOOT_MANAGER_OBJECT L"{9dea862c-5cdd-4e70-acc1-f32b344d4795}"
#define BCD_DESCRIPTION_ELEMENT L"12000004"
#define BCD_LOCALE_ELEMENT L"12000005"
#define BCD_DEFAULT_ELEMENT L"23000003"
#define BCD_DISPLAY_ORDER_ELEMENT L"24000001"
#define BCD_TIMEOUT_ELEMENT L"25000004"
#define BCD_OBJECT_TYPE_BOOTMGR 0x10100002
#define BCD_OBJECT_TYPE_OSLOADER 0x10200003
#define BCD_OBJECT_TYPE_NTLDR 0x10200004
#define BCD_MAX_IDS 64
#define BCD_ID_CHARS 64
#define BCD_LIST_CHARS 4096

typedef struct _BCD_OPTION
{
    PCWSTR Name;
    PCWSTR Element;
    ULONG Type;
} BCD_OPTION;

static BOOLEAN MessagePrinted;

static const BCD_OPTION BcdStringOptions[] =
{
    {L"description", L"12000004", REG_SZ},
    {L"path", L"12000002", REG_SZ},
    {L"systemroot", L"22000002", REG_SZ},
    {L"kernel", L"22000011", REG_SZ},
    {L"hal", L"22000012", REG_SZ},
    {L"loadoptions", L"12000030", REG_SZ},
};

static const BCD_OPTION BcdBooleanOptions[] =
{
    {L"debug", L"260000a0", REG_BINARY},
    {L"sos", L"26000091", REG_BINARY},
    {L"bootlog", L"26000090", REG_BINARY},
    {L"testsigning", L"16000049", REG_BINARY},
    {L"nointegritychecks", L"16000048", REG_BINARY},
};

static VOID
PrintUsage(VOID)
{
    fputws(L"BCDEDIT - Boot Configuration Data store editor.\n\n", stdout);
    fputws(L"BCDEDIT [/store <file>] <command> [<arguments>]\n\n", stdout);
    fputws(L"Commands:\n", stdout);
    fputws(L"  /enum [<id>]                       List boot entries\n", stdout);
    fputws(L"  /set <id> <option> <value>         Set an option\n", stdout);
    fputws(L"  /copy <id> [/d <text>]             Copy a boot entry\n", stdout);
    fputws(L"  /create <type> [/d <text>]         Create a boot entry\n", stdout);
    fputws(L"  /delete <id>                       Delete a boot entry\n", stdout);
    fputws(L"  /deletevalue <id> <option>         Delete an option\n", stdout);
    fputws(L"  /mirror <id> <device> [/d <text>]  Copy an entry and set its device\n", stdout);
    fputws(L"  /default <id>                      Set the default entry\n", stdout);
    fputws(L"  /displayorder <id> [addlast|addfirst|remove]\n", stdout);
    fputws(L"                                     Change the boot menu order\n", stdout);
    fputws(L"  /displayorder cleanup              Remove missing entries from the menu\n", stdout);
    fputws(L"  /timeout <seconds>                 Set the boot menu timeout\n", stdout);
    fputws(L"  /debug <id> on|off                 Enable or disable kernel debugging\n", stdout);
    fputws(L"  /dbgsettings [serial debugport:<n> baudrate:<n>]\n", stdout);
    fputws(L"                                     Show or set debugger settings\n", stdout);
    fputws(L"  /? or /help                        Show this help\n\n", stdout);
    fputws(L"Running BCDEDIT without arguments lists the boot entries.\n", stdout);
    fputws(L"Create types are osloader, ntldr, and bootmgr.\n", stdout);
    fputws(L"Identifiers may be a loader GUID, {default}, or {current}.\n", stdout);
    fputws(L"Device values are boot or partition=<volume>, for example partition=C:.\n", stdout);
    fputws(L"COM1 is debugport:1; COM2 is debugport:2.\n", stdout);
    fputws(L"Supported options include device, osdevice, path, systemroot, kernel,\n", stdout);
    fputws(L"hal, description, loadoptions, debug, sos, bootlog, testsigning,\n", stdout);
    fputws(L"nointegritychecks, numproc, safeboot, and bootmenupolicy.\n", stdout);
    fputws(L"Any other option with yes/no is stored as a custom load option.\n", stdout);
}

static BOOLEAN
ObjectExists(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId)
{
    WCHAR Path[128];
    HKEY Key;
    BOOLEAN Found;

    if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s%s", BCD_KEY_ROOT, ObjectId)))
        return FALSE;

    Found = RegOpenKeyExW(Store, Path, REG_OPTION_BACKUP_RESTORE, KEY_QUERY_VALUE, &Key) == ERROR_SUCCESS;
    if (Found)
        RegCloseKey(Key);
    return Found;
}

static BOOLEAN
IsObjectIdText(
    _In_ PCWSTR Text)
{
    SIZE_T Length = wcslen(Text);

    return Length == 38 && Text[0] == L'{' && Text[Length - 1] == L'}';
}

static BOOLEAN
GetObjectId(
    _In_ HKEY Store,
    _In_ PCWSTR Text,
    _Out_writes_z_(Chars) PWSTR ObjectId,
    _In_ ULONG Chars)
{
    BOOLEAN Found;

    if (_wcsicmp(Text, L"{default}") == 0 || _wcsicmp(Text, L"{current}") == 0)
        Found = BcdGetDefaultObjectId(Store, ObjectId, Chars);
    else
        Found = IsObjectIdText(Text) && SUCCEEDED(StringCchCopyW(ObjectId, Chars, Text));

    return Found && ObjectExists(Store, ObjectId);
}

static BOOLEAN
GetElementKey(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _In_ REGSAM Access,
    _Out_ PHKEY Key)
{
    WCHAR Path[128];

    if (FAILED(StringCchPrintfW(Path,
                                ARRAYSIZE(Path),
                                L"%s%s\\Elements\\%s",
                                BCD_KEY_ROOT,
                                ObjectId,
                                ElementId)))
    {
        return FALSE;
    }

    return RegOpenKeyExW(Store, Path, 0, Access, Key) == ERROR_SUCCESS;
}

static BOOLEAN
QueryElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _Out_writes_bytes_(BufferSize) BYTE *Buffer,
    _In_ DWORD BufferSize,
    _Out_ PDWORD Type,
    _Out_ PDWORD Size)
{
    HKEY Key;
    LSTATUS Status;

    if (!GetElementKey(Store, ObjectId, ElementId, KEY_QUERY_VALUE, &Key))
        return FALSE;

    *Size = BufferSize;
    Status = RegQueryValueExW(Key, L"Element", NULL, Type, Buffer, Size);
    RegCloseKey(Key);
    return Status == ERROR_SUCCESS;
}

static BOOLEAN
SetElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _In_ ULONG Type,
    _In_reads_bytes_(Size) const BYTE *Data,
    _In_ DWORD Size)
{
    WCHAR Path[128];
    HKEY Key;
    LSTATUS Status;

    if (FAILED(StringCchPrintfW(Path,
                                ARRAYSIZE(Path),
                                L"%s%s\\Elements\\%s",
                                BCD_KEY_ROOT,
                                ObjectId,
                                ElementId)))
    {
        return FALSE;
    }

    Status = RegCreateKeyExW(Store, Path, 0, NULL, REG_OPTION_BACKUP_RESTORE, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &Key, NULL);
    if (Status != ERROR_SUCCESS)
        return FALSE;

    Status = RegSetValueExW(Key, L"Element", 0, Type, Data, Size);
    RegCloseKey(Key);
    return Status == ERROR_SUCCESS;
}

static BOOLEAN
CreateKeyPath(
    _In_ HKEY Store,
    _In_ PCWSTR Path,
    _Out_ PHKEY Key)
{
    return RegCreateKeyExW(Store,
                           Path,
                           0,
                           NULL,
                           REG_OPTION_BACKUP_RESTORE,
                           KEY_ALL_ACCESS,
                           NULL,
                           Key,
                           NULL) == ERROR_SUCCESS;
}

static BOOLEAN
CopyRegistryTree(
    _In_ HKEY Source,
    _In_ HKEY Target)
{
    WCHAR Name[256];
    BYTE Data[4096];
    HKEY SourceChild, TargetChild;
    LSTATUS Status;
    DWORD Index;

    for (Index = 0; ; Index++)
    {
        DWORD Length = ARRAYSIZE(Name);
        DWORD Type, Size = sizeof(Data);

        Status = RegEnumValueW(Source, Index, Name, &Length, NULL, &Type, Data, &Size);
        if (Status == ERROR_NO_MORE_ITEMS)
            break;
        if (Status != ERROR_SUCCESS)
            return FALSE;
        if (RegSetValueExW(Target, Name, 0, Type, Data, Size) != ERROR_SUCCESS)
            return FALSE;
    }

    for (Index = 0; ; Index++)
    {
        DWORD Length = ARRAYSIZE(Name);

        Status = RegEnumKeyExW(Source, Index, Name, &Length, NULL, NULL, NULL, NULL);
        if (Status == ERROR_NO_MORE_ITEMS)
            break;
        if (Status != ERROR_SUCCESS)
            return FALSE;

        Status = RegOpenKeyExW(Source, Name, 0, KEY_READ, &SourceChild);
        if (Status != ERROR_SUCCESS)
            return FALSE;

        if (!CreateKeyPath(Target, Name, &TargetChild))
        {
            RegCloseKey(SourceChild);
            return FALSE;
        }

        Status = CopyRegistryTree(SourceChild, TargetChild) ? ERROR_SUCCESS : ERROR_INVALID_DATA;
        RegCloseKey(TargetChild);
        RegCloseKey(SourceChild);
        if (Status != ERROR_SUCCESS)
            return FALSE;
    }

    return TRUE;
}

static BOOLEAN
DeleteRegistryTree(
    _In_ HKEY Parent,
    _In_ PCWSTR Path)
{
    WCHAR Names[64][256];
    HKEY Key;
    DWORD Index, Count = 0;

    if (RegOpenKeyExW(Parent, Path, REG_OPTION_BACKUP_RESTORE, KEY_ALL_ACCESS, &Key) != ERROR_SUCCESS)
        return FALSE;

    for (Index = 0; Count < ARRAYSIZE(Names); Index++)
    {
        DWORD Length = ARRAYSIZE(Names[0]);

        if (RegEnumKeyExW(Key, Index, Names[Count], &Length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        Count++;
    }

    for (Index = 0; Index < Count; Index++)
    {
        if (!DeleteRegistryTree(Key, Names[Index]))
        {
            RegCloseKey(Key);
            return FALSE;
        }
    }
    RegCloseKey(Key);

    return RegDeleteKeyW(Parent, Path) == ERROR_SUCCESS;
}

static BOOLEAN
QueryListElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _Out_writes_(MaxCount * IdChars) PWSTR Ids,
    _In_ ULONG MaxCount,
    _In_ ULONG IdChars,
    _Out_ PULONG Count)
{
    WCHAR Data[BCD_LIST_CHARS];
    DWORD Type, Size = sizeof(Data);
    ULONG Chars, i, j;

    *Count = 0;
    if (!QueryElement(Store, ObjectId, ElementId, (BYTE *)Data, sizeof(Data), &Type, &Size) ||
        Type != REG_MULTI_SZ)
    {
        return FALSE;
    }

    Chars = Size / sizeof(WCHAR);
    for (i = 0; i < Chars && Data[i] != UNICODE_NULL; )
    {
        j = i;
        while (j < Chars && Data[j] != UNICODE_NULL)
            j++;
        if (j == Chars || j == i || j - i >= IdChars || *Count >= MaxCount)
            return FALSE;

        CopyMemory(Ids + *Count * IdChars, &Data[i], (j - i + 1) * sizeof(WCHAR));
        (*Count)++;
        i = j + 1;
    }

    return TRUE;
}

static BOOLEAN
WriteListElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _In_reads_(Count * IdChars) PWSTR Ids,
    _In_ ULONG Count,
    _In_ ULONG IdChars)
{
    WCHAR Data[BCD_LIST_CHARS];
    PWSTR Write = Data;
    ULONG Remaining = ARRAYSIZE(Data);
    ULONG i, Length;

    for (i = 0; i < Count; i++)
    {
        Length = (ULONG)wcslen(Ids + i * IdChars);
        if (Length == 0 || Length >= IdChars || Length + 2 > Remaining)
            return FALSE;

        CopyMemory(Write, Ids + i * IdChars, Length * sizeof(WCHAR));
        Write += Length;
        Remaining -= Length;
        *Write++ = UNICODE_NULL;
        Remaining--;
    }

    if (Remaining == 0)
        return FALSE;
    *Write++ = UNICODE_NULL;

    return SetElement(Store,
                      ObjectId,
                      ElementId,
                      REG_MULTI_SZ,
                      (const BYTE *)Data,
                      (DWORD)((Write - Data) * sizeof(WCHAR)));
}

static BOOLEAN
SetObjectType(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ DWORD Type)
{
    WCHAR Path[128];
    HKEY Key;
    LSTATUS Status;

    if (FAILED(StringCchPrintfW(Path,
                                ARRAYSIZE(Path),
                                L"%s%s\\Description",
                                BCD_KEY_ROOT,
                                ObjectId)))
    {
        return FALSE;
    }

    if (!CreateKeyPath(Store, Path, &Key))
        return FALSE;

    Status = RegSetValueExW(Key, L"Type", 0, REG_DWORD, (const BYTE *)&Type, sizeof(Type));
    RegCloseKey(Key);
    return Status == ERROR_SUCCESS;
}

static BOOLEAN
NewObjectId(
    _Out_writes_z_(Chars) PWSTR ObjectId,
    _In_ ULONG Chars)
{
    GUID Guid;

    return SUCCEEDED(CoCreateGuid(&Guid)) && StringFromGUID2(&Guid, ObjectId, (int)Chars) > 0;
}

static const BCD_OPTION *
FindOption(
    _In_ PCWSTR Name,
    _In_reads_(Count) const BCD_OPTION *Options,
    _In_ ULONG Count)
{
    ULONG i;

    for (i = 0; i < Count; i++)
    {
        if (_wcsicmp(Name, Options[i].Name) == 0)
            return &Options[i];
    }

    return NULL;
}

static BOOLEAN
SetStringOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ const BCD_OPTION *Option,
    _In_ PCWSTR Value)
{
    SIZE_T Chars = wcslen(Value) + 1;

    if (Chars > MAXDWORD / sizeof(WCHAR))
        return FALSE;

    return SetElement(Store,
                      ObjectId,
                      Option->Element,
                      Option->Type,
                      (const BYTE *)Value,
                      (DWORD)(Chars * sizeof(WCHAR)));
}

static BOOLEAN
SetBooleanOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ const BCD_OPTION *Option,
    _In_ BOOLEAN Value)
{
    BYTE Data[8] = {0};

    Data[0] = Value ? 1 : 0;
    return SetElement(Store, ObjectId, Option->Element, REG_BINARY, Data, sizeof(Data));
}

static BOOLEAN
SetDeviceOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _In_ PCWSTR Value)
{
    WCHAR PartitionPath[MAX_PATH];
    BYTE Device[BCD_PARTITION_DEVICE_SIZE] = {0};
    DWORD Type = BCD_BOOT_DEVICE_TYPE;
    DWORD Size = BCD_PARTITION_DEVICE_SIZE;
    DWORD Local = 0;

    if (_wcsicmp(Value, L"boot") != 0)
    {
        if (_wcsnicmp(Value, L"partition=", 10) != 0 ||
            FAILED(StringCchPrintfW(PartitionPath,
                                    ARRAYSIZE(PartitionPath),
                                    L"%s\\",
                                    Value + 10)) ||
            !BcdBuildPartitionDevice(PartitionPath, Device))
        {
            return FALSE;
        }
    }
    else
    {
        CopyMemory(Device, &Type, sizeof(Type));
        CopyMemory(Device + 8, &Size, sizeof(Size));
        CopyMemory(Device + 0x20, &Local, sizeof(Local));
    }

    return BcdSetElementDevice(Store, ObjectId, ElementId, Device);
}

static BOOLEAN
SetNumericOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR Option,
    _In_ PCWSTR Value)
{
    WCHAR *End;
    ULONGLONG Number;
    BYTE Data[8] = {0};

    if (_wcsicmp(Option, L"numproc") == 0)
    {
        Number = _wcstoui64(Value, &End, 0);
        if (End == Value || *End != UNICODE_NULL || Number == 0 || Number > MAXDWORD)
            return FALSE;

        CopyMemory(Data, &Number, sizeof(Number));
        return SetElement(Store, ObjectId, L"25000061", REG_BINARY, Data, sizeof(Data));
    }

    if (_wcsicmp(Option, L"safeboot") == 0)
    {
        if (_wcsicmp(Value, L"minimal") == 0)
            Number = 0;
        else if (_wcsicmp(Value, L"network") == 0)
            Number = 1;
        else if (_wcsicmp(Value, L"dsrepair") == 0)
            Number = 2;
        else
            return FALSE;

        CopyMemory(Data, &Number, sizeof(Number));
        return SetElement(Store, ObjectId, L"25000080", REG_BINARY, Data, sizeof(Data));
    }

    if (_wcsicmp(Option, L"bootmenupolicy") == 0)
    {
        if (_wcsicmp(Value, L"standard") == 0)
            Number = 0;
        else if (_wcsicmp(Value, L"legacy") == 0)
            Number = 1;
        else
            return FALSE;

        CopyMemory(Data, &Number, sizeof(Number));
        return SetElement(Store, ObjectId, L"250000c2", REG_BINARY, Data, sizeof(Data));
    }

    return FALSE;
}

static BOOLEAN
NormalizeCustomOptionName(
    _In_ PCWSTR Name,
    _Out_writes_z_(Chars) PWSTR Normalized,
    _In_ ULONG Chars)
{
    ULONG i;

    if (!Name[0] || wcslen(Name) >= Chars)
        return FALSE;

    for (i = 0; Name[i] != UNICODE_NULL; ++i)
    {
        WCHAR Character = Name[i];
        if (Character >= L'a' && Character <= L'z')
            Character -= L'a' - L'A';
        if (!((Character >= L'A' && Character <= L'Z') ||
              (Character >= L'0' && Character <= L'9') ||
              Character == L'_'))
        {
            return FALSE;
        }
        Normalized[i] = Character;
    }
    Normalized[i] = UNICODE_NULL;
    return TRUE;
}

static VOID
RemoveLoadOptionsToken(
    _Inout_ PWSTR Options,
    _In_ PCWSTR Name)
{
    PWSTR Read = Options, Write = Options;
    ULONG NameLength = (ULONG)wcslen(Name);

    while (*Read != UNICODE_NULL)
    {
        PWSTR Start, End;

        while (*Read == L' ')
            ++Read;
        if (!*Read)
            break;

        Start = Read;
        while (*Read != UNICODE_NULL && *Read != L' ')
            ++Read;
        End = Read;

        if ((ULONG)(End - Start) >= NameLength &&
            _wcsnicmp(Start, Name, NameLength) == 0 &&
            ((ULONG)(End - Start) == NameLength || Start[NameLength] == L'='))
        {
            continue;
        }

        if (Write > Options)
            *Write++ = L' ';
        while (Start < End)
            *Write++ = *Start++;
    }
    *Write = UNICODE_NULL;
}

static VOID
PrintParameterFailure(
    _In_ PCWSTR Reason)
{
    wprintf(L"The parameter wasn't successfully added. %ls\n", Reason);
    MessagePrinted = TRUE;
}

static BOOLEAN
SetCustomOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR OptionName,
    _In_ PCWSTR Value)
{
    WCHAR Name[64];
    WCHAR Options[4096];
    DWORD Type, Size;
    BOOLEAN Enable, Written;

    if (_wcsicmp(Value, L"yes") == 0 || _wcsicmp(Value, L"on") == 0)
        Enable = TRUE;
    else if (_wcsicmp(Value, L"no") == 0 || _wcsicmp(Value, L"off") == 0)
        Enable = FALSE;
    else
    {
        PrintParameterFailure(L"The value must be yes or no.");
        return FALSE;
    }

    if (!NormalizeCustomOptionName(OptionName, Name, ARRAYSIZE(Name)))
    {
        PrintParameterFailure(L"The parameter name is not valid.");
        return FALSE;
    }

    Size = sizeof(Options);
    if (QueryElement(Store, ObjectId, L"12000030", (BYTE *)Options, Size, &Type, &Size))
    {
        if (Type != REG_SZ || Size < sizeof(WCHAR) || Size > sizeof(Options))
        {
            PrintParameterFailure(L"The existing BCD load options could not be read.");
            return FALSE;
        }
        Options[Size / sizeof(WCHAR) - 1] = UNICODE_NULL;
    }
    else
    {
        Options[0] = UNICODE_NULL;
    }

    RemoveLoadOptionsToken(Options, Name);
    if (Enable &&
        (FAILED(StringCchCatW(Options, ARRAYSIZE(Options), L" ")) ||
         FAILED(StringCchCatW(Options, ARRAYSIZE(Options), Name))))
    {
        PrintParameterFailure(L"The BCD load options are too long.");
        return FALSE;
    }

    Written = SetElement(Store,
                         ObjectId,
                         L"12000030",
                         REG_SZ,
                         (const BYTE *)Options,
                         (DWORD)((wcslen(Options) + 1) * sizeof(WCHAR)));
    if (!Written)
    {
        WCHAR Reason[128];
        StringCchPrintfW(Reason, ARRAYSIZE(Reason),
                         L"The BCD store could not be updated (status %lu).",
                         GetLastError());
        PrintParameterFailure(Reason);
        return FALSE;
    }

    wprintf(L"The parameter has been successfully set!\n");
    MessagePrinted = TRUE;
    return TRUE;
}

static BOOLEAN
IsYesNoValue(
    _In_ PCWSTR Value)
{
    return _wcsicmp(Value, L"yes") == 0 ||
           _wcsicmp(Value, L"no") == 0 ||
           _wcsicmp(Value, L"on") == 0 ||
           _wcsicmp(Value, L"off") == 0;
}

static BOOLEAN
SetOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR OptionName,
    _In_ PCWSTR Value)
{
    const BCD_OPTION *Option;

    if (_wcsicmp(OptionName, L"device") == 0)
        return SetDeviceOption(Store, ObjectId, L"11000001", Value);
    if (_wcsicmp(OptionName, L"osdevice") == 0)
        return SetDeviceOption(Store, ObjectId, L"21000001", Value);

    Option = FindOption(OptionName, BcdStringOptions, RTL_NUMBER_OF(BcdStringOptions));
    if (Option)
        return SetStringOption(Store, ObjectId, Option, Value);

    Option = FindOption(OptionName, BcdBooleanOptions, RTL_NUMBER_OF(BcdBooleanOptions));
    if (Option)
    {
        if (_wcsicmp(Value, L"on") == 0 || _wcsicmp(Value, L"yes") == 0)
            return SetBooleanOption(Store, ObjectId, Option, TRUE);
        if (_wcsicmp(Value, L"off") == 0 || _wcsicmp(Value, L"no") == 0)
            return SetBooleanOption(Store, ObjectId, Option, FALSE);
        return FALSE;
    }

    if (SetNumericOption(Store, ObjectId, OptionName, Value))
        return TRUE;

    if (!IsYesNoValue(Value))
        return FALSE;

    return SetCustomOption(Store, ObjectId, OptionName, Value);
}

static BOOLEAN
DeleteCustomOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR OptionName)
{
    WCHAR Name[64];
    WCHAR Options[4096];
    DWORD Type, Size;

    if (!NormalizeCustomOptionName(OptionName, Name, ARRAYSIZE(Name)))
        return FALSE;

    Size = sizeof(Options);
    if (QueryElement(Store, ObjectId, L"12000030", (BYTE *)Options, Size, &Type, &Size))
    {
        if (Type != REG_SZ || Size < sizeof(WCHAR) || Size > sizeof(Options))
            return FALSE;
        Options[Size / sizeof(WCHAR) - 1] = UNICODE_NULL;
    }
    else
    {
        Options[0] = UNICODE_NULL;
    }

    RemoveLoadOptionsToken(Options, Name);
    return SetElement(Store,
                      ObjectId,
                      L"12000030",
                      REG_SZ,
                      (const BYTE *)Options,
                      (DWORD)((wcslen(Options) + 1) * sizeof(WCHAR)));
}

static BOOLEAN
DeleteOption(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR OptionName)
{
    PCWSTR ElementId = NULL;
    const BCD_OPTION *Option;
    HKEY Key;
    LSTATUS Status;

    if (_wcsicmp(OptionName, L"device") == 0)
        ElementId = L"11000001";
    else if (_wcsicmp(OptionName, L"osdevice") == 0)
        ElementId = L"21000001";
    else if (_wcsicmp(OptionName, L"numproc") == 0)
        ElementId = L"25000061";
    else if (_wcsicmp(OptionName, L"safeboot") == 0)
        ElementId = L"25000080";
    else if (_wcsicmp(OptionName, L"bootmenupolicy") == 0)
        ElementId = L"250000c2";
    else if ((Option = FindOption(OptionName, BcdStringOptions, RTL_NUMBER_OF(BcdStringOptions))) != NULL)
        ElementId = Option->Element;
    else if ((Option = FindOption(OptionName, BcdBooleanOptions, RTL_NUMBER_OF(BcdBooleanOptions))) != NULL)
        ElementId = Option->Element;

    if (!ElementId)
        return DeleteCustomOption(Store, ObjectId, OptionName);

    if (!GetElementKey(Store, ObjectId, ElementId, KEY_SET_VALUE, &Key))
        return FALSE;

    Status = RegDeleteValueW(Key, L"Element");
    RegCloseKey(Key);
    return Status == ERROR_SUCCESS;
}

static BOOLEAN
SetIntegerElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _In_ ULONGLONG Value)
{
    return SetElement(Store,
                      ObjectId,
                      ElementId,
                      REG_BINARY,
                      (const BYTE *)&Value,
                      sizeof(Value));
}

static BOOLEAN
QueryIntegerElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR ElementId,
    _Out_ PULONGLONG Value)
{
    BYTE Data[sizeof(*Value)];
    DWORD Type, Size;

    if (!QueryElement(Store, ObjectId, ElementId, Data, sizeof(Data), &Type, &Size) ||
        Type != REG_BINARY ||
        Size != sizeof(Data))
    {
        return FALSE;
    }

    CopyMemory(Value, Data, sizeof(Data));
    return TRUE;
}

static BOOLEAN
PrintIntegerElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR Name,
    _In_ PCWSTR ElementId)
{
    ULONGLONG Value;

    if (!QueryIntegerElement(Store, ObjectId, ElementId, &Value))
        return FALSE;

    wprintf(L"  %-20ls %I64u\n", Name, Value);
    return TRUE;
}

static BOOLEAN
PrintBooleanElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR Name,
    _In_ PCWSTR ElementId)
{
    BYTE Data[8];
    DWORD Type, Size;

    if (!QueryElement(Store, ObjectId, ElementId, Data, sizeof(Data), &Type, &Size) ||
        Type != REG_BINARY ||
        Size == 0)
    {
        return FALSE;
    }

    wprintf(L"  %-20ls %ls\n", Name, Data[0] ? L"Yes" : L"No");
    return TRUE;
}

static BOOLEAN
ParseInteger(
    _In_ PCWSTR Text,
    _Out_ PULONGLONG Value)
{
    WCHAR *End;

    *Value = _wcstoui64(Text, &End, 10);
    return End != Text && *End == UNICODE_NULL;
}

static BOOLEAN
PrintDebugSettings(
    _In_ HKEY Store)
{
    ULONGLONG Type, Port, BaudRate;

    if (!QueryIntegerElement(Store, BCD_DEBUG_SETTINGS_OBJECT, L"15000011", &Type) ||
        !QueryIntegerElement(Store, BCD_DEBUG_SETTINGS_OBJECT, L"15000013", &Port) ||
        !QueryIntegerElement(Store, BCD_DEBUG_SETTINGS_OBJECT, L"15000014", &BaudRate))
    {
        fputws(L"Debugger settings are incomplete.\n", stderr);
        return FALSE;
    }

    if (Type == 0)
        wprintf(L"serial debugport:%I64u baudrate:%I64u\n", Port, BaudRate);
    else
        wprintf(L"debugtype %I64u debugport:%I64u baudrate:%I64u\n", Type, Port, BaudRate);
    return TRUE;
}

static BOOLEAN
SetDebugSettings(
    _In_ HKEY Store,
    _In_ int ArgumentCount,
    _In_reads_(ArgumentCount) PCWSTR Arguments[])
{
    ULONGLONG Port = 0, BaudRate = 0;
    BOOLEAN HavePort = FALSE, HaveBaudRate = FALSE;
    int i;

    if (ArgumentCount != 3 || _wcsicmp(Arguments[0], L"serial") != 0)
        return FALSE;

    for (i = 1; i < ArgumentCount; i++)
    {
        if (_wcsnicmp(Arguments[i], L"debugport:", 10) == 0)
        {
            if (HavePort || !ParseInteger(Arguments[i] + 10, &Port) || Port < 1 || Port > 4)
                return FALSE;
            HavePort = TRUE;
        }
        else if (_wcsnicmp(Arguments[i], L"baudrate:", 9) == 0)
        {
            if (HaveBaudRate || !ParseInteger(Arguments[i] + 9, &BaudRate) ||
                (BaudRate != 9600 && BaudRate != 19200 && BaudRate != 38400 &&
                 BaudRate != 57600 && BaudRate != 115200))
            {
                return FALSE;
            }
            HaveBaudRate = TRUE;
        }
        else
        {
            return FALSE;
        }
    }

    return HavePort && HaveBaudRate &&
           SetIntegerElement(Store, BCD_DEBUG_SETTINGS_OBJECT, L"15000013", Port) &&
           SetIntegerElement(Store, BCD_DEBUG_SETTINGS_OBJECT, L"15000014", BaudRate) &&
           SetIntegerElement(Store, BCD_DEBUG_SETTINGS_OBJECT, L"15000011", 0);
}

static BOOLEAN
PrintStringElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR Name,
    _In_ PCWSTR ElementId)
{
    BYTE Data[1024];
    DWORD Type, Size;

    if (!QueryElement(Store, ObjectId, ElementId, Data, sizeof(Data), &Type, &Size) ||
        Type != REG_SZ ||
        Size < sizeof(WCHAR) ||
        Size % sizeof(WCHAR) != 0)
    {
        return FALSE;
    }

    wprintf(L"  %-20ls %.*ls\n",
            Name,
            (int)(Size / sizeof(WCHAR)),
            (PCWSTR)Data);
    return TRUE;
}

static VOID
PrintDeviceElement(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ PCWSTR Name,
    _In_ PCWSTR ElementId)
{
    BYTE Data[BCD_ELEMENT_HEADER_SIZE + BCD_PARTITION_DEVICE_SIZE];
    DWORD Type, Size;
    DWORD DeviceType;

    if (!QueryElement(Store, ObjectId, ElementId, Data, sizeof(Data), &Type, &Size) ||
        Type != REG_BINARY ||
        Size < sizeof(Data))
    {
        return;
    }

    CopyMemory(&DeviceType, Data + BCD_ELEMENT_HEADER_SIZE, sizeof(DeviceType));
    if (DeviceType == BCD_BOOT_DEVICE_TYPE)
    {
        wprintf(L"  %-20ls boot\n", Name);
    }
    else if (DeviceType == 6)
    {
        DWORD Style;
        CopyMemory(&Style, Data + BCD_ELEMENT_HEADER_SIZE + 0x24, sizeof(Style));
        if (Style == 0)
        {
            GUID Partition;
            CopyMemory(&Partition, Data + BCD_ELEMENT_HEADER_SIZE + 0x10, sizeof(Partition));
            wprintf(L"  %-20ls partition={%08lx-%04x-%04x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x}\n",
                    Name,
                    Partition.Data1,
                    Partition.Data2,
                    Partition.Data3,
                    Partition.Data4[0],
                    Partition.Data4[1],
                    Partition.Data4[2],
                    Partition.Data4[3],
                    Partition.Data4[4],
                    Partition.Data4[5],
                    Partition.Data4[6],
                    Partition.Data4[7]);
        }
        else
        {
            ULONGLONG Offset;
            DWORD Signature;
            CopyMemory(&Offset, Data + BCD_ELEMENT_HEADER_SIZE + 0x10, sizeof(Offset));
            CopyMemory(&Signature, Data + BCD_ELEMENT_HEADER_SIZE + 0x28, sizeof(Signature));
            wprintf(L"  %-20ls partition=MBR:%08lx:%I64u\n", Name, Signature, Offset);
        }
    }
}

static VOID
EnumObject(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId)
{
    wprintf(L"\n%ls\n", ObjectId);
    PrintStringElement(Store, ObjectId, L"description", L"12000004");
    PrintDeviceElement(Store, ObjectId, L"device", L"11000001");
    PrintStringElement(Store, ObjectId, L"path", L"12000002");
    PrintDeviceElement(Store, ObjectId, L"osdevice", L"21000001");
    PrintStringElement(Store, ObjectId, L"systemroot", L"22000002");
    PrintStringElement(Store, ObjectId, L"kernel", L"22000011");
    PrintStringElement(Store, ObjectId, L"hal", L"22000012");
    PrintStringElement(Store, ObjectId, L"loadoptions", L"12000030");
    PrintBooleanElement(Store, ObjectId, L"debug", L"260000a0");
    if (_wcsicmp(ObjectId, BCD_DEBUG_SETTINGS_OBJECT) == 0)
    {
        PrintIntegerElement(Store, ObjectId, L"debugtype", L"15000011");
        PrintIntegerElement(Store, ObjectId, L"debugport", L"15000013");
        PrintIntegerElement(Store, ObjectId, L"baudrate", L"15000014");
    }
}

static BOOLEAN
EnumEntries(
    _In_ HKEY Store,
    _In_opt_ PCWSTR RequestedId)
{
    WCHAR ObjectId[64];
    WCHAR Path[160];
    WCHAR Ids[4096 / sizeof(WCHAR)];
    DWORD Type, Size = sizeof(Ids);
    HKEY Key;
    LSTATUS Status;
    ULONG i, Count = 0;

    if (RequestedId)
    {
        if (!GetObjectId(Store, RequestedId, ObjectId, ARRAYSIZE(ObjectId)))
            return FALSE;
        EnumObject(Store, ObjectId);
        return TRUE;
    }

    if (FAILED(StringCchPrintfW(Path,
                                ARRAYSIZE(Path),
                                L"%s{9dea862c-5cdd-4e70-acc1-f32b344d4795}\\Elements\\24000001",
                                BCD_KEY_ROOT)) ||
        RegOpenKeyExW(Store, Path, 0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
    {
        return FALSE;
    }

    Status = RegQueryValueExW(Key, L"Element", NULL, &Type, (BYTE *)Ids, &Size);
    RegCloseKey(Key);
    if (Status != ERROR_SUCCESS || Type != REG_MULTI_SZ || Size < 2 * sizeof(WCHAR))
        return FALSE;

    for (i = 0; i < Size / sizeof(WCHAR) && Ids[i] != UNICODE_NULL; )
    {
        ULONG j = i;
        while (j < Size / sizeof(WCHAR) && Ids[j] != UNICODE_NULL)
            j++;
        if (j == Size / sizeof(WCHAR) || j == i ||
            !SUCCEEDED(StringCchCopyNW(ObjectId, ARRAYSIZE(ObjectId), &Ids[i], j - i)))
        {
            return FALSE;
        }
        EnumObject(Store, ObjectId);
        Count++;
        i = j + 1;
    }

    return Count != 0;
}

static BOOLEAN
AppendDisplayOrder(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId,
    _In_ BOOLEAN First)
{
    WCHAR Ids[BCD_MAX_IDS][BCD_ID_CHARS];
    ULONG Count, i;

    if (!QueryListElement(Store,
                          BCD_BOOT_MANAGER_OBJECT,
                          BCD_DISPLAY_ORDER_ELEMENT,
                          (PWSTR)Ids,
                          BCD_MAX_IDS,
                          BCD_ID_CHARS,
                          &Count))
    {
        Count = 0;
    }

    for (i = 0; i < Count; i++)
    {
        if (_wcsicmp(Ids[i], ObjectId) == 0)
            return TRUE;
    }
    if (Count >= BCD_MAX_IDS)
        return FALSE;

    if (First)
    {
        for (i = Count; i > 0; i--)
            CopyMemory(Ids[i], Ids[i - 1], BCD_ID_CHARS * sizeof(WCHAR));
        CopyMemory(Ids[0], ObjectId, (wcslen(ObjectId) + 1) * sizeof(WCHAR));
        Count++;
    }
    else
    {
        CopyMemory(Ids[Count], ObjectId, (wcslen(ObjectId) + 1) * sizeof(WCHAR));
        Count++;
    }

    return WriteListElement(Store,
                            BCD_BOOT_MANAGER_OBJECT,
                            BCD_DISPLAY_ORDER_ELEMENT,
                            (PWSTR)Ids,
                            Count,
                            BCD_ID_CHARS);
}

static BOOLEAN
RemoveDisplayOrder(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId)
{
    WCHAR Ids[BCD_MAX_IDS][BCD_ID_CHARS];
    ULONG Count, i, Found = 0;

    if (!QueryListElement(Store,
                          BCD_BOOT_MANAGER_OBJECT,
                          BCD_DISPLAY_ORDER_ELEMENT,
                          (PWSTR)Ids,
                          BCD_MAX_IDS,
                          BCD_ID_CHARS,
                          &Count))
    {
        return TRUE;
    }

    for (i = 0; i < Count; i++)
    {
        if (_wcsicmp(Ids[i], ObjectId) == 0)
        {
            Found = 1;
            continue;
        }
        if (Found)
            CopyMemory(Ids[i - 1], Ids[i], BCD_ID_CHARS * sizeof(WCHAR));
    }
    if (!Found)
        return TRUE;

    return WriteListElement(Store,
                            BCD_BOOT_MANAGER_OBJECT,
                            BCD_DISPLAY_ORDER_ELEMENT,
                            (PWSTR)Ids,
                            Count - 1,
                            BCD_ID_CHARS);
}

static BOOLEAN
CleanupDisplayOrder(
    _In_ HKEY Store)
{
    WCHAR Ids[BCD_MAX_IDS][BCD_ID_CHARS];
    ULONG Count, i, Kept = 0;
    BOOLEAN Changed = FALSE;

    if (!QueryListElement(Store,
                          BCD_BOOT_MANAGER_OBJECT,
                          BCD_DISPLAY_ORDER_ELEMENT,
                          (PWSTR)Ids,
                          BCD_MAX_IDS,
                          BCD_ID_CHARS,
                          &Count))
    {
        return TRUE;
    }

    for (i = 0; i < Count; i++)
    {
        if (ObjectExists(Store, Ids[i]))
        {
            if (Kept != i)
                CopyMemory(Ids[Kept], Ids[i], BCD_ID_CHARS * sizeof(WCHAR));
            Kept++;
        }
        else
        {
            Changed = TRUE;
        }
    }

    if (!Changed)
        return TRUE;

    return WriteListElement(Store,
                            BCD_BOOT_MANAGER_OBJECT,
                            BCD_DISPLAY_ORDER_ELEMENT,
                            (PWSTR)Ids,
                            Kept,
                            BCD_ID_CHARS);
}

static BOOLEAN
CopyObject(
    _In_ HKEY Store,
    _In_ PCWSTR SourceId,
    _In_opt_ PCWSTR Description,
    _Out_writes_z_(Chars) PWSTR NewId,
    _In_ ULONG Chars)
{
    WCHAR SourcePath[128], TargetPath[128];
    HKEY Source, Target;
    BOOLEAN Success = FALSE;

    if (!NewObjectId(NewId, Chars) ||
        FAILED(StringCchPrintfW(SourcePath, ARRAYSIZE(SourcePath), L"%s%s", BCD_KEY_ROOT, SourceId)) ||
        FAILED(StringCchPrintfW(TargetPath, ARRAYSIZE(TargetPath), L"%s%s", BCD_KEY_ROOT, NewId)))
    {
        return FALSE;
    }

    if (RegOpenKeyExW(Store, SourcePath, REG_OPTION_BACKUP_RESTORE, KEY_READ, &Source) != ERROR_SUCCESS)
        return FALSE;

    if (!CreateKeyPath(Store, TargetPath, &Target))
    {
        RegCloseKey(Source);
        return FALSE;
    }

    Success = CopyRegistryTree(Source, Target);
    RegCloseKey(Target);
    RegCloseKey(Source);
    if (!Success)
    {
        DeleteRegistryTree(Store, TargetPath);
        return FALSE;
    }

    if (Description &&
        !SetElement(Store,
                    NewId,
                    BCD_DESCRIPTION_ELEMENT,
                    REG_SZ,
                    (const BYTE *)Description,
                    (DWORD)((wcslen(Description) + 1) * sizeof(WCHAR))))
    {
        DeleteRegistryTree(Store, TargetPath);
        return FALSE;
    }

    return TRUE;
}

static BOOLEAN
CreateObject(
    _In_ HKEY Store,
    _In_ PCWSTR TypeName,
    _In_opt_ PCWSTR Description,
    _Out_writes_z_(Chars) PWSTR NewId,
    _In_ ULONG Chars)
{
    WCHAR TemplateId[64], TargetPath[128];
    HKEY Source, Target;
    PCWSTR DefaultDescription;
    DWORD Type;
    BOOLEAN CopyTemplate = FALSE, Success;

    if (_wcsicmp(TypeName, L"osloader") == 0 ||
        _wcsicmp(TypeName, L"winload") == 0 ||
        _wcsicmp(TypeName, L"{winload}") == 0)
    {
        Type = BCD_OBJECT_TYPE_OSLOADER;
        DefaultDescription = L"LiberNT";
        CopyTemplate = BcdGetDefaultObjectId(Store, TemplateId, ARRAYSIZE(TemplateId)) &&
                       ObjectExists(Store, TemplateId);
    }
    else if (_wcsicmp(TypeName, L"ntldr") == 0 ||
             _wcsicmp(TypeName, L"legacy") == 0 ||
             _wcsicmp(TypeName, L"{ntldr}") == 0)
    {
        Type = BCD_OBJECT_TYPE_NTLDR;
        DefaultDescription = L"Legacy OS Loader";
    }
    else if (_wcsicmp(TypeName, L"bootmgr") == 0 ||
             _wcsicmp(TypeName, L"{bootmgr}") == 0)
    {
        Type = BCD_OBJECT_TYPE_BOOTMGR;
        DefaultDescription = L"LiberNT Boot Manager";
    }
    else
    {
        return FALSE;
    }

    if (!NewObjectId(NewId, Chars) ||
        FAILED(StringCchPrintfW(TargetPath, ARRAYSIZE(TargetPath), L"%s%s", BCD_KEY_ROOT, NewId)))
    {
        return FALSE;
    }

    if (!CreateKeyPath(Store, TargetPath, &Target))
        return FALSE;
    RegCloseKey(Target);

    if (CopyTemplate)
    {
        WCHAR SourcePath[128];

        if (FAILED(StringCchPrintfW(SourcePath, ARRAYSIZE(SourcePath), L"%s%s", BCD_KEY_ROOT, TemplateId)) ||
            RegOpenKeyExW(Store, SourcePath, REG_OPTION_BACKUP_RESTORE, KEY_READ, &Source) != ERROR_SUCCESS)
        {
            DeleteRegistryTree(Store, TargetPath);
            return FALSE;
        }

        if (!CreateKeyPath(Store, TargetPath, &Target))
        {
            RegCloseKey(Source);
            DeleteRegistryTree(Store, TargetPath);
            return FALSE;
        }

        Success = CopyRegistryTree(Source, Target);
        RegCloseKey(Target);
        RegCloseKey(Source);
        if (!Success)
        {
            DeleteRegistryTree(Store, TargetPath);
            return FALSE;
        }
    }

    Description = Description ? Description : DefaultDescription;
    Success = SetObjectType(Store, NewId, Type) &&
              SetElement(Store,
                         NewId,
                         BCD_DESCRIPTION_ELEMENT,
                         REG_SZ,
                         (const BYTE *)Description,
                         (DWORD)((wcslen(Description) + 1) * sizeof(WCHAR)));
    if (!Success)
    {
        DeleteRegistryTree(Store, TargetPath);
        return FALSE;
    }

    if (Type != BCD_OBJECT_TYPE_BOOTMGR && !AppendDisplayOrder(Store, NewId, FALSE))
    {
        DeleteRegistryTree(Store, TargetPath);
        return FALSE;
    }

    return TRUE;
}

static BOOLEAN
MirrorObject(
    _In_ HKEY Store,
    _In_ PCWSTR SourceId,
    _In_ PCWSTR Device,
    _In_opt_ PCWSTR Description,
    _Out_writes_z_(Chars) PWSTR NewId,
    _In_ ULONG Chars)
{
    WCHAR TargetPath[128];

    if (!CopyObject(Store, SourceId, Description, NewId, Chars))
        return FALSE;

    if (!SetDeviceOption(Store, NewId, L"11000001", Device) ||
        !SetDeviceOption(Store, NewId, L"21000001", Device) ||
        !AppendDisplayOrder(Store, NewId, FALSE))
    {
        if (SUCCEEDED(StringCchPrintfW(TargetPath,
                                       ARRAYSIZE(TargetPath),
                                       L"%s%s",
                                       BCD_KEY_ROOT,
                                       NewId)))
        {
            DeleteRegistryTree(Store, TargetPath);
        }
        return FALSE;
    }

    return TRUE;
}

static BOOLEAN
DeleteBcdObject(
    _In_ HKEY Store,
    _In_ PCWSTR ObjectId)
{
    WCHAR DefaultId[64], Ids[BCD_MAX_IDS][BCD_ID_CHARS], Path[128];
    ULONG Count;
    BOOLEAN IsDefault = FALSE;

    if (BcdGetDefaultObjectId(Store, DefaultId, ARRAYSIZE(DefaultId)) &&
        _wcsicmp(DefaultId, ObjectId) == 0)
    {
        IsDefault = TRUE;
    }

    if (!RemoveDisplayOrder(Store, ObjectId))
        return FALSE;

    if (IsDefault &&
        QueryListElement(Store,
                         BCD_BOOT_MANAGER_OBJECT,
                         BCD_DISPLAY_ORDER_ELEMENT,
                         (PWSTR)Ids,
                         BCD_MAX_IDS,
                         BCD_ID_CHARS,
                         &Count) &&
        Count > 0)
    {
        if (!SetElement(Store,
                        BCD_BOOT_MANAGER_OBJECT,
                        BCD_DEFAULT_ELEMENT,
                        REG_SZ,
                        (const BYTE *)Ids[0],
                        (DWORD)((wcslen(Ids[0]) + 1) * sizeof(WCHAR))))
        {
            return FALSE;
        }
    }

    if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s%s", BCD_KEY_ROOT, ObjectId)))
        return FALSE;

    return DeleteRegistryTree(Store, Path);
}

static BOOLEAN
ParseCreateArguments(
    _In_reads_(Count) PCWSTR Arguments[],
    _In_ int Count,
    _Out_writes_z_(Chars) PWSTR Type,
    _In_ ULONG Chars,
    _Out_opt_ PCWSTR *Description)
{
    int i;

    Type[0] = UNICODE_NULL;
    if (Description)
        *Description = NULL;

    for (i = 0; i < Count; i++)
    {
        if (_wcsicmp(Arguments[i], L"/d") == 0)
        {
            if (++i >= Count || Description == NULL || *Description != NULL)
                return FALSE;
            *Description = Arguments[i];
        }
        else if (_wcsicmp(Arguments[i], L"/application") == 0)
        {
            if (++i >= Count || Type[0] != UNICODE_NULL)
                return FALSE;
            if (FAILED(StringCchCopyW(Type, Chars, Arguments[i])))
                return FALSE;
        }
        else if (Arguments[i][0] == L'/')
        {
            return FALSE;
        }
        else
        {
            if (Type[0] != UNICODE_NULL)
                return FALSE;
            if (FAILED(StringCchCopyW(Type, Chars, Arguments[i])))
                return FALSE;
        }
    }

    return Type[0] != UNICODE_NULL;
}

static PCWSTR
ActionName(
    _In_ PCWSTR Text)
{
    return Text[0] == L'/' ? Text + 1 : Text;
}

int
wmain(
    _In_ int argc,
    _In_reads_(argc) WCHAR *argv[])
{
    PCWSTR StorePath = NULL;
    PCWSTR Arguments[16];
    PCWSTR Command, Description, Action;
    WCHAR ObjectId[64], CreatedId[64], Type[64];
    HKEY Store;
    BOOLEAN Success, Writable;
    ULONGLONG Timeout;
    int i, ArgumentCount = 0;

    MessagePrinted = FALSE;

    if (argc == 2 && (_wcsicmp(argv[1], L"/?") == 0 || _wcsicmp(argv[1], L"/help") == 0))
    {
        PrintUsage();
        return ERROR_SUCCESS;
    }

    for (i = 1; i < argc; i++)
    {
        if (_wcsicmp(argv[i], L"/store") == 0 && i + 1 < argc)
            StorePath = argv[++i];
        else
        {
            if (ArgumentCount == RTL_NUMBER_OF(Arguments))
            {
                PrintUsage();
                return ERROR_INVALID_PARAMETER;
            }
            Arguments[ArgumentCount++] = argv[i];
        }
    }

    if (ArgumentCount == 0)
        Arguments[ArgumentCount++] = L"/enum";

    Command = Arguments[0];
    Writable = _wcsicmp(Command, L"/set") == 0 ||
               _wcsicmp(Command, L"/copy") == 0 ||
               _wcsicmp(Command, L"/create") == 0 ||
               _wcsicmp(Command, L"/delete") == 0 ||
               _wcsicmp(Command, L"/deletevalue") == 0 ||
               _wcsicmp(Command, L"/mirror") == 0 ||
               _wcsicmp(Command, L"/default") == 0 ||
               _wcsicmp(Command, L"/displayorder") == 0 ||
               _wcsicmp(Command, L"/timeout") == 0 ||
               _wcsicmp(Command, L"/debug") == 0 ||
               (_wcsicmp(Command, L"/dbgsettings") == 0 && ArgumentCount > 1);
    if (!(StorePath ? BcdOpenStoreFile(StorePath, Writable, &Store)
                    : BcdOpenSystemStore(Writable, &Store)))
    {
        fputws(StorePath ? L"Failure: could not open the requested BCD store.\n"
                         : L"Failure: cannot access system BCD store; run elevated or use /store <file>.\n",
               stderr);
        return ERROR_FILE_NOT_FOUND;
    }

    if (_wcsicmp(Command, L"/enum") == 0)
    {
        Success = ArgumentCount <= 2 &&
                  EnumEntries(Store, ArgumentCount == 2 ? Arguments[1] : NULL);
    }
    else if (_wcsicmp(Command, L"/set") == 0 && ArgumentCount == 4 &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Success = SetOption(Store, ObjectId, Arguments[2], Arguments[3]);
    }
    else if (_wcsicmp(Command, L"/copy") == 0 &&
             (ArgumentCount == 2 ||
              (ArgumentCount == 4 && _wcsicmp(Arguments[2], L"/d") == 0)) &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Description = ArgumentCount == 4 ? Arguments[3] : NULL;
        Success = CopyObject(Store, ObjectId, Description, CreatedId, ARRAYSIZE(CreatedId)) &&
                  AppendDisplayOrder(Store, CreatedId, FALSE);
        if (Success)
        {
            wprintf(L"The entry %ls was successfully copied.\n", CreatedId);
            MessagePrinted = TRUE;
        }
    }
    else if (_wcsicmp(Command, L"/create") == 0)
    {
        Description = NULL;
        Success = ArgumentCount >= 2 &&
                  ParseCreateArguments(&Arguments[1],
                                       ArgumentCount - 1,
                                       Type,
                                       ARRAYSIZE(Type),
                                       &Description) &&
                  CreateObject(Store, Type, Description, CreatedId, ARRAYSIZE(CreatedId));
        if (Success)
        {
            wprintf(L"The entry %ls was successfully created.\n", CreatedId);
            MessagePrinted = TRUE;
        }
    }
    else if (_wcsicmp(Command, L"/delete") == 0 && ArgumentCount == 2 &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Success = DeleteBcdObject(Store, ObjectId);
    }
    else if (_wcsicmp(Command, L"/deletevalue") == 0 && ArgumentCount == 3 &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Success = DeleteOption(Store, ObjectId, Arguments[2]);
    }
    else if (_wcsicmp(Command, L"/mirror") == 0 &&
             (ArgumentCount == 3 ||
              (ArgumentCount == 5 && _wcsicmp(Arguments[3], L"/d") == 0)) &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Description = ArgumentCount == 5 ? Arguments[4] : NULL;
        Success = MirrorObject(Store,
                               ObjectId,
                               Arguments[2],
                               Description,
                               CreatedId,
                               ARRAYSIZE(CreatedId));
        if (Success)
        {
            wprintf(L"The entry %ls was successfully mirrored.\n", CreatedId);
            MessagePrinted = TRUE;
        }
    }
    else if (_wcsicmp(Command, L"/default") == 0 && ArgumentCount == 2 &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Success = SetElement(Store,
                             BCD_BOOT_MANAGER_OBJECT,
                             BCD_DEFAULT_ELEMENT,
                             REG_SZ,
                             (const BYTE *)ObjectId,
                             (DWORD)((wcslen(ObjectId) + 1) * sizeof(WCHAR)));
    }
    else if (_wcsicmp(Command, L"/displayorder") == 0)
    {
        if (ArgumentCount == 2 && _wcsicmp(Arguments[1], L"cleanup") == 0)
        {
            Success = CleanupDisplayOrder(Store);
        }
        else if (ArgumentCount >= 2 && ArgumentCount <= 3)
        {
            Action = ArgumentCount == 3 ? ActionName(Arguments[2]) : L"addlast";
            if (GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
            {
                if (_wcsicmp(Action, L"remove") == 0)
                    Success = RemoveDisplayOrder(Store, ObjectId);
                else if (_wcsicmp(Action, L"addlast") == 0)
                    Success = AppendDisplayOrder(Store, ObjectId, FALSE);
                else if (_wcsicmp(Action, L"addfirst") == 0)
                    Success = AppendDisplayOrder(Store, ObjectId, TRUE);
                else if (_wcsicmp(Action, L"cleanup") == 0)
                    Success = CleanupDisplayOrder(Store);
                else
                    Success = FALSE;
            }
            else if (_wcsicmp(Action, L"remove") == 0 && IsObjectIdText(Arguments[1]))
            {
                Success = RemoveDisplayOrder(Store, Arguments[1]);
            }
            else
            {
                Success = FALSE;
            }
        }
        else
        {
            Success = FALSE;
        }
    }
    else if (_wcsicmp(Command, L"/timeout") == 0 && ArgumentCount == 2 &&
             ParseInteger(Arguments[1], &Timeout) && Timeout <= MAXDWORD)
    {
        Success = SetIntegerElement(Store,
                                    BCD_BOOT_MANAGER_OBJECT,
                                    BCD_TIMEOUT_ELEMENT,
                                    Timeout);
    }
    else if (_wcsicmp(Command, L"/debug") == 0 && ArgumentCount == 3 &&
             GetObjectId(Store, Arguments[1], ObjectId, ARRAYSIZE(ObjectId)))
    {
        Success = SetOption(Store, ObjectId, L"debug", Arguments[2]);
    }
    else if (_wcsicmp(Command, L"/dbgsettings") == 0)
    {
        if (ArgumentCount == 1)
            Success = PrintDebugSettings(Store);
        else
            Success = SetDebugSettings(Store, ArgumentCount - 1, &Arguments[1]);
    }
    else if (_wcsicmp(Command, L"/set") == 0 && ArgumentCount == 4 &&
             IsYesNoValue(Arguments[3]))
    {
        PrintParameterFailure(L"The BCD object was not found or the value was not valid.");
        Success = FALSE;
    }
    else
    {
        Success = FALSE;
    }

    if (Success && Writable)
    {
        HANDLE Token;
        TOKEN_PRIVILEGES Priv, Prev[2];
        LUID Luid;
        DWORD PrevSize = sizeof(Prev[0]);

        if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &Token))
        {
            if (LookupPrivilegeValueW(NULL, SE_RESTORE_NAME, &Luid))
            {
                Priv.PrivilegeCount = 1;
                Priv.Privileges[0].Luid = Luid;
                Priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                AdjustTokenPrivileges(Token, FALSE, &Priv, sizeof(Prev[0]), &Prev[0], &PrevSize);
            }
            if (LookupPrivilegeValueW(NULL, SE_BACKUP_NAME, &Luid))
            {
                Priv.PrivilegeCount = 1;
                Priv.Privileges[0].Luid = Luid;
                Priv.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                AdjustTokenPrivileges(Token, FALSE, &Priv, sizeof(Prev[1]), &Prev[1], &PrevSize);
            }

            if (RegFlushKey(Store) != ERROR_SUCCESS)
                Success = FALSE;

            AdjustTokenPrivileges(Token, FALSE, &Prev[1], 0, NULL, NULL);
            AdjustTokenPrivileges(Token, FALSE, &Prev[0], 0, NULL, NULL);
            CloseHandle(Token);
        }
        else if (RegFlushKey(Store) != ERROR_SUCCESS)
        {
            Success = FALSE;
        }
    }
    RegCloseKey(Store);

    if (!Success)
    {
        if (!MessagePrinted)
            fputws(L"Failure: invalid BCD object, option, value, or store.\n", stderr);
        return ERROR_INVALID_PARAMETER;
    }

    if (Writable && !MessagePrinted)
        wprintf(L"The operation completed successfully.\n");

    return ERROR_SUCCESS;
}
