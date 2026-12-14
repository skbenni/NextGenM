#pragma once

// The launcher's line connection to the NextGenM payload (client/core/include/ngm_ipc.h).

#include <string>
#include <vector>

namespace ngm
{
struct Status
{
    int conn = 0; // 0 disconnected, 1 connecting, 2 connected
    bool game = false;
    int files_done = 0, files_total = 0;
    unsigned long long bytes_done = 0, bytes_total = 0;
    bool ready = false;
    std::string text;
};

struct View
{
    bool visible = false;
    std::string title, status, detail, prompt;
    bool wants_text = false, secret = false;
    int selected = 0;
    std::vector<std::string> lines;
};

class Link
{
  public:
    // Connects; if nobody answers, sends the bundled payload to the ELF
    // loader (127.0.0.1:9021) once and tries again for a few seconds.
    bool ensure(unsigned long long now_ms);
    bool connected() const { return fd_ >= 0; }
    bool status(Status &out);
    bool view(View &out);
    bool command(const std::string &line); // "ok" expected
    const std::string &error() const { return error_; }

  private:
    bool send_line(const std::string &line);
    bool read_line(std::string &line);
    void drop();

    int fd_ = -1;
    std::string buffer_, error_;
    bool payload_sent_ = false;
    unsigned long long next_try_ = 0, give_up_ = 0;
};

// Parses one "status ..." answer; false if it is not one.
bool parse_status(const std::string &line, Status &out);
} // namespace ngm
