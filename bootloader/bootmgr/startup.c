/*
 * PROJECT:     LiberNT Boot Loader
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Startup settings chosen from the boot menu
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include <bl.h>
#include <gui.h>

#define BM_PROFILE_NORMAL              0
#define BM_PROFILE_SAFE_MODE           1
#define BM_PROFILE_SAFE_NETWORK        2
#define BM_PROFILE_SAFE_CMD            3
#define BM_PROFILE_BOOT_LOG            4
#define BM_PROFILE_LOW_RESOLUTION      5
#define BM_PROFILE_LAST_KNOWN_GOOD     6
#define BM_PROFILE_DEBUGGING           7
#define BM_PROFILE_DISABLE_SIGNATURE   8
#define BM_PROFILE_EDIT                9

static PCSTR BmStartupNames[] =
{
    "Boot LiberNT normally",
    "Safe Mode",
    "Safe Mode with Networking",
    "Safe Mode with Command Prompt",
    "Enable Boot Logging",
    "Enable low-resolution video (640x480)",
    "Last Known Good Configuration",
    "Debugging Mode",
    "Disable driver signature enforcement",
    "Edit boot parameters",
    "Back"
};

static const ULONG BmStartupProfiles[] =
{
    BM_PROFILE_NORMAL,
    BM_PROFILE_SAFE_MODE,
    BM_PROFILE_SAFE_NETWORK,
    BM_PROFILE_SAFE_CMD,
    BM_PROFILE_BOOT_LOG,
    BM_PROFILE_LOW_RESOLUTION,
    BM_PROFILE_LAST_KNOWN_GOOD,
    BM_PROFILE_DEBUGGING,
    BM_PROFILE_DISABLE_SIGNATURE,
    BM_PROFILE_EDIT
};

static
VOID
BmWriteText(
    _In_ PCSTR Text,
    _In_ ULONG Column,
    _In_ ULONG Row)
{
    while (*Text != ANSI_NULL)
        FbConsPutChar((UCHAR)*Text++, BMUI_ATTR_NORMAL, Column++, Row);
}

static
BOOLEAN
BmEditOptionsText(
    _Inout_ PCHAR Buffer,
    _In_ ULONG Length)
{
    ULONG Cursor = (ULONG)strlen(Buffer);
    ULONG Visible, Start, i;
    int Key;

    for (;;)
    {
        Visible = min(Cursor, 70);
        Start = Cursor - Visible;

        FbConsClearScreen(BMUI_ATTR_NORMAL);
        BmWriteText("Edit boot parameters (this boot only)", 0, 0);
        BmWriteText("ENTER=Save  ESC=Cancel  BACKSPACE=Delete", 0, 1);
        BmWriteText("Type any extra parameters, for example: /YEAR=9999", 0, 2);
        for (i = 0; i < Visible; i++)
            FbConsPutChar((UCHAR)Buffer[Start + i], BMUI_ATTR_INVERSE, i, 4);
        FbConsPutChar('_', BMUI_ATTR_INVERSE, Visible, 4);

        Key = FwReadKey();
        if (Key == KEY_EXTENDED)
        {
            FwReadKey();
            continue;
        }

        if (Key == KEY_ENTER)
            return TRUE;

        if (Key == KEY_ESC)
            return FALSE;

        if (Key == KEY_BACKSPACE || Key == 0x7F)
        {
            if (Cursor > 0)
                Buffer[--Cursor] = ANSI_NULL;
            continue;
        }

        if (Key >= 0x20 && Key < 0x7F && Cursor + 1 < Length)
        {
            Buffer[Cursor++] = (CHAR)Key;
            Buffer[Cursor] = ANSI_NULL;
        }
    }
}

BOOLEAN
BmChooseStartupSettings(
    _In_ BOOLEAN Graphical,
    _In_ PBM_ENTRY Entry,
    _Out_ PBM_STARTUP Startup)
{
    WCHAR BcdOptions[BM_LOAD_OPTIONS_CHARS];
    CHAR Options[BM_PATH_CHARS];
    ULONG Choice = 0, i;

    RtlZeroMemory(Startup, sizeof(*Startup));

    if (Graphical)
    {
        if (!UiDisplayMenu("Advanced Boot Options", NULL, BmStartupNames,
                           RTL_NUMBER_OF(BmStartupNames), 0, -1, &Choice, TRUE, NULL, NULL))
        {
            return FALSE;
        }
    }
    else if (!BmUiStartupSettings(BmStartupNames, RTL_NUMBER_OF(BmStartupProfiles), &Choice))
    {
        return FALSE;
    }

    if (Choice >= RTL_NUMBER_OF(BmStartupProfiles))
        return FALSE;

    Startup->Profile = BmStartupProfiles[Choice];
    if (Startup->Profile != BM_PROFILE_EDIT)
        return TRUE;

    if (!BcdGetString(&Entry->Object, BcdLibraryString_LoadOptionsString,
                      BcdOptions, RTL_NUMBER_OF(BcdOptions)))
    {
        BcdOptions[0] = UNICODE_NULL;
    }

    for (i = 0; BcdOptions[i] != UNICODE_NULL && i < RTL_NUMBER_OF(Options) - 1; i++)
        Options[i] = (CHAR)BcdOptions[i];
    Options[i] = ANSI_NULL;

    if (Graphical)
    {
        if (!FbGuiVtbl.EditBox("Edit boot parameters (this boot only)", Options, sizeof(Options)))
            return FALSE;
    }
    else if (!BmEditOptionsText(Options, sizeof(Options)))
    {
        return FALSE;
    }

    Startup->Profile = BM_PROFILE_NORMAL;
    for (i = 0; Options[i] != ANSI_NULL && i < RTL_NUMBER_OF(Startup->Options) - 1; i++)
        Startup->Options[i] = (WCHAR)Options[i];
    Startup->Options[i] = UNICODE_NULL;

    return TRUE;
}
