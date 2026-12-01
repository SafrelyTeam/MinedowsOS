#ifndef _BOOTPAGE_H_
#define _BOOTPAGE_H_

extern HWND hBootPage;
#define hFreeLdrPage hBootPage

INT_PTR CALLBACK BootPageWndProc(HWND hDlg, UINT message, WPARAM wParam, LPARAM lParam);
#define FreeLdrPageWndProc BootPageWndProc

VOID SaveBootSettings(VOID);

#endif /* _BOOTPAGE_H_ */
