// AETHER Room Scan -- a headset (Quest) app that asks for a room scan and closes when it is done.
//
// Why: the game runs on the PC over Link, and Link gives PC apps no XR_FB_scene_capture, so the game can only read the
// room the headset already holds. A native headset app can ask for a new one -- the same call SM64-Quest-3 makes through
// OVRSceneManager.RequestSceneCapture: the Quest opens Space Setup with its automatic mesh scan (assisted scene capture).
// ar\start-ar.ps1 starts this app over adb before the game, waits until it is gone, and the game then reads the fresh
// room over Link.
//
// It draws nothing of its own (frames with no layers; Space Setup shows itself). Its result goes to logcat, tag
// AetherRoomScan, as one line "RESULT ok" / "RESULT failed <why>" / "RESULT cancelled".

#include <android_native_app_glue.h>
#include <android/log.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <jni.h>
#include <cstring>
#include <cstdlib>
#include <ctime>

#define XR_USE_PLATFORM_ANDROID
#define XR_USE_GRAPHICS_API_OPENGL_ES
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "AetherRoomScan", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "AetherRoomScan", __VA_ARGS__)

namespace
{
    struct State
    {
        XrInstance inst = XR_NULL_HANDLE;
        XrSystemId sys = XR_NULL_SYSTEM_ID;
        XrSession session = XR_NULL_HANDLE;
        XrSessionState sstate = XR_SESSION_STATE_UNKNOWN;
        bool running = false, requested = false, done = false, exitAsked = false;
        EGLDisplay dpy = EGL_NO_DISPLAY; EGLConfig cfg = nullptr; EGLContext ctx = EGL_NO_CONTEXT; EGLSurface surf = EGL_NO_SURFACE;
        PFN_xrRequestSceneCaptureFB requestSceneCapture = nullptr;
        const char *result = nullptr;
    } g;

    bool ok(XrResult r, const char *what)
    {
        if (XR_SUCCEEDED(r)) return true;
        char s[XR_MAX_RESULT_STRING_SIZE] = "?";
        if (g.inst) xrResultToString(g.inst, r, s);
        LOGE("%s failed: %s (%d)", what, s, int(r));
        return false;
    }

    void finish(const char *result)
    {   // the result once; then the session ends and the activity goes
        if (!g.result) { g.result = result; LOGI("RESULT %s", result); }
        g.done = true;
        if (g.session && g.running && !g.exitAsked) { g.exitAsked = true; xrRequestExitSession(g.session); }
    }

    bool initEgl()
    {
        g.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (g.dpy == EGL_NO_DISPLAY || !eglInitialize(g.dpy, nullptr, nullptr)) return false;
        const EGLint attrs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT_KHR, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
                                 EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
        EGLint n = 0;
        if (!eglChooseConfig(g.dpy, attrs, &g.cfg, 1, &n) || n < 1) return false;
        const EGLint ca[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
        g.ctx = eglCreateContext(g.dpy, g.cfg, EGL_NO_CONTEXT, ca);
        if (g.ctx == EGL_NO_CONTEXT) return false;
        const EGLint sa[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
        g.surf = eglCreatePbufferSurface(g.dpy, g.cfg, sa);
        return g.surf != EGL_NO_SURFACE && eglMakeCurrent(g.dpy, g.surf, g.surf, g.ctx);
    }

    bool initXr(android_app *app)
    {
        PFN_xrInitializeLoaderKHR initLoader = nullptr;
        if (XR_SUCCEEDED(xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrInitializeLoaderKHR", (PFN_xrVoidFunction *)&initLoader)) && initLoader)
        {
            XrLoaderInitInfoAndroidKHR li{ XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
            li.applicationVM = app->activity->vm; li.applicationContext = app->activity->clazz;
            initLoader((const XrLoaderInitInfoBaseHeaderKHR *)&li);
        }
        // what the headset offers (logged once: a missing one is named, not only "-9")
        uint32_t n = 0; xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr);
        XrExtensionProperties *props = new XrExtensionProperties[n ? n : 1];
        for (uint32_t i = 0; i < n; ++i) props[i] = { XR_TYPE_EXTENSION_PROPERTIES };
        xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props);
        auto has = [&](const char *e) { for (uint32_t i = 0; i < n; ++i) if (!std::strcmp(props[i].extensionName, e)) return true; return false; };
        LOGI("the headset offers %u OpenXR extensions", n);
        for (uint32_t i = 0; i < n; ++i) LOGI("  %s", props[i].extensionName);
        const char *want[] = { XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME, XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME, XR_FB_SCENE_CAPTURE_EXTENSION_NAME };
        const char *exts[3]; uint32_t ne = 0;
        for (const char *e : want) { if (has(e)) exts[ne++] = e; else LOGE("not offered: %s", e); }
        const bool haveCapture = has(XR_FB_SCENE_CAPTURE_EXTENSION_NAME);
        delete[] props;
        if (!haveCapture) { LOGE("no XR_FB_scene_capture on this headset"); return false; }
        XrInstanceCreateInfoAndroidKHR ai{ XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
        ai.applicationVM = app->activity->vm; ai.applicationActivity = app->activity->clazz;
        XrInstanceCreateInfo ci{ XR_TYPE_INSTANCE_CREATE_INFO };
        ci.next = &ai;
        std::strcpy(ci.applicationInfo.applicationName, "AETHER Room Scan");
        ci.applicationInfo.applicationVersion = 1;
        std::strcpy(ci.applicationInfo.engineName, "none");
        ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
        ci.enabledExtensionCount = ne; ci.enabledExtensionNames = exts;
        if (!ok(xrCreateInstance(&ci, &g.inst), "xrCreateInstance")) return false;
        if (!ok(xrGetInstanceProcAddr(g.inst, "xrRequestSceneCaptureFB", (PFN_xrVoidFunction *)&g.requestSceneCapture), "xrRequestSceneCaptureFB lookup")) return false;

        XrSystemGetInfo si{ XR_TYPE_SYSTEM_GET_INFO }; si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        if (!ok(xrGetSystem(g.inst, &si, &g.sys), "xrGetSystem")) return false;
        PFN_xrGetOpenGLESGraphicsRequirementsKHR req = nullptr;
        if (!ok(xrGetInstanceProcAddr(g.inst, "xrGetOpenGLESGraphicsRequirementsKHR", (PFN_xrVoidFunction *)&req), "GLES requirements lookup")) return false;
        XrGraphicsRequirementsOpenGLESKHR gr{ XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR };
        if (!ok(req(g.inst, g.sys, &gr), "xrGetOpenGLESGraphicsRequirementsKHR")) return false;
        if (!initEgl()) { LOGE("EGL setup failed"); return false; }

        XrGraphicsBindingOpenGLESAndroidKHR gb{ XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR };
        gb.display = g.dpy; gb.config = g.cfg; gb.context = g.ctx;
        XrSessionCreateInfo sci{ XR_TYPE_SESSION_CREATE_INFO }; sci.next = &gb; sci.systemId = g.sys;
        return ok(xrCreateSession(g.inst, &sci, &g.session), "xrCreateSession");
    }

    void pollXr()
    {
        XrEventDataBuffer ev{ XR_TYPE_EVENT_DATA_BUFFER };
        while (xrPollEvent(g.inst, &ev) == XR_SUCCESS)
        {
            if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
            {
                const auto &e = *reinterpret_cast<const XrEventDataSessionStateChanged *>(&ev);
                g.sstate = e.state;
                LOGI("session state %d", int(e.state));
                if (e.state == XR_SESSION_STATE_READY)
                {
                    XrSessionBeginInfo bi{ XR_TYPE_SESSION_BEGIN_INFO }; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                    g.running = ok(xrBeginSession(g.session, &bi), "xrBeginSession");
                }
                else if (e.state == XR_SESSION_STATE_FOCUSED && !g.requested && !g.done)
                {   // the scan is asked for once, with the app in focus (the Quest refuses it otherwise)
                    g.requested = true;
                    XrSceneCaptureRequestInfoFB ri{ XR_TYPE_SCENE_CAPTURE_REQUEST_INFO_FB };   // (no request string: the full Space Setup)
                    XrAsyncRequestIdFB id = 0;
                    if (ok(g.requestSceneCapture(g.session, &ri, &id), "xrRequestSceneCaptureFB")) LOGI("room scan asked for (request %llu)", (unsigned long long)id);
                    else finish("failed the Quest refused the room scan");
                }
                // Space Setup takes the headset over: this app goes to the background (STOPPING) or is closed by the
                // system (23.11.: 2 s after the request, while the scan ran on for 40 s). That is the scan running, not a
                // cancel -- the PC waits for the Quest's own "room capture ended" (start-ar.ps1), not for this app.
                else if (e.state == XR_SESSION_STATE_STOPPING) { xrEndSession(g.session); g.running = false; if (!g.requested && !g.done) finish("cancelled"); }
                else if (e.state == XR_SESSION_STATE_EXITING || e.state == XR_SESSION_STATE_LOSS_PENDING)
                {
                    g.running = false;
                    if (!g.done) finish(g.requested ? "handed over to Space Setup" : "cancelled");
                    g.done = true;
                }
            }
            else if (ev.type == XR_TYPE_EVENT_DATA_SCENE_CAPTURE_COMPLETE_FB)
            {
                const auto &e = *reinterpret_cast<const XrEventDataSceneCaptureCompleteFB *>(&ev);
                if (XR_SUCCEEDED(e.result)) finish("ok");
                else { LOGE("scene capture result %d", int(e.result)); finish("failed the room scan did not finish (cancelled in Space Setup?)"); }
            }
            ev = { XR_TYPE_EVENT_DATA_BUFFER };
        }
    }

    void frame()
    {   // an empty frame (no layers): the session stays alive and in focus; Space Setup draws itself
        XrFrameState fs{ XR_TYPE_FRAME_STATE };
        if (!XR_SUCCEEDED(xrWaitFrame(g.session, nullptr, &fs))) return;
        if (!XR_SUCCEEDED(xrBeginFrame(g.session, nullptr))) return;
        XrFrameEndInfo ei{ XR_TYPE_FRAME_END_INFO };
        ei.displayTime = fs.predictedDisplayTime; ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        xrEndFrame(g.session, &ei);
    }

    void onCmd(android_app *, int32_t) {}
}

void android_main(android_app *app)
{
    app->onAppCmd = onCmd;
    LOGI("starting");
    if (!initXr(app)) { LOGI("RESULT failed the headset's OpenXR did not start"); ANativeActivity_finish(app->activity); }
    // a time limit (15 min): a scan left open on a headset put aside does not hold the PC's Start for ever
    const time_t t0 = std::time(nullptr);
    while (!app->destroyRequested)
    {
        int events = 0; android_poll_source *src = nullptr;
        const int timeout = (g.session && g.running) ? 0 : 100;
        if (ALooper_pollOnce(timeout, nullptr, &events, (void **)&src) >= 0 && src) src->process(app, src);
        if (!g.session) continue;
        pollXr();
        if (g.running) frame();
        if (!g.done && std::time(nullptr) - t0 > 15 * 60) finish("failed no scan within 15 minutes");
        if (g.done && !g.running && g.sstate != XR_SESSION_STATE_READY)
        {   // the session is over: it goes, then the activity (destroyRequested ends the loop)
            xrDestroySession(g.session); g.session = XR_NULL_HANDLE;
            ANativeActivity_finish(app->activity);
        }
    }
    if (g.session) xrDestroySession(g.session);
    if (g.inst) xrDestroyInstance(g.inst);
    LOGI("closed");
    std::exit(0);   // the process goes too: start-ar.ps1 waits until it is gone
}
