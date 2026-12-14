#pragma once

#include "ngm_link.hpp"
#include "yap_gfx.hpp"
#include "yap_pad.hpp"

namespace ngm
{
// Talks to the payload, handles the buttons and draws one frame.
void frame(const yap::PadState &pad, yap::gfx::Surface &surface, unsigned long long now_ms);
} // namespace ngm
