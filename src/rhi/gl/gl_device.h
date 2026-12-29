#pragma once

#include "rhi/rhi.h"

namespace octa::rhi {

// 创建 OpenGL 3.3 Core RHI 设备；调用前需保证窗口 GL 上下文已创建并 current
Device *create_gl_device();

}  // namespace octa::rhi
