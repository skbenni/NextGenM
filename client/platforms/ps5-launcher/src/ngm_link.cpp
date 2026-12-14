#include "ngm_link.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" void yap_app_log_line(const char *format, ...);

namespace ngm
{
namespace
{
constexpr unsigned short kPayloadPort = 27461; // NGM_IPC_PORT
constexpr unsigned short kLoaderPort = 9021;   // the ELF loader
constexpr const char *kPayloadPath = "/app0/assets/nextgenm.elf";

int connect_local(unsigned short port, int timeout_ms)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    timeval tv{};
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(0x7F000001u);
    if (connect(fd, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0)
    {
        close(fd);
        return -1;
    }
    return fd;
}

bool send_all(int fd, const char *data, std::size_t size)
{
    while (size > 0)
    {
        const long n = send(fd, data, size, 0);
        if (n <= 0)
            return false;
        data += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

// Sends the payload bundled with the app to the ELF loader.
bool load_payload()
{
    const int file = open(kPayloadPath, O_RDONLY);
    if (file < 0)
    {
        yap_app_log_line("payload: %s missing", kPayloadPath);
        return false;
    }
    const int fd = connect_local(kLoaderPort, 3000);
    bool ok = fd >= 0;
    char chunk[16384];
    long n = 0;
    while (ok && (n = read(file, chunk, sizeof chunk)) > 0)
        ok = send_all(fd, chunk, static_cast<std::size_t>(n));
    close(file);
    if (fd >= 0)
        close(fd);
    yap_app_log_line("payload: sent to the ELF loader: %s", ok && n == 0 ? "ok" : "failed");
    return ok && n == 0;
}
} // namespace

bool parse_status(const std::string &line, Status &out)
{
    int conn = 0, game = 0, done = 0, total = 0, ready = 0, used = 0;
    unsigned long long bd = 0, bt = 0;
    if (std::sscanf(line.c_str(), "status %d %d %d %d %llu %llu %d %n", &conn, &game, &done, &total, &bd, &bt, &ready,
                    &used) < 7 ||
        used <= 0)
        return false;
    out.conn = conn;
    out.game = game != 0;
    out.files_done = done;
    out.files_total = total;
    out.bytes_done = bd;
    out.bytes_total = bt;
    out.ready = ready != 0;
    out.text = line.substr(static_cast<std::size_t>(used));
    return true;
}

bool Link::ensure(unsigned long long now)
{
    if (fd_ >= 0)
        return true;
    if (now < next_try_)
        return false;
    next_try_ = now + 1000;
    fd_ = connect_local(kPayloadPort, 1500);
    if (fd_ >= 0)
    {
        buffer_.clear();
        error_.clear();
        return true;
    }
    if (!payload_sent_)
    {
        payload_sent_ = true;
        give_up_ = now + 15000;
        error_ = load_payload() ? "Starting NextGenM..." : "Start the ELF loader (port 9021) and open the app again";
        return false;
    }
    if (now > give_up_)
        error_ = "NextGenM is not running. Load nextgenm.elf with your payload loader.";
    return false;
}

void Link::drop()
{
    if (fd_ >= 0)
        close(fd_);
    fd_ = -1;
    buffer_.clear();
}

bool Link::send_line(const std::string &line)
{
    if (fd_ < 0)
        return false;
    const std::string data = line + "\n";
    if (!send_all(fd_, data.data(), data.size()))
    {
        drop();
        return false;
    }
    return true;
}

bool Link::read_line(std::string &line)
{
    for (;;)
    {
        const std::size_t nl = buffer_.find('\n');
        if (nl != std::string::npos)
        {
            line = buffer_.substr(0, nl);
            buffer_.erase(0, nl + 1);
            return true;
        }
        char chunk[4096];
        const long n = recv(fd_, chunk, sizeof chunk, 0);
        if (n <= 0)
        {
            drop();
            return false;
        }
        buffer_.append(chunk, static_cast<std::size_t>(n));
    }
}

bool Link::status(Status &out)
{
    std::string line;
    return send_line("status") && read_line(line) && parse_status(line, out);
}

bool Link::view(View &out)
{
    std::string line;
    if (!send_line("view"))
        return false;
    View v;
    for (;;)
    {
        if (!read_line(line))
            return false;
        if (line == "end")
            break;
        const std::size_t sp = line.find(' ');
        const std::string key = line.substr(0, sp);
        const std::string value = sp == std::string::npos ? "" : line.substr(sp + 1);
        v.visible = true;
        if (key == "title")
            v.title = value;
        else if (key == "selected")
            v.selected = std::atoi(value.c_str());
        else if (key == "status")
            v.status = value;
        else if (key == "detail")
            v.detail = value;
        else if (key == "line")
            v.lines.push_back(value);
        else if (key == "prompt" && value.size() >= 2)
        {
            v.wants_text = true;
            v.secret = value[0] == '1';
            v.prompt = value.substr(2);
        }
    }
    out = v;
    return true;
}

bool Link::command(const std::string &line)
{
    std::string answer;
    if (!send_line(line) || !read_line(answer))
        return false;
    if (answer.rfind("err ", 0) == 0)
        error_ = answer.substr(4);
    return answer == "ok";
}
} // namespace ngm
