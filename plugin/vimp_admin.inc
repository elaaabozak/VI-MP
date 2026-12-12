// VI-MP's admin menu in game (included by vimp_sync.cpp). For a server's staff only: the server says
// "ROLE admin" or "ROLE moderator" to this game (server.cfg admins= / moderators=, by Discord id).
//
//   F1  the menu, in tabs (Left / Right or Tab to switch, Up / Down to choose, Enter to do it):
//         PLAYERS   teleport to the one chosen (staff)
//         VEHICLES  the game's vehicles, made in front of you (admins; V still gives the next quick one)
//         WEAPONS   the game's weapons, given to you (admins)
//         TOOLS     your position (Enter or C copies it to the clipboard), fly mode and its speed (staff)
//   F2  the same menu with its command line:  /tp <id|name>   /car [model]   /players
//       /kick <id> [reason]   /ban <id> [reason]   /help
//   Esc or F1 again: back to the game.
//
// The menu is a small window of ours over the game's (its own thread, GDI). It never takes the keyboard
// (the game keeps it: taking it worked only while the mouse was over the menu): while it is open the keys
// come from ScriptHookVI's keyboard handler, and the game's controls are turned off (vimp_lua.inc's Tick). What needs the game (teleport, vehicle) is done by the script fiber (AdminTick).
// A vehicle is asked of the game the way VISE does it (its create request and handler offset for
// game build 1.0.2.1, MIT, letilav0), only when the build check of SpawnSupported() passed.
// Part of VI-MP (GPL-3.0-or-later).

namespace admin
{
    std::mutex g_lock;                 // this menu's state (never held with ::g_lock taken first)
    int g_role = 0;                    // 0 none, 1 moderator, 2 admin (ROLE)
    HWND g_window = nullptr, g_game = nullptr;
    bool g_open = false, g_console = false;
    int g_choice = 0;
    int g_tab = 0;                     // F1's tab: 0 players, 1 vehicles, 2 weapons, 3 tools
    int g_scroll = 0;                  // the first row shown
    float g_myX = 0, g_myY = 0, g_myZ = 0, g_myH = 0;   // this player's position (fiber), for TOOLS
    bool g_fly = false;                // fly mode (TOOLS), read by the fiber
    float g_flySpeed = 25.0f;          // m/s
    std::atomic<bool> g_keys[256];     // keys held in the game (ScriptHookVI's keyboard handler), for fly mode
    std::wstring g_input;
    std::deque<std::wstring> g_lines;  // the console's output, the last 10

    struct Row { int id; std::string name; float x, y, z, distance; };
    std::vector<Row> g_rows;           // the players, refreshed by the fiber

    struct Order { int kind; int target; UINT64 model; };   // 1 teleport, 2 vehicle, 3 clear, 4 vehicle by spec (target = index), 5 weapon (target = index)
    std::deque<Order> g_orders;

    // Vehicles VISE's catalog verified (MurmurHash3 model keys), V picks the next one.
    struct Car { const char* name; UINT64 model; };
    const Car kCars[] = {
        { "Bravado Banshee", 0x4892BE1F9E76DE37ull }, { "Grotti Itali RSX", 0xFC18EF4CCE88602Dull }, { "Emperor Sultan", 0x17E47FD641C94862ull },
        { "Pfister Comet S2", 0xF061C09618DF81F2ull }, { "Vapid Dominator", 0x01A1AE9AB2380F78ull }, { "'85 Dinka Blista", 0x2C2AED8CDC208C27ull },
        { "Progen Emerus", 0x9132B1FA6B156C7Cull }, { "Obey 8F Drafter", 0x23C17EE8ED35894Aull },
    };
    int g_nextCar = 0;

    void Say(const std::wstring& line)
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_lines.push_back(line);
        while (g_lines.size() > 10)
            g_lines.pop_front();
        if (g_window)
            InvalidateRect(g_window, nullptr, FALSE);
    }

    std::wstring W(const std::string& s)
    {
        std::wstring w(s.size() + 1, L'\0');
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), static_cast<int>(w.size()));
        w.resize(n > 0 ? n : 0);
        return w;
    }

    std::string U8(const std::wstring& w)
    {
        std::string s(w.size() * 4 + 1, '\0');
        const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), static_cast<int>(s.size()), nullptr, nullptr);
        s.resize(n > 0 ? n : 0);
        return s;
    }

    // A model's key from its name (MurmurHash3 x64 128, seed 0, low half, lower case), as the game keys them.
    UINT64 ModelKey(const std::string& name)
    {
        std::string d;
        for (char ch : name)
            d += static_cast<char>(tolower(static_cast<unsigned char>(ch)));
        auto rotl = [](UINT64 x, int r) { return (x << r) | (x >> (64 - r)); };
        auto fmix = [](UINT64 k) {
            k ^= k >> 33;
            k *= 0xff51afd7ed558ccdull;
            k ^= k >> 33;
            k *= 0xc4ceb9fe1a85ec53ull;
            k ^= k >> 33;
            return k;
        };
        const UINT64 c1 = 0x87c37b91114253d5ull, c2 = 0x4cf5ad432745937full;
        UINT64 h1 = 0, h2 = 0;
        const size_t n = d.size(), blocks = n / 16;
        auto word = [&](size_t at, size_t len) {
            UINT64 v = 0;
            for (size_t b = 0; b < len; ++b)
                v |= static_cast<UINT64>(static_cast<unsigned char>(d[at + b])) << (8 * b);
            return v;
        };
        for (size_t i = 0; i < blocks; ++i)
        {
            UINT64 k1 = word(i * 16, 8), k2 = word(i * 16 + 8, 8);
            k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
            h1 = rotl(h1, 27); h1 += h2; h1 = h1 * 5 + 0x52dce729;
            k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
            h2 = rotl(h2, 31); h2 += h1; h2 = h2 * 5 + 0x38495ab5;
        }
        const size_t tail = blocks * 16, rest = n & 15;
        if (rest > 8)
        {
            UINT64 k2 = word(tail + 8, rest - 8);
            k2 *= c2; k2 = rotl(k2, 33); k2 *= c1; h2 ^= k2;
        }
        if (rest > 0)
        {
            UINT64 k1 = word(tail, rest < 8 ? rest : 8);
            k1 *= c1; k1 = rotl(k1, 31); k1 *= c2; h1 ^= k1;
        }
        h1 ^= n; h2 ^= n;
        h1 += h2; h2 += h1;
        h1 = fmix(h1); h2 = fmix(h2);
        h1 += h2;
        return h1;
    }

    // --- The menu window ---------------------------------------------------------------------
    // Two small panels: F1 the players (choose, teleport, vehicle), F2 the command console. One at a time.
    constexpr int kW = 420, kH = 380;            // F1
    constexpr int kConsoleW = 500, kConsoleH = 230;   // F2
    SIZE PanelSize(bool console) { return console ? SIZE{ kConsoleW, kConsoleH } : SIZE{ kW, kH }; }

    // The rows of F1's tab (under g_lock): left text, right text.
    std::vector<std::pair<std::wstring, std::wstring>> RowsLocked()
    {
        std::vector<std::pair<std::wstring, std::wstring>> rows;
        wchar_t right[64];
        if (g_tab == 0)
            for (const Row& r : g_rows)
            {
                swprintf_s(right, L"%.0f m", r.distance);
                rows.push_back({ std::to_wstring(r.id) + L"   " + W(r.name), right });
            }
        else if (g_tab == 1 && g_role == 2)
            for (const Spec& v : kVehicleSpecs)
                rows.push_back({ W(v.label), L"" });
        else if (g_tab == 2 && g_role == 2)
            for (const Spec& w : kWeaponSpecs)
                rows.push_back({ W(w.label), L"" });
        else if (g_tab == 3 && g_role)
        {
            wchar_t pos[160];
            swprintf_s(pos, L"%.2f, %.2f, %.2f  (heading %.2f)", g_myX, g_myY, g_myZ, g_myH);
            rows.push_back({ pos, L"copy" });
            rows.push_back({ L"Fly mode (W A S D, Space up, Ctrl down, Shift fast)", g_fly ? L"ON" : L"OFF" });
            swprintf_s(right, L"%.0f m/s", g_flySpeed);
            rows.push_back({ L"Fly speed", right });
        }
        return rows;
    }

    int RowCountLocked() { return static_cast<int>(RowsLocked().size()); }

    void Paint(HWND hwnd)
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT c;
        GetClientRect(hwnd, &c);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, c.right, c.bottom);
        HGDIOBJ old = SelectObject(mem, bmp);
        HBRUSH bg = CreateSolidBrush(RGB(58, 26, 72));
        FillRect(mem, &c, bg);
        DeleteObject(bg);
        HBRUSH accent = CreateSolidBrush(RGB(233, 30, 140));
        RECT bar{ 0, 0, c.right, 3 };
        FillRect(mem, &bar, accent);
        SetBkMode(mem, TRANSPARENT);
        HFONT title = CreateFontW(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Bahnschrift SemiBold Condensed");
        HFONT normal = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HFONT small = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HGDIOBJ oldFont = SelectObject(mem, title);
        std::lock_guard<std::mutex> l(g_lock);
        SetTextColor(mem, RGB(255, 255, 255));
        RECT t{ 14, 8, c.right - 14, 34 };
        const wchar_t* name = g_console ? L"CONSOLE" : g_role == 2 ? L"ADMIN" : g_role == 1 ? L"MODERATOR" : L"PLAYERS";
        DrawTextW(mem, name, -1, &t, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        SelectObject(mem, small);
        SetTextColor(mem, RGB(255, 170, 215));
        RECT hint{ 14, 34, c.right - 14, 50 };
        const wchar_t* keys = g_console ? L"Enter send  \x2022  /help  \x2022  F1 menu  \x2022  Esc close"
                            : g_role ? L"\x2190\x2192 tab  \x2022  \x2191\x2193 choose  \x2022  Enter  \x2022  F2 console  \x2022  Esc"
                                     : L"F2 console  \x2022  Esc close";
        DrawTextW(mem, keys, -1, &hint, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (!g_console)
        {
            // F1: the tabs, then the chosen tab's rows (scrolled to keep the chosen one in view).
            static const wchar_t* const kTabs[] = { L"PLAYERS", L"VEHICLES", L"WEAPONS", L"TOOLS" };
            SelectObject(mem, small);
            int tx = 14;
            for (int i = 0; i < 4; ++i)
            {
                SIZE sz{};
                GetTextExtentPoint32W(mem, kTabs[i], static_cast<int>(wcslen(kTabs[i])), &sz);
                RECT tr{ tx - 6, 52, tx + sz.cx + 6, 70 };
                if (i == g_tab)
                    FillRect(mem, &tr, accent);
                SetTextColor(mem, i == g_tab ? RGB(255, 255, 255) : RGB(200, 170, 215));
                DrawTextW(mem, kTabs[i], -1, &tr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
                tx += sz.cx + 18;
            }
            SelectObject(mem, normal);
            const std::vector<std::pair<std::wstring, std::wstring>> rows = RowsLocked();
            const int top = 76, rowH = 26;
            const int visible = std::max<int>(1, (c.bottom - 8 - top) / rowH);
            if (g_choice < g_scroll)
                g_scroll = g_choice;
            if (g_choice >= g_scroll + visible)
                g_scroll = g_choice - visible + 1;
            if (rows.empty())
            {
                SetTextColor(mem, RGB(200, 180, 215));
                RECT r{ 14, top, c.right - 14, top + rowH };
                DrawTextW(mem, g_tab == 0 ? L"No other player in the game." : L"Staff only.", -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            }
            for (int i = g_scroll, y = top; i < static_cast<int>(rows.size()) && i < g_scroll + visible; ++i, y += rowH)
            {
                RECT r{ 8, y, c.right - 8, y + rowH - 2 };
                const bool chosen = i == g_choice;
                if (chosen)
                {
                    HBRUSH white = CreateSolidBrush(RGB(250, 245, 252));
                    FillRect(mem, &r, white);
                    DeleteObject(white);
                }
                SetTextColor(mem, chosen ? RGB(60, 20, 70) : RGB(255, 255, 255));
                RECT lr{ r.left + 8, r.top, r.right - 90, r.bottom };
                DrawTextW(mem, rows[i].first.c_str(), -1, &lr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
                RECT rr{ r.right - 90, r.top, r.right - 8, r.bottom };
                DrawTextW(mem, rows[i].second.c_str(), -1, &rr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
            }
        }
        else
        {
            // F2: the console, its answers and the line typed.
            RECT box{ 8, 56, c.right - 8, c.bottom - 8 };
            HBRUSH dark = CreateSolidBrush(RGB(30, 12, 40));
            FillRect(mem, &box, dark);
            DeleteObject(dark);
            SelectObject(mem, small);
            SetTextColor(mem, RGB(220, 205, 235));
            const int rows = (box.bottom - box.top - 34) / 16;
            size_t first = g_lines.size() > static_cast<size_t>(rows) ? g_lines.size() - rows : 0;
            int ly = box.top + 6;
            for (size_t i = first; i < g_lines.size(); ++i, ly += 16)
            {
                RECT lr{ box.left + 8, ly, box.right - 8, ly + 16 };
                DrawTextW(mem, g_lines[i].c_str(), -1, &lr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
            RECT in{ box.left, box.bottom - 26, box.right, box.bottom };
            FillRect(mem, &in, accent);
            SetTextColor(mem, RGB(255, 255, 255));
            RECT ir{ in.left + 8, in.top, in.right - 8, in.bottom };
            const std::wstring prompt = L"> " + g_input + ((GetTickCount64() / 500) % 2 ? L"_" : L"");
            DrawTextW(mem, prompt.c_str(), -1, &ir, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        }
        DeleteObject(accent);
        BitBlt(dc, 0, 0, c.right, c.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, oldFont);
        DeleteObject(title);
        DeleteObject(normal);
        DeleteObject(small);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
    }

    void Close();
    void Press(DWORD key);
    void Command(const std::wstring& text);

    void Teleport(int index)
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (index < 0 || index >= static_cast<int>(g_rows.size()) || !g_role)
            return;
        g_orders.push_back({ 1, g_rows[index].id, 0 });
    }

    void Vehicle(UINT64 model, const char* name)
    {
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (g_role != 2)
                return;
            g_orders.push_back({ 2, 0, model });
        }
        Say(L"Vehicle: " + W(name) + L" (in front of you)");
    }

    // This player's position, as text, to the clipboard ("x, y, z, heading").
    void CopyPosition()
    {
        wchar_t text[160];
        {
            std::lock_guard<std::mutex> l(g_lock);
            swprintf_s(text, L"%.2f, %.2f, %.2f, %.2f", g_myX, g_myY, g_myZ, g_myH);
        }
        bool ok = false;
        if (OpenClipboard(g_window))
        {
            EmptyClipboard();
            const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
            if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes))
            {
                if (void* p = GlobalLock(mem))
                {
                    memcpy(p, text, bytes);
                    GlobalUnlock(mem);
                    ok = SetClipboardData(CF_UNICODETEXT, mem) != nullptr;
                }
                if (!ok)
                    GlobalFree(mem);
            }
            CloseClipboard();
        }
        Say(ok ? std::wstring(L"Position copied: ") + text : std::wstring(L"Could not copy the position."));
    }

    // Enter on F1's row.
    void Activate(int tab, int choice)
    {
        int role;
        {
            std::lock_guard<std::mutex> l(g_lock);
            role = g_role;
        }
        if (tab == 0)
            Teleport(choice);
        else if (tab == 1 && role == 2 && choice >= 0 && choice < static_cast<int>(sizeof(kVehicleSpecs) / sizeof(kVehicleSpecs[0])))
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_orders.push_back({ 4, choice, 0 });
        }
        else if (tab == 2 && role == 2 && choice >= 0 && choice < static_cast<int>(sizeof(kWeaponSpecs) / sizeof(kWeaponSpecs[0])))
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_orders.push_back({ 5, choice, 0 });
        }
        else if (tab == 3 && role)
        {
            if (choice == 0)
                CopyPosition();
            else if (choice == 1)
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_fly = !g_fly;
            }
            else if (choice == 2)
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_flySpeed = g_flySpeed < 15 ? 25.0f : g_flySpeed < 50 ? 60.0f : g_flySpeed < 100 ? 150.0f : 10.0f;
            }
        }
    }

    // The game can be seen: it (or a window of ours) is in front, or what is in front is on another screen (the
    // mouse on a second monitor must not hide the menus and the overlays).
    bool GameShown(HWND game)
    {
        HWND front = GetForegroundWindow();
        DWORD pid = 0;
        GetWindowThreadProcessId(front, &pid);
        if (pid == GetCurrentProcessId())
            return true;
        if (!game || !front || !IsWindow(game) || IsIconic(game))
            return false;
        return MonitorFromWindow(front, MONITOR_DEFAULTTONEAREST) != MonitorFromWindow(game, MONITOR_DEFAULTTONEAREST);
    }

    // A key for the open menu (from the game's keyboard handler, or the window itself).
    void Key(DWORD wp)
    {
        bool console;
        {
            std::lock_guard<std::mutex> l(g_lock);
            console = g_console;
        }
        if (wp == VK_ESCAPE)
            Close();
        else if (wp == VK_F1 || wp == VK_F2 || wp == VK_F9)
            Press(static_cast<DWORD>(wp));   // the same as in the game: open, switch or close
        else if (console)
        {
            if (wp == VK_RETURN)
            {
                std::wstring text;
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    text.swap(g_input);
                }
                Command(text);
            }
            else if (wp == VK_BACK)
            {
                std::lock_guard<std::mutex> l(g_lock);
                if (!g_input.empty())
                    g_input.pop_back();
            }
        }
        else if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_TAB)
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_tab = (g_tab + (wp == VK_LEFT ? 3 : 1)) % 4;
            g_choice = 0;
            g_scroll = 0;
        }
        else if (wp == VK_UP || wp == VK_DOWN || wp == VK_PRIOR || wp == VK_NEXT)
        {
            std::lock_guard<std::mutex> l(g_lock);
            const int n = RowCountLocked();
            const int step = (wp == VK_PRIOR || wp == VK_NEXT) ? 10 : 1;
            if (n)
                g_choice = (wp == VK_UP || wp == VK_PRIOR) ? std::max(0, g_choice - step) : std::min(n - 1, g_choice + step);
        }
        else if (wp == VK_RETURN || (wp == 'C' && g_tab == 3))
        {
            int choice, tab;
            {
                std::lock_guard<std::mutex> l(g_lock);
                choice = g_choice;
                tab = g_tab;
            }
            Activate(tab, choice);
        }
        else if (wp == 'V')
        {
            const Car& car = kCars[g_nextCar++ % (sizeof(kCars) / sizeof(kCars[0]))];
            Vehicle(car.model, car.name);
        }
        if (g_window)
            InvalidateRect(g_window, nullptr, FALSE);
    }

    // A character typed in the console.
    void Char(wchar_t wp)
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_console && wp >= 32 && g_input.size() < 120)
            g_input += static_cast<wchar_t>(wp);
        if (g_window)
            InvalidateRect(g_window, nullptr, FALSE);
    }

    LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        switch (msg)
        {
        case WM_PAINT:
            Paint(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
        {
            // Only over the game: when another program comes in front of it (Discord, a browser, the
            // desktop) on the same screen, the menu hides; it shows again when the game is in front.
            bool open;
            {
                std::lock_guard<std::mutex> l(g_lock);
                open = g_open;
            }
            HWND game;
            {
                std::lock_guard<std::mutex> l(g_lock);
                game = g_game;
            }
            const bool ours = GameShown(game);
            if (open && !ours && IsWindowVisible(hwnd))
                ShowWindow(hwnd, SW_HIDE);
            else if (open && ours && !IsWindowVisible(hwnd))
            {
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            // It follows the game's window (moved, resized), at the same place over it, and stays above it.
            if (open && ours && IsWindowVisible(hwnd))
            {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                RECT gr{};
                if (g_game && GetWindowRect(g_game, &gr))
                    SetWindowPos(hwnd, nullptr, gr.left + 30, gr.top + 50, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_KEYDOWN:
            Key(static_cast<DWORD>(wp));
            return 0;
        case WM_CHAR:
            Char(static_cast<wchar_t>(wp));
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void Close()
    {
        for (auto& k : g_keys)
            k = false;   // keys held when the menu took the keyboard are not seen going up
        HWND game;
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_open = false;
            g_console = false;
            game = g_game;
        }
        if (g_window)
            ShowWindow(g_window, SW_HIDE);
        (void)game;
    }

    DWORD WINAPI WindowThread(LPVOID)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"VI-MP admin";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, wc.lpszClassName, L"VI-MP admin", WS_POPUP, 40, 40, kW, kH, nullptr,
                                    nullptr, wc.hInstance, nullptr);
        SetLayeredWindowAttributes(hwnd, 0, 238, LWA_ALPHA);
        SetTimer(hwnd, 1, 250, nullptr);
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_window = hwnd;
        }
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        return 0;
    }

    // F1 / F2 in the game (ScriptHookVI's keyboard handler, the game's thread).
    // F1 / F2 / F9, from the game or from the menu itself (a press can come from both: one counts).
    // F1 players, F2 console: closed -> opened at the game's top left; open on the same -> closed;
    // open on the other -> switched in place. F9 (the performance panel) closes the menu.
    void Press(DWORD key)
    {
        static std::atomic<ULONGLONG> last{ 0 };
        const ULONGLONG now = GetTickCount64();
        if (now - last.load() < 300)
            return;
        last = now;
        static bool started = false;
        if (!started && key != VK_F9)
        {
            started = true;
            if (HANDLE t = CreateThread(nullptr, 0, WindowThread, nullptr, 0, nullptr))
                CloseHandle(t);
            for (int i = 0; i < 50 && !g_window; ++i)
                Sleep(10);
        }
        bool open, console;
        HWND window;
        {
            std::lock_guard<std::mutex> l(g_lock);
            open = g_open;
            console = g_console;
            window = g_window;
        }
        if (!window)
            return;
        const bool want = key == VK_F2;
        if (key == VK_F9 || (open && console == want))
        {
            if (open)
                Close();
            return;
        }
        if (open)
        {
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_console = want;
            }
            const SIZE sz = PanelSize(want);
            SetWindowPos(window, HWND_TOPMOST, 0, 0, sz.cx, sz.cy, SWP_NOMOVE | SWP_NOACTIVATE);
            InvalidateRect(window, nullptr, FALSE);
            return;
        }
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_game = GetForegroundWindow();
            g_open = true;
            g_console = want;
        }
        RECT gr{};
        const SIZE sz = PanelSize(want);
        if (g_game && GetWindowRect(g_game, &gr))
            SetWindowPos(window, HWND_TOPMOST, gr.left + 30, gr.top + 50, sz.cx, sz.cy, SWP_SHOWWINDOW | SWP_NOACTIVATE);
        else
            ShowWindow(window, SW_SHOWNOACTIVATE);
        // The game keeps the keyboard: OnKey hands the keys to the menu while it is open.
        InvalidateRect(window, nullptr, FALSE);
    }

    void OnKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL wasDownBefore, BOOL isUpNow)
    {
        if (key < 256)
            g_keys[key] = !isUpNow;   // held keys, for fly mode (no polling of the keyboard)
        if (isUpNow || wasDownBefore)
            return;
        if (key == VK_F1 || key == VK_F2 || key == VK_F9)
            return Press(key);
        bool open, console;
        {
            std::lock_guard<std::mutex> l(g_lock);
            open = g_open;
            console = g_console;
        }
        if (!open)
            return;
        // The menu's keys, and in the console the characters they make (keyboard layout, Shift, AltGr).
        Key(key);
        if (console && key != VK_RETURN && key != VK_BACK && key != VK_ESCAPE)
        {
            BYTE state[256] = {};
            if (g_keys[VK_SHIFT] || g_keys[VK_LSHIFT] || g_keys[VK_RSHIFT]) state[VK_SHIFT] = 0x80;
            if (g_keys[VK_CONTROL] || g_keys[VK_LCONTROL] || g_keys[VK_RCONTROL]) state[VK_CONTROL] = 0x80;
            if (g_keys[VK_MENU] || g_keys[VK_LMENU] || g_keys[VK_RMENU]) state[VK_MENU] = 0x80;
            if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 0x01;
            wchar_t buf[8] = {};
            HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
            const int n = ToUnicodeEx(key, MapVirtualKeyExW(key, MAPVK_VK_TO_VSC, layout), state, buf, 8, 4, layout);
            for (int i = 0; i < n; ++i)
                Char(buf[i]);
        }
    }

    void Command(const std::wstring& text)
    {
        std::wstring t = text;
        while (!t.empty() && t[0] == L' ')
            t.erase(0, 1);
        if (!t.empty() && t[0] == L'/')
            t.erase(0, 1);
        if (t.empty())
            return;
        Say(L"> " + text);
        const size_t sp = t.find(L' ');
        std::wstring cmd = t.substr(0, sp), arg = sp == std::wstring::npos ? L"" : t.substr(sp + 1);
        for (wchar_t& ch : cmd)
            ch = towlower(ch);
        int role;
        {
            std::lock_guard<std::mutex> l(g_lock);
            role = g_role;
        }
        if (cmd == L"help")
        {
            Say(L"/players  /clear  /tp <id|name>  /car [model]  /cars  /pos  /fly  /kick <id> [why]  /ban <id> [why]  /bans  /unban <id|IP>");
            return;
        }
        if (cmd == L"clear")
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_orders.push_back({ 3, 0, 0 });
            return;
        }
        if (cmd == L"cars")
        {
            // The vehicle list (for /car <number or model>).
            std::wstring line;
            for (std::size_t i = 0; i < sizeof(kCars) / sizeof(kCars[0]); ++i)
            {
                line += std::to_wstring(i + 1) + L" " + W(kCars[i].name) + L"   ";
                if (line.size() > 70)
                {
                    Say(line);
                    line.clear();
                }
            }
            if (!line.empty())
                Say(line);
            return;
        }
        if (cmd == L"players")
        {
            std::lock_guard<std::mutex> l(g_lock);
            for (const Row& r : g_rows)
            {
                wchar_t line[200];
                swprintf_s(line, L"  %d  %s  (%.0f m)", r.id, W(r.name).c_str(), r.distance);
                g_lines.push_back(line);
            }
            while (g_lines.size() > 10)
                g_lines.pop_front();
            return;
        }
        if (!role)
        {
            Say(L"Not staff on this server.");
            return;
        }
        if (cmd == L"pos")
        {
            CopyPosition();
            return;
        }
        if (cmd == L"fly")
        {
            bool on;
            {
                std::lock_guard<std::mutex> l(g_lock);
                g_fly = !g_fly;
                on = g_fly;
            }
            Say(on ? L"Fly mode on." : L"Fly mode off.");
            return;
        }
        if (cmd == L"tp")
        {
            int found = -1;
            {
                std::lock_guard<std::mutex> l(g_lock);
                for (size_t i = 0; i < g_rows.size(); ++i)
                    if (std::to_wstring(g_rows[i].id) == arg || _wcsicmp(W(g_rows[i].name).c_str(), arg.c_str()) == 0)
                        found = static_cast<int>(i);
            }
            if (found < 0)
                Say(L"No player " + arg + L" (see /players).");
            else
                Teleport(found);
        }
        else if (cmd == L"car")
        {
            if (role != 2)
                Say(L"Vehicles: admins only.");
            else if (arg.empty())
            {
                const Car& car = kCars[g_nextCar++ % (sizeof(kCars) / sizeof(kCars[0]))];
                Vehicle(car.model, car.name);
            }
            else if (const int k = _wtoi(arg.c_str()); k >= 1 && k <= static_cast<int>(sizeof(kCars) / sizeof(kCars[0])))
                Vehicle(kCars[k - 1].model, kCars[k - 1].name);   // /car <number> from /cars
            else
                Vehicle(ModelKey(U8(arg)), U8(arg).c_str());
        }
        else if (cmd == L"kick" || cmd == L"ban" || cmd == L"unban" || cmd == L"bans")
        {
            std::lock_guard<std::mutex> l(::g_lock);
            g_adminOut.push_back("ADMIN\t" + U8(cmd) + "\t" + U8(arg));   // sent by the network thread
        }
        else
            Say(L"Unknown command (/help).");
    }

    // --- The fiber's part: the player list, and the orders that need the game ------------------
    UINT64 g_carModel = 0;
    ULONGLONG g_carSince = 0;

    // The game's vehicle request handler (1.0.2.1), guarded: no C++ objects here (SEH).
    UINT32 SubmitGuarded(void* request, int* status)
    {
        alignas(16) UINT64 callbacks[12] = {};
        __try
        {
            return reinterpret_cast<UINT32 (*)(void*, const void*, int*)>(g_base + 0x04ABE250ull)(request, callbacks, status);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            *status = -2;
            return 0xFFFFFFFF;
        }
    }

    // A vehicle in front of the player: the game's create request (VISE's reading), once its model is in.
    void SubmitVehicle(UINT64 model, const Vector3& at, float heading)
    {
        struct alignas(16) Request
        {
            UINT64 model;
            UINT32 randomType, reserved0;
            void* variation;
            UINT32 variationHash;
            INT32 region;
            float position[4];
            float heading, groundOffset;
            UINT8 flags[0x18];
            float tuning, placementRadius;
            UINT64 reserved1;
            UINT32 modCapacity, modCount;
            UINT32* mods;
            UINT32 inlineMods[9];
            UINT32 reserved2[3];
            float rotation[4];
            UINT32 scriptHash;
            INT32 sourceIndex;
            float extraTuning;
            UINT32 reserved3;
        };
        static_assert(sizeof(Request) == 0xC0, "the game's vehicle request");
        Request req{};
        req.model = model;
        req.region = -1;
        req.position[0] = at.x - sinf(heading) * 5.0f;
        req.position[1] = at.y + cosf(heading) * 5.0f;
        req.position[2] = at.z + 0.5f;
        req.heading = heading;
        req.flags[0x3A - 0x38] = 1;
        req.flags[0x45 - 0x38] = 1;
        req.placementRadius = 3.0f;
        req.modCapacity = 9;
        req.mods = req.inlineMods;
        req.sourceIndex = -1;
        int status = -1;
        const UINT32 id = SubmitGuarded(&req, &status);
        if (status == 5 && id != 0xFFFFFFFF)
        {
            ::g_adminSpawns.push_back({ req.position[0], req.position[1], req.position[2], GetTickCount64() });   // kept by the clean-up
            {
                // The others make it too, at once (VEH, relayed by the server): before, they saw it only once
                // it was driven.
                char line[160];
                sprintf_s(line, "VEH\t%llu\t%.3f\t%.3f\t%.3f\t%.3f", model, req.position[0], req.position[1], req.position[2], heading);
                std::lock_guard<std::mutex> l(::g_lock);
                g_adminOut.push_back(line);
            }
            Say(L"Vehicle on its way.");
        }
        else
            Say(L"The game refused the vehicle (status " + std::to_wstring(status) + L").");
    }

    // A name's joaat (lower case), as the game keys its specs.
    UINT32 Joaat(const char* s)
    {
        UINT32 h = 0;
        for (; *s; ++s)
        {
            char c = *s;
            if (c >= 'A' && c <= 'Z')
                c += 32;
            h += static_cast<BYTE>(c);
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        return h;
    }

    // A vehicle spec's model key: the game's own lookup (_GET_VEHICLE_MODEL_FROM_ITEM, as nanoeray's trainer
    // does), else the key of the model's name (the spec without its "_base_spec" tail).
    UINT64 ModelOfSpec(const char* spec)
    {
        constexpr UINT64 kModelFromItem = 0x745232A5EAF4CDBFull;
        UINT64 model = shviNativeExists(kModelFromItem) ? invoke<UINT64>(kModelFromItem, static_cast<DWORD>(Joaat(spec))) : 0;
        if (!model)
        {
            std::string name = spec;
            const size_t cut = name.find('_');
            model = ModelKey(cut == std::string::npos ? name : name.substr(0, cut));
        }
        return model;
    }

    // A weapon given to the player, by the game's own inventory functions (nanoeray's trainer, MIT): the
    // script native for it needs a script callback a mod cannot supply, so its two inner steps are called.
    // Their addresses are for one game build and are checked (their first bytes) before use: -100 when this
    // build differs. Returns the request id (> 0), or a negative step number.
    int GiveWeaponGuarded(UINT8* base, const Entity& ped, UINT32 spec, int ammo)
    {
        auto lockEnter = reinterpret_cast<void (*)(void*)>(base + 0x4b40);
        auto lockLeave = reinterpret_cast<void (*)(void*)>(base + 0x4d9dab0);
        auto parse = reinterpret_cast<bool (*)(void*, void*, void*)>(base + 0x192da80);
        auto give = reinterpret_cast<void (*)(void*, void*, int*, void*)>(base + 0x192d2a0);
        struct alignas(32) Block { UINT8 raw[0x140]; };
        static Block opts, out, req, res, who;
        memset(&opts, 0, sizeof opts);
        memset(&out, 0, sizeof out);
        memset(&req, 0, sizeof req);
        memset(&res, 0, sizeof res);
        memcpy(who.raw, &ped, 16);
        memcpy(opts.raw + 0x10, &spec, 4);
        int mode = 1;
        memcpy(opts.raw + 0x18, &mode, 4);
        memcpy(opts.raw + 0x1C, &ammo, 4);
        UINT64 tag = 0xA1212100;
        memcpy(out.raw + 0x78, &tag, 8);
        int result = -1, other = -1;
        __try
        {
            lockEnter(base + 0xaad44e0);
            if (!parse(who.raw, opts.raw, out.raw))
                result = -11;
            else if (out.raw[0] == 1)
                result = -12;
            else
            {
                req.raw[0] = out.raw[0];
                memcpy(req.raw + 0x28, out.raw + 0x28, 0x5B);
                int none = -1;
                memcpy(res.raw, &none, 4);
                give(res.raw, who.raw, &other, req.raw);
                memcpy(&result, res.raw, 4);
                if (result <= 0)
                    result = -13;
            }
            lockLeave(base + 0xaad44e0);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            result = -20;
        }
        return result;
    }

    int GiveWeapon(const Entity& ped, UINT32 spec, int ammo)
    {
        UINT8* base = reinterpret_cast<UINT8*>(g_base);
        static const UINT8 sigParse[] = { 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0x28, 0x02, 0x00, 0x00 };
        static const UINT8 sigGive[] = { 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0xA8, 0x01, 0x00, 0x00 };
        if (!base || !Readable(g_base + 0x192da80, sizeof sigParse) || !Readable(g_base + 0x192d2a0, sizeof sigGive) ||
            memcmp(base + 0x192da80, sigParse, sizeof sigParse) || memcmp(base + 0x192d2a0, sigGive, sizeof sigGive))
            return -100;
        return GiveWeaponGuarded(base, ped, spec, ammo);
    }

    // Fly mode (staff): the player, or the vehicle they sit in, moved where the keys say along the camera's
    // direction every frame (walls do not stop it), no collision, unhurt; 8 s unhurt after landing.
    void FlyTick(const Entity& me, float dt)
    {
        static bool flying = false;
        static Entity target{};
        static float pos[3]{};
        static ULONGLONG guardUntil = 0;
        bool on;
        float speed;
        {
            std::lock_guard<std::mutex> l(g_lock);
            on = g_fly && g_role;
            speed = g_flySpeed;
        }
        const ULONGLONG now = GetTickCount64();
        Entity e = ::g_myCar.valid() ? ::g_myCar : me;
        if (!on || !me.valid())
        {
            if (flying)
            {
                flying = false;
                if (N(SET_ENTITY_COLLISION))
                    invokeVoid(N(SET_ENTITY_COLLISION), target, true, true);
                if (N(FREEZE_ENTITY))
                    invokeVoid(N(FREEZE_ENTITY), target, false);
                guardUntil = now + 8000;
                Say(L"Fly mode off.");
            }
            if (guardUntil && now > guardUntil)
            {
                guardUntil = 0;
                if (N(SET_ENTITY_INVINCIBLE) && me.valid())
                    invokeVoid(N(SET_ENTITY_INVINCIBLE), me, false);
            }
            return;
        }
        if (!flying || !SameEntity(e, target))
        {
            if (flying && N(SET_ENTITY_COLLISION))
                invokeVoid(N(SET_ENTITY_COLLISION), target, true, true);
            const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), e, false);
            pos[0] = c.x, pos[1] = c.y, pos[2] = c.z;
            target = e;
            if (!flying)
                Say(L"Fly mode on: W A S D, Space up, Ctrl down, Shift faster.");
            flying = true;
        }
        if (N(SET_ENTITY_INVINCIBLE))
            invokeVoid(N(SET_ENTITY_INVINCIBLE), me, true);
        if (N(SET_ENTITY_COLLISION))
            invokeVoid(N(SET_ENTITY_COLLISION), e, false, false);
        // The camera's direction: GET_FINAL_RENDERED_CAM_ROT(2), radians (pitch x, yaw z).
        constexpr UINT64 kCamRot = 0x7A22D9359FD97A42ull;
        float fwd[3] = { 0, 1, 0 }, right[3] = { 1, 0, 0 };
        if (shviNativeExists(kCamRot))
        {
            const Vector3 rot = invoke<Vector3>(kCamRot, 2);
            const float sx = sinf(rot.x), cx = cosf(rot.x), sz = sinf(rot.z), cz = cosf(rot.z);
            fwd[0] = -sz * cx, fwd[1] = cz * cx, fwd[2] = sx;
            right[0] = cz, right[1] = sz, right[2] = 0;
        }
        auto held = [](int vk) { return g_keys[vk].load(); };
        const float f = (held('W') ? 1.0f : 0.0f) - (held('S') ? 1.0f : 0.0f);
        const float r = (held('D') ? 1.0f : 0.0f) - (held('A') ? 1.0f : 0.0f);
        const float u = (held(VK_SPACE) ? 1.0f : 0.0f) - (held(VK_CONTROL) ? 1.0f : 0.0f);
        const float step = speed * (held(VK_SHIFT) ? 4.0f : 1.0f) * dt;
        for (int i = 0; i < 3; ++i)
            pos[i] += (fwd[i] * f + right[i] * r) * step;
        pos[2] += u * step;
        invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), e, Vector3{ pos[0], pos[1], pos[2], 0 }, false, false, 0, -1.0f);
        if (N(SET_ENTITY_VELOCITY))
            invokeVoid(N(SET_ENTITY_VELOCITY), e, Vector3{ 0, 0, 0, 0 });
        if (N(SET_ENTITY_HEADING))
            invokeVoid(N(SET_ENTITY_HEADING), e, atan2f(-fwd[0], fwd[1]));
    }

    // A vehicle of the given model exactly at a place (another player's), for the sync: true when asked.
    bool SubmitVehicleAt(UINT64 model, float x, float y, float z, float heading)
    {
        struct alignas(16) Request
        {
            UINT64 model;
            UINT32 randomType, reserved0;
            void* variation;
            UINT32 variationHash;
            INT32 region;
            float position[4];
            float heading, groundOffset;
            UINT8 flags[0x18];
            float tuning, placementRadius;
            UINT64 reserved1;
            UINT32 modCapacity, modCount;
            UINT32* mods;
            UINT32 inlineMods[9];
            UINT32 reserved2[3];
            float rotation[4];
            UINT32 scriptHash;
            INT32 sourceIndex;
            float extraTuning;
            UINT32 reserved3;
        };
        static_assert(sizeof(Request) == 0xC0, "the game's vehicle request");
        if (!g_base)
            return false;
        Request req{};
        req.model = model;
        req.region = -1;
        req.position[0] = x;
        req.position[1] = y;
        req.position[2] = z + 0.3f;
        req.heading = heading;
        req.flags[0x3A - 0x38] = 1;
        req.flags[0x45 - 0x38] = 1;
        req.placementRadius = 1.0f;
        req.modCapacity = 9;
        req.mods = req.inlineMods;
        req.sourceIndex = -1;
        int status = -1;
        const UINT32 id = SubmitGuarded(&req, &status);
        return status == 5 && id != 0xFFFFFFFF;
    }

    void Tick(const Entity& me, const Vector3& p)
    {
        // TOOLS: this player's position; fly mode.
        {
            const float h = me.valid() && N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), me) : 0.0f;
            std::lock_guard<std::mutex> l(g_lock);
            g_myX = p.x, g_myY = p.y, g_myZ = p.z, g_myH = h;
        }
        {
            static ULONGLONG last = 0;
            const ULONGLONG now = GetTickCount64();
            const float dt = last && now > last ? std::min(0.1f, (now - last) / 1000.0f) : 0.016f;
            last = now;
            FlyTick(me, dt);
        }
        // The player list for the menu (others, by distance).
        std::vector<Row> rows;
        int role;
        std::deque<std::string> said;
        {
            std::lock_guard<std::mutex> l(::g_lock);
            role = g_serverRole;
            said.swap(g_adminIn);
            for (const auto& [id, r] : g_remotes)
                if (!r.gone && !r.snaps.empty())
                {
                    const Snapshot& s = r.snaps.back();
                    rows.push_back({ id, r.name, s.x, s.y, s.z, sqrtf((s.x - p.x) * (s.x - p.x) + (s.y - p.y) * (s.y - p.y) + (s.z - p.z) * (s.z - p.z)) });
                }
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.distance < b.distance; });
        std::deque<Order> orders;
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_role = role;
            g_rows = rows;
            // Only the PLAYERS tab's rows are the players: the other tabs keep their own row.
            if (g_tab == 0 && g_choice >= static_cast<int>(g_rows.size()))
                g_choice = std::max(0, static_cast<int>(g_rows.size()) - 1);
            orders.swap(g_orders);
        }
        for (const std::string& line : said)
            Say(W(line));
        for (const Order& o : orders)
        {
            if (o.kind == 1)
            {
                const auto it = std::find_if(rows.begin(), rows.end(), [&](const Row& r) { return r.id == o.target; });
                if (it == rows.end() || !me.valid())
                    continue;
                invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), me, Vector3{ it->x + 1.5f, it->y, it->z + 0.3f, 0 }, false, false, 0, -1.0f);
                Say(L"Teleported to " + W(it->name) + L".");
            }
            else if (o.kind == 4)
            {
                // VEHICLES: by spec, its model asked, made once in (the same way as /car).
                const Spec& v = kVehicleSpecs[o.target];
                if (!SpawnSupported())
                {
                    Say(L"Vehicles: not on this game build.");
                    continue;
                }
                const UINT64 model = ModelOfSpec(v.spec);
                Say(L"Vehicle: " + W(v.label) + L" (in front of you)");
                g_carModel = model;
                g_carSince = GetTickCount64();
                invokeVoid(N(REQUEST_MODEL), model);
            }
            else if (o.kind == 5)
            {
                // WEAPONS: given with 250 rounds.
                const Spec& w = kWeaponSpecs[o.target];
                const int req = me.valid() ? GiveWeapon(me, Joaat(w.spec), 250) : -1;
                if (req > 0)
                    Say(L"Weapon given: " + W(w.label));
                else if (req == -100)
                    Say(L"Weapons: not on this game build.");
                else
                    Say(L"The game refused " + W(w.label) + L" (step " + std::to_wstring(-req) + L"; a full weapon slot?).");
                Log("VI-MP: give weapon %s -> %d", w.spec, req);
            }
            else if (o.kind == 3)
            {
                const int n = ClearParked(p, 50.0f);
                Say(std::to_wstring(n) + L" vehicle(s) cleared within 50 m.");
                {
                    // For everyone (and for the games that join later): the server forgets them too.
                    char line[160];
                    sprintf_s(line, "VEHCLEAR\t%.2f\t%.2f\t%.2f\t50", p.x, p.y, p.z);
                    std::lock_guard<std::mutex> l(::g_lock);
                    g_adminOut.push_back(line);
                }
            }
            else if (o.kind == 2)
            {
                if (!SpawnSupported())
                {
                    Say(L"Vehicles: not on this game build.");
                    continue;
                }
                g_carModel = o.model;
                g_carSince = GetTickCount64();
                invokeVoid(N(REQUEST_MODEL), o.model);
            }
        }
        // The vehicle's model asked: made once it is in (10 s at most).
        if (g_carModel)
        {
            if (invoke<bool>(N(HAS_MODEL_LOADED), g_carModel))
            {
                const float heading = N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), me) : 0.0f;
                SubmitVehicle(g_carModel, p, heading);
                g_carModel = 0;
            }
            else if (GetTickCount64() - g_carSince > 10000)
            {
                Say(L"That vehicle's model did not load (wrong name?).");
                g_carModel = 0;
            }
        }
    }
}
