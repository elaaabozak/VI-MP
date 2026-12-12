// VI-MP's client scripts: Lua 5.4 in the game (included by vimp_sync.cpp, inside its namespace).
//
// The server sends the client_script and shared_script files of every started resource to the game
// (CSCRIPT <resource> <file> <base64>, then CSTART <resource>; CSTOP <resource> when it stops). Each
// resource runs in its own Lua state, on the game's script fiber (natives can be called at any time).
// The functions are the usual client functions of multiplayer mods (see resources\README.md):
//   events      AddEventHandler, RemoveEventHandler, RegisterNetEvent, TriggerEvent, TriggerServerEvent, source
//   threads     CreateThread, Wait, SetTimeout, GetGameTimer, Citizen.CreateThread / Wait / SetTimeout / Trace
//   natives     Citizen.InvokeNative(hash, ..., Citizen.ResultAsInteger() / ResultAsFloat() / ResultAsVector() /
//               ResultAsEntity() / ResultAsLong() / ResultAsString() / ResultAsBool())
//   helpers     PlayerPedId, PlayerId, GetPlayerServerId, GetActivePlayers, GetPlayerName, GetPlayerPed,
//               GetEntityCoords, SetEntityCoords, GetEntityHeading, SetEntityHeading, GetEntityHealth,
//               SetEntityHealth, GetEntityModel, DoesEntityExist, GetVehiclePedIsIn, KeepEntity, GetHashKey
//   data        vector3(x, y, z) (+ - * and #(a - b) for a distance), json.encode / json.decode, print
//   screen      SetOverlayText / RemoveOverlayText (text over the game), OpenTextInput / CloseTextInput /
//               IsTextInputOpen (a line typed by the player), GetActiveScreenResolution
//   commands    RegisterCommand, ExecuteCommand, RegisterKeyMapping (a key runs a command)
//   menus       SetKeyboardCapture (keys to the event onKeyDown), SetOverlayImage, SetOverlayImageView, SetOverlayRect,
//               SetGamePauseMenu, IsGamePauseMenuOn, GetPlayerMapPositions, QuitGame, Disconnect,
//   pause menu  Esc while the game's is off: Resume, Map (VI-MPMaps), Disconnect, Quit (C++, below InputTick's helpers) IsWorldReady, GetVehicleList, GetWeaponList,
//               IsVehicleSpawnSupported, SpawnVehicle, GiveWeapon, RemoveBlip, AddBlipForCoord, DisplayRadar, IsRadarDisplayed, SetPlayerCharacter,
//               GetLastAttacker, GetEntityMaxHealth, SetRespawnPoint,
//               GetOwnHealth, SetOwnHealth, SetServerHealth; event 'VI-MP:hurt' (LuaHurt)
// Messages: server -> game  CSCRIPT, CSTART, CSTOP, CEVENT <name> <json array>
//           game -> server  SEVENT <name> <json array> (only events the server's scripts RegisterNetEvent)
// Part of VI-MP (GPL-3.0-or-later).

// --- On-screen text, pictures and panels for the client scripts (SetOverlayText / Image / Rect) ----------------
// A transparent window of ours over the game's (its own thread, GDI, per-pixel alpha): clicks go through it and
// it never takes the keyboard (the game keeps it). Typing (OpenTextInput) and menus (SetKeyboardCapture) read
// the keys from ScriptHookVI's keyboard handler instead, and the game's controls are turned off meanwhile.
// It shows only while there is something to show and the game is in front; it is put back on top every
// 50 ms (the game's window puts itself above it). Colours: VI-MP's launcher (pink, purple, dark panels).
namespace overlay
{
    struct Item
    {
        std::wstring text;           // may hold colour codes ^0 .. ^9
        float x = 0, y = 0;          // the top left corner, 0..1 of the game's window
        BYTE r = 236, g = 232, b = 244, alpha = 255;
        int size = 18;               // text height in pixels at 1080p (scaled with the window)
        bool title = false;          // the launcher's title font (Bahnschrift SemiBold Condensed)
        int align = 0;               // the text in its box: 0 left, 1 centre, 2 right
        int background = 0;          // 0..255: a box behind the text
        BYTE bgR = 13, bgG = 11, bgB = 20;   // its colour (the launcher's panels)
        bool gradient = false;       // ... to this one, left to right
        BYTE bg2R = 0, bg2G = 0, bg2B = 0;
        int radius = 0;              // rounded corners, pixels at 1080p
        bool accent = false;         // a bar on the box's left side
        BYTE acR = 233, acG = 30, acB = 140;
        float width = 0;             // the box width, 0..1 of the window (0: the text's own)
        float boxHeight = 0;         // the box height, 0..1 of the window (0: the text's own)
        int layer = 0;               // drawn from the lowest layer up
        // SetOverlayImage: premultiplied BGRA pixels instead of text, drawn height (0..1 of the window) high.
        std::vector<UINT32> image;   // empty: a text item
        int imageW = 0, imageH = 0;
        int cropX = 0, cropY = 0, cropW = 0, cropH = 0;   // the part of the picture shown (cropW 0: all of it)
        float height = 0;
        bool right = false;          // x is the right edge

        bool operator==(const Item& o) const
        {
            return text == o.text && x == o.x && y == o.y && r == o.r && g == o.g && b == o.b && alpha == o.alpha && size == o.size &&
                   title == o.title && align == o.align && background == o.background && bgR == o.bgR && bgG == o.bgG && bgB == o.bgB &&
                   gradient == o.gradient && bg2R == o.bg2R && bg2G == o.bg2G && bg2B == o.bg2B && radius == o.radius && accent == o.accent &&
                   acR == o.acR && acG == o.acG && acB == o.acB && width == o.width && boxHeight == o.boxHeight && layer == o.layer &&
                   image.empty() && o.image.empty();
        }
    };
    struct Input
    {
        bool open = false;
        std::wstring prompt, text;
        size_t max = 200;
        float x = 0.015f, y = 0.42f, width = 0.36f;
        int size = 18;
    };
    struct Done { std::wstring text; bool ok; };

    std::mutex g_mx;                          // everything below; never held with ::g_lock taken first
    std::map<std::string, Item> g_items;      // by "<resource>:<id>"
    Input g_in;
    std::deque<Done> g_done;                  // finished inputs, for the fiber (lua::Tick)
    bool g_capture = false;                   // SetKeyboardCapture: the keys go to the scripts (a menu)
    std::deque<std::wstring> g_history;       // lines sent, Up / Down in the input
    int g_historyAt = -1;
    bool g_dirty = true;
    HWND g_hwnd = nullptr, g_game = nullptr;

    // The colours of ^0 .. ^9 (as other multiplayer mods have them; ^9 the launcher's pink).
    const COLORREF kCodes[10] = { RGB(236, 232, 244), RGB(244, 67, 54), RGB(76, 175, 80), RGB(255, 235, 59), RGB(66, 165, 245),
                                  RGB(3, 169, 244), RGB(171, 110, 230), RGB(255, 255, 255), RGB(255, 87, 34), RGB(255, 132, 196) };

    struct Surface
    {
        HDC dc = nullptr, mask = nullptr;
        HBITMAP bmp = nullptr, maskBmp = nullptr;
        HGDIOBJ oldBmp = nullptr, oldMask = nullptr;
        UINT32* px = nullptr;     // premultiplied BGRA, top-down
        UINT32* mpx = nullptr;    // the text mask (white on black)
        int w = 0, h = 0;
        std::map<int, HFONT> fonts;

        void Free()
        {
            if (dc) { SelectObject(dc, oldBmp); DeleteDC(dc); }
            if (mask) { SelectObject(mask, oldMask); DeleteDC(mask); }
            if (bmp) DeleteObject(bmp);
            if (maskBmp) DeleteObject(maskBmp);
            for (auto& [s, f] : fonts)
                DeleteObject(f);
            *this = Surface{};
        }
        bool Make(int width, int height)
        {
            if (width == w && height == h && dc)
                return true;
            Free();
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = width;
            bi.bmiHeader.biHeight = -height;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            void* mbits = nullptr;
            dc = CreateCompatibleDC(nullptr);
            mask = CreateCompatibleDC(nullptr);
            bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            maskBmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &mbits, nullptr, 0);
            if (!dc || !mask || !bmp || !maskBmp || !bits || !mbits)
            {
                Free();
                return false;
            }
            oldBmp = SelectObject(dc, bmp);
            oldMask = SelectObject(mask, maskBmp);
            px = static_cast<UINT32*>(bits);
            mpx = static_cast<UINT32*>(mbits);
            w = width;
            h = height;
            SetBkMode(mask, TRANSPARENT);
            SetTextColor(mask, RGB(255, 255, 255));
            return true;
        }
        HFONT Font(int pixels, bool title)
        {
            const int key = pixels * 2 + (title ? 1 : 0);
            if (auto it = fonts.find(key); it != fonts.end())
                return it->second;
            if (fonts.size() > 24)
            {
                for (auto& [s, f] : fonts)
                    DeleteObject(f);
                fonts.clear();
            }
            HFONT f = title ? CreateFontW(-pixels, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Bahnschrift SemiBold Condensed")
                            : CreateFontW(-pixels, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
            fonts[key] = f;
            return f;
        }
        void Blend(UINT32& d, UINT32 r, UINT32 g, UINT32 b, UINT32 a)   // straight colour, alpha 0..255
        {
            const UINT32 inv = 255 - a, da = d >> 24, dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
            d = ((a + da * inv / 255) << 24) | ((r * a / 255 + dr * inv / 255) << 16) | ((g * a / 255 + dg * inv / 255) << 8) | (b * a / 255 + db * inv / 255);
        }
        // A box, with rounded corners (radius in pixels) and a colour going from c1 to c2 left to right.
        void Fill(int x0, int y0, int x1, int y1, COLORREF c1, COLORREF c2, int a, int radius = 0)
        {
            if (a <= 0 || x0 >= x1 || y0 >= y1)
                return;
            radius = std::min(radius, std::min((x1 - x0) / 2, (y1 - y0) / 2));
            const int width = std::max(1, x1 - x0 - 1);
            for (int y = std::max(0, y0); y < std::min(h, y1); ++y)
                for (int x = std::max(0, x0); x < std::min(w, x1); ++x)
                {
                    int cover = 255;
                    if (radius > 0)
                    {
                        const int cx = x < x0 + radius ? x0 + radius : x >= x1 - radius ? x1 - radius - 1 : x;
                        const int cy = y < y0 + radius ? y0 + radius : y >= y1 - radius ? y1 - radius - 1 : y;
                        if (cx != x || cy != y)
                        {
                            const float d = sqrtf(static_cast<float>((x - cx) * (x - cx) + (y - cy) * (y - cy))) - (radius - 0.5f);
                            if (d >= 1.0f)
                                continue;
                            if (d > 0)
                                cover = static_cast<int>(255 * (1.0f - d));
                        }
                    }
                    const int t = (x - x0) * 255 / width;
                    const UINT32 r = (GetRValue(c1) * (255 - t) + GetRValue(c2) * t) / 255, g = (GetGValue(c1) * (255 - t) + GetGValue(c2) * t) / 255,
                                 b = (GetBValue(c1) * (255 - t) + GetBValue(c2) * t) / 255;
                    Blend(px[y * w + x], r, g, b, static_cast<UINT32>(a * cover / 255));
                }
        }
        SIZE Measure(const std::wstring& t, int pixels, bool title)
        {
            SelectObject(mask, Font(pixels, title));
            SIZE sz{};
            GetTextExtentPoint32W(mask, t.c_str(), static_cast<int>(t.size()), &sz);
            return sz;
        }
        int TextWidth(const std::wstring& t, int pixels, bool title = false) { return Measure(t, pixels, title).cx; }
        // Text in one colour at x, y (its top), with a soft shadow; returns its width.
        int Text(int x, int y, const std::wstring& t, int pixels, COLORREF c, int alpha, bool title = false)
        {
            if (t.empty())
                return 0;
            const SIZE sz = Measure(t, pixels, title);
            RECT r{ std::max(0, x), std::max(0, y), std::min(w, static_cast<int>(x + sz.cx + 2)), std::min(h, static_cast<int>(y + sz.cy + 2)) };
            if (r.left >= r.right || r.top >= r.bottom)
                return sz.cx;
            FillRect(mask, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            TextOutW(mask, x, y, t.c_str(), static_cast<int>(t.size()));
            GdiFlush();
            for (int pass = 0; pass < 2; ++pass)   // the shadow, then the text
            {
                const int off = pass == 0 ? 1 : 0;
                const UINT32 cr = pass == 0 ? 0 : GetRValue(c), cg = pass == 0 ? 0 : GetGValue(c), cb = pass == 0 ? 0 : GetBValue(c);
                const int ca = pass == 0 ? alpha / 2 : alpha;
                for (int yy = r.top; yy < r.bottom && yy + off < h; ++yy)
                    for (int xx = r.left; xx < r.right && xx + off < w; ++xx)
                    {
                        const UINT32 cov = mpx[yy * w + xx] & 255;
                        if (cov)
                            Blend(px[(yy + off) * w + xx + off], cr, cg, cb, ca * cov / 255);
                    }
            }
            return sz.cx;
        }
    } g_surface;

    // Text with ^n colour codes -> runs of one colour.
    std::vector<std::pair<std::wstring, COLORREF>> Runs(const std::wstring& text, COLORREF base)
    {
        std::vector<std::pair<std::wstring, COLORREF>> out(1, { L"", base });
        for (size_t i = 0; i < text.size(); ++i)
        {
            if (text[i] == L'^' && i + 1 < text.size() && text[i + 1] >= L'0' && text[i + 1] <= L'9')
            {
                const COLORREF c = text[i + 1] == L'0' ? base : kCodes[text[i + 1] - L'0'];
                if (out.back().first.empty())
                    out.back().second = c;
                else
                    out.push_back({ L"", c });
                ++i;
                continue;
            }
            out.back().first += text[i];
        }
        return out;
    }

    void DrawImage(Surface& s, const Item& it)
    {
        // Scaled by averaging the source pixels under each screen pixel.
        // The part shown (crop): all of the picture unless SetOverlayImageView chose a part.
        int cx = 0, cy = 0, cw = it.imageW, ch = it.imageH;
        if (it.cropW > 0 && it.cropH > 0)
        {
            cx = std::max(0, std::min(it.imageW - 1, it.cropX));
            cy = std::max(0, std::min(it.imageH - 1, it.cropY));
            cw = std::max(1, std::min(it.imageW - cx, it.cropW));
            ch = std::max(1, std::min(it.imageH - cy, it.cropH));
        }
        const int dh = std::max(1, static_cast<int>(it.height * s.h)), dw = std::max(1, dh * cw / ch);
        const int x0 = static_cast<int>(it.x * s.w) - (it.right ? dw : 0), y0 = static_cast<int>(it.y * s.h);
        const std::vector<UINT32>& src = it.image;
        for (int dy = 0; dy < dh; ++dy)
        {
            const int ty = y0 + dy;
            if (ty < 0 || ty >= s.h)
                continue;
            const int sy0 = cy + dy * ch / dh, sy1 = std::max(sy0 + 1, cy + (dy + 1) * ch / dh);
            for (int dx = 0; dx < dw; ++dx)
            {
                const int tx = x0 + dx;
                if (tx < 0 || tx >= s.w)
                    continue;
                const int sx0 = cx + dx * cw / dw, sx1 = std::max(sx0 + 1, cx + (dx + 1) * cw / dw);
                UINT32 sum[4] = {}, n = 0;
                for (int sy = sy0; sy < sy1 && sy < it.imageH; ++sy)
                    for (int sx = sx0; sx < sx1 && sx < it.imageW; ++sx, ++n)
                    {
                        const UINT32 p = src[static_cast<size_t>(sy) * it.imageW + sx];
                        sum[0] += p & 255, sum[1] += (p >> 8) & 255, sum[2] += (p >> 16) & 255, sum[3] += p >> 24;
                    }
                if (!n)
                    continue;
                const UINT32 a = sum[3] / n * it.alpha / 255;
                if (!a)
                    continue;
                const UINT32 b = sum[0] / n * it.alpha / 255, g = sum[1] / n * it.alpha / 255, r = sum[2] / n * it.alpha / 255, inv = 255 - a;
                UINT32& d = s.px[ty * s.w + tx];
                const UINT32 da = d >> 24, dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
                d = (std::min<UINT32>(255, a + da * inv / 255) << 24) | (std::min<UINT32>(255, r + dr * inv / 255) << 16) |
                    (std::min<UINT32>(255, g + dg * inv / 255) << 8) | std::min<UINT32>(255, b + db * inv / 255);
            }
        }
    }

    void DrawItem(Surface& s, const Item& it, float scale)
    {
        if (!it.image.empty())
            return DrawImage(s, it);
        const int pixels = std::max(8, static_cast<int>(it.size * scale + 0.5f));
        const int pad = std::max(3, pixels / 3);
        const int x = static_cast<int>(it.x * s.w), y = static_cast<int>(it.y * s.h);
        const auto runs = Runs(it.text, RGB(it.r, it.g, it.b));
        int textW = 0;
        for (auto& [t, c] : runs)
            textW += s.TextWidth(t, pixels, it.title);
        const int textH = s.Measure(L"Ag", pixels, it.title).cy;
        const int boxW = it.width > 0 ? static_cast<int>(it.width * s.w) : textW + 2 * pad;
        const int boxH = it.boxHeight > 0 ? static_cast<int>(it.boxHeight * s.h) : textH + pad / 2;
        if (it.background > 0)
            s.Fill(x, y, x + boxW, y + boxH, RGB(it.bgR, it.bgG, it.bgB), it.gradient ? RGB(it.bg2R, it.bg2G, it.bg2B) : RGB(it.bgR, it.bgG, it.bgB),
                   it.background * it.alpha / 255, static_cast<int>(it.radius * scale + 0.5f));
        int left = x + pad;
        if (it.accent)
        {
            const int bar = std::max(3, static_cast<int>(4 * scale));
            s.Fill(x, y, x + bar, y + boxH, RGB(it.acR, it.acG, it.acB), RGB(it.acR, it.acG, it.acB), it.alpha, std::min(bar / 2, static_cast<int>(it.radius * scale)));
            left += bar;
        }
        const int right = x + boxW - pad;
        int tx = it.align == 1 ? x + (boxW - textW) / 2 : it.align == 2 ? right - textW : left;
        const int ty = y + (boxH - textH) / 2;
        for (auto& [t, c] : runs)
        {
            std::wstring part = t;
            while (!part.empty() && tx + s.TextWidth(part, pixels, it.title) > right && it.width > 0)
                part.pop_back();   // clipped to its box
            tx += s.Text(tx, ty, part, pixels, c, it.alpha, it.title);
            if (part.size() < t.size())
                break;
        }
    }

    void Render()
    {
        if (!g_hwnd)
            return;
        RECT cr{};
        POINT org{ 0, 0 };
        HWND game;
        std::vector<std::pair<std::string, Item>> items;
        Input in;
        {
            std::lock_guard<std::mutex> l(g_mx);
            game = g_game;
            for (auto& [k, it] : g_items)
                items.emplace_back(k, it);
            in = g_in;
            g_dirty = false;
        }
        std::stable_sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.second.layer < b.second.layer; });
        if (!game || !GetClientRect(game, &cr) || !ClientToScreen(game, &org) || cr.right <= 0 || cr.bottom <= 0)
            return;
        Surface& s = g_surface;
        if (!s.Make(cr.right, cr.bottom))
            return;
        memset(s.px, 0, static_cast<size_t>(s.w) * s.h * 4);
        const float scale = s.h / 1080.0f;
        for (const auto& [k, it] : items)
            DrawItem(s, it, scale);
        if (in.open)
        {
            const int pixels = std::max(8, static_cast<int>(in.size * scale + 0.5f));
            const int pad = std::max(4, pixels / 2);
            const int x = static_cast<int>(in.x * s.w), y = static_cast<int>(in.y * s.h), boxW = static_cast<int>(in.width * s.w);
            const int boxH = pixels + pad + pad / 2, rad = static_cast<int>(6 * scale);
            s.Fill(x, y, x + boxW, y + boxH, RGB(13, 11, 20), RGB(40, 16, 52), 225, rad);
            s.Fill(x, y + boxH - std::max(2, static_cast<int>(2 * scale)), x + boxW, y + boxH, RGB(233, 30, 140), RGB(120, 50, 200), 255);
            int tx = x + pad;
            const int ty = y + (boxH - s.Measure(L"Ag", pixels, false).cy) / 2;
            if (!in.prompt.empty())
                tx += s.Text(tx, ty, in.prompt + L" ", pixels, RGB(255, 132, 196), 255);
            std::wstring shown = in.text;
            const int room = x + boxW - pad - tx - pixels / 2;
            while (!shown.empty() && s.TextWidth(shown, pixels) > room)
                shown.erase(0, 1);   // the end of a long line stays in view
            tx += s.Text(tx, ty, shown, pixels, RGB(255, 255, 255), 255);
            if ((GetTickCount64() / 500) % 2 == 0)
                s.Fill(tx + 1, ty + 2, tx + 3, ty + pixels + 2, RGB(255, 132, 196), RGB(255, 132, 196), 240);
        }
        POINT src{ 0, 0 };
        SIZE sz{ s.w, s.h };
        BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_hwnd, nullptr, &org, &sz, s.dc, &src, 0, &bf, ULW_ALPHA);
    }

    bool IsGameWindow(HWND hwnd)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        return hwnd && pid == GetCurrentProcessId() && hwnd != g_hwnd && IsWindowVisible(hwnd) && !(GetWindowLongW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW);
    }

    // The game's main window: the largest visible window of this process that is not one of ours.
    BOOL CALLBACK FindGame(HWND hwnd, LPARAM lp)
    {
        if (!IsGameWindow(hwnd))
            return TRUE;
        RECT r{};
        GetClientRect(hwnd, &r);
        auto* best = reinterpret_cast<std::pair<HWND, LONG>*>(lp);
        if (r.right * r.bottom > best->second)
            *best = { hwnd, r.right * r.bottom };
        return TRUE;
    }

    // The input's end (on the fiber, from the keys): its text for the script.
    void Finish(bool ok)
    {
        std::lock_guard<std::mutex> l(g_mx);
        if (!g_in.open)
            return;
        g_in.open = false;
        g_done.push_back({ g_in.text, ok });
        if (ok && !g_in.text.empty() && (g_history.empty() || g_history.back() != g_in.text))
        {
            g_history.push_back(g_in.text);
            while (g_history.size() > 30)
                g_history.pop_front();
        }
        g_in.text.clear();
        g_historyAt = -1;
        g_dirty = true;
    }

    LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_TIMER)
        {
            bool any, dirty;
            HWND game;
            {
                // The game's window: the one in front when it is the game's, else the largest of the process.
                HWND front = GetForegroundWindow();
                std::lock_guard<std::mutex> l(g_mx);
                if (IsGameWindow(front))
                {
                    RECT r{};
                    GetClientRect(front, &r);
                    if (r.right >= 640 && r.bottom >= 360)
                        g_game = front;
                }
                if (!g_game || !IsWindow(g_game) || !IsWindowVisible(g_game))
                {
                    std::pair<HWND, LONG> best{ nullptr, 0 };
                    EnumWindows(FindGame, reinterpret_cast<LPARAM>(&best));
                    g_game = best.first;
                }
                game = g_game;
                any = !g_items.empty() || g_in.open;
                dirty = g_dirty || g_in.open;   // the caret blinks
            }
            // Shown while the game can be seen (in front, or another screen's window is), like the admin menu.
            const bool show = any && game && !IsIconic(game) && admin::GameShown(game);
            if (!show)
            {
                if (IsWindowVisible(hwnd))
                    ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            static RECT last{};
            RECT now{};
            POINT org{ 0, 0 };
            GetClientRect(game, &now);
            ClientToScreen(game, &org);
            OffsetRect(&now, org.x, org.y);
            if (dirty || !EqualRect(&now, &last) || !IsWindowVisible(hwnd))
            {
                last = now;
                Render();
            }
            // Above the game every time: its window puts itself on top (borderless full screen).
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            return 0;
        }
        if (msg == WM_MOUSEACTIVATE)
            return MA_NOACTIVATE;
        if (msg == WM_DESTROY)
        {
            g_surface.Free();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    DWORD WINAPI WindowThread(LPVOID)
    {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"VI-MP overlay";
        RegisterClassW(&wc);
        HWND hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, wc.lpszClassName, L"VI-MP overlay",
                                    WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
        SetTimer(hwnd, 1, 50, nullptr);
        {
            std::lock_guard<std::mutex> l(g_mx);
            g_hwnd = hwnd;
        }
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0)
        {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        return 0;
    }

    void Start()
    {
        static bool started = false;
        if (started)
            return;
        started = true;
        if (HANDLE t = CreateThread(nullptr, 0, WindowThread, nullptr, 0, nullptr))
            CloseHandle(t);
    }

    bool OpenInput(const Input& in)
    {
        Start();
        std::lock_guard<std::mutex> l(g_mx);
        if (g_in.open || g_capture)
            return false;
        g_in = in;
        g_in.open = true;
        g_in.text.clear();
        g_historyAt = -1;
        g_dirty = true;
        return true;
    }

    bool Capture(bool on)
    {
        Start();
        std::lock_guard<std::mutex> l(g_mx);
        if (on && g_in.open)
            return false;
        g_capture = on;
        g_dirty = true;
        return true;
    }

    // A key typed into the open input (fiber): true when the input took it.
    bool TypeKey(int vk)
    {
        if (vk == VK_RETURN || vk == VK_ESCAPE)
        {
            Finish(vk == VK_RETURN);
            return true;
        }
        const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
        std::wstring add;
        if (ctrl && !alt && vk == 'V')
        {
            if (OpenClipboard(nullptr))
            {
                if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
                    if (const wchar_t* t = static_cast<const wchar_t*>(GlobalLock(h)))
                    {
                        add = t;
                        GlobalUnlock(h);
                    }
                CloseClipboard();
            }
        }
        else if (vk != VK_BACK && vk != VK_UP && vk != VK_DOWN)
        {
            // The character this key makes with the keyboard layout (Shift, Caps Lock, AltGr).
            BYTE state[256] = {};
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) state[VK_SHIFT] = 0x80;
            if (ctrl) state[VK_CONTROL] = 0x80;
            if (alt) state[VK_MENU] = 0x80;
            if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 0x01;
            wchar_t buf[8] = {};
            HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
            const int n = ToUnicodeEx(static_cast<UINT>(vk), MapVirtualKeyExW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC, layout), state, buf, 8, 4, layout);
            if (n > 0)
                add.assign(buf, n);
        }
        std::lock_guard<std::mutex> l(g_mx);
        if (vk == VK_BACK && !g_in.text.empty())
            g_in.text.pop_back();
        else if ((vk == VK_UP || vk == VK_DOWN) && !g_history.empty())
        {
            const int n = static_cast<int>(g_history.size());
            if (vk == VK_UP)
                g_historyAt = g_historyAt < 0 ? n - 1 : std::max(0, g_historyAt - 1);
            else
                g_historyAt = g_historyAt < 0 || g_historyAt >= n - 1 ? -1 : g_historyAt + 1;
            g_in.text = g_historyAt < 0 ? L"" : g_history[g_historyAt];
        }
        for (const wchar_t ch : add)
            if (ch >= 32 && ch != 127 && g_in.text.size() < g_in.max)
                g_in.text += ch;
        g_dirty = true;
        return true;
    }
}

namespace lua
{
    // --- Base64 (the scripts' text on the wire) --------------------------------------------------------------
    std::string FromBase64(const std::string& in)
    {
        auto val = [](char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        std::string out;
        out.reserve(in.size() * 3 / 4);
        int bits = 0, acc = 0;
        for (const char c : in)
        {
            const int v = val(c);
            if (v < 0)
                continue;
            acc = (acc << 6) | v;
            bits += 6;
            if (bits >= 8)
            {
                bits -= 8;
                out += static_cast<char>((acc >> bits) & 0xFF);
            }
        }
        return out;
    }

    // --- State ----------------------------------------------------------------------------------------------
    struct Res
    {
        std::string name;
        lua_State* L = nullptr;
    };
    std::map<std::string, Res> g_res;                                                  // running, by name
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> g_files;  // received, by resource
    struct Sleeper
    {
        lua_State* L;       // the resource's main state
        int ref;            // the coroutine, in L's registry
        ULONGLONG wake;
    };
    std::vector<Sleeper> g_sleepers;
    int g_nextHandler = 0;

    const char* const kEntityMeta = "vimp.entity";
    const char* const kVectorMeta = "vimp.vector3";
    enum Result { kNone = 0, kInt, kFloat, kVector, kEntity, kLong, kString, kBool };

    void LogL(lua_State* L, const char* what)
    {
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.name");
        const char* name = lua_tostring(L, -1);
        char line[600];
        _snprintf_s(line, _TRUNCATE, "[%s] %s", name ? name : "?", what);
        lua_pop(L, 1);
        Log("%s", line);
    }

    // --- Values -----------------------------------------------------------------------------------------------
    void PushEntity(lua_State* L, const Entity& e)
    {
        if (!e.valid())
        {
            lua_pushinteger(L, 0);
            return;
        }
        auto* p = static_cast<Entity*>(lua_newuserdatauv(L, sizeof(Entity), 0));
        *p = e;
        luaL_setmetatable(L, kEntityMeta);
    }

    bool ToEntity(lua_State* L, int idx, Entity& out)
    {
        if (auto* p = static_cast<Entity*>(luaL_testudata(L, idx, kEntityMeta)))
        {
            out = *p;
            return true;
        }
        out = Entity{};
        return false;
    }

    Entity CheckEntity(lua_State* L, int idx)
    {
        Entity e{};
        if (!ToEntity(L, idx, e) && !lua_isnoneornil(L, idx) && !(lua_isinteger(L, idx) && lua_tointeger(L, idx) == 0))
            luaL_typeerror(L, idx, "entity");
        return e;
    }

    void PushVector(lua_State* L, float x, float y, float z)
    {
        lua_createtable(L, 0, 3);
        lua_pushnumber(L, x);
        lua_setfield(L, -2, "x");
        lua_pushnumber(L, y);
        lua_setfield(L, -2, "y");
        lua_pushnumber(L, z);
        lua_setfield(L, -2, "z");
        luaL_setmetatable(L, kVectorMeta);
    }

    bool ToVector(lua_State* L, int idx, Vector3& v)
    {
        if (!lua_istable(L, idx))
            return false;
        idx = lua_absindex(L, idx);
        float f[3];
        const char* keys[3] = { "x", "y", "z" };
        for (int i = 0; i < 3; ++i)
        {
            lua_getfield(L, idx, keys[i]);
            if (!lua_isnumber(L, -1))
            {
                lua_pop(L, 1);
                lua_rawgeti(L, idx, i + 1);   // { 1.0, 2.0, 3.0 } too
                if (!lua_isnumber(L, -1))
                {
                    lua_pop(L, 1);
                    return false;
                }
            }
            f[i] = static_cast<float>(lua_tonumber(L, -1));
            lua_pop(L, 1);
        }
        v = Vector3{ f[0], f[1], f[2], 0 };
        return true;
    }

    // --- JSON (event arguments) ------------------------------------------------------------------------------
    void JsonStr(std::string& out, const char* s, size_t n)
    {
        out += '"';
        for (size_t i = 0; i < n; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            if (c == '"') out += "\\\"";
            else if (c == '\\') out += "\\\\";
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else if (c < 0x20)
            {
                char u[8];
                sprintf_s(u, "\\u%04x", c);
                out += u;
            }
            else
                out += static_cast<char>(c);
        }
        out += '"';
    }

    void ToJson(lua_State* L, int idx, std::string& out, int depth = 0)
    {
        idx = lua_absindex(L, idx);
        if (depth > 32)
        {
            out += "null";
            return;
        }
        switch (lua_type(L, idx))
        {
        case LUA_TBOOLEAN: out += lua_toboolean(L, idx) ? "true" : "false"; return;
        case LUA_TNUMBER:
        {
            char n[64];
            if (lua_isinteger(L, idx))
                sprintf_s(n, "%lld", static_cast<long long>(lua_tointeger(L, idx)));
            else
            {
                const double d = lua_tonumber(L, idx);
                if (!isfinite(d))
                    strcpy_s(n, "0");
                else
                    sprintf_s(n, "%.17g", d);
            }
            out += n;
            return;
        }
        case LUA_TSTRING:
        {
            size_t len = 0;
            const char* s = lua_tolstring(L, idx, &len);
            JsonStr(out, s, len);
            return;
        }
        case LUA_TTABLE:
        {
            // An array when its keys are 1..n (n > 0), else an object (keys as text).
            const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
            lua_Integer count = 0;
            lua_pushnil(L);
            while (lua_next(L, idx))
            {
                ++count;
                lua_pop(L, 1);
            }
            if (n > 0 && count == n)
            {
                out += '[';
                for (lua_Integer i = 1; i <= n; ++i)
                {
                    if (i > 1)
                        out += ',';
                    lua_rawgeti(L, idx, i);
                    ToJson(L, -1, out, depth + 1);
                    lua_pop(L, 1);
                }
                out += ']';
                return;
            }
            out += '{';
            bool first = true;
            lua_pushnil(L);
            while (lua_next(L, idx))
            {
                if (lua_type(L, -2) == LUA_TSTRING || lua_type(L, -2) == LUA_TNUMBER)
                {
                    if (!first)
                        out += ',';
                    first = false;
                    lua_pushvalue(L, -2);
                    size_t len = 0;
                    const char* k = lua_tolstring(L, -1, &len);   // a copy: the key itself is left as it is
                    JsonStr(out, k, len);
                    lua_pop(L, 1);
                    out += ':';
                    ToJson(L, -1, out, depth + 1);
                }
                lua_pop(L, 1);
            }
            out += '}';
            return;
        }
        default: out += "null"; return;
        }
    }

    struct JsonIn
    {
        const char* p;
        const char* end;
        int depth = 0;
        void Ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p; }
        // Pushes one value; false (nothing pushed) on bad text.
        bool Read(lua_State* L)
        {
            Ws();
            if (p >= end || ++depth > 64 || !lua_checkstack(L, 4))
                return false;
            bool ok = true;
            if (*p == '{' || *p == '[')
            {
                const bool arr = *p == '[';
                const char close = arr ? ']' : '}';
                ++p;
                lua_newtable(L);
                lua_Integer i = 0;
                Ws();
                if (p < end && *p == close)
                    ++p;
                else
                    for (;;)
                    {
                        if (!arr)
                        {
                            Ws();
                            if (p >= end || *p != '"' || !Read(L))
                            {
                                ok = false;
                                break;
                            }
                            Ws();
                            if (p >= end || *p != ':')
                            {
                                lua_pop(L, 1);
                                ok = false;
                                break;
                            }
                            ++p;
                        }
                        if (!Read(L))
                        {
                            if (!arr)
                                lua_pop(L, 1);
                            ok = false;
                            break;
                        }
                        if (arr)
                            lua_rawseti(L, -2, ++i);
                        else
                            lua_rawset(L, -3);
                        Ws();
                        if (p < end && *p == ',')
                        {
                            ++p;
                            continue;
                        }
                        if (p < end && *p == close)
                        {
                            ++p;
                            break;
                        }
                        ok = false;
                        break;
                    }
                if (!ok)
                    lua_pop(L, 1);
            }
            else if (*p == '"')
            {
                ++p;
                std::string s;
                while (p < end && *p != '"')
                {
                    if (*p == '\\' && p + 1 < end)
                    {
                        ++p;
                        switch (*p)
                        {
                        case 'n': s += '\n'; break;
                        case 'r': s += '\r'; break;
                        case 't': s += '\t'; break;
                        case 'b': s += '\b'; break;
                        case 'f': s += '\f'; break;
                        case 'u':
                        {
                            unsigned cp = 0;
                            for (int k = 0; k < 4 && p + 1 < end; ++k)
                            {
                                ++p;
                                const char c = *p;
                                cp = cp * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
                            }
                            if (cp < 0x80) s += static_cast<char>(cp);
                            else if (cp < 0x800) { s += static_cast<char>(0xC0 | (cp >> 6)); s += static_cast<char>(0x80 | (cp & 0x3F)); }
                            else { s += static_cast<char>(0xE0 | (cp >> 12)); s += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); s += static_cast<char>(0x80 | (cp & 0x3F)); }
                            break;
                        }
                        default: s += *p; break;
                        }
                        ++p;
                    }
                    else
                        s += *p++;
                }
                if (p >= end)
                    ok = false;
                else
                {
                    ++p;
                    lua_pushlstring(L, s.data(), s.size());
                }
            }
            else if (end - p >= 4 && !strncmp(p, "true", 4)) { p += 4; lua_pushboolean(L, 1); }
            else if (end - p >= 5 && !strncmp(p, "false", 5)) { p += 5; lua_pushboolean(L, 0); }
            else if (end - p >= 4 && !strncmp(p, "null", 4)) { p += 4; lua_pushnil(L); }
            else
            {
                const char* start = p;
                bool real = false;
                while (p < end && (isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E'))
                {
                    real = real || *p == '.' || *p == 'e' || *p == 'E';
                    ++p;
                }
                if (p == start)
                    ok = false;
                else
                {
                    const std::string num(start, p);
                    if (real)
                        lua_pushnumber(L, strtod(num.c_str(), nullptr));
                    else
                        lua_pushinteger(L, static_cast<lua_Integer>(_strtoi64(num.c_str(), nullptr, 10)));
                }
            }
            --depth;
            return ok;
        }
    };

    // Pushes the elements of a JSON array; returns how many.
    int PushJsonArgs(lua_State* L, const std::string& json)
    {
        JsonIn in{ json.data(), json.data() + json.size() };
        const int top = lua_gettop(L);
        if (!in.Read(L) || !lua_istable(L, -1))
        {
            lua_settop(L, top);
            return 0;
        }
        const int n = static_cast<int>(lua_rawlen(L, -1));
        if (!lua_checkstack(L, n + 2))
        {
            lua_settop(L, top);
            return 0;
        }
        for (int i = 1; i <= n; ++i)
            lua_rawgeti(L, top + 1, i);
        lua_remove(L, top + 1);
        return n;
    }

    std::string ArgsJson(lua_State* L, int first)
    {
        std::string out = "[";
        for (int i = first; i <= lua_gettop(L); ++i)
        {
            if (i > first)
                out += ',';
            ToJson(L, i, out);
        }
        return out + "]";
    }

    // --- Threads ----------------------------------------------------------------------------------------------
    lua_State* MainOf(lua_State* L)
    {
        lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
        lua_State* m = lua_tothread(L, -1);
        lua_pop(L, 1);
        return m;
    }

    // Resumes a coroutine (ref in the registry) with nargs on its stack; from: the thread running now.
    void Resume(lua_State* main, int ref, lua_State* co, int nargs, lua_State* from)
    {
        int nres = 0;
        const int st = lua_resume(co, from, nargs, &nres);
        if (st == LUA_YIELD)
        {
            const lua_Integer ms = nres > 0 && lua_isinteger(co, -1) ? lua_tointeger(co, -1) : nres > 0 ? static_cast<lua_Integer>(lua_tonumber(co, -1)) : 0;
            lua_pop(co, nres);
            g_sleepers.push_back({ main, ref, NowMs() + static_cast<ULONGLONG>(ms > 0 ? ms : 0) });
            return;
        }
        if (st != LUA_OK)
        {
            luaL_traceback(from, co, lua_tostring(co, -1), 0);
            char line[512];
            _snprintf_s(line, _TRUNCATE, "SCRIPT ERROR: %s", lua_tostring(from, -1));
            lua_pop(from, 1);
            LogL(from, line);
        }
        luaL_unref(from, LUA_REGISTRYINDEX, ref);
    }

    // Runs the function on the top of L's stack (with nargs above it) as a new coroutine.
    void Spawn(lua_State* L, int nargs)
    {
        lua_State* main = MainOf(L);
        lua_State* co = lua_newthread(L);
        const int ref = luaL_ref(L, LUA_REGISTRYINDEX);   // kept alive while it runs or sleeps
        lua_xmove(L, co, nargs + 1);
        Resume(main, ref, co, nargs, L);
    }

    // Every handler of an event in every resource (net: only where it was registered with RegisterNetEvent).
    void Dispatch(const std::string& name, const std::string& argsJson, bool net)
    {
        std::vector<lua_State*> states;
        for (auto& [n, r] : g_res)
            states.push_back(r.L);
        for (lua_State* L : states)
        {
            if (net)
            {
                lua_getfield(L, LUA_REGISTRYINDEX, "vimp.net");
                const bool allowed = lua_getfield(L, -1, name.c_str()) != LUA_TNIL;
                lua_pop(L, 2);
                if (!allowed)
                    continue;
            }
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
            if (lua_getfield(L, -1, name.c_str()) != LUA_TTABLE)
            {
                lua_pop(L, 2);
                continue;
            }
            std::vector<int> fns;   // the handlers, referenced while they run (one may remove another)
            lua_pushnil(L);
            while (lua_next(L, -2))
            {
                if (lua_isfunction(L, -1))
                    fns.push_back(luaL_ref(L, LUA_REGISTRYINDEX));
                else
                    lua_pop(L, 1);
            }
            lua_pop(L, 2);
            lua_pushinteger(L, net ? 65535 : 0);   // the global "source": the server, as other mods have it
            lua_setglobal(L, "source");
            for (const int fn : fns)
            {
                lua_rawgeti(L, LUA_REGISTRYINDEX, fn);
                luaL_unref(L, LUA_REGISTRYINDEX, fn);
                const int n = PushJsonArgs(L, argsJson);
                Spawn(L, n);
            }
        }
    }

    // --- Functions for the scripts ---------------------------------------------------------------------------
    int L_print(lua_State* L)
    {
        std::string line;
        for (int i = 1; i <= lua_gettop(L); ++i)
        {
            if (i > 1)
                line += "  ";
            line += luaL_tolstring(L, i, nullptr);
            lua_pop(L, 1);
        }
        LogL(L, line.c_str());
        return 0;
    }

    int L_AddEventHandler(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
        if (lua_getfield(L, -1, name) != LUA_TTABLE)
        {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, name);
        }
        const int id = ++g_nextHandler;
        lua_pushvalue(L, 2);
        lua_rawseti(L, -2, id);
        lua_pop(L, 2);
        lua_createtable(L, 0, 2);
        lua_pushstring(L, name);
        lua_setfield(L, -2, "key");
        lua_pushinteger(L, id);
        lua_setfield(L, -2, "id");
        return 1;
    }

    int L_RemoveEventHandler(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TTABLE);
        lua_getfield(L, 1, "key");
        lua_getfield(L, 1, "id");
        const char* name = lua_tostring(L, -2);
        const lua_Integer id = lua_tointeger(L, -1);
        if (name)
        {
            lua_getfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
            if (lua_getfield(L, -1, name) == LUA_TTABLE)
            {
                lua_pushnil(L);
                lua_rawseti(L, -2, id);
            }
        }
        return 0;
    }

    int L_RegisterNetEvent(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.net");
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, name);
        lua_pop(L, 1);
        if (lua_isfunction(L, 2))
            return L_AddEventHandler(L);
        return 0;
    }

    int L_TriggerEvent(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        const std::string json = ArgsJson(L, 2);
        Dispatch(name, json, false);
        return 0;
    }

    int L_TriggerServerEvent(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        std::string line = "SEVENT\t";
        for (const char* c = name; *c; ++c)
            line += (*c == '\t' || *c == '\n' || *c == '\r') ? ' ' : *c;
        line += '\t';
        line += ArgsJson(L, 2);   // JSON has no raw tab or newline in it
        if (line.size() > 60000)
        {
            LogL(L, "TriggerServerEvent: too much data (60 KB at most), not sent");
            return 0;
        }
        std::lock_guard<std::mutex> l(::g_lock);
        if (g_luaOut.size() < 512)
            g_luaOut.push_back(line);
        return 0;
    }

    int L_CreateThread(lua_State* L)
    {
        luaL_checktype(L, 1, LUA_TFUNCTION);
        lua_pushvalue(L, 1);
        Spawn(L, 0);
        return 0;
    }

    int L_Wait(lua_State* L)
    {
        const lua_Integer ms = luaL_optinteger(L, 1, 0);
        if (!lua_isyieldable(L))
            return luaL_error(L, "Wait: only inside a thread (CreateThread) or an event handler");
        lua_pushinteger(L, ms);
        return lua_yield(L, 1);
    }

    int L_SetTimeout(lua_State* L)
    {
        const lua_Integer ms = luaL_checkinteger(L, 1);
        luaL_checktype(L, 2, LUA_TFUNCTION);
        // A thread that waits, then calls it.
        luaL_dostring(L, "return function(ms, fn) Wait(ms) fn() end");
        lua_pushinteger(L, ms);
        lua_pushvalue(L, 2);
        Spawn(L, 2);
        return 0;
    }

    int L_GetGameTimer(lua_State* L)
    {
        lua_pushinteger(L, static_cast<lua_Integer>(GetTickCount64()));
        return 1;
    }

    int L_Result(lua_State* L)
    {
        lua_pushlightuserdata(L, reinterpret_cast<void*>(static_cast<uintptr_t>(lua_tointeger(L, lua_upvalueindex(1)))));
        return 1;
    }

    // load() with text chunks only: precompiled Lua bytecode can break out of the sandbox.
    int L_SafeLoad(lua_State* L)
    {
        const int top = lua_gettop(L);
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_pushvalue(L, 1);
        if (top >= 2)
            lua_pushvalue(L, 2);
        else
            lua_pushnil(L);
        lua_pushliteral(L, "t");
        if (top >= 4)
            lua_pushvalue(L, 4);
        else
            lua_pushnil(L);
        lua_call(L, 4, LUA_MULTRET);
        return lua_gettop(L) - top;
    }

    // Client scripts come from whatever server the player joins, so they get the safe libraries only:
    // base, coroutine, table, string, math, utf8. No io, os, package, debug, dofile or loadfile.
    void OpenSafeLibs(lua_State* L)
    {
        static const luaL_Reg libs[] = {
            { LUA_GNAME, luaopen_base }, { LUA_COLIBNAME, luaopen_coroutine }, { LUA_TABLIBNAME, luaopen_table },
            { LUA_STRLIBNAME, luaopen_string }, { LUA_MATHLIBNAME, luaopen_math }, { LUA_UTF8LIBNAME, luaopen_utf8 },
        };
        for (const luaL_Reg& lib : libs)
        {
            luaL_requiref(L, lib.name, lib.func, 1);
            lua_pop(L, 1);
        }
        lua_pushnil(L);
        lua_setglobal(L, "dofile");
        lua_pushnil(L);
        lua_setglobal(L, "loadfile");
        lua_getglobal(L, "load");
        lua_pushcclosure(L, L_SafeLoad, 1);
        lua_setglobal(L, "load");
    }

    // The native's call itself, under a guard: a wrong hash or wrong arguments must not take the game down.
    bool RawCall(UINT64 hash, const UINT64* slots, int n, UINT64 out[2])
    {
        __try
        {
            nativeInit(hash);
            for (int i = 0; i < n; ++i)
                nativePush64(slots[i]);
            const UINT64* r = nativeCall();
            out[0] = r ? r[0] : 0;
            out[1] = r ? r[1] : 0;
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // Citizen.InvokeNative(hash, args..., [result kind]).
    int L_InvokeNative(lua_State* L)
    {
        const UINT64 hash = static_cast<UINT64>(luaL_checkinteger(L, 1));
        int top = lua_gettop(L);
        int kind = kNone;
        if (top >= 2 && lua_islightuserdata(L, top))
        {
            kind = static_cast<int>(reinterpret_cast<uintptr_t>(lua_touserdata(L, top)));
            --top;
        }
        UINT64 slots[64];
        int n = 0;
        for (int i = 2; i <= top; ++i)
        {
            if (n > 60)
                return luaL_error(L, "InvokeNative: too many arguments");
            Entity e{};
            Vector3 v{};
            switch (lua_type(L, i))
            {
            case LUA_TNIL: slots[n++] = 0; break;
            case LUA_TBOOLEAN: slots[n++] = lua_toboolean(L, i) ? 1 : 0; break;
            case LUA_TNUMBER:
                if (lua_isinteger(L, i))
                {
                    const lua_Integer x = lua_tointeger(L, i);
                    // A 32-bit value (an int or a hash) as the game's own calls pass it; a wider one as it is.
                    slots[n++] = (x >= INT32_MIN && x <= static_cast<lua_Integer>(UINT32_MAX)) ? static_cast<UINT64>(static_cast<UINT32>(x)) : static_cast<UINT64>(x);
                }
                else
                {
                    const float f = static_cast<float>(lua_tonumber(L, i));
                    UINT64 bits = 0;
                    memcpy(&bits, &f, 4);
                    slots[n++] = bits;
                }
                break;
            case LUA_TSTRING: slots[n++] = reinterpret_cast<UINT64>(lua_tostring(L, i)); break;   // stays on the stack during the call
            case LUA_TUSERDATA:
                if (!ToEntity(L, i, e))
                    return luaL_argerror(L, i, "unknown userdata");
                slots[n++] = e.type;
                slots[n++] = e.id;
                break;
            case LUA_TTABLE:
                if (!ToVector(L, i, v))
                    return luaL_argerror(L, i, "a table that is not a vector3");
                memcpy(&slots[n], &v, 16);
                n += 2;
                break;
            default: return luaL_argerror(L, i, "unsupported type");
            }
        }
        UINT64 out[2] = {};
        if (!RawCall(hash, slots, n, out))
            return luaL_error(L, "InvokeNative 0x%016llX: the game's code faulted (wrong hash or arguments?)", static_cast<unsigned long long>(hash));
        switch (kind)
        {
        case kNone:
        case kInt: lua_pushinteger(L, static_cast<lua_Integer>(static_cast<INT32>(out[0]))); return 1;
        case kLong: lua_pushinteger(L, static_cast<lua_Integer>(out[0])); return 1;
        case kBool: lua_pushboolean(L, (out[0] & 0xFF) != 0); return 1;
        case kFloat:
        {
            float f;
            memcpy(&f, &out[0], 4);
            lua_pushnumber(L, f);
            return 1;
        }
        case kVector:
        {
            float f[4];
            memcpy(f, out, 16);
            PushVector(L, f[0], f[1], f[2]);
            return 1;
        }
        case kEntity: PushEntity(L, Entity{ out[0], out[1] }); return 1;
        case kString:
            if (out[0])
                lua_pushstring(L, reinterpret_cast<const char*>(out[0]));
            else
                lua_pushnil(L);
            return 1;
        }
        return 0;
    }

    // --- Helpers (the game's natives VI-MP already knows) ----------------------------------------------------
    int L_PlayerPedId(lua_State* L)
    {
        PushEntity(L, N(PLAYER_PED_ID) ? invoke<Entity>(N(PLAYER_PED_ID)) : Entity{});
        return 1;
    }

    int L_PlayerId(lua_State* L)
    {
        lua_pushinteger(L, -1);   // "this player", for GetPlayerServerId / GetPlayerPed / GetPlayerName
        return 1;
    }

    int ServerIdArg(lua_State* L, int idx)
    {
        const lua_Integer id = luaL_optinteger(L, idx, -1);
        return id < 0 ? g_myId : static_cast<int>(id);
    }

    int L_GetPlayerServerId(lua_State* L)
    {
        lua_pushinteger(L, ServerIdArg(L, 1));
        return 1;
    }

    int L_GetActivePlayers(lua_State* L)
    {
        std::vector<int> ids{ g_myId };
        for (const auto& [id, r] : g_draw)
            if (id != g_myId)
                ids.push_back(id);
        lua_createtable(L, static_cast<int>(ids.size()), 0);
        for (size_t i = 0; i < ids.size(); ++i)
        {
            lua_pushinteger(L, ids[i]);
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return 1;
    }

    int L_GetPlayerName(lua_State* L)
    {
        const int id = ServerIdArg(L, 1);
        std::string name;
        if (id == g_myId)
        {
            char buf[128] = {};
            GetEnvironmentVariableA("VI_MP_NAME", buf, sizeof(buf));
            name = buf;
        }
        else if (const auto it = g_draw.find(id); it != g_draw.end())
            name = it->second.name;
        lua_pushlstring(L, name.data(), name.size());
        return 1;
    }

    int L_GetPlayerPed(lua_State* L)
    {
        const int id = ServerIdArg(L, 1);
        if (id == g_myId)
            return L_PlayerPedId(L);
        const auto it = g_draw.find(id);
        PushEntity(L, it != g_draw.end() ? it->second.ped : Entity{});
        return 1;
    }

    int L_GetEntityCoords(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        if (!e.valid() || !N(GET_ENTITY_COORDS))
        {
            PushVector(L, 0, 0, 0);
            return 1;
        }
        const Vector3 c = invoke<Vector3>(N(GET_ENTITY_COORDS), e, false);
        PushVector(L, c.x, c.y, c.z);
        return 1;
    }

    int L_SetEntityCoords(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        Vector3 v{};
        if (!ToVector(L, 2, v))
            v = Vector3{ static_cast<float>(luaL_checknumber(L, 2)), static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_checknumber(L, 4)), 0 };
        if (e.valid() && N(SET_ENTITY_COORDS_NO_OFFSET))
            invokeVoid(N(SET_ENTITY_COORDS_NO_OFFSET), e, v, false, false, 0, -1.0f);
        return 0;
    }

    int L_GetEntityHeading(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        lua_pushnumber(L, e.valid() && N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), e) : 0.0f);
        return 1;
    }

    int L_SetEntityHeading(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        const float h = static_cast<float>(luaL_checknumber(L, 2));
        if (e.valid() && N(SET_ENTITY_HEADING))
            invokeVoid(N(SET_ENTITY_HEADING), e, h);
        return 0;
    }

    int L_GetEntityHealth(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        lua_pushinteger(L, e.valid() && N(GET_ENTITY_HEALTH) ? invoke<int>(N(GET_ENTITY_HEALTH), e) : 0);
        return 1;
    }

    int L_GetEntityMaxHealth(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        lua_pushinteger(L, e.valid() && N(GET_ENTITY_MAX_HEALTH) ? invoke<int>(N(GET_ENTITY_MAX_HEALTH), e) : 0);
        return 1;
    }

    // VI-MP's own health (server_health=1 in VI-MP.ini): the game's damage is off, hits come from the server.
    // GetOwnHealth() -> 0..100, or nil when the game's own health is used. SetOwnHealth(hp): 0 kills.
    // SetServerHealth(on): turn it on or off for this game.
    int L_GetOwnHealth(lua_State* L)
    {
        const int hp = OwnHealth();
        if (hp < 0)
            lua_pushnil(L);
        else
            lua_pushinteger(L, hp);
        return 1;
    }

    int L_SetOwnHealth(lua_State* L)
    {
        SetOwnHealth(static_cast<int>(luaL_checknumber(L, 1)));
        return 0;
    }

    int L_SetServerHealth(lua_State* L)
    {
        SetServerHealth(lua_toboolean(L, 1) != 0);
        return 0;
    }

    // Hurts told by the sync code (LuaHurt, any thread), raised on the fiber as the event 'VI-MP:hurt'.
    struct Hurt { int attacker, damage, left; };
    std::mutex g_hurtLock;
    std::deque<Hurt> g_hurt;

    // SetRespawnPoint(x, y, z, heading): after a death the player comes back there (not at the server's
    // arrival point); SetRespawnPoint(false): the server's again.
    int L_SetRespawnPoint(lua_State* L)
    {
        if (lua_isboolean(L, 1) && !lua_toboolean(L, 1))
        {
            SetRespawnPoint(false, 0, 0, 0, 0);
            return 0;
        }
        SetRespawnPoint(true, static_cast<float>(luaL_checknumber(L, 1)), static_cast<float>(luaL_checknumber(L, 2)),
                        static_cast<float>(luaL_checknumber(L, 3)), static_cast<float>(luaL_optnumber(L, 4, 0.0)));
        return 0;
    }

    int L_SetEntityHealth(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        const int hp = static_cast<int>(luaL_checkinteger(L, 2));
        if (e.valid() && N(SET_ENTITY_HEALTH))
            invokeVoid(N(SET_ENTITY_HEALTH), e, hp, 0);
        return 0;
    }

    int L_GetEntityModel(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        lua_pushinteger(L, e.valid() && N(GET_ENTITY_MODEL) ? static_cast<lua_Integer>(invoke<UINT64>(N(GET_ENTITY_MODEL), e)) : 0);
        return 1;
    }

    int L_DoesEntityExist(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        lua_pushboolean(L, e.valid() && Exists(e));
        return 1;
    }

    int L_GetVehiclePedIsIn(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        const bool last = lua_toboolean(L, 2) != 0;
        PushEntity(L, e.valid() && N(GET_VEHICLE_PED_IS_IN) ? invoke<Entity>(N(GET_VEHICLE_PED_IS_IN), e, last) : Entity{});
        return 1;
    }

    // An entity a script made: never removed by VI-MP's world clean-up.
    int L_KeepEntity(lua_State* L)
    {
        const Entity e = CheckEntity(L, 1);
        if (e.valid() && g_keepEntities.size() < 4096)
            g_keepEntities.push_back(e);
        return 0;
    }

    int L_GetHashKey(lua_State* L)
    {
        size_t len = 0;
        const char* s = luaL_checklstring(L, 1, &len);
        UINT32 h = 0;
        for (size_t i = 0; i < len; ++i)
        {
            h += static_cast<UINT32>(tolower(static_cast<unsigned char>(s[i])));
            h += h << 10;
            h ^= h >> 6;
        }
        h += h << 3;
        h ^= h >> 11;
        h += h << 15;
        lua_pushinteger(L, static_cast<lua_Integer>(h));
        return 1;
    }

    int L_GetCurrentResourceName(lua_State* L)
    {
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.name");
        return 1;
    }

    int L_json_encode(lua_State* L)
    {
        luaL_checkany(L, 1);
        std::string out;
        ToJson(L, 1, out);
        lua_pushlstring(L, out.data(), out.size());
        return 1;
    }

    int L_json_decode(lua_State* L)
    {
        size_t len = 0;
        const char* s = luaL_checklstring(L, 1, &len);
        JsonIn in{ s, s + len };
        if (!in.Read(L))
            return 0;
        return 1;
    }

    int L_EntityEq(lua_State* L)
    {
        Entity a{}, b{};
        lua_pushboolean(L, ToEntity(L, 1, a) && ToEntity(L, 2, b) && a.type == b.type && a.id == b.id);
        return 1;
    }

    int L_EntityText(lua_State* L)
    {
        Entity e{};
        ToEntity(L, 1, e);
        char t[64];
        sprintf_s(t, "entity %llX:%llX", static_cast<unsigned long long>(e.type), static_cast<unsigned long long>(e.id));
        lua_pushstring(L, t);
        return 1;
    }

    // --- On-screen text, text input, commands and keys (the chat resource uses these) --------------------------
    std::string ItemKey(lua_State* L, int idx)
    {
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.name");
        std::string key = lua_tostring(L, -1) ? lua_tostring(L, -1) : "?";
        lua_pop(L, 1);
        return key + ":" + luaL_checkstring(L, idx);
    }

    // A number field of an options table (or the fallback).
    double Opt(lua_State* L, int idx, const char* name, double fallback)
    {
        if (!lua_istable(L, idx))
            return fallback;
        lua_getfield(L, idx, name);
        const double v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : fallback;
        lua_pop(L, 1);
        return v;
    }

    BYTE Byte(double v) { return static_cast<BYTE>(v < 0 ? 0 : v > 255 ? 255 : v); }

    // SetOverlayText(id, text, x, y[, { color = { r, g, b }, alpha, size, background, width }]): text on the screen
    // until RemoveOverlayText(id) (or the resource stops). x, y: 0..1 of the game's window. ^0 .. ^9: colours.
    // A { r, g, b } field of an options table.
    bool OptColor(lua_State* L, int idx, const char* name, BYTE& r, BYTE& g, BYTE& b)
    {
        if (!lua_istable(L, idx))
            return false;
        const bool table = lua_getfield(L, idx, name) == LUA_TTABLE;
        if (table)
        {
            const int c = lua_gettop(L);
            BYTE* out[3] = { &r, &g, &b };
            for (int i = 0; i < 3; ++i)
            {
                lua_rawgeti(L, c, i + 1);
                if (lua_isnumber(L, -1))
                    *out[i] = Byte(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
        return table;
    }

    // The options of SetOverlayText / SetOverlayRect (table at idx) into it.
    void ItemOptions(lua_State* L, int o, overlay::Item& it)
    {
        OptColor(L, o, "color", it.r, it.g, it.b);
        OptColor(L, o, "backgroundColor", it.bgR, it.bgG, it.bgB);
        it.gradient = OptColor(L, o, "backgroundColor2", it.bg2R, it.bg2G, it.bg2B);
        it.accent = OptColor(L, o, "accent", it.acR, it.acG, it.acB);
        it.alpha = Byte(Opt(L, o, "alpha", 255));
        it.size = static_cast<int>(std::max(6.0, std::min(96.0, Opt(L, o, "size", 18))));
        it.background = static_cast<int>(Byte(Opt(L, o, "background", 0)));
        it.width = static_cast<float>(std::max(0.0, std::min(1.0, Opt(L, o, "width", 0))));
        it.boxHeight = static_cast<float>(std::max(0.0, std::min(1.0, Opt(L, o, "height", 0))));
        it.radius = static_cast<int>(std::max(0.0, std::min(60.0, Opt(L, o, "radius", 0))));
        it.layer = static_cast<int>(Opt(L, o, "layer", 0));
        if (lua_istable(L, o))
        {
            lua_getfield(L, o, "align");
            const char* a = lua_tostring(L, -1);
            it.align = a && strcmp(a, "center") == 0 ? 1 : a && strcmp(a, "right") == 0 ? 2 : 0;
            lua_pop(L, 1);
            lua_getfield(L, o, "font");
            const char* f = lua_tostring(L, -1);
            it.title = f && strcmp(f, "title") == 0;
            lua_pop(L, 1);
        }
    }

    void PutItem(const std::string& key, overlay::Item&& it)
    {
        overlay::Start();
        std::lock_guard<std::mutex> l(overlay::g_mx);
        auto& slot = overlay::g_items[key];
        if (!(slot == it))
        {
            slot = std::move(it);
            overlay::g_dirty = true;
        }
    }

    // SetOverlayText(id, text, x, y[, options]): text on the screen until RemoveOverlayText(id) (or the resource
    // stops). x, y: 0..1 of the game's window; ^0 .. ^9 change the colour. Options: color = { r, g, b }, alpha,
    // size (pixels at 1080p), font = 'title', align = 'center' / 'right', width, height (the box, 0..1),
    // background (0..255), backgroundColor, backgroundColor2 (a gradient), radius, accent = { r, g, b }, layer.
    int L_SetOverlayText(lua_State* L)
    {
        const std::string key = ItemKey(L, 1);
        if (lua_isnoneornil(L, 2))
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            overlay::g_dirty = overlay::g_items.erase(key) > 0 || overlay::g_dirty;
            return 0;
        }
        overlay::Item it;
        it.text = admin::W(luaL_checkstring(L, 2));
        if (it.text.size() > 500)
            it.text.resize(500);
        it.x = static_cast<float>(luaL_optnumber(L, 3, 0.0));
        it.y = static_cast<float>(luaL_optnumber(L, 4, 0.0));
        ItemOptions(L, 5, it);
        PutItem(key, std::move(it));
        return 0;
    }

    // SetOverlayRect(id, x, y, width, height[, options]): a box (a panel, a bar), the same options.
    int L_SetOverlayRect(lua_State* L)
    {
        const std::string key = ItemKey(L, 1);
        overlay::Item it;
        it.x = static_cast<float>(luaL_checknumber(L, 2));
        it.y = static_cast<float>(luaL_checknumber(L, 3));
        ItemOptions(L, 6, it);
        it.width = static_cast<float>(std::max(0.0, std::min(1.0, luaL_checknumber(L, 4))));
        it.boxHeight = static_cast<float>(std::max(0.0, std::min(1.0, luaL_checknumber(L, 5))));
        if (!lua_istable(L, 6) || (lua_getfield(L, 6, "background"), lua_pop(L, 1), Opt(L, 6, "background", -1) < 0))
            it.background = 255;
        it.text = L" ";
        if (it.width <= 0 || it.boxHeight <= 0)
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            overlay::g_dirty = overlay::g_items.erase(key) > 0 || overlay::g_dirty;
            return 0;
        }
        PutItem(key, std::move(it));
        return 0;
    }

    // IsWorldReady(): the player is in the world and VI-MP's loading screen has gone.
    int L_IsWorldReady(lua_State* L)
    {
        lua_pushboolean(L, g_worldClean);
        return 1;
    }

    int L_RemoveOverlayText(lua_State* L)
    {
        const std::string key = ItemKey(L, 1);
        std::lock_guard<std::mutex> l(overlay::g_mx);
        if (overlay::g_items.erase(key))
            overlay::g_dirty = true;
        return 0;
    }

    // The game's window size in pixels.
    int L_GetActiveScreenResolution(lua_State* L)
    {
        HWND game;
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            game = overlay::g_game;
        }
        RECT r{ 0, 0, 1920, 1080 };
        if (game)
            GetClientRect(game, &r);
        lua_pushinteger(L, r.right);
        lua_pushinteger(L, r.bottom);
        return 2;
    }

    // The text input open now: its resource and callback (one at a time, for all resources).
    lua_State* g_inputL = nullptr;
    int g_inputRef = LUA_NOREF;

    // OpenTextInput({ prompt, maxLength, x, y, width, size }, function(text) end): a line typed by the player.
    // The function gets the text after Enter, nil after Esc. False when another input is open.
    int L_OpenTextInput(lua_State* L)
    {
        luaL_checktype(L, 2, LUA_TFUNCTION);
        overlay::Input in;
        if (lua_istable(L, 1))
        {
            lua_getfield(L, 1, "prompt");
            if (lua_isstring(L, -1))
                in.prompt = admin::W(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
        in.max = static_cast<size_t>(std::max(1.0, std::min(1000.0, Opt(L, 1, "maxLength", 200))));
        in.x = static_cast<float>(Opt(L, 1, "x", in.x));
        in.y = static_cast<float>(Opt(L, 1, "y", in.y));
        in.width = static_cast<float>(Opt(L, 1, "width", in.width));
        in.size = static_cast<int>(std::max(6.0, std::min(96.0, Opt(L, 1, "size", in.size))));
        if (g_inputL || !overlay::OpenInput(in))
        {
            lua_pushboolean(L, 0);
            return 1;
        }
        lua_State* main = MainOf(L);
        lua_pushvalue(L, 2);
        g_inputRef = luaL_ref(L, LUA_REGISTRYINDEX);
        g_inputL = main;
        lua_pushboolean(L, 1);
        return 1;
    }

    int L_CloseTextInput(lua_State*)
    {
        overlay::Finish(false);
        return 0;
    }

    int L_IsTextInputOpen(lua_State* L)
    {
        std::lock_guard<std::mutex> l(overlay::g_mx);
        lua_pushboolean(L, overlay::g_in.open);
        return 1;
    }

    // Client commands: RegisterCommand(name, function(source, args, raw) end). ExecuteCommand(line) runs one
    // (true) or says there is none here (false: the chat then sends "/line" to the server).
    std::map<std::string, std::string> g_commands;   // command (lower case) -> its resource

    std::string Lower(std::string s)
    {
        for (char& c : s)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return s;
    }

    int L_RegisterCommand(lua_State* L)
    {
        const std::string name = Lower(luaL_checkstring(L, 1));
        luaL_checktype(L, 2, LUA_TFUNCTION);
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.commands");
        lua_pushvalue(L, 2);
        lua_setfield(L, -2, name.c_str());
        lua_pop(L, 1);
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.name");
        g_commands[name] = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        return 0;
    }

    bool RunCommand(const std::string& line)
    {
        std::string text = line;
        while (!text.empty() && (text[0] == ' ' || text[0] == '/'))
            text.erase(0, 1);
        std::vector<std::string> words;
        std::string w;
        for (const char c : text + " ")
            if (c == ' ')
            {
                if (!w.empty())
                    words.push_back(w);
                w.clear();
            }
            else
                w += c;
        if (words.empty())
            return false;
        const auto cmd = g_commands.find(Lower(words[0]));
        if (cmd == g_commands.end())
            return false;
        const auto res = g_res.find(cmd->second);
        if (res == g_res.end())
            return false;
        lua_State* L = res->second.L;
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.commands");
        lua_getfield(L, -1, cmd->first.c_str());
        lua_remove(L, -2);
        if (!lua_isfunction(L, -1))
        {
            lua_pop(L, 1);
            return false;
        }
        lua_pushinteger(L, 0);
        lua_createtable(L, static_cast<int>(words.size()), 0);
        for (size_t i = 1; i < words.size(); ++i)
        {
            lua_pushstring(L, words[i].c_str());
            lua_rawseti(L, -2, static_cast<lua_Integer>(i));
        }
        lua_pushstring(L, text.c_str());
        Spawn(L, 3);
        return true;
    }

    int L_ExecuteCommand(lua_State* L)
    {
        lua_pushboolean(L, RunCommand(luaL_checkstring(L, 1)));
        return 1;
    }

    // RegisterKeyMapping(command, description, 'keyboard', key): the key (T, F7, RETURN, ...) runs the command.
    struct KeyMap { std::string resource, command; };
    std::map<int, std::vector<KeyMap>> g_keyMaps;   // virtual key -> commands
    std::mutex g_keyLock;
    std::deque<int> g_keysIn;                      // keys pressed in the game (keyboard handler), for Tick

    int KeyCode(std::string k)
    {
        for (char& c : k)
            c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        if (k.size() == 1 && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9')))
            return k[0];
        if (k.size() >= 2 && k[0] == 'F' && isdigit(static_cast<unsigned char>(k[1])))
        {
            const int n = atoi(k.c_str() + 1);
            return n >= 1 && n <= 24 ? VK_F1 + n - 1 : 0;
        }
        if (k.rfind("NUMPAD", 0) == 0 && k.size() == 7 && isdigit(static_cast<unsigned char>(k[6])))
            return VK_NUMPAD0 + (k[6] - '0');
        static const std::pair<const char*, int> names[] = {
            { "RETURN", VK_RETURN }, { "ENTER", VK_RETURN }, { "ESCAPE", VK_ESCAPE }, { "SPACE", VK_SPACE }, { "TAB", VK_TAB }, { "BACK", VK_BACK },
            { "UP", VK_UP }, { "DOWN", VK_DOWN }, { "LEFT", VK_LEFT }, { "RIGHT", VK_RIGHT }, { "PAGEUP", VK_PRIOR }, { "PAGEDOWN", VK_NEXT },
            { "HOME", VK_HOME }, { "END", VK_END }, { "INSERT", VK_INSERT }, { "DELETE", VK_DELETE }, { "GRAVE", VK_OEM_3 }, { "SLASH", VK_OEM_2 },
            { "LSHIFT", VK_LSHIFT }, { "RSHIFT", VK_RSHIFT }, { "LCONTROL", VK_LCONTROL }, { "RCONTROL", VK_RCONTROL }, { "LMENU", VK_LMENU },
            { "RMENU", VK_RMENU }, { "CAPITAL", VK_CAPITAL }, { "MULTIPLY", VK_MULTIPLY }, { "ADD", VK_ADD }, { "SUBTRACT", VK_SUBTRACT },
        };
        for (const auto& [n, v] : names)
            if (k == n)
                return v;
        return 0;
    }

    int L_RegisterKeyMapping(lua_State* L)
    {
        const std::string command = Lower(luaL_checkstring(L, 1));
        const std::string key = luaL_checkstring(L, 4);
        const int vk = KeyCode(key);
        if (!vk)
        {
            LogL(L, ("RegisterKeyMapping: unknown key " + key).c_str());
            return 0;
        }
        lua_getfield(L, LUA_REGISTRYINDEX, "vimp.name");
        const std::string res = lua_tostring(L, -1) ? lua_tostring(L, -1) : "";
        lua_pop(L, 1);
        auto& list = g_keyMaps[vk];
        for (const KeyMap& m : list)
            if (m.command == command)
                return 0;
        list.push_back({ res, command });
        return 0;
    }

    // ScriptHookVI's keyboard handler (the game's thread): key presses for the key mappings.
    ULONGLONG g_heldSince[256] = {};               // keys held now (since when), for the repeat; under g_keyLock

    void OnKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL wasDownBefore, BOOL isUpNow)
    {
        if (key >= 256)
            return;
        std::lock_guard<std::mutex> l(g_keyLock);
        g_heldSince[key] = isUpNow ? 0 : (g_heldSince[key] ? g_heldSince[key] : GetTickCount64());
        if (isUpNow || wasDownBefore)
            return;
        if (g_keysIn.size() < 64)
            g_keysIn.push_back(static_cast<int>(key));
    }

    // While a menu or an input is open the game's controls are off (else the keys typed walk, shoot...).
    void BlockControls()
    {
        static bool broken = false;
        if (broken)
            return;
        const UINT64 pad = 0;
        UINT64 out[2] = {};
        if (!RawCall(0xEF835089D65467A5ull, &pad, 1, out))   // DISABLE_ALL_CONTROL_ACTIONS(0)
        {
            broken = true;
            Log("VI-MP: DISABLE_ALL_CONTROL_ACTIONS faulted: the game's controls stay on in menus");
        }
    }

    std::string KeyName(int vk);

    // --- VI-MP's pause menu (Esc), while the game's own is off (SetGamePauseMenu(false)) -------------------
    // Resume, Map (VI-MPMaps, when it runs), Disconnect (back to VI-MP's server list), Quit. Disconnect and
    // Quit ask for Enter a second time. Drawn with the overlay, above the resources' items.
    const char* const kPausePrefix = "\x01vimp:pause:";
    bool g_pauseOpen = false;
    int g_pauseSel = 0, g_pauseConfirm = -1;

    enum PauseEntry { kResume, kMap, kDisconnect, kQuit };

    std::vector<PauseEntry> PauseEntries()
    {
        std::vector<PauseEntry> v{ kResume };
        if (g_res.count("VI-MPMaps"))
            v.push_back(kMap);
        v.push_back(kDisconnect);
        v.push_back(kQuit);
        return v;
    }

    void PauseClear()
    {
        std::lock_guard<std::mutex> l(overlay::g_mx);
        for (auto it = overlay::g_items.begin(); it != overlay::g_items.end();)
            if (it->first.rfind(kPausePrefix, 0) == 0)
            {
                it = overlay::g_items.erase(it);
                overlay::g_dirty = true;
            }
            else
                ++it;
    }

    void PauseDraw()
    {
        const std::vector<PauseEntry> entries = PauseEntries();
        g_pauseSel = std::max(0, std::min(static_cast<int>(entries.size()) - 1, g_pauseSel));
        const std::string k = kPausePrefix;
        const float px = 0.37f, pw = 0.26f, top = 0.26f, rowH = 0.058f, gap = 0.014f;
        const float ph = 0.135f + entries.size() * (rowH + gap) + 0.05f;
        auto rect = [&](const std::string& id, float x, float y, float w, float h, BYTE r, BYTE g, BYTE b, int a, int radius, int layer,
                        bool grad = false, BYTE r2 = 0, BYTE g2 = 0, BYTE b2 = 0) {
            overlay::Item it;
            it.text = L" ";
            it.x = x, it.y = y, it.width = w, it.boxHeight = h;
            it.background = a, it.bgR = r, it.bgG = g, it.bgB = b, it.radius = radius, it.layer = layer;
            it.gradient = grad, it.bg2R = r2, it.bg2G = g2, it.bg2B = b2;
            PutItem(k + id, std::move(it));
        };
        auto text = [&](const std::string& id, const std::wstring& t, float x, float y, float w, float h, int size, bool title, int align,
                        BYTE r, BYTE g, BYTE b, int layer) {
            overlay::Item it;
            it.text = t;
            it.x = x, it.y = y, it.width = w, it.boxHeight = h;
            it.size = size, it.title = title, it.align = align, it.r = r, it.g = g, it.b = b, it.layer = layer;
            PutItem(k + id, std::move(it));
        };
        rect("dim", 0, 0, 1, 1, 8, 6, 14, 170, 0, 60);
        rect("panel", px, top, pw, ph, 13, 11, 20, 245, 14, 61);
        rect("head", px, top, pw, 0.11f, 233, 30, 140, 255, 14, 62, true, 120, 50, 200);
        text("title", L"VI-MP", px, top + 0.008f, pw, 0.06f, 44, true, 1, 255, 255, 255, 63);
        text("sub", L"PAUSED", px, top + 0.062f, pw, 0.04f, 17, false, 1, 255, 228, 246, 63);
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const bool sel = static_cast<int>(i) == g_pauseSel;
            const bool confirm = sel && g_pauseConfirm == static_cast<int>(i);
            const float y = top + 0.135f + i * (rowH + gap);
            const wchar_t* label = entries[i] == kResume ? L"RESUME" : entries[i] == kMap ? L"MAP"
                                 : entries[i] == kDisconnect ? (confirm ? L"DISCONNECT?  ENTER AGAIN" : L"DISCONNECT")
                                                             : (confirm ? L"QUIT THE GAME?  ENTER AGAIN" : L"QUIT");
            const std::string id = "row" + std::to_string(i);
            if (sel && confirm)
                rect(id, px + 0.02f, y, pw - 0.04f, rowH, 233, 30, 140, 255, 10, 62, true, 120, 50, 200);
            else if (sel)
                rect(id, px + 0.02f, y, pw - 0.04f, rowH, 255, 255, 255, 255, 10, 62);
            else
                rect(id, px + 0.02f, y, pw - 0.04f, rowH, 30, 24, 44, 255, 10, 62);
            if (sel && !confirm)
                text(id + "t", label, px + 0.02f, y, pw - 0.04f, rowH, 24, true, 1, 30, 18, 40, 63);
            else
                text(id + "t", label, px + 0.02f, y, pw - 0.04f, rowH, 24, true, 1, 236, 232, 244, 63);
        }
        // rows of an older, longer list
        for (size_t i = entries.size(); i < 6; ++i)
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            overlay::g_items.erase(k + "row" + std::to_string(i));
            overlay::g_items.erase(k + "row" + std::to_string(i) + "t");
        }
        text("hint", L"\x2191\x2193 choose   \x2022   Enter   \x2022   Esc resume", px, top + ph - 0.045f, pw, 0.035f, 14, false, 1, 146, 136, 166, 63);
    }

    void PauseClose()
    {
        g_pauseOpen = false;
        g_pauseConfirm = -1;
        PauseClear();
    }

    void PauseKey(int vk)
    {
        const std::vector<PauseEntry> entries = PauseEntries();
        const int n = static_cast<int>(entries.size());
        if (vk == VK_ESCAPE)
            return PauseClose();
        if (vk == VK_UP || vk == VK_DOWN)
        {
            g_pauseSel = (g_pauseSel + (vk == VK_UP ? n - 1 : 1)) % n;
            g_pauseConfirm = -1;
        }
        else if (vk == VK_RETURN && g_pauseSel < n)
        {
            const PauseEntry e = entries[g_pauseSel];
            if (e == kResume)
                return PauseClose();
            if (e == kMap)
            {
                PauseClose();
                Dispatch("VI-MPMaps:open", "[]", false);
                return;
            }
            if (g_pauseConfirm != g_pauseSel)
                g_pauseConfirm = g_pauseSel;   // asks again: Enter a second time
            else
            {
                PauseClose();
                Log(e == kQuit ? "VI-MP: pause menu: quit" : "VI-MP: pause menu: disconnect");
                if (e == kQuit)
                    QuitGame();
                else
                    DisconnectToBrowser();
                return;
            }
        }
        else
            return;
        PauseDraw();
    }

    // Tick: the keys pressed and the inputs finished since the last frame.
    void InputTick()
    {
        std::deque<int> keys;
        const ULONGLONG now = GetTickCount64();
        {
            std::lock_guard<std::mutex> l(g_keyLock);
            keys.swap(g_keysIn);
            // Held keys repeat (Backspace, arrows, Page Up / Down): after 400 ms, every 60 ms.
            static ULONGLONG lastRepeat = 0;
            if (now - lastRepeat >= 60)
                for (const int vk : { VK_BACK, VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_PRIOR, VK_NEXT })
                    if (g_heldSince[vk] && now - g_heldSince[vk] >= 400)
                    {
                        keys.push_back(vk);
                        lastRepeat = now;
                    }
        }
        bool typing, capture, admin;
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            typing = overlay::g_in.open;
            capture = overlay::g_capture;
        }
        {
            std::lock_guard<std::mutex> l(admin::g_lock);
            admin = admin::g_open;
        }
        if (admin && g_pauseOpen)
            PauseClose();   // the admin menu came up over it
        if (typing || capture || admin || g_pauseOpen)
            BlockControls();
        std::deque<int> captured;
        for (const int vk : keys)
        {
            if (admin)
                break;   // the admin menu has them
            if (g_pauseOpen)
            {
                PauseKey(vk);
                continue;
            }
            if (vk == VK_ESCAPE && !overlay::g_in.open && !capture && !GamePauseMenuOn())
            {
                // VI-MP's pause menu instead of the game's (kept closed)
                g_pauseOpen = true;
                g_pauseSel = 0;
                g_pauseConfirm = -1;
                PauseDraw();
                continue;
            }
            if (overlay::g_in.open)
            {
                overlay::TypeKey(vk);
                continue;
            }
            if (capture)
            {
                captured.push_back(vk);
                continue;
            }
            const auto it = g_keyMaps.find(vk);
            if (it == g_keyMaps.end())
                continue;
            const std::vector<KeyMap> maps = it->second;
            for (const KeyMap& m : maps)
                if (g_res.count(m.resource))
                    RunCommand(m.command);
        }
        std::deque<overlay::Done> done;
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            done.swap(overlay::g_done);
        }
        for (const int vk : captured)
            Dispatch("onKeyDown", "[\"" + KeyName(vk) + "\"]", false);
        for (const overlay::Done& d : done)
        {
            lua_State* L = g_inputL;
            const int ref = g_inputRef;
            g_inputL = nullptr;
            g_inputRef = LUA_NOREF;
            if (!L)
                continue;
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            luaL_unref(L, LUA_REGISTRYINDEX, ref);
            if (d.ok)
                lua_pushstring(L, admin::U8(d.text).c_str());
            else
                lua_pushnil(L);
            Spawn(L, 1);
        }
    }

    // A resource stops: its texts, commands, keys and open input go with it.
    void ForgetResource(const std::string& name, lua_State* L)
    {
        {
            std::lock_guard<std::mutex> l(overlay::g_mx);
            const std::string prefix = name + ":";
            for (auto it = overlay::g_items.begin(); it != overlay::g_items.end();)
                if (it->first.rfind(prefix, 0) == 0)
                {
                    it = overlay::g_items.erase(it);
                    overlay::g_dirty = true;
                }
                else
                    ++it;
        }
        for (auto it = g_commands.begin(); it != g_commands.end();)
            it = it->second == name ? g_commands.erase(it) : std::next(it);
        for (auto& [vk, list] : g_keyMaps)
            list.erase(std::remove_if(list.begin(), list.end(), [&](const KeyMap& m) { return m.resource == name; }), list.end());
        if (g_inputL == L)
        {
            g_inputL = nullptr;
            g_inputRef = LUA_NOREF;
            L_CloseTextInput(L);
        }
    }

    // SetOverlayImage(id, pixels, width, height, x, y[, { height = 0..1 of the window, alpha, align = 'right' }]):
    // a picture over the game. pixels: base64 of width * height premultiplied BGRA pixels (the server's
    // LoadResourceImage gives them), so a game never decodes image files sent by a server.
    int L_SetOverlayImage(lua_State* L)
    {
        const std::string key = ItemKey(L, 1);
        size_t n = 0;
        const char* b64 = luaL_checklstring(L, 2, &n);
        const lua_Integer w = luaL_checkinteger(L, 3), h = luaL_checkinteger(L, 4);
        if (w <= 0 || h <= 0 || w > 1024 || h > 1024)
            return luaL_error(L, "SetOverlayImage: width and height must be 1 to 1024");
        const std::string raw = FromBase64(std::string(b64, n));
        if (raw.size() != static_cast<size_t>(w * h * 4))
            return luaL_error(L, "SetOverlayImage: %d bytes of pixels, %d expected", static_cast<int>(raw.size()), static_cast<int>(w * h * 4));
        overlay::Item it;
        it.image.resize(static_cast<size_t>(w * h));
        memcpy(it.image.data(), raw.data(), raw.size());
        it.imageW = static_cast<int>(w);
        it.imageH = static_cast<int>(h);
        it.x = static_cast<float>(luaL_optnumber(L, 5, 0.0));
        it.y = static_cast<float>(luaL_optnumber(L, 6, 0.0));
        it.height = static_cast<float>(std::max(0.005, std::min(1.0, Opt(L, 7, "height", 0.08))));
        it.alpha = Byte(Opt(L, 7, "alpha", 255));
        if (lua_istable(L, 7))
        {
            lua_getfield(L, 7, "align");
            it.right = lua_isstring(L, -1) && strcmp(lua_tostring(L, -1), "right") == 0;
            lua_pop(L, 1);
            lua_getfield(L, 7, "layer");
            if (lua_isinteger(L, -1))
                it.layer = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
        }
        overlay::Start();
        std::lock_guard<std::mutex> l(overlay::g_mx);
        overlay::g_items[key] = std::move(it);
        overlay::g_dirty = true;
        return 0;
    }

    // SetOverlayImageView(id, x, y, height, sx, sy, sw, sh) -> false if id is not a picture: moves a picture of
    // SetOverlayImage and shows only its part sx, sy, sw, sh (pixels of the picture; sw 0: all of it), height
    // high (0..1 of the window). For a map: zoom and move without sending the pixels again.
    int L_SetOverlayImageView(lua_State* L)
    {
        const std::string key = ItemKey(L, 1);
        std::lock_guard<std::mutex> l(overlay::g_mx);
        const auto it = overlay::g_items.find(key);
        if (it == overlay::g_items.end() || it->second.image.empty())
        {
            lua_pushboolean(L, false);
            return 1;
        }
        overlay::Item& m = it->second;
        m.x = static_cast<float>(luaL_checknumber(L, 2));
        m.y = static_cast<float>(luaL_checknumber(L, 3));
        m.height = static_cast<float>(std::max(0.005, std::min(4.0, luaL_checknumber(L, 4))));
        m.cropX = static_cast<int>(luaL_optinteger(L, 5, 0));
        m.cropY = static_cast<int>(luaL_optinteger(L, 6, 0));
        m.cropW = static_cast<int>(luaL_optinteger(L, 7, 0));
        m.cropH = static_cast<int>(luaL_optinteger(L, 8, 0));
        overlay::g_dirty = true;
        lua_pushboolean(L, true);
        return 1;
    }

    // SetGamePauseMenu(on): false keeps the game's own pause menu and map closed (a resource shows its own map).
    // IsGamePauseMenuOn() -> true when the game's one may open.
    int L_SetGamePauseMenu(lua_State* L)
    {
        SetGamePauseMenu(lua_toboolean(L, 1) != 0);
        return 0;
    }

    int L_IsGamePauseMenuOn(lua_State* L)
    {
        lua_pushboolean(L, GamePauseMenuOn());
        return 1;
    }

    // QuitGame(): the game (and VI-MP) closes. Disconnect(): back to VI-MP's server list, the game closes.
    int L_QuitGame(lua_State* L)
    {
        LogL(L, "QuitGame()");
        QuitGame();
        return 0;
    }

    int L_Disconnect(lua_State* L)
    {
        LogL(L, "Disconnect()");
        DisconnectToBrowser();
        return 0;
    }

    // GetPlayerMapPositions() -> { { id, name, x, y, z, heading, me }, ... }: every player in the game, also the
    // ones too far to be drawn (their last received position), for a map.
    int L_GetPlayerMapPositions(lua_State* L)
    {
        struct P { int id; std::string name; float x, y, z, h; bool me; };
        std::vector<P> all;
        {
            std::lock_guard<std::mutex> l(::g_lock);
            for (const auto& [id, r] : g_remotes)
                if (!r.gone && !r.snaps.empty() && id != g_myId)
                {
                    const Snapshot& s = r.snaps.back();
                    all.push_back({ id, r.name, s.x, s.y, s.z, s.heading, false });
                }
        }
        const Entity me = N(PLAYER_PED_ID) ? invoke<Entity>(N(PLAYER_PED_ID)) : Entity{};
        if (me.valid() && N(GET_ENTITY_COORDS))
        {
            const Vector3 v = invoke<Vector3>(N(GET_ENTITY_COORDS), me, false);
            const float h = N(GET_ENTITY_HEADING) ? invoke<float>(N(GET_ENTITY_HEADING), me) : 0.0f;
            char buf[128] = {};
            GetEnvironmentVariableA("VI_MP_NAME", buf, sizeof(buf));
            all.push_back({ g_myId, buf, v.x, v.y, v.z, h, true });
        }
        lua_createtable(L, static_cast<int>(all.size()), 0);
        for (size_t i = 0; i < all.size(); ++i)
        {
            lua_createtable(L, 0, 7);
            lua_pushinteger(L, all[i].id); lua_setfield(L, -2, "id");
            lua_pushlstring(L, all[i].name.data(), all[i].name.size()); lua_setfield(L, -2, "name");
            lua_pushnumber(L, all[i].x); lua_setfield(L, -2, "x");
            lua_pushnumber(L, all[i].y); lua_setfield(L, -2, "y");
            lua_pushnumber(L, all[i].z); lua_setfield(L, -2, "z");
            lua_pushnumber(L, all[i].h); lua_setfield(L, -2, "heading");
            lua_pushboolean(L, all[i].me); lua_setfield(L, -2, "me");
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return 1;
    }

    // SetKeyboardCapture(true): the keys go to the scripts (event onKeyDown(key)) instead of the game, for a
    // menu; false gives them back. If the player clicks the game, the capture ends: onKeyDown('LOST').
    int L_SetKeyboardCapture(lua_State* L)
    {
        lua_pushboolean(L, overlay::Capture(lua_toboolean(L, 1) != 0));
        return 1;
    }

    // A key's name, as RegisterKeyMapping takes them.
    std::string KeyName(int vk)
    {
        if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9'))
            return std::string(1, static_cast<char>(vk));
        if (vk >= VK_F1 && vk <= VK_F24)
            return "F" + std::to_string(vk - VK_F1 + 1);
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
            return "NUMPAD" + std::to_string(vk - VK_NUMPAD0);
        static const std::pair<int, const char*> names[] = {
            { VK_RETURN, "RETURN" }, { VK_ESCAPE, "ESCAPE" }, { VK_SPACE, "SPACE" }, { VK_TAB, "TAB" }, { VK_BACK, "BACK" }, { VK_UP, "UP" },
            { VK_DOWN, "DOWN" }, { VK_LEFT, "LEFT" }, { VK_RIGHT, "RIGHT" }, { VK_PRIOR, "PAGEUP" }, { VK_NEXT, "PAGEDOWN" }, { VK_HOME, "HOME" },
            { VK_END, "END" }, { VK_INSERT, "INSERT" }, { VK_DELETE, "DELETE" }, { VK_OEM_3, "GRAVE" }, { VK_SHIFT, "SHIFT" }, { VK_CONTROL, "CONTROL" },
        };
        for (const auto& [v, n] : names)
            if (v == vk)
                return n;
        return "VK" + std::to_string(vk);
    }

    // The game's vehicles and weapons (the admin menu's lists): { { spec = '...', label = '...' }, ... }.
    int PushSpecs(lua_State* L, const admin::Spec* specs, size_t n)
    {
        lua_createtable(L, static_cast<int>(n), 0);
        for (size_t i = 0; i < n; ++i)
        {
            lua_createtable(L, 0, 2);
            lua_pushstring(L, specs[i].spec);
            lua_setfield(L, -2, "spec");
            lua_pushstring(L, specs[i].label);
            lua_setfield(L, -2, "label");
            lua_rawseti(L, -2, static_cast<lua_Integer>(i + 1));
        }
        return 1;
    }
    int L_GetVehicleList(lua_State* L) { return PushSpecs(L, admin::kVehicleSpecs, sizeof(admin::kVehicleSpecs) / sizeof(admin::kVehicleSpecs[0])); }
    int L_GetWeaponList(lua_State* L) { return PushSpecs(L, admin::kWeaponSpecs, sizeof(admin::kWeaponSpecs) / sizeof(admin::kWeaponSpecs[0])); }

    int L_IsVehicleSpawnSupported(lua_State* L)
    {
        lua_pushboolean(L, SpawnSupported());
        return 1;
    }

    // SpawnVehicle(spec or model name): made in front of the player (as the admin menu does) and shown to the
    // others. False on a game build where VI-MP cannot make vehicles.
    int L_SpawnVehicle(lua_State* L)
    {
        const char* name = luaL_checkstring(L, 1);
        if (!SpawnSupported())
        {
            lua_pushboolean(L, 0);
            return 1;
        }
        bool spec = false;
        for (const admin::Spec& v : admin::kVehicleSpecs)
            spec = spec || _stricmp(v.spec, name) == 0;
        const UINT64 model = spec ? admin::ModelOfSpec(name) : admin::ModelKey(name);
        {
            std::lock_guard<std::mutex> l(admin::g_lock);
            admin::g_orders.push_back({ 2, 0, model });
        }
        lua_pushboolean(L, model != 0);
        return 1;
    }

    // GiveWeapon(spec[, ammo]): to this player. Returns true, or false and why.
    int L_GiveWeapon(lua_State* L)
    {
        const char* spec = luaL_checkstring(L, 1);
        const int ammo = static_cast<int>(luaL_optinteger(L, 2, 250));
        const Entity me = N(PLAYER_PED_ID) ? invoke<Entity>(N(PLAYER_PED_ID)) : Entity{};
        const int r = me.valid() ? admin::GiveWeapon(me, admin::Joaat(spec), ammo) : -1;
        lua_pushboolean(L, r > 0);
        if (r > 0)
            return 1;
        lua_pushstring(L, r == -100 ? "not on this game build" : r == -1 ? "no player" : "the game refused it");
        return 2;
    }

    // SetPlayerCharacter('female' | 'male' | 'default'): this player's character, for everyone (VI-MP's sync).
    int L_SetPlayerCharacter(lua_State* L)
    {
        const std::string kind = Lower(luaL_checkstring(L, 1));
        const int k = kind == "female" ? 1 : kind == "male" ? 2 : kind == "default" ? 0 : -1;
        if (k < 0)
            return luaL_argerror(L, 1, "'female', 'male' or 'default'");
        lua_pushboolean(L, RequestOwnCharacter(k));
        return 1;
    }

    // GetLastAttacker() -> the server id of the last player who hurt this one (0: none), and how long ago (ms).
    int L_GetLastAttacker(lua_State* L)
    {
        ULONGLONG at = 0;
        const int id = LastAttacker(&at);
        lua_pushinteger(L, id);
        lua_pushinteger(L, id && at ? static_cast<lua_Integer>(GetTickCount64() - at) : -1);
        return 2;
    }

    // RemoveBlip(handle): a map icon (AddBlipForCoord, or one a script made).
    int L_RemoveBlip(lua_State* L)
    {
        DeleteBlip(static_cast<UINT64>(luaL_checkinteger(L, 1)));
        return 0;
    }

    // AddBlipForCoord(x, y, z[, { sprite, color, scale, name }]) -> a handle for RemoveBlip, or nil.
    // sprite: a BLIP_... name or its hash (number). color and name: kept for later (no native known yet).
    int L_AddBlipForCoord(lua_State* L)
    {
        const float x = static_cast<float>(luaL_checknumber(L, 1)), y = static_cast<float>(luaL_checknumber(L, 2)),
                    z = static_cast<float>(luaL_checknumber(L, 3));
        UINT32 sprite = 0;
        int colour = 0;
        float scale = 1.0f;
        std::string name;
        if (lua_istable(L, 4))
        {
            lua_getfield(L, 4, "sprite");
            if (lua_type(L, -1) == LUA_TSTRING)
            {
                std::string n = lua_tostring(L, -1);
                for (char& c : n)
                    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
                sprite = admin::Joaat(n.c_str());
            }
            else if (lua_isinteger(L, -1))
                sprite = static_cast<UINT32>(lua_tointeger(L, -1));
            lua_getfield(L, 4, "color");
            if (lua_isinteger(L, -1))
                colour = static_cast<int>(lua_tointeger(L, -1));
            lua_getfield(L, 4, "scale");
            if (lua_isnumber(L, -1))
                scale = static_cast<float>(lua_tonumber(L, -1));
            lua_getfield(L, 4, "name");
            if (lua_type(L, -1) == LUA_TSTRING)
                name = lua_tostring(L, -1);
            lua_pop(L, 4);
        }
        const UINT64 h = MakeBlip(x, y, z, sprite, colour, scale, name.c_str());
        if (h)
            lua_pushinteger(L, static_cast<lua_Integer>(h));
        else
            lua_pushnil(L);
        return 1;
    }

    // DisplayRadar(on): the minimap shown or hidden. IsRadarDisplayed() -> true when shown.
    int L_DisplayRadar(lua_State* L)
    {
        SetMinimapVisible(lua_toboolean(L, 1) != 0);
        return 0;
    }

    int L_IsRadarDisplayed(lua_State* L)
    {
        lua_pushboolean(L, MinimapVisible());
        return 1;
    }

    // vector3 and its operators, in Lua.
    const char* const kPrelude = R"LUA(
local V = ...   -- the vimp.vector3 metatable (the debug library is not opened for client scripts)
local function mk(x, y, z) return setmetatable({ x = x or 0.0, y = y or 0.0, z = z or 0.0 }, V) end
local function num(v) return type(v) == 'number' end
V.__index = V
V.__add = function(a, b) if num(a) then a, b = b, a end if num(b) then return mk(a.x + b, a.y + b, a.z + b) end return mk(a.x + b.x, a.y + b.y, a.z + b.z) end
V.__sub = function(a, b) if num(b) then return mk(a.x - b, a.y - b, a.z - b) end return mk(a.x - b.x, a.y - b.y, a.z - b.z) end
V.__mul = function(a, b) if num(a) then a, b = b, a end if num(b) then return mk(a.x * b, a.y * b, a.z * b) end return mk(a.x * b.x, a.y * b.y, a.z * b.z) end
V.__div = function(a, b) if num(b) then return mk(a.x / b, a.y / b, a.z / b) end return mk(a.x / b.x, a.y / b.y, a.z / b.z) end
V.__unm = function(a) return mk(-a.x, -a.y, -a.z) end
V.__eq = function(a, b) return a.x == b.x and a.y == b.y and a.z == b.z end
V.__len = function(a) return math.sqrt(a.x * a.x + a.y * a.y + a.z * a.z) end
V.__tostring = function(a) return string.format('vector3(%.3f, %.3f, %.3f)', a.x, a.y, a.z) end
vector3 = mk
vec3 = mk
vec = mk
Citizen = Citizen or {}
Citizen.CreateThread = CreateThread
Citizen.Wait = Wait
Citizen.SetTimeout = SetTimeout
Citizen.Trace = function(s) print(s) end
Citizen.InvokeNative = InvokeNative
Citizen.ResultAsInteger = ResultAsInteger
Citizen.ResultAsFloat = ResultAsFloat
Citizen.ResultAsVector = ResultAsVector
Citizen.ResultAsEntity = ResultAsEntity
Citizen.ResultAsLong = ResultAsLong
Citizen.ResultAsString = ResultAsString
Citizen.ResultAsBool = ResultAsBool
)LUA";

    void Register(lua_State* L)
    {
        static const luaL_Reg fns[] = {
            { "print", L_print },
            { "AddEventHandler", L_AddEventHandler },
            { "RemoveEventHandler", L_RemoveEventHandler },
            { "RegisterNetEvent", L_RegisterNetEvent },
            { "RegisterClientEvent", L_RegisterNetEvent },
            { "TriggerEvent", L_TriggerEvent },
            { "TriggerServerEvent", L_TriggerServerEvent },
            { "TriggerLatentServerEvent", L_TriggerServerEvent },
            { "CreateThread", L_CreateThread },
            { "Wait", L_Wait },
            { "SetTimeout", L_SetTimeout },
            { "GetGameTimer", L_GetGameTimer },
            { "InvokeNative", L_InvokeNative },
            { "PlayerPedId", L_PlayerPedId },
            { "GetPlayerPed", L_GetPlayerPed },
            { "PlayerId", L_PlayerId },
            { "GetPlayerServerId", L_GetPlayerServerId },
            { "GetActivePlayers", L_GetActivePlayers },
            { "GetPlayerName", L_GetPlayerName },
            { "GetEntityCoords", L_GetEntityCoords },
            { "SetEntityCoords", L_SetEntityCoords },
            { "SetEntityCoordsNoOffset", L_SetEntityCoords },
            { "GetEntityHeading", L_GetEntityHeading },
            { "SetEntityHeading", L_SetEntityHeading },
            { "GetEntityHealth", L_GetEntityHealth },
            { "SetEntityHealth", L_SetEntityHealth },
            { "GetEntityModel", L_GetEntityModel },
            { "DoesEntityExist", L_DoesEntityExist },
            { "GetVehiclePedIsIn", L_GetVehiclePedIsIn },
            { "KeepEntity", L_KeepEntity },
            { "GetHashKey", L_GetHashKey },
            { "GetCurrentResourceName", L_GetCurrentResourceName },
            { "SetOverlayText", L_SetOverlayText },
            { "RemoveOverlayText", L_RemoveOverlayText },
            { "GetActiveScreenResolution", L_GetActiveScreenResolution },
            { "OpenTextInput", L_OpenTextInput },
            { "CloseTextInput", L_CloseTextInput },
            { "IsTextInputOpen", L_IsTextInputOpen },
            { "RegisterCommand", L_RegisterCommand },
            { "ExecuteCommand", L_ExecuteCommand },
            { "RegisterKeyMapping", L_RegisterKeyMapping },
            { "SetOverlayImage", L_SetOverlayImage },
            { "SetOverlayImageView", L_SetOverlayImageView },
            { "SetGamePauseMenu", L_SetGamePauseMenu },
            { "IsGamePauseMenuOn", L_IsGamePauseMenuOn },
            { "QuitGame", L_QuitGame },
            { "Disconnect", L_Disconnect },
            { "GetPlayerMapPositions", L_GetPlayerMapPositions },
            { "SetOverlayRect", L_SetOverlayRect },
            { "IsWorldReady", L_IsWorldReady },
            { "GetEntityMaxHealth", L_GetEntityMaxHealth },
            { "SetRespawnPoint", L_SetRespawnPoint },
            { "GetOwnHealth", L_GetOwnHealth },
            { "SetOwnHealth", L_SetOwnHealth },
            { "SetServerHealth", L_SetServerHealth },
            { "SetKeyboardCapture", L_SetKeyboardCapture },
            { "GetVehicleList", L_GetVehicleList },
            { "GetWeaponList", L_GetWeaponList },
            { "IsVehicleSpawnSupported", L_IsVehicleSpawnSupported },
            { "SpawnVehicle", L_SpawnVehicle },
            { "GiveWeapon", L_GiveWeapon },
            { "RemoveBlip", L_RemoveBlip },
            { "AddBlipForCoord", L_AddBlipForCoord },
            { "DisplayRadar", L_DisplayRadar },
            { "IsRadarDisplayed", L_IsRadarDisplayed },
            { "SetPlayerCharacter", L_SetPlayerCharacter },
            { "GetLastAttacker", L_GetLastAttacker },
            { nullptr, nullptr } };
        lua_pushglobaltable(L);
        luaL_setfuncs(L, fns, 0);
        lua_pop(L, 1);
        static const char* const results[] = { "ResultAsInteger", "ResultAsFloat", "ResultAsVector", "ResultAsEntity", "ResultAsLong", "ResultAsString", "ResultAsBool" };
        static const int kinds[] = { kInt, kFloat, kVector, kEntity, kLong, kString, kBool };
        for (int i = 0; i < 7; ++i)
        {
            lua_pushinteger(L, kinds[i]);
            lua_pushcclosure(L, L_Result, 1);
            lua_setglobal(L, results[i]);
        }
        lua_createtable(L, 0, 2);
        lua_pushcfunction(L, L_json_encode);
        lua_setfield(L, -2, "encode");
        lua_pushcfunction(L, L_json_decode);
        lua_setfield(L, -2, "decode");
        lua_setglobal(L, "json");
        luaL_newmetatable(L, kEntityMeta);
        lua_pushcfunction(L, L_EntityEq);
        lua_setfield(L, -2, "__eq");
        lua_pushcfunction(L, L_EntityText);
        lua_setfield(L, -2, "__tostring");
        lua_pop(L, 1);
        luaL_newmetatable(L, kVectorMeta);
        const int meta = lua_gettop(L);
        if (luaL_loadbufferx(L, kPrelude, strlen(kPrelude), "=vimp", "t") != LUA_OK)
        {
            LogL(L, lua_tostring(L, -1));
            lua_pop(L, 1);
        }
        else
        {
            lua_pushvalue(L, meta);
            if (lua_pcall(L, 1, 0, 0) != LUA_OK)
            {
                LogL(L, lua_tostring(L, -1));
                lua_pop(L, 1);
            }
        }
        lua_settop(L, meta - 1);
    }

    // --- Resources --------------------------------------------------------------------------------------------
    void Stop(const std::string& name)
    {
        const auto it = g_res.find(name);
        if (it == g_res.end())
            return;
        Dispatch("onClientResourceStop", "[\"" + name + "\"]", false);
        lua_State* L = it->second.L;
        g_sleepers.erase(std::remove_if(g_sleepers.begin(), g_sleepers.end(), [&](const Sleeper& s) { return s.L == L; }), g_sleepers.end());
        ForgetResource(name, L);
        lua_close(L);
        g_res.erase(it);
        Log("VI-MP: client resource %s stopped", name.c_str());
    }

    void Start(const std::string& name)
    {
        Stop(name);
        const auto files = g_files.find(name);
        if (files == g_files.end())
            return;
        Res r;
        r.name = name;
        r.L = luaL_newstate();
        if (!r.L)
            return;
        lua_State* L = r.L;
        OpenSafeLibs(L);   // a server's scripts run on every player's PC: no files, no programs, no binary chunks
        lua_pushstring(L, name.c_str());
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.name");
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.handlers");
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.net");
        lua_newtable(L);
        lua_setfield(L, LUA_REGISTRYINDEX, "vimp.commands");
        Register(L);
        static bool keys = false;
        if (!keys)
        {
            keys = true;
            keyboardHandlerRegister(OnKey);   // RegisterKeyMapping
            overlay::Start();                 // SetOverlayText / OpenTextInput
        }
        g_res[name] = r;
        int loaded = 0;
        for (const auto& [file, code] : files->second)
        {
            const std::string chunk = "@" + name + "/" + file;
            if (luaL_loadbufferx(L, code.data(), code.size(), chunk.c_str(), "t") != LUA_OK)
            {
                char line[512];
                _snprintf_s(line, _TRUNCATE, "SCRIPT ERROR: %s", lua_tostring(L, -1));
                lua_pop(L, 1);
                LogL(L, line);
                continue;
            }
            Spawn(L, 0);   // the file runs as a thread (it may Wait)
            ++loaded;
        }
        g_files.erase(files);
        Log("VI-MP: client resource %s started (%d script%s)", name.c_str(), loaded, loaded == 1 ? "" : "s");
        Dispatch("onClientResourceStart", "[\"" + name + "\"]", false);
    }

    void StopAll()
    {
        std::vector<std::string> names;
        for (auto& [n, r] : g_res)
            names.push_back(n);
        for (const std::string& n : names)
            Stop(n);
        g_files.clear();
    }

    // Every frame, on the script fiber, once the player is in the world: the server's messages, then the
    // threads that are due.
    void Tick()
    {
        std::deque<std::vector<std::string>> in;
        {
            std::lock_guard<std::mutex> l(::g_lock);
            in.swap(g_luaIn);
        }
        for (const auto& f : in)
        {
            if (f[0] == "CRESET")
                StopAll();
            else if (f[0] == "CSCRIPT" && f.size() >= 4)
                g_files[f[1]].emplace_back(f[2], FromBase64(f[3]));
            else if (f[0] == "CSTART" && f.size() >= 2)
                Start(f[1]);
            else if (f[0] == "CSTOP" && f.size() >= 2)
                Stop(f[1]);
            else if (f[0] == "CEVENT" && f.size() >= 3)
                Dispatch(f[1], f[2], true);
        }
        std::deque<Hurt> hurt;
        {
            std::lock_guard<std::mutex> l(g_hurtLock);
            hurt.swap(g_hurt);
        }
        for (const Hurt& h : hurt)
            Dispatch("VI-MP:hurt", "[" + std::to_string(h.attacker) + "," + std::to_string(h.damage) + "," + std::to_string(h.left) + "]", false);
        InputTick();
        if (g_sleepers.empty())
            return;
        const ULONGLONG now = NowMs();
        std::vector<Sleeper> due;
        for (auto it = g_sleepers.begin(); it != g_sleepers.end();)
            if (it->wake <= now)
            {
                due.push_back(*it);
                it = g_sleepers.erase(it);
            }
            else
                ++it;
        for (const Sleeper& s : due)
        {
            // A resource stopped by one of these: its later sleepers are gone with it.
            bool alive = false;
            for (auto& [n, r] : g_res)
                alive = alive || r.L == s.L;
            if (!alive)
                continue;
            lua_rawgeti(s.L, LUA_REGISTRYINDEX, s.ref);
            lua_State* co = lua_tothread(s.L, -1);
            lua_pop(s.L, 1);
            if (co)
                Resume(s.L, s.ref, co, 0, s.L);
        }
    }
}

// Called by the sync code (vimp_sync.cpp) for every hurt it applied to this player's VI-MP health:
// who (server id), how much, and what is left (0..100). Any thread; the event is raised on the fiber.
void LuaHurt(int attacker, int damage, int hpLeft)
{
    std::lock_guard<std::mutex> l(lua::g_hurtLock);
    if (lua::g_hurt.size() < 64)
        lua::g_hurt.push_back({ attacker, damage, hpLeft });
}
