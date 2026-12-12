// rb3x-web (2026-12-12): rb3-app boot steps that exist only in the browser.
// Compiled into rb3-app under emscripten only (native/CMakeLists.txt).
//
// WebGPU's adapter and device arrive asynchronously. WgpuRnd::Init
// (engine Rnd_Wgpu.cpp, __EMSCRIPTEN__ arm) takes the device as given when
// mGpu.IsReady() already holds, and otherwise only STARTS the request and
// expects the consumer to call InitGpuResources later. rb3-app's App::App
// draws the splash inside its own constructor (Splash::Draw ->
// WgpuRnd::BeginDrawing), long before any later, so the device has to be up
// before App is constructed, with its GPU resources -- which is what rb3-web
// does too (main_web.cpp BOOT_GPU_WAIT / BOOT_GPU_READY). main() is JSPI-exported, so the wait yields to the browser.
#ifdef __EMSCRIPTEN__
#include "platform/Rnd_Wgpu.h"
#include <GLFW/glfw3.h>
#include <cstdio>
#include <emscripten.h>

// The engine defines gNativeWindow only off the web (Rnd_Wgpu.cpp,
// #ifndef __EMSCRIPTEN__), but rb3-app reads it on every target (main_app.cpp's
// glfwSetWindowTitle and per-frame glfwWindowShouldClose, rb3_app_playtest.cpp,
// rb3_app_joypad.cpp). Under --allow-undefined wasm-ld resolved the undefined DATA
// symbol to linear-memory address 0, so the pointer read whatever sits there:
// 0 in the release link, and in the debug link (-sASSERTIONS) emscripten's
// address-zero integrity cookie 0x63736d65 ('emsc', writeStackCookie). Debug
// therefore saw a "window", called the GLFW stubs, and ?debug=true aborted on
// glfwSetWindowTitle. The browser has no GLFW window: define it, null, here.
// (Engine-side fix: define it on the web too; see SLICE8.md.)
GLFWwindow *gNativeWindow = nullptr;

bool Rb3AppWebGpuPreInit() {
    if (!gWgpuRnd) {
        printf("rb3x-web: no WgpuRnd instance\n");
        return false;
    }
    GpuDevice &gpu = gWgpuRnd->Gpu();
    if (gpu.IsReady()) return true;
    GpuDeviceDesc desc{};
    desc.headless = false;
    desc.width = 1280;
    desc.height = 720;
    desc.title = "Rock Band 3 (Xbox 360) web";
    if (!gpu.Init(desc)) {
        printf("rb3x-web: GpuDevice::Init failed before the async request\n");
        return false;
    }
    for (int ms = 0; ms < 20000 && !gpu.IsReady(); ms += 10) {
        gpu.PollEvents();
        emscripten_sleep(10);
    }
    printf("rb3x-web: WebGPU device %s before App::App\n", gpu.IsReady() ? "ready" : "NOT ready after 20 s");
    fflush(stdout);
    if (!gpu.IsReady()) return false;
    // WgpuRnd::BeginDrawing gates on the DEVICE only, so with a device and no
    // rings the splash drawn inside App::App would write a zero-sized uniform
    // ring. Bring the resources up now (rb3-web: BOOT_GPU_READY); the
    // WgpuRnd::Init that App::App runs later finds IsReady and its own
    // InitGpuResources call is a no-op.
    gWgpuRnd->InitGpuResources();
    return true;
}
#endif
