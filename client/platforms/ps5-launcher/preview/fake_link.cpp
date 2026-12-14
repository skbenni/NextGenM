// In-process stand-in for ngm_link.cpp (no sockets): answers like
// fake_payload.py, so the preview also builds on Windows.
#include "ngm_link.hpp"

#include <cstdlib>

namespace ngm
{
namespace
{
const char *kServers[] = {"Leonida Roleplay   12/64   modded", "Vice City Freeroam   3/32", "LAN: Benni's server   1/8"};
int g_sel = 0, g_polls = 0;
bool g_prompt = false, g_joined = false;
} // namespace

bool parse_status(const std::string &, Status &) { return false; }
bool Link::ensure(unsigned long long) { return (fd_ = 1) > 0; }
bool Link::status(Status &out)
{
    out = Status{};
    if (g_joined)
    {
        const int done = ++g_polls < 9 ? g_polls : 9;
        out.conn = 2;
        out.files_done = done;
        out.files_total = 14;
        out.bytes_done = done * 1000000ull;
        out.bytes_total = 14000000ull;
        out.text = "Leonida Roleplay";
    }
    return true;
}
bool Link::view(View &v)
{
    v = View{};
    v.visible = true;
    v.title = "SERVERS";
    v.selected = g_sel;
    v.status = g_joined ? "Joining..." : "";
    v.detail = "Lua scripts and 14 MB of files. Character names on.  Ping 23 ms";
    v.wants_text = v.secret = g_prompt;
    v.prompt = "Password for your NextGenM account";
    for (const char *s : kServers)
        v.lines.push_back(s);
    v.lines.push_back("Add server");
    return true;
}
bool Link::command(const std::string &line)
{
    if (line.rfind("key ", 0) == 0)
    {
        const int k = std::atoi(line.c_str() + 4);
        if (k == 0 && g_sel > 0)
            --g_sel;
        if (k == 1 && g_sel < 3)
            ++g_sel;
        if (k == 4)
            g_prompt = true;
        if (k == 2)
            g_joined = true;
    }
    if (line.rfind("text ", 0) == 0 || line == "cancel")
        g_prompt = false;
    return true;
}
bool Link::send_line(const std::string &) { return true; }
bool Link::read_line(std::string &) { return false; }
void Link::drop() {}
} // namespace ngm
