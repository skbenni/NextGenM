// The launcher's screen, laid out like GTA VI's pause menu: a dark blade on
// the left with the logo and the entries, the selected entry on a white bar,
// details on the right, button hints at the bottom right. The menu itself
// (login, server list) lives in the payload; this file only draws it.

#include "ngm_ui.hpp"

#include <cstdio>
#include <string>

namespace ngm
{
using namespace yap::gfx;

namespace
{
constexpr Col kInk = 0xf4f4f6;
constexpr Col kDim = 0x9c9ca8;
constexpr Col kDark = 0x15151c;
constexpr Col kAccent = 0xf0559a; // the pink of the logo
constexpr int kBlade = 544;
constexpr int kRowY = 216, kRowH = 62, kRowStep = 72, kRowX = 34, kRowW = 478;
constexpr int kRows = 10;

// The on-screen keyboard (no system dialog in this app context).
const char *const kKeys[2][4] = {{"1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm.:_"},
                                 {"!@#$%&*()/", "QWERTYUIOP", "ASDFGHJKL+", "ZXCVBNM,;?"}};
const char *const kActions[4] = {"Shift", "Space", "Delete", "Done"};

struct Keyboard
{
    bool open = false;
    bool shift = false;
    int row = 1, col = 0;
    std::string text;
};

Link g_link;
View g_view;
Status g_status;
Keyboard g_kb;
unsigned long long g_next_poll = 0;
bool g_opened = false;
std::string g_note; // shown when the payload is not there

void background(Surface &s)
{
    s.vgradient(0, 0, kWidth, kHeight, 0x2b1d3f, 0x0c0d16);
    s.circle(1250.f, 380.f, 420.f, 0x7a2f8f, 40); // soft light, like the blurred game behind the real menu
    s.circle(1650.f, 760.f, 300.f, 0x2e47a8, 36);
    s.circle(980.f, 820.f, 240.f, kAccent, 18);
    s.fill(0, 0, kBlade, kHeight, 0x1b1c24, 236);
}

void logo(Surface &s)
{
    s.text(36, 44, "NextGenM", Font::Display, kAccent);
    s.text(40, 128, "ONLINE", Font::Small, kDim);
}

// One button hint: a ring with the button's symbol, then the label left of it.
int hint(Surface &s, int right, const char *label, char symbol)
{
    const int y = 1018;
    const float cx = static_cast<float>(right - 16), cy = static_cast<float>(y + 14);
    s.ring(cx, cy, 14.f, 2.f, kInk);
    switch (symbol)
    {
    case 'x':
        s.line(cx - 6, cy - 6, cx + 6, cy + 6, 2.f, kInk);
        s.line(cx - 6, cy + 6, cx + 6, cy - 6, 2.f, kInk);
        break;
    case 'o':
        s.ring(cx, cy, 6.f, 2.f, kInk);
        break;
    case 't':
        s.line(cx, cy - 7, cx - 7, cy + 5, 2.f, kInk);
        s.line(cx - 7, cy + 5, cx + 7, cy + 5, 2.f, kInk);
        s.line(cx + 7, cy + 5, cx, cy - 7, 2.f, kInk);
        break;
    default:
        s.rrect_outline(static_cast<int>(cx) - 6, static_cast<int>(cy) - 6, 12, 12, 1, 2, kInk);
    }
    const int w = measure(label, Font::BodyBold);
    s.text(right - 40 - w, y + 2, label, Font::BodyBold, kInk);
    return right - 40 - w - 34;
}

void entries(Surface &s)
{
    const int n = static_cast<int>(g_view.lines.size());
    int first = g_view.selected - kRows + 1;
    if (first < 0)
        first = 0;
    if (!g_view.title.empty())
        s.text(kRowX + 6, kRowY - 46, g_view.title, Font::Small, kDim);
    for (int i = first; i < n && i < first + kRows; ++i)
    {
        const int y = kRowY + (i - first) * kRowStep;
        const std::string label = ellipsize(g_view.lines[static_cast<std::size_t>(i)], Font::Body, kRowW - 40);
        if (i == g_view.selected)
        {
            s.hgradient(kRowX, y, kRowW, kRowH, 0xffffff, 0x8e8e98);
            s.text(kRowX + 22, y + 16, label, Font::Body, kDark);
        }
        else
            s.text(kRowX + 22, y + 16, label, Font::Body, kInk);
    }
}

void details(Surface &s)
{
    const int x = kBlade + 90, w = kWidth - x - 120;
    int y = 216;
    if (g_view.selected >= 0 && g_view.selected < static_cast<int>(g_view.lines.size()))
    {
        s.text(x, y, ellipsize(g_view.lines[static_cast<std::size_t>(g_view.selected)], Font::Heading, w),
               Font::Heading, kInk);
        y += line_height(Font::Heading) + 20;
    }
    for (const std::string &l : wrap(g_view.detail, Font::Body, w, 8))
    {
        s.text(x, y, l, Font::Body, kDim);
        y += line_height(Font::Body) + 4;
    }
    if (!g_view.status.empty())
        for (const std::string &l : wrap(g_view.status, Font::Body, w, 3))
        {
            y += 8;
            s.text(x, y, l, Font::BodyBold, kAccent);
            y += line_height(Font::Body);
        }
}

// "Preparing assets and scripts": shown from the join until GTA VI starts.
void preparing(Surface &s)
{
    const int x = kBlade + 90, w = kWidth - x - 120, y = 420;
    const char *head = g_status.conn == 1 ? "Connecting" : g_status.ready ? "Starting GTA VI" : "Preparing assets and scripts";
    s.fill(kBlade, 0, kWidth - kBlade, kHeight, 0x0c0d16, 150);
    s.text(x, y, head, Font::Heading, kInk);
    s.text(x, y + 70, ellipsize(g_status.text, Font::Body, w), Font::Body, kDim);
    s.rrect(x, y + 130, w, 10, 5, 0x3a3a48);
    double part = g_status.ready ? 1.0 : 0.0;
    if (!g_status.ready && g_status.bytes_total > 0)
        part = static_cast<double>(g_status.bytes_done) / static_cast<double>(g_status.bytes_total);
    if (part > 0)
        s.rrect(x, y + 130, static_cast<int>(w * part), 10, 5, kAccent);
    char line[96];
    std::snprintf(line, sizeof line, "%d of %d files", g_status.files_done, g_status.files_total);
    if (g_status.files_total > 0)
        s.text(x, y + 160, line, Font::Small, kDim);
}

void keyboard(Surface &s)
{
    const int x = kBlade + 90, y = 300, kw = 92, kh = 74, gap = 10;
    s.fill(kBlade, 0, kWidth - kBlade, kHeight, 0x0c0d16, 170);
    s.text(x, y - 120, g_view.prompt, Font::Title, kInk);
    std::string shown = g_view.secret ? std::string(g_kb.text.size(), '*') : g_kb.text;
    s.rrect(x, y - 60, 10 * (kw + gap) - gap, 52, 6, 0x2a2b36);
    s.text(x + 16, y - 50, ellipsize(shown + "_", Font::Body, 10 * (kw + gap) - 40), Font::Body, kInk);
    for (int r = 0; r < 5; ++r)
        for (int c = 0; c < (r < 4 ? 10 : 4); ++c)
        {
            const int cw = r < 4 ? kw : (10 * (kw + gap) - gap - 3 * gap) / 4;
            const int cx = x + c * (cw + gap), cy = y + 20 + r * (kh + gap);
            const bool on = g_kb.row == r && g_kb.col == c;
            s.rrect(cx, cy, cw, kh, 6, on ? 0xffffff : 0x2a2b36);
            const char key[2] = {r < 4 ? kKeys[g_kb.shift ? 1 : 0][r][c] : '\0', '\0'};
            const char *label = r < 4 ? key : kActions[c];
            s.text_center(cx + cw / 2, cy + 22, label, Font::Body, on ? kDark : kInk);
        }
}

void keyboard_input(const yap::PadState &p)
{
    const int cols = g_kb.row < 4 ? 10 : 4;
    if (p.left)
        g_kb.col = (g_kb.col + cols - 1) % cols;
    if (p.right)
        g_kb.col = (g_kb.col + 1) % cols;
    if (p.up || p.down)
    {
        const int old_cols = cols;
        g_kb.row = (g_kb.row + (p.up ? 4 : 1)) % 5;
        const int new_cols = g_kb.row < 4 ? 10 : 4;
        g_kb.col = g_kb.col * new_cols / old_cols;
    }
    bool done = p.options || p.r2;
    if (p.square && !g_kb.text.empty())
        g_kb.text.pop_back();
    if (p.triangle)
        g_kb.text += ' ';
    if (p.l2)
        g_kb.shift = !g_kb.shift;
    if (p.cross)
    {
        if (g_kb.row < 4)
            g_kb.text += kKeys[g_kb.shift ? 1 : 0][g_kb.row][g_kb.col];
        else if (g_kb.col == 0)
            g_kb.shift = !g_kb.shift;
        else if (g_kb.col == 1)
            g_kb.text += ' ';
        else if (g_kb.col == 2 && !g_kb.text.empty())
            g_kb.text.pop_back();
        else if (g_kb.col == 3)
            done = true;
    }
    if (g_kb.text.size() > 200)
        g_kb.text.resize(200);
    if (done)
    {
        g_link.command("text " + g_kb.text);
        g_kb = Keyboard{};
        g_next_poll = 0;
    }
    else if (p.circle)
    {
        g_link.command("cancel");
        g_kb = Keyboard{};
        g_next_poll = 0;
    }
}

void menu_input(const yap::PadState &p)
{
    int key = -1;
    if (p.up)
        key = 0;
    else if (p.down)
        key = 1;
    else if (p.cross)
        key = 2;
    else if (p.circle)
        key = 3;
    else if (p.square)
        key = 4;
    else if (p.triangle)
        key = 5;
    if (key >= 0)
    {
        g_link.command("key " + std::to_string(key));
        g_next_poll = 0;
    }
}
} // namespace

void frame(const yap::PadState &pad, Surface &s, unsigned long long now)
{
    if (g_link.ensure(now) && now >= g_next_poll)
    {
        g_next_poll = now + 150;
        if (!g_opened)
            g_opened = g_link.command("open");
        Status st;
        View v;
        if (g_link.status(st))
            g_status = st;
        if (g_link.view(v))
        {
            g_view = v;
            if (!v.visible) // the player backed out of the list: show it again
                g_opened = false;
        }
    }
    g_note = g_link.connected() ? "" : g_link.error();

    const bool busy = g_status.conn != 0 && !g_view.wants_text && g_link.connected();
    if (g_link.connected())
    {
        if (g_view.wants_text && !g_kb.open)
        {
            g_kb = Keyboard{};
            g_kb.open = true;
        }
        if (g_kb.open && !g_view.wants_text)
            g_kb = Keyboard{};
        if (g_kb.open)
            keyboard_input(pad);
        else if (!busy || pad.circle)
            menu_input(pad);
    }

    background(s);
    logo(s);
    if (!g_link.connected())
    {
        s.text(kBlade + 90, 420, "Waiting for NextGenM", Font::Heading, kInk);
        s.text(kBlade + 90, 490, g_note.empty() ? "..." : g_note, Font::Body, kDim);
        return;
    }
    entries(s);
    if (g_kb.open)
        keyboard(s);
    else if (busy)
        preparing(s);
    else
        details(s);

    int right = kWidth - 60;
    if (g_kb.open)
    {
        right = hint(s, right, "CANCEL", 'o');
        right = hint(s, right, "SPACE", 't');
        right = hint(s, right, "DELETE", 's');
        hint(s, right, "TYPE", 'x');
    }
    else if (busy)
        hint(s, right, "CANCEL", 'o');
    else
    {
        right = hint(s, right, "BACK", 'o');
        right = hint(s, right, "REFRESH", 't');
        right = hint(s, right, "REMOVE", 's');
        hint(s, right, "SELECT", 'x');
    }
}
} // namespace ngm
