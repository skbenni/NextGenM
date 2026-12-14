// Renders the launcher UI on a PC into BMP files, against fake_payload.py
// (which answers like the payload). Build and run: preview.sh.
#include <cstdarg>
#include <cstdio>
#include <string>

#include "ngm_ui.hpp"

extern "C" void yap_app_log_line(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::fputc('\n', stderr);
}

static bool save(const yap::gfx::Surface &surface, const std::string &path)
{
    std::FILE *file = std::fopen(path.c_str(), "wb");
    if (!file)
        return false;
    const int w = yap::gfx::kWidth, h = yap::gfx::kHeight;
    const unsigned size = 54u + static_cast<unsigned>(w * h * 3);
    unsigned char header[54] = {'B', 'M'};
    auto put = [&](int at, unsigned v) {
        for (int i = 0; i < 4; ++i)
            header[at + i] = static_cast<unsigned char>(v >> (8 * i));
    };
    put(2, size);
    put(10, 54);
    put(14, 40);
    put(18, static_cast<unsigned>(w));
    put(22, static_cast<unsigned>(h));
    header[26] = 1;
    header[28] = 24;
    std::fwrite(header, 1, 54, file);
    for (int y = h - 1; y >= 0; --y)
        for (int x = 0; x < w; ++x)
        {
            const std::uint32_t p = surface.pixels()[static_cast<std::size_t>(y) * w + x];
            const unsigned char bgr[3] = {static_cast<unsigned char>(p >> 16), static_cast<unsigned char>(p >> 8),
                                          static_cast<unsigned char>(p)};
            std::fwrite(bgr, 1, 3, file);
        }
    std::fclose(file);
    std::printf("%s\n", path.c_str());
    return true;
}

int main(int argc, char **argv)
{
    const std::string out = argc > 1 ? argv[1] : ".";
    static yap::gfx::Surface surface;
    unsigned long long t = 1000;
    auto run = [&](yap::PadState pad, int frames) {
        ngm::frame(pad, surface, t += 200);
        for (int i = 0; i < frames; ++i)
            ngm::frame({}, surface, t += 200);
    };
    yap::PadState down, cross, square;
    down.down = true;
    cross.cross = true;
    square.square = true;
    run({}, 3);
    if (!save(surface, out + "/1-servers.bmp"))
        return 1;
    run(down, 2);
    save(surface, out + "/2-second-server.bmp");
    run(square, 2); // the fake asks for a password here
    yap::PadState right;
    right.right = true;
    run(right, 1);
    run(cross, 1);
    save(surface, out + "/3-keyboard.bmp");
    yap::PadState done;
    done.options = true;
    run(done, 2);
    run(cross, 4); // join: the fake reports downloads
    save(surface, out + "/4-preparing.bmp");
    return 0;
}
