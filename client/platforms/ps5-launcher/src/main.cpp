// NextGenM launcher: a PS5 app that shows the NextGenM login and server list
// (held by the payload) and starts GTA VI on the chosen server.

#include "demo_renderer.hpp"

#include <chrono>

#include "ngm_ui.hpp"
#include "yap_gfx.hpp"
#include "yap_pad.hpp"

extern "C" void yap_app_log_line(const char *format, ...);

namespace
{
yap::gfx::Surface *g_surface = nullptr;
yap::Pad g_pad;

unsigned long long now_ms()
{
    using namespace std::chrono;
    return static_cast<unsigned long long>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void draw_scene(ps5::demo::Canvas &canvas) noexcept
{
    if (g_surface == nullptr)
        return;
    ngm::frame(g_pad.poll(), *g_surface, now_ms());
    canvas.present(g_surface->pixels());
}
} // namespace

int main()
{
    yap_app_log_line("----- launcher start -----");
    g_pad.open();
    static yap::gfx::Surface surface;
    g_surface = &surface;
    ps5::demo::run(draw_scene, "NextGenM ready");
}
