// VI-MP's admin menu in game (included by vimp_sync.cpp). For a server's staff only: the server says
// "ROLE admin" or "ROLE moderator" to this game (server.cfg admins= / moderators=, by Discord id).
//
//   F1  the menu: the players (distance), teleport to the one chosen (Enter), a vehicle (V, admins)
//   F2  the same menu with its command line:  /tp <id|name>   /car [model]   /players
//       /kick <id> [reason]   /ban <id> [reason]   /help
//   Esc or F1 again: back to the game.
//
// The menu is a small window of ours over the game's (its own thread, GDI); it takes the keyboard
// while open. What needs the game (teleport, vehicle) is done by the script fiber (AdminTick).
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
    std::wstring g_input;
    std::deque<std::wstring> g_lines;  // the console's output, the last 10

    struct Row { int id; std::string name; float x, y, z, distance; };
    std::vector<Row> g_rows;           // the players, refreshed by the fiber

    struct Order { int kind; int target; UINT64 model; };   // 1 teleport, 2 vehicle, 3 clear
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
    constexpr int kW = 360, kH = 300;            // F1
    constexpr int kConsoleW = 500, kConsoleH = 230;   // F2
    SIZE PanelSize(bool console) { return console ? SIZE{ kConsoleW, kConsoleH } : SIZE{ kW, kH }; }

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
        const wchar_t* keys = g_console ? L"Enter send  \x2022  /help  \x2022  F1 players  \x2022  Esc close"
                            : g_role == 2 ? L"\x2191\x2193 choose  \x2022  Enter go to  \x2022  V vehicle  \x2022  F2 console  \x2022  Esc"
                            : g_role ? L"\x2191\x2193 choose  \x2022  Enter go to  \x2022  F2 console  \x2022  Esc"
                                     : L"F2 console  \x2022  Esc close";
        DrawTextW(mem, keys, -1, &hint, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        if (!g_console)
        {
            // F1: the players, closest first.
            SelectObject(mem, normal);
            int y = 58;
            if (g_rows.empty())
            {
                SetTextColor(mem, RGB(200, 180, 215));
                RECT r{ 14, y, c.right - 14, y + 26 };
                DrawTextW(mem, L"No other player in the game.", -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            }
            for (size_t i = 0; i < g_rows.size() && y + 26 <= c.bottom - 8; ++i, y += 28)
            {
                RECT r{ 8, y, c.right - 8, y + 26 };
                const bool chosen = static_cast<int>(i) == g_choice;
                if (chosen)
                {
                    HBRUSH white = CreateSolidBrush(RGB(250, 245, 252));
                    FillRect(mem, &r, white);
                    DeleteObject(white);
                }
                SetTextColor(mem, chosen ? RGB(60, 20, 70) : RGB(255, 255, 255));
                wchar_t line[200];
                swprintf_s(line, L"%d   %s", g_rows[i].id, W(g_rows[i].name).c_str());
                RECT tr{ r.left + 8, r.top, r.right - 80, r.bottom };
                DrawTextW(mem, line, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
                swprintf_s(line, L"%.0f m", g_rows[i].distance);
                RECT dr{ r.right - 80, r.top, r.right - 8, r.bottom };
                DrawTextW(mem, line, -1, &dr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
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
            // Only over the game: when another program comes in front (Discord, a browser, the
            // desktop), the menu hides; it shows again when the game (or the menu) is in front.
            bool open;
            {
                std::lock_guard<std::mutex> l(g_lock);
                open = g_open;
            }
            DWORD front = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &front);
            const bool ours = front == GetCurrentProcessId();
            if (open && !ours && IsWindowVisible(hwnd))
                ShowWindow(hwnd, SW_HIDE);
            else if (open && ours && !IsWindowVisible(hwnd))
            {
                ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            // It follows the game's window (moved, resized), at the same place over it.
            if (open && ours && IsWindowVisible(hwnd))
            {
                RECT gr{};
                if (g_game && GetWindowRect(g_game, &gr))
                    SetWindowPos(hwnd, nullptr, gr.left + 30, gr.top + 50, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_KEYDOWN:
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
            else if (wp == VK_UP || wp == VK_DOWN)
            {
                std::lock_guard<std::mutex> l(g_lock);
                const int n = static_cast<int>(g_rows.size());
                if (n)
                    g_choice = (g_choice + (wp == VK_UP ? n - 1 : 1)) % n;
            }
            else if (wp == VK_RETURN)
            {
                int choice;
                {
                    std::lock_guard<std::mutex> l(g_lock);
                    choice = g_choice;
                }
                Teleport(choice);
            }
            else if (wp == 'V')
            {
                const Car& car = kCars[g_nextCar++ % (sizeof(kCars) / sizeof(kCars[0]))];
                Vehicle(car.model, car.name);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_CHAR:
        {
            std::lock_guard<std::mutex> l(g_lock);
            if (g_console && wp >= 32 && g_input.size() < 120)
                g_input += static_cast<wchar_t>(wp);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    void Close()
    {
        HWND game;
        {
            std::lock_guard<std::mutex> l(g_lock);
            g_open = false;
            g_console = false;
            game = g_game;
        }
        if (g_window)
            ShowWindow(g_window, SW_HIDE);
        if (game)
            SetForegroundWindow(game);
    }

    DWORD WINAPI WindowThread(LPVOID)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = L"VI-MP admin";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, wc.lpszClassName, L"VI-MP admin", WS_POPUP, 40, 40, kW, kH, nullptr,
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
            SetWindowPos(window, HWND_TOPMOST, gr.left + 30, gr.top + 50, sz.cx, sz.cy, SWP_SHOWWINDOW);
        else
            ShowWindow(window, SW_SHOW);
        // The menu takes the keyboard while open (the game gets it back on Esc, or the same key again).
        AllowSetForegroundWindow(GetCurrentProcessId());
        SetForegroundWindow(window);
        InvalidateRect(window, nullptr, FALSE);
    }

    void OnKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL wasDownBefore, BOOL isUpNow)
    {
        if (isUpNow || wasDownBefore || (key != VK_F1 && key != VK_F2 && key != VK_F9))
            return;
        Press(key);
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
            Say(L"/players  /clear  /tp <id|name>  /car [model]  /cars  /kick <id> [why]  /ban <id> [why]  /bans  /unban <id|IP>");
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
            Say(L"Vehicle on its way.");
        }
        else
            Say(L"The game refused the vehicle (status " + std::to_wstring(status) + L").");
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
            if (g_choice >= static_cast<int>(g_rows.size()))
                g_choice = 0;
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
            else if (o.kind == 3)
            {
                const int n = ClearParked(p, 50.0f);
                Say(std::to_wstring(n) + L" vehicle(s) cleared within 50 m.");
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
