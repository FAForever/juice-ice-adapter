#include "ui/AdapterUi.h"
#include "ui/DiagnosticsView.h"
#include "ui/resource.h"

#ifdef _WIN32

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace native_ice::ui
{
  namespace
  {
    constexpr UINT kMsgTray = WM_APP + 1;
    constexpr UINT kMsgShutdown = WM_APP + 2;

    constexpr UINT_PTR kTimerRefresh = 1;
    constexpr UINT_PTR kTimerDelayedShow = 2;
    constexpr UINT_PTR kTimerTrayTip = 3;
    constexpr UINT kRefreshIntervalMs = 500;
    constexpr UINT kTrayTipIntervalMs = 1500;
    constexpr auto kHintTtl = std::chrono::seconds(5);

    constexpr UINT kTrayIconId = 1;

    constexpr int kIdHeader = 1001;
    constexpr int kIdPeerList = 1002;
    constexpr int kIdBtnReconnect = 1003;
    constexpr int kIdBtnOpenLog = 1004;
    constexpr int kIdHint = 1005;

    constexpr UINT kMenuShowWindow = 2001;
    constexpr UINT kMenuOpenLog = 2002;
    constexpr UINT kMenuShowLogFolder = 2003;
    constexpr UINT kMenuReconnect = 2004;

    constexpr wchar_t kWindowClass[] = L"JuiceIceAdapterDebugWindow";
    constexpr wchar_t kDefaultWindowTitle[] = L"FAF ICE";
    constexpr wchar_t kDefaultTrayTooltip[] = L"FAF juice-ice-adapter";

    constexpr std::size_t kColumnCount = static_cast<std::size_t>(PeerColumn::Count);

    std::wstring MultiByteToWide(const std::string& input, UINT codePage, DWORD flags)
    {
      if (input.empty()) {
        return {};
      }
      const int needed = MultiByteToWideChar(
        codePage, flags, input.data(), static_cast<int>(input.size()), nullptr, 0
      );
      if (needed <= 0) {
        return {};
      }
      std::wstring out(static_cast<std::size_t>(needed), L'\0');
      MultiByteToWideChar(
        codePage, flags, input.data(), static_cast<int>(input.size()), out.data(), needed
      );
      return out;
    }

    std::wstring Utf8ToWide(const std::string& input)
    {
      if (input.empty()) {
        return {};
      }
      std::wstring wide = MultiByteToWide(input, CP_UTF8, 0);
      if (!wide.empty()) {
        return wide;
      }
      wide.reserve(input.size());
      for (const char ch : input) {
        wide.push_back(static_cast<wchar_t>(static_cast<unsigned char>(ch)));
      }
      return wide;
    }

    std::wstring PathToWide(const std::string& input)
    {
      if (input.empty()) {
        return {};
      }
      // main(argv) and std::getenv on Windows use CP_ACP; prefer valid UTF-8, else fall back to CP_ACP.
      std::wstring wide = MultiByteToWide(input, CP_UTF8, MB_ERR_INVALID_CHARS);
      if (!wide.empty()) {
        return wide;
      }
      wide = MultiByteToWide(input, CP_ACP, 0);
      if (!wide.empty()) {
        return wide;
      }
      return Utf8ToWide(input);
    }

    std::wstring ResolveFullPath(const std::wstring& path)
    {
      if (path.empty()) {
        return {};
      }
      const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
      if (needed == 0) {
        return path;
      }
      std::wstring full(static_cast<std::size_t>(needed), L'\0');
      const DWORD written = GetFullPathNameW(path.c_str(), needed, full.data(), nullptr);
      if (written == 0 || written >= needed) {
        return path;
      }
      full.resize(static_cast<std::size_t>(written));
      return full;
    }

    std::wstring ParentDir(const std::wstring& path)
    {
      const auto pos = path.find_last_of(L"\\/");
      if (pos == std::wstring::npos) {
        return {};
      }
      if (pos == 2 && path.size() >= 3 && path[1] == L':') {
        return path.substr(0, 3);
      }
      return path.substr(0, pos);
    }

    std::string FormatCurrentTime()
    {
      const std::time_t tt = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
      std::tm tmBuf{};
      localtime_s(&tmBuf, &tt);
      char buf[16]{};
      std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
      return buf;
    }

    bool ShouldUseCustomColors()
    {
      HIGHCONTRASTW hc{};
      hc.cbSize = sizeof(hc);
      if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) &&
          (hc.dwFlags & HCF_HIGHCONTRASTON) != 0)
      {
        return false;
      }
      const COLORREF bg = GetSysColor(COLOR_WINDOW);
      const int lum = (GetRValue(bg) * 299 + GetGValue(bg) * 587 + GetBValue(bg) * 114) / 1000;
      return lum >= 128;
    }

    int ScalePx(int px, UINT dpi)
    {
      return MulDiv(px, static_cast<int>(dpi == 0 ? 96u : dpi), 96);
    }

    UINT QueryWindowDpi(HWND hwnd)
    {
      const UINT dpi = hwnd != nullptr ? GetDpiForWindow(hwnd) : 0;
      if (dpi != 0) {
        return dpi;
      }
      HDC dc = GetDC(nullptr);
      const UINT sysDpi = dc != nullptr ? static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX)) : 96u;
      if (dc != nullptr) {
        ReleaseDC(nullptr, dc);
      }
      return sysDpi == 0 ? 96u : sysDpi;
    }

    struct ColumnSpec
    {
      const wchar_t* title;
      int width;
      int format;
    };

    constexpr std::array<ColumnSpec, kColumnCount> kColumns = {{
      {L"ID", 64, LVCFMT_RIGHT},
      {L"Login", 112, LVCFMT_LEFT},
      {L"Role", 54, LVCFMT_CENTER},
      {L"State", 78, LVCFMT_LEFT},
      {L"Conn", 44, LVCFMT_CENTER},
      {L"Path", 52, LVCFMT_CENTER},
      {L"RTT", 70, LVCFMT_RIGHT},
      {L"Age", 58, LVCFMT_RIGHT},
      {L"Local Cand", 156, LVCFMT_LEFT},
      {L"Remote Cand", 156, LVCFMT_LEFT},
      {L"UDP", 54, LVCFMT_RIGHT},
      {L"TX (pkts / bytes)", 108, LVCFMT_RIGHT},
      {L"RX (pkts / bytes)", 108, LVCFMT_RIGHT},
      {L"Drops", 58, LVCFMT_RIGHT},
      {L"Restarts", 148, LVCFMT_LEFT},
    }};

    void SetListItemText(HWND list, int row, int col, const std::wstring& text)
    {
      wchar_t current[256]{};
      LVITEMW getItem{};
      getItem.iItem = row;
      getItem.iSubItem = col;
      getItem.pszText = current;
      getItem.cchTextMax = static_cast<int>(sizeof(current) / sizeof(current[0]));
      SendMessageW(list, LVM_GETITEMTEXTW, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(&getItem));
      if (text == current) {
        return;
      }
      LVITEMW setItem{};
      setItem.iSubItem = col;
      setItem.pszText = const_cast<wchar_t*>(text.c_str());
      SendMessageW(list, LVM_SETITEMTEXTW, static_cast<WPARAM>(row), reinterpret_cast<LPARAM>(&setItem));
    }

    class Win32AdapterUi final : public AdapterUi
    {
    public:
      Win32AdapterUi(AdapterDiagnosticsSource source, const AdapterUiOptions& options)
        : mSource(std::move(source))
        , mOptions(options)
      {
      }

      ~Win32AdapterUi() override
      {
        Stop();
      }

      void Start() override
      {
        if (mStarted) {
          return;
        }
        {
          std::lock_guard lock(mSyncMutex);
          mInitDone = false;
          mStopping = false;
          mHwnd = nullptr;
        }
        mShuttingDown = false;
        mRows.clear();
        mLastTitle.clear();
        mLastTooltip.clear();
        mLastHeader.clear();
        mLastHint.clear();
        mHintSetAt.reset();
        mSelectedPeerId.reset();
        mStarted = true;
        mThread = std::thread([this]() { ThreadMain(); });
      }

      void Stop() override
      {
        if (!mStarted) {
          return;
        }
        HWND hwnd = nullptr;
        {
          std::unique_lock lock(mSyncMutex);
          mStopping = true;
          mSyncCv.wait(lock, [this]() { return mInitDone; });
          hwnd = mHwnd;
        }
        if (hwnd != nullptr) {
          PostMessageW(hwnd, kMsgShutdown, 0, 0);
        }
        if (mThread.joinable()) {
          mThread.join();
        }
        mStarted = false;
      }

    private:
      struct RowMeta
      {
        std::int64_t remoteId = 0;
        bool offerer = false;
        PeerSeverity severity = PeerSeverity::Normal;
        std::array<PeerSeverity, kColumnCount> cellSeverity{};
        std::wstring tooltip;
      };

      void SetHintMessage(const std::wstring& msg)
      {
        mLastHint = msg;
        mHintSetAt = std::chrono::steady_clock::now();
        if (mHint != nullptr) {
          SetWindowTextW(mHint, mLastHint.c_str());
        }
      }

      void ClearHintMessage()
      {
        mLastHint.clear();
        mHintSetAt.reset();
      }

      void ThreadMain()
      {
        INITCOMMONCONTROLSEX icc{};
        icc.dwSize = sizeof(icc);
        icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
        InitCommonControlsEx(&icc);

        HINSTANCE hInstance = GetModuleHandleW(nullptr);
        mTaskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &Win32AdapterUi::StaticWndProc;
        wc.hInstance = hInstance;
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
        wc.lpszClassName = kWindowClass;
        mIconBig = static_cast<HICON>(LoadImageW(
          hInstance, MAKEINTRESOURCEW(IDI_FAF_LOGO), IMAGE_ICON,
          GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR
        ));
        mOwnsIconBig = (mIconBig != nullptr);
        mIconSmall = static_cast<HICON>(LoadImageW(
          hInstance, MAKEINTRESOURCEW(IDI_FAF_LOGO), IMAGE_ICON,
          GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR
        ));
        mOwnsIconSmall = (mIconSmall != nullptr);
        if (mIconBig == nullptr) {
          mIconBig = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
        }
        if (mIconSmall == nullptr) {
          mIconSmall = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
        }
        wc.hIcon = mIconBig;
        wc.hIconSm = mIconSmall;
        RegisterClassExW(&wc);

        const UINT initDpi = QueryWindowDpi(nullptr);
        HWND hwnd = CreateWindowExW(
          WS_EX_APPWINDOW,
          kWindowClass,
          kDefaultWindowTitle,
          WS_OVERLAPPEDWINDOW,
          CW_USEDEFAULT,
          CW_USEDEFAULT,
          ScalePx(1400, initDpi),
          ScalePx(560, initDpi),
          nullptr,
          nullptr,
          hInstance,
          this
        );

        bool shouldAbort = false;
        {
          std::lock_guard lock(mSyncMutex);
          mHwnd = hwnd;
          mInitDone = true;
          shouldAbort = mStopping;
        }
        mSyncCv.notify_all();

        if (hwnd == nullptr) {
          CleanupIcons();
          return;
        }

        if (shouldAbort) {
          DestroyWindow(hwnd);
          CleanupIcons();
          return;
        }

        if (mOptions.enableTray) {
          AddTrayIcon();
          SetTimer(hwnd, kTimerTrayTip, kTrayTipIntervalMs, nullptr);
        }

        if (mOptions.showOnStart) {
          if (mOptions.delayShowMs > 0) {
            SetTimer(hwnd, kTimerDelayedShow, static_cast<UINT>(mOptions.delayShowMs), nullptr);
          } else {
            ShowMainWindow();
          }
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
          if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            HideMainWindow();
            continue;
          }
          if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
          }
        }

        if (mSource.setFastRefresh) {
          mSource.setFastRefresh(false);
        }
        RemoveTrayIcon();
        CleanupIcons();
        CleanupFont();
      }

      void CleanupIcons()
      {
        if (mIconBig != nullptr && mOwnsIconBig) {
          DestroyIcon(mIconBig);
        }
        mIconBig = nullptr;
        mOwnsIconBig = false;
        if (mIconSmall != nullptr && mOwnsIconSmall) {
          DestroyIcon(mIconSmall);
        }
        mIconSmall = nullptr;
        mOwnsIconSmall = false;
      }

      void CleanupFont()
      {
        if (mFont != nullptr && mOwnsFont) {
          DeleteObject(mFont);
        }
        mFont = nullptr;
        mOwnsFont = false;
      }

      void RebuildFont(UINT dpi)
      {
        HFONT oldFont = mFont;
        const bool oldOwnsFont = mOwnsFont;

        HFONT newFont = nullptr;
        bool newOwnsFont = false;
        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi)) {
          newFont = CreateFontIndirectW(&ncm.lfMessageFont);
          newOwnsFont = (newFont != nullptr);
        }
        if (newFont == nullptr) {
          newFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
          newOwnsFont = false;
        }
        mFont = newFont;
        mOwnsFont = newOwnsFont;
        for (HWND ctrl : {mHeader, mPeerList, mBtnReconnect, mBtnOpenLog, mHint}) {
          if (ctrl != nullptr) {
            SendMessageW(ctrl, WM_SETFONT, reinterpret_cast<WPARAM>(mFont), TRUE);
          }
        }
        if (oldFont != nullptr && oldOwnsFont) {
          DeleteObject(oldFont);
        }
      }

      void ResizeColumns(UINT dpi)
      {
        if (mPeerList == nullptr) {
          return;
        }
        int fixedTotal = 0;
        const int lastIdx = static_cast<int>(kColumnCount) - 1;
        for (int i = 0; i < lastIdx; ++i) {
          const int w = ScalePx(kColumns[static_cast<std::size_t>(i)].width, dpi);
          fixedTotal += w;
          SendMessageW(mPeerList, LVM_SETCOLUMNWIDTH, static_cast<WPARAM>(i), w);
        }
        RECT rc{};
        GetClientRect(mPeerList, &rc);
        const int clientW = static_cast<int>(rc.right - rc.left);
        const int minLast = ScalePx(kColumns[static_cast<std::size_t>(lastIdx)].width, dpi);
        const int lastW = std::max(minLast, clientW - fixedTotal);
        SendMessageW(mPeerList, LVM_SETCOLUMNWIDTH, static_cast<WPARAM>(lastIdx), lastW);
      }

      void AddTrayIcon()
      {
        if (mTrayAdded || mHwnd == nullptr) {
          return;
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = mHwnd;
        nid.uID = kTrayIconId;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = kMsgTray;
        nid.hIcon = mIconSmall != nullptr ? mIconSmall : mIconBig;
        const std::wstring tip = mLastTooltip.empty() ? std::wstring(kDefaultTrayTooltip) : mLastTooltip;
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
          mTrayAdded = true;
          mLastTooltip = tip;
        }
      }

      void UpdateTrayTooltip(const bridge::BridgeSnapshot& snap)
      {
        if (!mTrayAdded || mHwnd == nullptr) {
          return;
        }
        const std::wstring tip = Utf8ToWide(FormatTrayTooltip(snap));
        if (tip == mLastTooltip) {
          return;
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = mHwnd;
        nid.uID = kTrayIconId;
        nid.uFlags = NIF_TIP;
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        if (Shell_NotifyIconW(NIM_MODIFY, &nid)) {
          mLastTooltip = tip;
        }
      }

      void RemoveTrayIcon()
      {
        if (!mTrayAdded || mHwnd == nullptr) {
          return;
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = mHwnd;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        mTrayAdded = false;
      }

      void CreateControls(HWND hwnd)
      {
        HINSTANCE hInstance = GetModuleHandleW(nullptr);
        mDpi = QueryWindowDpi(hwnd);

        mHeader = CreateWindowExW(
          0, L"STATIC", L"",
          WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
          0, 0, 100, 42,
          hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdHeader)), hInstance, nullptr
        );

        mPeerList = CreateWindowExW(
          WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
          0, 0, 100, 100,
          hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdPeerList)), hInstance, nullptr
        );
        ListView_SetExtendedListViewStyle(
          mPeerList,
          LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | LVS_EX_INFOTIP
        );

        for (int i = 0; i < static_cast<int>(kColumnCount); ++i) {
          LVCOLUMNW col{};
          col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
          col.fmt = kColumns[static_cast<std::size_t>(i)].format;
          col.cx = ScalePx(kColumns[static_cast<std::size_t>(i)].width, mDpi);
          col.pszText = const_cast<wchar_t*>(kColumns[static_cast<std::size_t>(i)].title);
          col.iSubItem = i;
          SendMessageW(mPeerList, LVM_INSERTCOLUMNW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&col));
        }

        mBtnReconnect = CreateWindowExW(
          0, L"BUTTON", L"Reconnect",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, 0, 100, 28,
          hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnReconnect)), hInstance, nullptr
        );

        mBtnOpenLog = CreateWindowExW(
          0, L"BUTTON", L"Open log",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, 0, 92, 28,
          hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdBtnOpenLog)), hInstance, nullptr
        );

        mHint = CreateWindowExW(
          0, L"STATIC", L"",
          WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX | SS_CENTERIMAGE,
          0, 0, 400, 28,
          hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdHint)), hInstance, nullptr
        );

        RebuildFont(mDpi);
        LayoutControls(hwnd);
        RefreshUi();
      }

      void LayoutControls(HWND hwnd)
      {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int w = std::max(ScalePx(320, mDpi), static_cast<int>(rc.right - rc.left));
        const int h = std::max(ScalePx(240, mDpi), static_cast<int>(rc.bottom - rc.top));

        const int margin = ScalePx(12, mDpi);
        const int gap = ScalePx(8, mDpi);
        const int headerH = ScalePx(56, mDpi);
        const int bottomH = ScalePx(30, mDpi);
        const int btnReconnectW = ScalePx(100, mDpi);
        const int btnOpenLogW = ScalePx(92, mDpi);
        const int listY = margin + headerH + ScalePx(6, mDpi);
        const int listH = std::max(ScalePx(80, mDpi), h - listY - bottomH - margin * 2);
        const int bottomY = listY + listH + margin;

        MoveWindow(mHeader, margin, margin, w - margin * 2, headerH, TRUE);
        MoveWindow(mPeerList, margin, listY, w - margin * 2, listH, TRUE);
        int x = margin;
        MoveWindow(mBtnReconnect, x, bottomY, btnReconnectW, bottomH, TRUE);
        x += btnReconnectW + gap;
        MoveWindow(mBtnOpenLog, x, bottomY, btnOpenLogW, bottomH, TRUE);
        x += btnOpenLogW + ScalePx(12, mDpi);
        MoveWindow(mHint, x, bottomY, std::max(ScalePx(60, mDpi), w - x - margin), bottomH, TRUE);
        ResizeColumns(mDpi);
      }

      void ShowMainWindow()
      {
        if (mHwnd == nullptr) {
          return;
        }
        KillTimer(mHwnd, kTimerDelayedShow);
        if (mSource.setFastRefresh) {
          mSource.setFastRefresh(true);
        }
        RefreshUi();
        if (IsIconic(mHwnd)) {
          ShowWindow(mHwnd, SW_RESTORE);
        } else {
          ShowWindow(mHwnd, SW_SHOW);
        }
        SetForegroundWindow(mHwnd);
        if (mPeerList != nullptr) {
          SetFocus(mPeerList);
        }
        SetTimer(mHwnd, kTimerRefresh, kRefreshIntervalMs, nullptr);
      }

      void HideMainWindow()
      {
        if (mHwnd == nullptr) {
          return;
        }
        KillTimer(mHwnd, kTimerRefresh);
        if (mSource.setFastRefresh) {
          mSource.setFastRefresh(false);
        }
        ShowWindow(mHwnd, SW_HIDE);
      }

      void ShowTrayMenu()
      {
        if (mHwnd == nullptr || !mSource.getSnapshot) {
          return;
        }
        const auto snap = mSource.getSnapshot();
        HMENU menu = CreatePopupMenu();
        if (menu == nullptr) {
          return;
        }
        AppendMenuW(menu, MF_STRING, kMenuShowWindow, L"Show window");
        const UINT logFlags = MF_STRING | (snap.logPath.empty() ? MF_GRAYED : 0);
        AppendMenuW(menu, logFlags, kMenuOpenLog, L"Open log");
        AppendMenuW(menu, logFlags, kMenuShowLogFolder, L"Show log in folder");
        SetMenuDefaultItem(menu, kMenuShowWindow, FALSE);

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(mHwnd);
        const UINT cmd = static_cast<UINT>(TrackPopupMenu(
          menu,
          TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
          pt.x,
          pt.y,
          0,
          mHwnd,
          nullptr
        ));
        DestroyMenu(menu);
        if (mShuttingDown) {
          return;
        }
        PostMessageW(mHwnd, WM_NULL, 0, 0);

        switch (cmd) {
          case kMenuShowWindow:
            ShowMainWindow();
            break;
          case kMenuOpenLog:
            DoOpenLog();
            break;
          case kMenuShowLogFolder:
            DoShowLogInExplorer();
            break;
          default:
            break;
        }
      }

      void ShowPeerContextMenu(int screenX, int screenY)
      {
        if (mHwnd == nullptr || !mSource.getSnapshot) {
          return;
        }
        const int sel = ListView_GetNextItem(mPeerList, -1, LVNI_SELECTED);
        const bool canReconnect = (sel >= 0 && static_cast<std::size_t>(sel) < mRows.size() &&
                                   mRows[static_cast<std::size_t>(sel)].offerer);
        const auto snap = mSource.getSnapshot();
        HMENU menu = CreatePopupMenu();
        if (menu == nullptr) {
          return;
        }
        AppendMenuW(menu, MF_STRING | (canReconnect ? 0 : MF_GRAYED), kMenuReconnect, L"Reconnect");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        const UINT logFlags = MF_STRING | (snap.logPath.empty() ? MF_GRAYED : 0);
        AppendMenuW(menu, logFlags, kMenuOpenLog, L"Open log");
        AppendMenuW(menu, logFlags, kMenuShowLogFolder, L"Show log in folder");

        const UINT cmd = static_cast<UINT>(TrackPopupMenu(
          menu,
          TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
          screenX,
          screenY,
          0,
          mHwnd,
          nullptr
        ));
        DestroyMenu(menu);
        if (mShuttingDown) {
          return;
        }
        switch (cmd) {
          case kMenuReconnect:
            DoReconnectSelected();
            break;
          case kMenuOpenLog:
            DoOpenLog();
            break;
          case kMenuShowLogFolder:
            DoShowLogInExplorer();
            break;
          default:
            break;
        }
      }

      void OpenFolderFallback(const std::wstring& pathW, const wchar_t* hintOnOk)
      {
        const std::wstring dirW = ParentDir(pathW);
        if (dirW.empty() || GetFileAttributesW(dirW.c_str()) == INVALID_FILE_ATTRIBUTES) {
          SetHintMessage(L"Log file and folder not found");
          return;
        }
        const auto res = reinterpret_cast<INT_PTR>(
          ShellExecuteW(mHwnd, L"open", dirW.c_str(), nullptr, nullptr, SW_SHOWNORMAL)
        );
        if (res > 32) {
          SetHintMessage(hintOnOk);
        } else {
          SetHintMessage(L"Failed to open log folder");
        }
      }

      void DoOpenLog()
      {
        if (!mSource.getSnapshot) {
          return;
        }
        const auto snap = mSource.getSnapshot();
        if (snap.logPath.empty()) {
          return;
        }
        const std::wstring pathW = ResolveFullPath(PathToWide(snap.logPath));
        if (GetFileAttributesW(pathW.c_str()) == INVALID_FILE_ATTRIBUTES) {
          OpenFolderFallback(pathW, L"Log file not created yet \x2014 opened folder");
          return;
        }
        const auto res = reinterpret_cast<INT_PTR>(
          ShellExecuteW(mHwnd, L"open", pathW.c_str(), nullptr, nullptr, SW_SHOWNORMAL)
        );
        if (res <= 32) {
          SetHintMessage(L"Failed to open log file");
        }
      }

      void DoShowLogInExplorer()
      {
        if (!mSource.getSnapshot) {
          return;
        }
        const auto snap = mSource.getSnapshot();
        if (snap.logPath.empty()) {
          return;
        }
        const std::wstring pathW = ResolveFullPath(PathToWide(snap.logPath));
        if (GetFileAttributesW(pathW.c_str()) == INVALID_FILE_ATTRIBUTES) {
          OpenFolderFallback(pathW, L"Log file not created yet \x2014 opened folder");
          return;
        }
        const std::wstring args = L"/select,\"" + pathW + L"\"";
        const auto res = reinterpret_cast<INT_PTR>(
          ShellExecuteW(mHwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL)
        );
        if (res <= 32) {
          SetHintMessage(L"Failed to open Explorer");
        }
      }

      void DoReconnectSelected()
      {
        const int sel = ListView_GetNextItem(mPeerList, -1, LVNI_SELECTED);
        if (sel < 0 || static_cast<std::size_t>(sel) >= mRows.size()) {
          return;
        }
        const auto& meta = mRows[static_cast<std::size_t>(sel)];
        if (!meta.offerer || !mSource.requestReconnect) {
          return;
        }
        mSource.requestReconnect(meta.remoteId);
        SetHintMessage(L"Reconnect requested for peer " + std::to_wstring(meta.remoteId));
      }

      void UpdateSelectionControls()
      {
        if (mBtnReconnect == nullptr || mHint == nullptr) {
          return;
        }
        if (mHintSetAt.has_value() && std::chrono::steady_clock::now() - *mHintSetAt >= kHintTtl) {
          ClearHintMessage();
        }
        const int sel = ListView_GetNextItem(mPeerList, -1, LVNI_SELECTED);
        if (sel < 0 || static_cast<std::size_t>(sel) >= mRows.size()) {
          mSelectedPeerId.reset();
          EnableWindow(mBtnReconnect, FALSE);
          const wchar_t* text = mLastHint.empty()
            ? L"Select an Offer peer to reconnect"
            : mLastHint.c_str();
          SetWindowTextW(mHint, text);
          return;
        }
        const auto& meta = mRows[static_cast<std::size_t>(sel)];
        mSelectedPeerId = meta.remoteId;
        if (meta.offerer) {
          EnableWindow(mBtnReconnect, TRUE);
          SetWindowTextW(mHint, mLastHint.empty() ? L"Ready" : mLastHint.c_str());
        } else {
          EnableWindow(mBtnReconnect, FALSE);
          SetWindowTextW(
            mHint,
            mLastHint.empty() ? L"Answerer peers wait for the remote offer" : mLastHint.c_str()
          );
        }
      }

      void RefreshUi()
      {
        if (mHwnd == nullptr || mHeader == nullptr || mPeerList == nullptr || !mSource.getSnapshot) {
          return;
        }
        auto snap = mSource.getSnapshot();

        const std::wstring title = Utf8ToWide(FormatWindowTitle(snap));
        if (title != mLastTitle) {
          mLastTitle = title;
          SetWindowTextW(mHwnd, title.c_str());
        }
        UpdateTrayTooltip(snap);

        const std::string nowStr = FormatCurrentTime();
        const std::wstring headerText = Utf8ToWide(FormatHeaderText(snap, nowStr));
        if (headerText != mLastHeader) {
          mLastHeader = headerText;
          SetWindowTextW(mHeader, headerText.c_str());
        }

        const bool hasLog = !snap.logPath.empty();
        if (IsWindowEnabled(mBtnOpenLog) != (hasLog ? TRUE : FALSE)) {
          EnableWindow(mBtnOpenLog, hasLog ? TRUE : FALSE);
        }

        SortPeers(snap.peers);

        bool sameShape = (snap.peers.size() == mRows.size());
        if (sameShape) {
          for (std::size_t i = 0; i < snap.peers.size(); ++i) {
            if (snap.peers[i].remoteId != mRows[i].remoteId) {
              sameShape = false;
              break;
            }
          }
        }

        if (!sameShape) {
          const int scrollX = GetScrollPos(mPeerList, SB_HORZ);
          const int topIndex = ListView_GetTopIndex(mPeerList);
          mRebuildingList = true;
          SendMessageW(mPeerList, WM_SETREDRAW, FALSE, 0);
          ListView_DeleteAllItems(mPeerList);
          mRows.clear();
          mRows.reserve(snap.peers.size());
          int reselectRow = -1;
          for (std::size_t i = 0; i < snap.peers.size(); ++i) {
            const auto& p = snap.peers[i];
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            std::wstring idText = std::to_wstring(p.remoteId);
            item.pszText = const_cast<wchar_t*>(idText.c_str());
            SendMessageW(mPeerList, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
            RowMeta meta;
            meta.remoteId = p.remoteId;
            meta.offerer = p.offerer;
            meta.severity = ClassifyPeerSeverity(p);
            mRows.push_back(std::move(meta));
            if (mSelectedPeerId.has_value() && *mSelectedPeerId == p.remoteId) {
              reselectRow = static_cast<int>(i);
            }
          }
          if (reselectRow >= 0) {
            ListView_SetItemState(mPeerList, reselectRow, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
          } else if (mSelectedPeerId.has_value()) {
            ClearHintMessage();
          }
          if (!mRows.empty() && (scrollX > 0 || topIndex > 0)) {
            RECT itemRc{};
            itemRc.left = LVIR_BOUNDS;
            SendMessageW(mPeerList, LVM_GETITEMRECT, 0, reinterpret_cast<LPARAM>(&itemRc));
            const int rowH = std::max(1, static_cast<int>(itemRc.bottom - itemRc.top));
            const int clampedTop = std::min(topIndex, static_cast<int>(mRows.size()) - 1);
            const int dx = scrollX - GetScrollPos(mPeerList, SB_HORZ);
            const int dy = (clampedTop - ListView_GetTopIndex(mPeerList)) * rowH;
            if (dx != 0 || dy != 0) {
              SendMessageW(mPeerList, LVM_SCROLL, static_cast<WPARAM>(dx), static_cast<LPARAM>(dy));
            }
          }
          SendMessageW(mPeerList, WM_SETREDRAW, TRUE, 0);
          RedrawWindow(mPeerList, nullptr, nullptr, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
          mRebuildingList = false;
        }

        bool severityChanged = false;
        for (std::size_t i = 0; i < snap.peers.size(); ++i) {
          const auto& p = snap.peers[i];
          auto& meta = mRows[i];
          const PeerSeverity sev = ClassifyPeerSeverity(p);
          if (meta.severity != sev) {
            meta.severity = sev;
            severityChanged = true;
          }
          for (std::size_t c = 0; c < kColumnCount; ++c) {
            const PeerSeverity csev = ClassifyCellSeverity(p, static_cast<PeerColumn>(c));
            if (meta.cellSeverity[c] != csev) {
              meta.cellSeverity[c] = csev;
              severityChanged = true;
            }
          }
          meta.offerer = p.offerer;
          meta.tooltip = Utf8ToWide(FormatPeerTooltip(p));
          const int row = static_cast<int>(i);
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Id), std::to_wstring(p.remoteId));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Login), Utf8ToWide(p.remoteLogin));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Role), p.offerer ? L"Offer" : L"Answer");
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::State), Utf8ToWide(netlink::IceStateName(p.state)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Conn), p.connected ? L"Yes" : L"No");
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Path), p.connected ? (p.usingRelay ? L"relay" : L"direct") : L"\x2014");
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Rtt), Utf8ToWide(FormatRtt(p)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Age), Utf8ToWide(FormatAge(p.lastActivityAgeMs)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::LocalCand), Utf8ToWide(FormatCandidate(p.localCandAddr, p.localCandType)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::RemoteCand), Utf8ToWide(FormatCandidate(p.remoteCandAddr, p.remoteCandType)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::UdpPort), std::to_wstring(p.localUdpPort));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Tx), Utf8ToWide(FormatTraffic(p.txPackets, p.txBytes)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Rx), Utf8ToWide(FormatTraffic(p.rxPackets, p.rxBytes)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Drops), Utf8ToWide(FormatDrops(p)));
          SetListItemText(mPeerList, row, static_cast<int>(PeerColumn::Restarts), Utf8ToWide(FormatRestarts(p)));
        }
        if (severityChanged) {
          InvalidateRect(mPeerList, nullptr, FALSE);
        }

        UpdateSelectionControls();
      }

      static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
      {
        Win32AdapterUi* self = nullptr;
        if (msg == WM_NCCREATE) {
          const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
          self = static_cast<Win32AdapterUi*>(cs->lpCreateParams);
          SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
          self->mHwnd = hwnd;
        } else {
          self = reinterpret_cast<Win32AdapterUi*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self != nullptr) {
          return self->WndProc(hwnd, msg, wp, lp);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
      }

      LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
      {
        if (mTaskbarCreatedMsg != 0 && msg == mTaskbarCreatedMsg) {
          if (mOptions.enableTray) {
            mTrayAdded = false;
            AddTrayIcon();
          }
          return 0;
        }

        switch (msg) {
          case WM_CREATE:
            CreateControls(hwnd);
            return 0;
          case WM_SIZE:
            LayoutControls(hwnd);
            return 0;
          case WM_DPICHANGED: {
            mDpi = LOWORD(wp) != 0 ? static_cast<UINT>(LOWORD(wp)) : QueryWindowDpi(hwnd);
            RebuildFont(mDpi);
            ResizeColumns(mDpi);
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            if (suggested != nullptr) {
              SetWindowPos(
                hwnd, nullptr,
                suggested->left, suggested->top,
                suggested->right - suggested->left,
                suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE
              );
            }
            LayoutControls(hwnd);
            return 0;
          }
          case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            const UINT dpi = mDpi != 0 ? mDpi : QueryWindowDpi(hwnd);
            mmi->ptMinTrackSize.x = ScalePx(760, dpi);
            mmi->ptMinTrackSize.y = ScalePx(320, dpi);
            return 0;
          }
          case WM_TIMER:
            if (wp == kTimerRefresh) {
              if (IsWindowVisible(hwnd)) {
                RefreshUi();
              } else {
                KillTimer(hwnd, kTimerRefresh);
              }
            } else if (wp == kTimerDelayedShow) {
              KillTimer(hwnd, kTimerDelayedShow);
              ShowMainWindow();
            } else if (wp == kTimerTrayTip) {
              if (mTrayAdded && !IsWindowVisible(hwnd) && mSource.getSnapshot) {
                UpdateTrayTooltip(mSource.getSnapshot());
              }
            }
            return 0;
          case WM_COMMAND:
            switch (LOWORD(wp)) {
              case kIdBtnReconnect:
                DoReconnectSelected();
                return 0;
              case kIdBtnOpenLog:
                DoOpenLog();
                return 0;
              default:
                break;
            }
            break;
          case WM_CONTEXTMENU:
            if (reinterpret_cast<HWND>(wp) == mPeerList) {
              const int x = static_cast<short>(LOWORD(lp));
              const int y = static_cast<short>(HIWORD(lp));
              if (x == -1 && y == -1) {
                POINT pt{};
                const int sel = ListView_GetNextItem(mPeerList, -1, LVNI_SELECTED);
                if (sel >= 0) {
                  RECT rc{};
                  rc.left = LVIR_BOUNDS;
                  SendMessageW(mPeerList, LVM_GETITEMRECT, static_cast<WPARAM>(sel), reinterpret_cast<LPARAM>(&rc));
                  pt.x = rc.left + ScalePx(20, mDpi);
                  pt.y = rc.bottom;
                }
                ClientToScreen(mPeerList, &pt);
                ShowPeerContextMenu(pt.x, pt.y);
              } else {
                ShowPeerContextMenu(x, y);
              }
              return 0;
            }
            break;
          case WM_NOTIFY: {
            const auto* hdr = reinterpret_cast<const NMHDR*>(lp);
            if (hdr == nullptr || hdr->idFrom != static_cast<UINT_PTR>(kIdPeerList)) {
              break;
            }
            if (hdr->code == NM_CUSTOMDRAW) {
              auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
              if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
              }
              if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                const auto idx = static_cast<std::size_t>(cd->nmcd.dwItemSpec);
                if (idx < mRows.size() && ShouldUseCustomColors() &&
                    ListView_GetItemState(mPeerList, static_cast<int>(idx), LVIS_SELECTED) == 0)
                {
                  return CDRF_NOTIFYSUBITEMDRAW;
                }
                return CDRF_DODEFAULT;
              }
              if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                const auto idx = static_cast<std::size_t>(cd->nmcd.dwItemSpec);
                const auto sub = static_cast<std::size_t>(cd->iSubItem);
                if (idx < mRows.size() && sub < kColumnCount) {
                  const PeerSeverity cellSev = mRows[idx].cellSeverity[sub];
                  const PeerSeverity rowSev = mRows[idx].severity;
                  if (cellSev == PeerSeverity::Error) {
                    cd->clrTextBk = RGB(255, 196, 196);
                    cd->clrText = RGB(0, 0, 0);
                    return CDRF_NEWFONT;
                  }
                  if (cellSev == PeerSeverity::Warning) {
                    cd->clrTextBk = RGB(255, 228, 168);
                    cd->clrText = RGB(0, 0, 0);
                    return CDRF_NEWFONT;
                  }
                  if (rowSev == PeerSeverity::Error) {
                    cd->clrTextBk = RGB(255, 232, 232);
                    cd->clrText = RGB(0, 0, 0);
                    return CDRF_NEWFONT;
                  }
                  if (rowSev == PeerSeverity::Warning) {
                    cd->clrTextBk = RGB(255, 246, 224);
                    cd->clrText = RGB(0, 0, 0);
                    return CDRF_NEWFONT;
                  }
                }
                return CDRF_DODEFAULT;
              }
            } else if (hdr->code == LVN_GETINFOTIPW) {
              auto* info = reinterpret_cast<NMLVGETINFOTIPW*>(lp);
              const auto idx = static_cast<std::size_t>(info->iItem);
              if (idx < mRows.size() && info->pszText != nullptr && info->cchTextMax > 0) {
                wcsncpy_s(
                  info->pszText,
                  static_cast<std::size_t>(info->cchTextMax),
                  mRows[idx].tooltip.c_str(),
                  _TRUNCATE
                );
              }
              return 0;
            } else if (!mRebuildingList && hdr->code == LVN_ITEMCHANGED) {
              const auto* nmlv = reinterpret_cast<const NMLISTVIEW*>(lp);
              if ((nmlv->uChanged & LVIF_STATE) &&
                  ((nmlv->uNewState ^ nmlv->uOldState) & LVIS_SELECTED))
              {
                ClearHintMessage();
                UpdateSelectionControls();
              }
            }
            break;
          }
          case kMsgTray:
            switch (LOWORD(lp)) {
              case WM_LBUTTONUP:
              case WM_LBUTTONDBLCLK:
                ShowMainWindow();
                return 0;
              case WM_RBUTTONUP:
              case WM_CONTEXTMENU:
                ShowTrayMenu();
                return 0;
              default:
                break;
            }
            return 0;
          case WM_CLOSE:
            HideMainWindow();
            return 0;
          case kMsgShutdown:
            mShuttingDown = true;
            EndMenu();
            KillTimer(hwnd, kTimerRefresh);
            KillTimer(hwnd, kTimerDelayedShow);
            KillTimer(hwnd, kTimerTrayTip);
            if (mSource.setFastRefresh) {
              mSource.setFastRefresh(false);
            }
            RemoveTrayIcon();
            DestroyWindow(hwnd);
            return 0;
          case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
          default:
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
      }

      AdapterDiagnosticsSource mSource;
      AdapterUiOptions mOptions;

      bool mStarted = false;
      std::mutex mSyncMutex;
      std::condition_variable mSyncCv;
      bool mInitDone = false;
      bool mStopping = false;
      HWND mHwnd = nullptr;
      std::thread mThread;

      UINT mDpi = 96;
      HICON mIconBig = nullptr;
      HICON mIconSmall = nullptr;
      bool mOwnsIconBig = false;
      bool mOwnsIconSmall = false;
      HFONT mFont = nullptr;
      bool mOwnsFont = false;
      HWND mHeader = nullptr;
      HWND mPeerList = nullptr;
      HWND mBtnReconnect = nullptr;
      HWND mBtnOpenLog = nullptr;
      HWND mHint = nullptr;

      UINT mTaskbarCreatedMsg = 0;
      bool mTrayAdded = false;
      bool mRebuildingList = false;
      bool mShuttingDown = false;

      std::wstring mLastTitle;
      std::wstring mLastTooltip;
      std::wstring mLastHeader;
      std::wstring mLastHint;
      std::optional<std::chrono::steady_clock::time_point> mHintSetAt;
      std::vector<RowMeta> mRows;
      std::optional<std::int64_t> mSelectedPeerId;
    };
  } // namespace

  std::unique_ptr<AdapterUi> CreateAdapterUi(
    AdapterDiagnosticsSource source,
    const AdapterUiOptions& options
  )
  {
    return std::make_unique<Win32AdapterUi>(std::move(source), options);
  }
} // namespace native_ice::ui

#endif // _WIN32
