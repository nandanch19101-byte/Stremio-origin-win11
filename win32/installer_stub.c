#define _WIN32_IE 0x0500
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shellapi.h>
#include <objbase.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAS_GENERATED_CHANGELOG
#include "changelog_inc.h"
#else
static const char INSTALLER_CHANGELOG_TEXT[] =
    "v1.0.0 - Initial Windows 11 Release\r\n"
    "* Native Windows 11 port with libmpv, P2P torrent streaming, and LAN Cast.\r\n"
    "* Allow Windows Firewall access on Private/Local networks for Casting & P2P.";
#endif

#define NV_COMPRESS_ALGORITHM_LZMS 5
typedef BOOL (WINAPI *PFN_CreateDecompressor)(DWORD, void *, HANDLE *);
typedef BOOL (WINAPI *PFN_Decompress)(HANDLE, const void *, SIZE_T, void *, SIZE_T, SIZE_T *);
typedef BOOL (WINAPI *PFN_CloseDecompressor)(HANDLE);

#define MAGIC_STR "NVPK"
#define ID_ED_DIR      101
#define ID_BTN_BROWSE  102
#define ID_CHK_START   103
#define ID_CHK_DESK    104
#define ID_CHK_LAUNCH  105
#define ID_PB_PROG     106
#define ID_ST_STATUS   107
#define ID_BTN_INSTALL IDOK
#define ID_BTN_CANCEL  IDCANCEL

#define WM_INST_PROG   (WM_APP + 1)
#define WM_INST_DONE   (WM_APP + 2)

#pragma pack(push, 1)
typedef struct {
  uint64_t payload_offset;
  uint32_t file_count;
  char     magic[4];
} PackFooter;
#pragma pack(pop)

typedef struct {
  HWND hwnd;
  HWND hDir, hBrowse, hStart, hDesk, hLaunch, hProg, hStatus, hOk, hCancel;
  char installDir[MAX_PATH];
  int  mkStart, mkDesk, launchAfter;
  int  installing;
  int  silent;
  int  resultCode;
} InstState;

static int ensure_parent_dirs(const char *fullpath) {
  char buf[MAX_PATH];
  snprintf(buf, sizeof buf, "%s", fullpath);
  for (char *p = buf; *p; p++) {
    if (*p == '/' || *p == '\\') {
      char saved = *p;
      if (p - buf >= 2 && p[-1] == ':') continue;
      *p = 0;
      if (buf[0]) CreateDirectoryA(buf, NULL);
      *p = saved;
    }
  }
  return 1;
}

static int create_shortcut(const char *lnkPath, const char *targetExe,
                           const char *args, const char *workDir, const char *desc) {
  IShellLinkA *psl = NULL;
  IPersistFile *ppf = NULL;
  WCHAR wsz[MAX_PATH];
  HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IShellLinkA, (void **)&psl);
  if (FAILED(hr) || !psl) return 0;
  psl->lpVtbl->SetPath(psl, targetExe);
  if (args && *args) psl->lpVtbl->SetArguments(psl, args);
  if (workDir && *workDir) psl->lpVtbl->SetWorkingDirectory(psl, workDir);
  if (desc && *desc) psl->lpVtbl->SetDescription(psl, desc);
  hr = psl->lpVtbl->QueryInterface(psl, &IID_IPersistFile, (void **)&ppf);
  if (SUCCEEDED(hr) && ppf) {
    MultiByteToWideChar(CP_ACP, 0, lnkPath, -1, wsz, MAX_PATH);
    ensure_parent_dirs(lnkPath);
    hr = ppf->lpVtbl->Save(ppf, wsz, TRUE);
    ppf->lpVtbl->Release(ppf);
  }
  psl->lpVtbl->Release(psl);
  return SUCCEEDED(hr);
}

static void register_uninstall(const char *installDir, const char *uninstExe) {
  HKEY hk = NULL;
  const char *sub = "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\StremioOriginWin11";
  if (RegCreateKeyExA(HKEY_CURRENT_USER, sub, 0, NULL, 0, KEY_WRITE, NULL, &hk, NULL) != ERROR_SUCCESS)
    return;
  char cmd[MAX_PATH + 64];
  char icon[MAX_PATH + 32];
  snprintf(cmd, sizeof cmd, "\"%s\" --uninstall \"%s\"", uninstExe, installDir);
  snprintf(icon, sizeof icon, "%s\\stremioorigin.exe", installDir);
  const char *name = "Stremio Origin (Windows 11 Port)";
  const char *pub  = "Stremio Origin Win11 Community";
  const char *ver  = "1.0.0";
  DWORD one = 1;
  RegSetValueExA(hk, "DisplayName", 0, REG_SZ, (const BYTE *)name, (DWORD)strlen(name) + 1);
  RegSetValueExA(hk, "Publisher", 0, REG_SZ, (const BYTE *)pub, (DWORD)strlen(pub) + 1);
  RegSetValueExA(hk, "DisplayVersion", 0, REG_SZ, (const BYTE *)ver, (DWORD)strlen(ver) + 1);
  RegSetValueExA(hk, "InstallLocation", 0, REG_SZ, (const BYTE *)installDir, (DWORD)strlen(installDir) + 1);
  RegSetValueExA(hk, "DisplayIcon", 0, REG_SZ, (const BYTE *)icon, (DWORD)strlen(icon) + 1);
  RegSetValueExA(hk, "UninstallString", 0, REG_SZ, (const BYTE *)cmd, (DWORD)strlen(cmd) + 1);
  RegSetValueExA(hk, "NoModify", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
  RegSetValueExA(hk, "NoRepair", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
  RegCloseKey(hk);
}

static int run_extract(InstState *st) {
  char selfExe[MAX_PATH];
  GetModuleFileNameA(NULL, selfExe, sizeof selfExe);
  FILE *fp = fopen(selfExe, "rb");
  if (!fp) return 0;

  if (_fseeki64(fp, -(int64_t)sizeof(PackFooter), SEEK_END) != 0) { fclose(fp); return 0; }
  PackFooter ft;
  if (fread(&ft, 1, sizeof ft, fp) != sizeof ft || memcmp(ft.magic, MAGIC_STR, 4) != 0) {
    fclose(fp);
    return 0;
  }
  if (_fseeki64(fp, (int64_t)ft.payload_offset, SEEK_SET) != 0) { fclose(fp); return 0; }

  HMODULE hCab = LoadLibraryA("Cabinet.dll");
  PFN_CreateDecompressor pCreateDecomp = hCab ? (PFN_CreateDecompressor)GetProcAddress(hCab, "CreateDecompressor") : NULL;
  PFN_Decompress pDecomp = hCab ? (PFN_Decompress)GetProcAddress(hCab, "Decompress") : NULL;
  PFN_CloseDecompressor pCloseDecomp = hCab ? (PFN_CloseDecompressor)GetProcAddress(hCab, "CloseDecompressor") : NULL;
  HANDLE hDecomp = NULL;
  if (!pCreateDecomp || !pDecomp || !pCloseDecomp ||
      !pCreateDecomp(NV_COMPRESS_ALGORITHM_LZMS, NULL, &hDecomp)) {
    if (hCab) FreeLibrary(hCab);
    fclose(fp);
    return 0;
  }

  CreateDirectoryA(st->installDir, NULL);

  for (uint32_t i = 0; i < ft.file_count; i++) {
    uint16_t plen = 0;
    uint32_t rawSz = 0, compSz = 0;
    char rel[512];
    if (fread(&plen, sizeof plen, 1, fp) != 1 || plen == 0 || plen >= sizeof rel) {
      pCloseDecomp(hDecomp); FreeLibrary(hCab); fclose(fp); return 0;
    }
    if (fread(rel, 1, plen, fp) != plen) {
      pCloseDecomp(hDecomp); FreeLibrary(hCab); fclose(fp); return 0;
    }
    rel[plen] = 0;
    if (fread(&rawSz, sizeof rawSz, 1, fp) != 1 || fread(&compSz, sizeof compSz, 1, fp) != 1) {
      pCloseDecomp(hDecomp); FreeLibrary(hCab); fclose(fp); return 0;
    }

    uint8_t *compBuf = compSz ? (uint8_t *)malloc(compSz) : NULL;
    if (compSz && (!compBuf || fread(compBuf, 1, compSz, fp) != compSz)) {
      free(compBuf); pCloseDecomp(hDecomp); FreeLibrary(hCab); fclose(fp); return 0;
    }

    char outPath[MAX_PATH];
    snprintf(outPath, sizeof outPath, "%s\\%s", st->installDir, rel);
    for (char *p = outPath; *p; p++) if (*p == '/') *p = '\\';
    ensure_parent_dirs(outPath);

    uint8_t *rawBuf = rawSz ? (uint8_t *)malloc(rawSz) : NULL;
    int ok = 1;
    if (rawSz) {
      SIZE_T outLen = 0;
      if (!rawBuf || !pDecomp(hDecomp, compBuf, compSz, rawBuf, rawSz, &outLen) || outLen != rawSz) {
        ok = 0;
      }
    }
    free(compBuf);

    if (ok) {
      FILE *out = fopen(outPath, "wb");
      if (!out) ok = 0;
      else {
        if (rawSz && fwrite(rawBuf, 1, rawSz, out) != rawSz) ok = 0;
        fclose(out);
      }
    }
    free(rawBuf);
    if (!ok) { pCloseDecomp(hDecomp); FreeLibrary(hCab); fclose(fp); return 0; }

    if (!st->silent && st->hwnd && ((i & 7) == 0 || i + 1 == ft.file_count)) {
      uint32_t pct = (uint32_t)(((uint64_t)(i + 1) * 100u) / (ft.file_count ? ft.file_count : 1));
      PostMessageA(st->hwnd, WM_INST_PROG, (WPARAM)pct, (LPARAM)(i + 1));
    }
  }
  pCloseDecomp(hDecomp);
  FreeLibrary(hCab);
  fclose(fp);

  /* Copy installer itself as uninstall.exe */
  char uninstExe[MAX_PATH];
  snprintf(uninstExe, sizeof uninstExe, "%s\\uninstall.exe", st->installDir);
  CopyFileA(selfExe, uninstExe, FALSE);

  CoInitialize(NULL);
  char targetExe[MAX_PATH];
  snprintf(targetExe, sizeof targetExe, "%s\\stremioorigin.exe", st->installDir);

  if (st->mkStart) {
    char smDir[MAX_PATH], lnk[MAX_PATH], ulnk[MAX_PATH];
    if (SHGetFolderPathA(NULL, CSIDL_PROGRAMS, NULL, 0, smDir) == S_OK) {
      snprintf(lnk, sizeof lnk, "%s\\Stremio Origin\\Stremio Origin.lnk", smDir);
      create_shortcut(lnk, targetExe, NULL, st->installDir, "Stremio Origin");
      snprintf(ulnk, sizeof ulnk, "%s\\Stremio Origin\\Uninstall Stremio Origin.lnk", smDir);
      char uargs[MAX_PATH + 32];
      snprintf(uargs, sizeof uargs, "--uninstall \"%s\"", st->installDir);
      create_shortcut(ulnk, uninstExe, uargs, st->installDir, "Uninstall Stremio Origin");
    }
  }
  if (st->mkDesk) {
    char deskDir[MAX_PATH], lnk[MAX_PATH];
    if (SHGetFolderPathA(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, deskDir) == S_OK) {
      snprintf(lnk, sizeof lnk, "%s\\Stremio Origin.lnk", deskDir);
      create_shortcut(lnk, targetExe, NULL, st->installDir, "Stremio Origin");
    }
  }
  CoUninitialize();

  register_uninstall(st->installDir, uninstExe);
  return 1;
}

static DWORD WINAPI install_thread(LPVOID lp) {
  InstState *st = (InstState *)lp;
  int ok = run_extract(st);
  PostMessageA(st->hwnd, WM_INST_DONE, (WPARAM)ok, 0);
  return 0;
}

static int do_uninstall(const char *dir) {
  char msg[MAX_PATH + 128];
  snprintf(msg, sizeof msg, "Uninstall Stremio Origin from:\n%s\n\n(Your personal settings in AppData are preserved.)", dir);
  if (MessageBoxA(NULL, msg, "Uninstall Stremio Origin", MB_ICONQUESTION | MB_YESNO) != IDYES)
    return 0;

  char smDir[MAX_PATH], deskDir[MAX_PATH], p[MAX_PATH];
  if (SHGetFolderPathA(NULL, CSIDL_PROGRAMS, NULL, 0, smDir) == S_OK) {
    snprintf(p, sizeof p, "%s\\Stremio Origin\\Stremio Origin.lnk", smDir); DeleteFileA(p);
    snprintf(p, sizeof p, "%s\\Stremio Origin\\Uninstall Stremio Origin.lnk", smDir); DeleteFileA(p);
    snprintf(p, sizeof p, "%s\\Stremio Origin", smDir); RemoveDirectoryA(p);
  }
  if (SHGetFolderPathA(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, deskDir) == S_OK) {
    snprintf(p, sizeof p, "%s\\Stremio Origin.lnk", deskDir); DeleteFileA(p);
  }
  RegDeleteKeyA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\StremioOriginWin11");

  /* Remove installed folder after process exits via detached cmd */
  char cmd[MAX_PATH * 2 + 128];
  snprintf(cmd, sizeof cmd, "cmd.exe /c ping 127.0.0.1 -n 2 >nul & rmdir /s /q \"%s\"", dir);
  STARTUPINFOA si = {0}; si.cb = sizeof si; si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
  PROCESS_INFORMATION pi = {0};
  if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
  }
  MessageBoxA(NULL, "Stremio Origin has been uninstalled.", "Uninstall Stremio Origin", MB_ICONINFORMATION | MB_OK);
  return 0;
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  InstState *st = (InstState *)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
  switch (msg) {
    case WM_CREATE: {
      CREATESTRUCTA *cs = (CREATESTRUCTA *)lp;
      SetWindowLongPtrA(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
      return 0;
    }
    case WM_COMMAND: {
      WORD id = LOWORD(wp);
      if (!st) break;
      if (id == ID_BTN_BROWSE && !st->installing) {
        BROWSEINFOA bi = {0};
        bi.hwndOwner = hwnd;
        bi.lpszTitle = "Choose installation folder for Stremio Origin:";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
        if (pidl) {
          char chosen[MAX_PATH];
          if (SHGetPathFromIDListA(pidl, chosen)) {
            char finalDir[MAX_PATH];
            snprintf(finalDir, sizeof finalDir, "%s\\Stremio Origin", chosen);
            SetWindowTextA(st->hDir, finalDir);
          }
          CoTaskMemFree(pidl);
        }
        return 0;
      }
      if (id == ID_BTN_INSTALL && !st->installing) {
        GetWindowTextA(st->hDir, st->installDir, sizeof st->installDir);
        if (!st->installDir[0]) return 0;
        st->mkStart = SendMessageA(st->hStart, BM_GETCHECK, 0, 0) == BST_CHECKED;
        st->mkDesk  = SendMessageA(st->hDesk,  BM_GETCHECK, 0, 0) == BST_CHECKED;
        st->launchAfter = SendMessageA(st->hLaunch, BM_GETCHECK, 0, 0) == BST_CHECKED;
        st->installing = 1;
        EnableWindow(st->hOk, FALSE);
        EnableWindow(st->hBrowse, FALSE);
        EnableWindow(st->hDir, FALSE);
        EnableWindow(st->hCancel, FALSE);
        SetWindowTextA(st->hStatus, "Extracting Stremio Origin and runtime dependencies...");
        HANDLE th = CreateThread(NULL, 0, install_thread, st, 0, NULL);
        if (th) CloseHandle(th);
        return 0;
      }
      if (id == ID_BTN_CANCEL && !st->installing) {
        st->resultCode = 1;
        DestroyWindow(hwnd);
        return 0;
      }
      break;
    }
    case WM_INST_PROG:
      if (st) {
        SendMessageA(st->hProg, PBM_SETPOS, wp, 0);
        char s[128];
        snprintf(s, sizeof s, "Installing... %u%% (%u files)", (unsigned)wp, (unsigned)lp);
        SetWindowTextA(st->hStatus, s);
      }
      return 0;
    case WM_INST_DONE:
      if (st) {
        st->installing = 0;
        if (wp) {
          SendMessageA(st->hProg, PBM_SETPOS, 100, 0);
          SetWindowTextA(st->hStatus, "Installation complete!");
          if (st->launchAfter) {
            char exe[MAX_PATH];
            snprintf(exe, sizeof exe, "%s\\stremioorigin.exe", st->installDir);
            ShellExecuteA(NULL, "open", exe, NULL, st->installDir, SW_SHOWNORMAL);
          } else {
            MessageBoxA(hwnd, "Stremio Origin has been installed successfully.", "Stremio Origin Setup", MB_ICONINFORMATION | MB_OK);
          }
          st->resultCode = 0;
          DestroyWindow(hwnd);
        } else {
          EnableWindow(st->hOk, TRUE);
          EnableWindow(st->hBrowse, TRUE);
          EnableWindow(st->hDir, TRUE);
          EnableWindow(st->hCancel, TRUE);
          SetWindowTextA(st->hStatus, "Installation failed.");
          MessageBoxA(hwnd, "Failed to extract files to the selected folder.", "Stremio Origin Setup", MB_ICONERROR | MB_OK);
        }
      }
      return 0;
    case WM_CLOSE:
      if (st && st->installing) return 0;
      if (st) st->resultCode = 1;
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcA(hwnd, msg, wp, lp);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmdLine, int nCmdShow) {
  (void)hPrev; (void)nCmdShow;
  int argc = 0;
  LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
  InstState st;
  memset(&st, 0, sizeof st);

  char localApp[MAX_PATH] = {0};
  if (SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, localApp) == S_OK && localApp[0])
    snprintf(st.installDir, sizeof st.installDir, "%s\\Programs\\Stremio Origin", localApp);
  else
    snprintf(st.installDir, sizeof st.installDir, "C:\\Stremio Origin");

  if (wargv) {
    for (int i = 1; i < argc; i++) {
      char arg[MAX_PATH];
      WideCharToMultiByte(CP_ACP, 0, wargv[i], -1, arg, sizeof arg, NULL, NULL);
      if (!strcmp(arg, "--uninstall") && i + 1 < argc) {
        char udir[MAX_PATH];
        WideCharToMultiByte(CP_ACP, 0, wargv[i + 1], -1, udir, sizeof udir, NULL, NULL);
        LocalFree(wargv);
        return do_uninstall(udir);
      }
      if (!strcmp(arg, "--silent")) st.silent = 1;
      else if (!strncmp(arg, "--dir=", 6)) snprintf(st.installDir, sizeof st.installDir, "%s", arg + 6);
    }
    LocalFree(wargv);
  }
  (void)lpCmdLine;

  if (st.silent) {
    st.mkStart = 0; st.mkDesk = 0; st.launchAfter = 0;
    return run_extract(&st) ? 0 : 1;
  }

  INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_PROGRESS_CLASS };
  InitCommonControlsEx(&icc);

  WNDCLASSA wc = {0};
  wc.lpfnWndProc = wnd_proc;
  wc.hInstance = hInst;
  wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
  wc.lpszClassName = "StremioOriginWin11Setup";
  RegisterClassA(&wc);

  int ww = 540, wh = 475;
  int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
  st.hwnd = CreateWindowExA(WS_EX_DLGMODALFRAME, wc.lpszClassName,
                            "Stremio Origin for Windows 11 - Setup",
                            WS_POPUP | WS_CAPTION | WS_SYSMENU,
                            (sw - ww) / 2, (sh - wh) / 2, ww, wh,
                            NULL, NULL, hInst, &st);

  NONCLIENTMETRICSA ncm = {0};
  ncm.cbSize = sizeof ncm;
  HFONT hFont = SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0)
                  ? CreateFontIndirectA(&ncm.lfMessageFont)
                  : (HFONT)GetStockObject(DEFAULT_GUI_FONT);

  HWND hT1 = CreateWindowA("STATIC", "Install Stremio Origin (Unofficial Windows 11 Port)",
                           WS_CHILD | WS_VISIBLE, 18, 14, 498, 20, st.hwnd, NULL, hInst, NULL);
  HWND hT2 = CreateWindowA("STATIC", "Includes all required runtime DLLs, ANGLE GLES2, shaders, and fonts.",
                           WS_CHILD | WS_VISIBLE, 18, 36, 498, 18, st.hwnd, NULL, hInst, NULL);
  HWND hTc = CreateWindowA("STATIC", "Release Notes & Changelog:",
                           WS_CHILD | WS_VISIBLE, 18, 62, 260, 18, st.hwnd, NULL, hInst, NULL);
  HWND hLog = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", INSTALLER_CHANGELOG_TEXT,
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                              ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                              18, 82, 498, 148, st.hwnd, NULL, hInst, NULL);
  HWND hT3 = CreateWindowA("STATIC", "Destination folder:",
                           WS_CHILD | WS_VISIBLE, 18, 240, 200, 18, st.hwnd, NULL, hInst, NULL);
  st.hDir = CreateWindowExA(WS_EX_CLIENTEDGE, "EDIT", st.installDir,
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                            18, 260, 404, 24, st.hwnd, (HMENU)(INT_PTR)ID_ED_DIR, hInst, NULL);
  st.hBrowse = CreateWindowA("BUTTON", "Browse...",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                             430, 259, 86, 26, st.hwnd, (HMENU)(INT_PTR)ID_BTN_BROWSE, hInst, NULL);
  st.hStart = CreateWindowA("BUTTON", "Create Start Menu shortcut",
                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                            18, 294, 240, 20, st.hwnd, (HMENU)(INT_PTR)ID_CHK_START, hInst, NULL);
  st.hDesk = CreateWindowA("BUTTON", "Create Desktop shortcut",
                           WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                           18, 318, 240, 20, st.hwnd, (HMENU)(INT_PTR)ID_CHK_DESK, hInst, NULL);
  st.hLaunch = CreateWindowA("BUTTON", "Launch Stremio Origin after installation",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                             18, 342, 260, 20, st.hwnd, (HMENU)(INT_PTR)ID_CHK_LAUNCH, hInst, NULL);
  st.hStatus = CreateWindowA("STATIC", "Ready to install.",
                             WS_CHILD | WS_VISIBLE, 18, 370, 498, 18, st.hwnd, (HMENU)(INT_PTR)ID_ST_STATUS, hInst, NULL);
  st.hProg = CreateWindowExA(0, PROGRESS_CLASSA, NULL,
                             WS_CHILD | WS_VISIBLE, 18, 390, 498, 16, st.hwnd, (HMENU)(INT_PTR)ID_PB_PROG, hInst, NULL);
  st.hOk = CreateWindowA("BUTTON", "Install",
                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                         328, 414, 92, 28, st.hwnd, (HMENU)(INT_PTR)ID_BTN_INSTALL, hInst, NULL);
  st.hCancel = CreateWindowA("BUTTON", "Cancel",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                             426, 414, 90, 28, st.hwnd, (HMENU)(INT_PTR)ID_BTN_CANCEL, hInst, NULL);

  HWND ctrls[] = { hT1, hT2, hTc, hLog, hT3, st.hDir, st.hBrowse, st.hStart, st.hDesk, st.hLaunch, st.hStatus, st.hOk, st.hCancel };
  for (int i = 0; i < (int)(sizeof ctrls / sizeof ctrls[0]); i++)
    SendMessageA(ctrls[i], WM_SETFONT, (WPARAM)hFont, TRUE);

  SendMessageA(st.hStart, BM_SETCHECK, BST_CHECKED, 0);
  SendMessageA(st.hDesk, BM_SETCHECK, BST_CHECKED, 0);
  SendMessageA(st.hLaunch, BM_SETCHECK, BST_CHECKED, 0);
  SendMessageA(st.hProg, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

  ShowWindow(st.hwnd, SW_SHOW);
  UpdateWindow(st.hwnd);
  SetFocus(st.hOk);

  MSG msg;
  while (GetMessageA(&msg, NULL, 0, 0) > 0) {
    if (!IsDialogMessageA(st.hwnd, &msg)) {
      TranslateMessage(&msg);
      DispatchMessageA(&msg);
    }
  }
  if (hFont && hFont != (HFONT)GetStockObject(DEFAULT_GUI_FONT)) DeleteObject(hFont);
  return st.resultCode;
}

