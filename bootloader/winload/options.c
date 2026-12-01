/*
 * PROJECT:     LiberNT Boot Loader
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Kernel load options from a BCD OS loader entry
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <bl.h>

static const struct
{
    ULONG Element;
    PCWSTR Option;
} OslBooleanOptions[] =
{
    {BcdOSLoaderBoolean_DetectKernelAndHal,    L" DETECTHAL"},
    {BcdOSLoaderBoolean_WinPEMode,             L" MININT"},
    {BcdOSLoaderBoolean_UseLastGoodSettings,   L" LASTKNOWNGOOD"},
    {BcdOSLoaderBoolean_UseVgaDriver,          L" BASEVIDEO"},
    {BcdOSLoaderBoolean_DisableBootDisplay,    L" NOGUIBOOT"},
    {BcdOSLoaderBoolean_UseBootProcessorOnly,  L" ONECPU"},
    {BcdOSLoaderBoolean_BootLogInitialization, L" BOOTLOG"},
    {BcdOSLoaderBoolean_VerboseObjectLoadMode, L" SOS"},
    {BcdOSLoaderBoolean_EmsEnabled,            L" REDIRECT"},
    {BcdLibraryBoolean_DisableIntegrityChecks, L" DISABLEINTEGRITYCHECKS"},
    {BcdLibraryBoolean_AllowPrereleaseSignatures, L" TESTSIGNING"},
};

static const PCWSTR OslSafeBootModes[] =
{
    L"MINIMAL",
    L"NETWORK",
    L"DSREPAIR",
};

static
VOID
OslAppend(
    _Inout_ POSL_PARAMETERS Parameters,
    _In_ PCWSTR Format,
    ...)
{
    SIZE_T Length = wcslen(Parameters->LoadOptions);
    va_list Arguments;

    va_start(Arguments, Format);
    RtlStringCchVPrintfW(Parameters->LoadOptions + Length,
                         RTL_NUMBER_OF(Parameters->LoadOptions) - Length,
                         Format,
                         Arguments);
    va_end(Arguments);
}

static
BOOLEAN
OslHasOption(
    _In_ PCWSTR Options,
    _In_ PCWSTR Name)
{
    PCWSTR P = Options;
    SIZE_T NameLength = wcslen(Name);

    while (*P)
    {
        PCWSTR Start, End;

        while (*P == L' ')
            P++;

        Start = P;
        while (*P && *P != L' ')
            P++;
        End = P;

        if ((SIZE_T)(End - Start) == NameLength &&
            _wcsnicmp(Start, Name, NameLength) == 0)
        {
            return TRUE;
        }
    }

    return FALSE;
}

static
VOID
OslAppendOptions(
    _Inout_ POSL_PARAMETERS Parameters,
    _In_ PCWSTR Options)
{
    PCWSTR P = Options;

    while (*P)
    {
        PCWSTR Start, End;

        while (*P == L' ')
            P++;

        Start = P;
        while (*P && *P != L' ')
            P++;
        End = P;

        if (End > Start)
        {
            WCHAR Token[BM_PATH_CHARS];
            ULONG Length = (ULONG)(End - Start);

            if (Length >= RTL_NUMBER_OF(Token))
                Length = RTL_NUMBER_OF(Token) - 1;

            RtlCopyMemory(Token, Start, Length * sizeof(WCHAR));
            Token[Length] = UNICODE_NULL;

            if (!OslHasOption(Parameters->LoadOptions, Token))
                OslAppend(Parameters, L" %s", Token);
        }
    }
}

VOID
OslAppendCustomOptions(
    _Inout_ POSL_PARAMETERS Parameters,
    _In_ PCWSTR Options)
{
    OslAppendOptions(Parameters, Options);
}

BOOLEAN
OslGetParameters(
    _In_ PBM_ENTRY Entry,
    _Out_ POSL_PARAMETERS Parameters)
{
    PBCD_OBJECT Object = &Entry->Object;
    WCHAR Text[BM_PATH_CHARS];
    ULONGLONG Integer;
    BOOLEAN Enabled;
    ULONG i;

    if (!BcdGetDevice(Object, BcdOSLoaderDevice_OSDevice, &Parameters->OsDevice) ||
        !BcdGetString(Object,
                      BcdOSLoaderString_SystemRoot,
                      Parameters->SystemRoot,
                      RTL_NUMBER_OF(Parameters->SystemRoot)))
    {
        return FALSE;
    }

    Parameters->LoadOptions[0] = UNICODE_NULL;

    if (!BcdGetString(Object,
                      BcdOSLoaderString_KernelPath,
                      Parameters->KernelFile,
                      RTL_NUMBER_OF(Parameters->KernelFile)))
    {
        RtlStringCchCopyW(Parameters->KernelFile, RTL_NUMBER_OF(Parameters->KernelFile), L"ntoskrnl.exe");
    }

    if (!BcdGetString(Object,
                      BcdOSLoaderString_HalPath,
                      Parameters->HalFile,
                      RTL_NUMBER_OF(Parameters->HalFile)))
    {
        RtlStringCchCopyW(Parameters->HalFile, RTL_NUMBER_OF(Parameters->HalFile), L"hal.dll");
    }

    for (i = 0; i < RTL_NUMBER_OF(OslBooleanOptions); i++)
    {
        if (BcdGetBoolean(Object, OslBooleanOptions[i].Element, &Enabled) && Enabled)
            OslAppend(Parameters, L"%s", OslBooleanOptions[i].Option);
    }

    if (BcdGetInteger(Object, BcdOSLoaderInteger_NumberOfProcessors, &Integer))
        OslAppend(Parameters, L" NUMPROC=%I64u", Integer);

    if (BcdGetInteger(Object, BcdOSLoaderInteger_SafeBoot, &Integer) && Integer < RTL_NUMBER_OF(OslSafeBootModes))
    {
        OslAppend(Parameters, L" SAFEBOOT:%s", OslSafeBootModes[Integer]);
        if (BcdGetBoolean(Object, BcdOSLoaderBoolean_SafeBootAlternateShell, &Enabled) && Enabled)
            OslAppend(Parameters, L"(ALTERNATESHELL)");
    }

    if (BcdGetBoolean(Object, BcdOSLoaderBoolean_KernelDebuggerEnabled, &Enabled) && Enabled)
    {
        OslAppend(Parameters, L" DEBUG");

        if (BcdGetInteger(Object, BcdLibraryInteger_SerialDebuggerPort, &Integer))
            OslAppend(Parameters, L" DEBUGPORT=COM%I64u", Integer);

        if (BcdGetInteger(Object, BcdLibraryInteger_SerialDebuggerBaudRate, &Integer))
            OslAppend(Parameters, L" BAUDRATE=%I64u", Integer);
    }

    if (BcdGetString(Object, BcdLibraryString_LoadOptionsString, Text, RTL_NUMBER_OF(Text)))
        OslAppendOptions(Parameters, Text);

    return TRUE;
}
