// [arxr] See ar_xr.h. OpenXR over Meta Quest Link: Vulkan instance/device through the runtime, passthrough behind the
// fighters, the Mario scan's anchor located by UUID so game space sits in the real room.
#include "ar_xr.h"
#if defined(PS2X_HAVE_ARXR)
#define XR_USE_GRAPHICS_API_VULKAN
#include <vulkan/vulkan.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" const char *ps2xExeDirC();   // main.cpp
extern "C" [[noreturn]] void ps2xHardExit(int code);   // main.cpp [arexit]: ends the process without the DLLs' detach (it hung)
extern "C" bool ps2xRestartArranged();   // main.cpp [artile]: the start script restarts the game, or a new copy is started here
extern "C" bool ps2xLauncherAlive();      // main.cpp [artile]: the start script (AETHER_AR_LAUNCHER) is running
extern "C" bool ps2xRunHidden(const char *cmdline);   // main.cpp [artile]: a program started without a window, not waited for
#if defined(_WIN32)
#if !defined(_WINUSER_)
extern "C" __declspec(dllimport) int __stdcall MessageBoxA(struct HWND__ *, const char *, const char *, unsigned int);   // (user32; windows.h comes in through Granite's logging.hpp today -- these only cover it going away)
#endif
extern "C" __declspec(dllimport) void *__stdcall OpenProcess(unsigned long, int, unsigned long);   // (kernel32)
extern "C" __declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *, unsigned long);
extern "C" __declspec(dllimport) int __stdcall CloseHandle(void *);
// [arclock] the PC clock for XR_KHR_win32_convert_performance_counter_time (the same declaration windows.h makes; the
// union is named here at global scope, so the arxr namespace below refers to this one)
extern "C" __declspec(dllimport) int __stdcall QueryPerformanceCounter(union _LARGE_INTEGER *);
#endif
extern std::atomic<uint32_t> g_bt3StateLive;   // ps2_runtime.cpp
uint32_t arRoomFighterCount();                  // ar_room_collision.cpp
// [arscreen] the screen mode: the whole game on the floating screen, fights too. PS2X_AR_SCREEN=1 from the start (the
// room collision stays off then: the fights are the PS2's own); both grips + menu button toggle it while playing (the
// view only -- a way out when something gets stuck in the room)
static std::atomic<bool> g_arScreen{ [](){ const char *v = std::getenv("PS2X_AR_SCREEN"); return v && v[0] == '1'; }() };
bool arScreenMode() { return g_arScreen.load(std::memory_order_relaxed); }
bool arRoomFightLive();   // [arover] ar_room_collision.cpp: false once the fight is decided (result, menu)
// [arlog] the room's geometry (plane / box sizes and positions, the head's place in it) goes to the log only with
// PS2X_AR_ROOMLOG=1: testers send bt3.log, and nothing of the player's room is saved to disk unasked (review 01.11.)
static bool roomLog() { static const bool s = [](){ const char *v = std::getenv("PS2X_AR_ROOMLOG"); return v && v[0] == '1'; }(); return s; }
static bool arFightActive() { return !arScreenMode() && arRoomFighterCount() >= 2u && arRoomFightLive(); }   // (every mode's fights: [arover])
bool arcamScreenAxes(float fwd[3], float right[3]);   // ps2_seamvk.cpp: the game camera's forward / right in game space
bool arRoomFighterPos(int i, float out[3]);          // ar_room_collision.cpp
extern "C" bool (*ps2xExtraPad)(int port, uint16_t *buttons, uint8_t *lx, uint8_t *ly, uint8_t *rx, uint8_t *ry);   // Pad.cpp

namespace arxr
{
    [[noreturn]] void fail(const char *m);   // [arfail] below; the room check ([arlayout] one room) uses it
    void status(const char *m);              // [arstatus] below; the room wait ([arroomwait]) uses it
    bool needRoom();                         // below; the lost-room stop ([arroomlost]) asks it
    namespace
    {
        struct State
        {
            bool tried = false, ok = false;
            XrInstance inst = XR_NULL_HANDLE; XrSystemId system = XR_NULL_SYSTEM_ID;
            XrSession session = XR_NULL_HANDLE; XrSpace stage = XR_NULL_HANDLE;
            XrSessionState sstate = XR_SESSION_STATE_UNKNOWN; bool running = false;
            bool havePassthrough = false, haveQuery = false;
            XrPassthroughFB passthrough = XR_NULL_HANDLE; XrPassthroughLayerFB ptLayer = XR_NULL_HANDLE;
            XrSwapchain sc[2] = {}; uint32_t w[2] = {}, h[2] = {};
            std::vector<Vulkan::ImageHandle> img[2]; std::vector<Vulkan::ImageViewHandle> views_[2]; uint32_t cur[2] = {};
            XrViewConfigurationView cfg[2] = { { XR_TYPE_VIEW_CONFIGURATION_VIEW }, { XR_TYPE_VIEW_CONFIGURATION_VIEW } };
            XrView views[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
            XrFrameState frame = { XR_TYPE_FRAME_STATE }; bool inFrame = false, viewsValid = false;
            bool released[2] = { false, false };   // the eye images rendered and handed back this frame
            // the scan anchor
            XrSpace anchor = XR_NULL_HANDLE; XrAsyncRequestIdFB query = 0; bool queried = false; int queryTries = 0;
            XrPosef anchorPose{}; bool anchorValid = false;
            VkInstance vkInst = VK_NULL_HANDLE; VkPhysicalDevice gpu = VK_NULL_HANDLE; VkDevice vkDev = VK_NULL_HANDLE;
            Vulkan::Device *dev = nullptr;
            PFN_xrGetVulkanGraphicsRequirements2KHR getReq = nullptr;
            PFN_xrCreateVulkanInstanceKHR createInst = nullptr;
            PFN_xrGetVulkanGraphicsDevice2KHR getGpu = nullptr;
            PFN_xrCreateVulkanDeviceKHR createDev = nullptr;
            PFN_xrCreatePassthroughFB ptCreate = nullptr; PFN_xrCreatePassthroughLayerFB ptLayerCreate = nullptr;
            PFN_xrPassthroughStartFB ptStart = nullptr; PFN_xrPassthroughLayerResumeFB ptResume = nullptr;
            PFN_xrQuerySpacesFB querySpaces = nullptr; PFN_xrRetrieveSpaceQueryResultsFB retrieve = nullptr;
            PFN_xrSetSpaceComponentStatusFB setStatus = nullptr; PFN_xrGetSpaceComponentStatusFB getStatus = nullptr;
            int locateFails = 0;
            // [arplace] controllers: aim pose, trigger (confirm), thumbstick click (choose again)
            XrActionSet actions = XR_NULL_HANDLE; XrAction aAim = XR_NULL_HANDLE, aSelect = XR_NULL_HANDLE, aReplace = XR_NULL_HANDLE;
            XrPath hand[2] = {}; XrSpace aimSpace[2] = {}; bool inputOk = false;
            bool selectWas[2] = {}, replaceWas[2] = {}; int activeHand = 1;
            // [arpad] the controllers as player 1's PS2 pad (once the fight's spot is placed)
            XrAction aGrip = XR_NULL_HANDLE, aStick = XR_NULL_HANDLE, aBtn[5] = {};   // A B X Y menu
            std::mutex padMx; bool padLive = false; uint16_t padButtons = 0xFFFF; uint8_t padAxes[4] = { 128, 128, 128, 128 };   // lx ly rx ry
            // the fight starts at the scan's desk point; the ray only on request (both thumbsticks in) -- placing first
            // blocked controller input before the fight could start. PS2X_AR_PLACE_AT_START=1: the old way.
            bool placing = [](){ const char *v = std::getenv("PS2X_AR_PLACE_AT_START"); return !(v && v[0] == '0'); }();   // on from the start (22.10.): the ray shows during the menus, the pad stays live
            bool rayValid = false, hitValid = false, hitFloor = false;
            float rayO[3] = {}, rayD[3] = {}, hit[3] = {}, rayLen = 0.0f;   // game space
            // [arlayout] the headset's Space Setup room (walls, floor, ceiling): closes every gap of the scan
            bool haveScene = false; int layoutStage = 0;   // 0 idle, 1 room asked, 2 planes asked, 3 planes loaded, 4 done
            XrAsyncRequestIdFB layoutQuery = 0, planeQuery = 0; int layoutTries = 0; uint32_t layoutWaitFrames = 0;
            int noRoomTries = 0;   // [arroomwait] answers with no room yet (its own count: layoutTries also limits the plane retries)
            bool resizedThisHold = false;   // [arresize] the Menu button held now has resized (no room rescan, no START for that hold)
            // more than one Space Setup room on the headset (another place, or a home with several): each try takes the
            // next one, and the room the player stands in wins (31.10.: always the first one, a room elsewhere never located)
            uint32_t roomCount = 0, roomPick = 0;
            // each room is tried once (by its id: the answer's order is not fixed); none holds the player -> the nearest
            std::vector<XrUuidEXT> roomsTried; XrUuidEXT nearestRoom{}; float nearestDist = 1e9f; bool roomFinal = false;
            // [arroomid] which Space Setup room the game plays in, and every room the headset had when it was read; a new
            // Link session mid-game asks again (roomCheck*): a room changed meanwhile (Space Setup redone from the Quest
            // menu while the game ran) restarts the game so it reads the new one
            std::vector<XrUuidEXT> roomSet; XrUuidEXT roomInUse{}; bool haveRoomInUse = false;
            XrAsyncRequestIdFB roomCheckQuery = 0; bool roomCheckPending = false, roomCheckGot = false; int roomCheckTries = 0;
            std::chrono::steady_clock::time_point roomCheckAt{};
            // [aroutdoor] Outdoor mode: no Space Setup room -- a play area of its own around the player (its floor the Quest's
            // floor level, its edges invisible walls that keep the fighters in); moved with Menu held 3 s, sized with them
            bool stageIsFloor = false;   // the STAGE space was made (its y = 0 is the Quest's floor); LOCAL has no floor
            bool outMove = false; float outC[2] = {}, outF[2] = { 0.0f, -1.0f }, outSide = 0.0f, outH = 0.0f; bool outHave = false;
            // an empty answer is asked again after a pause, not on the very next frame (release review 31.10.); the room
            // read's time limit counts only time the headset is worn and tracked (it survived a new session before)
            std::chrono::steady_clock::time_point layoutRetryAt{}; double roomReadSec = 0.0;
            XrResult lastCreate = XR_SUCCESS;   // xrCreateSession's last answer: which message a failed start gets
            std::vector<XrSpace> planes;
            // [armesh] PROBE: does Link hand the headset's room TRIANGLE MESH to the PC (XR_META_spatial_entity_mesh)?
            // 0 idle, 1 asked, 2 components switched on, 3 read / given up. Only logs; nothing goes into the collision yet.
            bool haveMesh = false; int meshStage = 0; XrAsyncRequestIdFB meshQuery = 0; uint32_t meshFrames = 0;
            std::vector<XrSpace> meshSpaces;
            PFN_xrGetSpaceTriangleMeshMETA getTriMesh = nullptr;
            // [arfurn] the whole Space Setup like Meta's MRUK loads it: the room's container holds every object (walls,
            // floor, ceiling, the furniture boxes the Quest found or the user drew, the room mesh) -- the furniture
            // comes as labelled boxes, already located in the room
            PFN_xrGetSpaceContainerFB getContainer = nullptr; PFN_xrGetSpaceBoundingBox3DFB getBox3D = nullptr; PFN_xrGetSpaceSemanticLabelsFB getLabels = nullptr;
            PFN_xrGetSpaceRoomLayoutFB getRoomLayout = nullptr; PFN_xrGetSpaceBoundingBox2DFB getBox2D = nullptr;
            // room -> stage as it was when the Space Setup planes were read: the scan is fitted to those planes in this
            // frame, so from then on the view uses it (not the anchor's later, drifting pose)
            float frozenRoomToStage[4][4] = {}; bool haveFrozen = false;
            // [aranchor] the room stays on the real room like Meta's MRUK keeps it: the Space Setup anchors are located
            // every frame and the room follows them; this keeps it aligned with the real room when tracking recentres
            // headset's stage frame moves under a room frozen in it -- tracking corrections, the boundary paused, a recentre)
            struct RoomRef { XrSpace space; float roomToRef[4][4]; XrUuidEXT uuid; };
            std::vector<RoomRef> roomRefs; float liveRoomToStage[4][4] = {}; bool haveLive = false;
            std::vector<XrUuidEXT> planeUuids;   // (with g.planes, index for index: a new session finds the anchors again)
            // [arhold] 01.11.: following the anchors every frame shook the room with every head turn -- over Link an anchor
            // located at the predicted display time comes back as the newest cached sample (~0.2 s old, more when Link's
            // pacing runs away) composed with the head of the requested time, so all of them moved with the head. Now
            // liveRoomToStage is the APPLIED room: it changes only by a logged take-over
            // -- a consensus reading taken at a time inside Link's anchor cache that differs from the applied room, stays the
            // same for 0.5 s, and was read with the head still (or differs far more than the head moved) -- and glides there.
            using PfnQpcToTime = XrResult (XRAPI_PTR *)(XrInstance, const union ::_LARGE_INTEGER *, XrTime *);
            PfnQpcToTime qpcToTime = nullptr; XrTime nowXr = 0, roomT = 0; int clockFailFrames = 0;
            XrSpace viewSpace = XR_NULL_HANDLE;   // the head itself, located at the PC's now (not the predicted display time)
            struct HeadSample { double t; XrVector3f p; XrQuaternionf q; };
            std::vector<HeadSample> head; bool headValid = false; double headLastT = -1.0;
            float roomTarget[4][4] = {}, glideFrom[4][4] = {}, pend[4][4] = {}, prevTarget[4][4] = {};
            bool havePend = false, gliding = false; double pendSince = 0, glideT0 = 0, nextWatch = 0, lastTakeT = -1.0;
            float glidePivot[3] = {}, glideRest[3] = {}; XrQuaternionf glideRot{ 0, 0, 0, 1 };
            XrAsyncRequestIdFB reanchorQuery = 0; bool reanchorPending = false; int reanchorTries = 0;
            std::chrono::steady_clock::time_point reanchorAt{};
            // [arpace] how far ahead Link predicts the frames (the anchor cache never reaches that far)
            double leadSum = 0.0, leadMax = 0.0; uint32_t leadN = 0; double leadBase = 0.0; uint32_t leadBaseN = 0;
            // [arhud] the fight's HUD panel: kept while seen, re-placed after a dwell by a glide around the head
            std::chrono::steady_clock::time_point hudOffSince{}, hudStepAt{}, hudReleasedAt{};
            bool hudGlide = false, haveHudDir = false; float hudDir[2] = { 0.0f, -1.0f }; uint32_t hudGlides = 0, hudKept = 0;
            // [armenu] the game's own screen (menus, character select, loading) as a floating screen while no fight
            // is drawn in the room
            XrSwapchain menuSc = XR_NULL_HANDLE; uint32_t menuW = 0, menuH = 0, menuCur = 0; int64_t scFormat = 0; VkFormat scView = VK_FORMAT_UNDEFINED;
            std::vector<Vulkan::ImageHandle> menuImg; std::vector<Vulkan::ImageViewHandle> menuViews;
            bool menuReleased = false, menuHasImage = false; XrPosef menuPose{}; XrTime menuLastShown = 0; bool menuHud = false; uint32_t menuRectW = 0, menuRectH = 0;
            bool fighterGap = false;   // [arblink] setFighterGap: the HUD panel is kept through the gap
        } g;

        // runs f on its own thread and waits for it at most 'sec' seconds: OpenXR calls that close things never returned
        // over Link at times (xrDestroySession, 21.10.) and froze the whole game. true = it came back.
        template <class F> bool within(int sec, F f)
        {
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::thread([f, done]() { f(); done->store(true); }).detach();
            const auto t0 = std::chrono::steady_clock::now();
            while (!done->load() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(sec)) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return done->load();
        }
        // the session and the instance closed for a process that is about to end (fail, the room-update hold): on a thread
        // with the time limit, and WITHOUT the GPU wait shutdown() does -- inside the renderer's frame (a command buffer is
        // open) Granite's wait_idle waits on itself forever (21.10.; the 3 s hold froze the game that way, review 31.10.)
        void closeForExit()
        {
            within(6, []() {
                if (g.inFrame && g.session)
                {   // a frame begun: ended with no layers first (inside the time limit too)
                    XrFrameEndInfo ei{ XR_TYPE_FRAME_END_INFO }; ei.displayTime = g.frame.predictedDisplayTime; ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                    xrEndFrame(g.session, &ei); g.inFrame = false;
                }
                if (g.session) { if (g.running) xrEndSession(g.session); xrDestroySession(g.session); }
                if (g.inst) xrDestroyInstance(g.inst);
            });
        }

        bool check(XrResult r, const char *what)
        {
            if (XR_SUCCEEDED(r)) return true;
            char s[XR_MAX_RESULT_STRING_SIZE] = "?";
            if (g.inst) xrResultToString(g.inst, r, s);
            std::fprintf(stderr, "[arxr] %s failed: %s (%d)\n", what, s, int(r));
            return false;
        }
        template <class F> bool load(const char *name, F &fn)
        {
            return XR_SUCCEEDED(xrGetInstanceProcAddr(g.inst, name, reinterpret_cast<PFN_xrVoidFunction *>(&fn))) && fn;
        }

        struct XrInstFactory final : Vulkan::InstanceFactory
        {
            VkInstance create_instance(const VkInstanceCreateInfo *info) override
            {
                XrVulkanInstanceCreateInfoKHR ci{ XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR };
                ci.systemId = g.system;
                ci.pfnGetInstanceProcAddr = Vulkan::Context::get_instance_proc_addr();
                ci.vulkanCreateInfo = info;
                VkInstance vi = VK_NULL_HANDLE; VkResult vr = VK_SUCCESS;
                if (!check(g.createInst(g.inst, &ci, &vi, &vr), "xrCreateVulkanInstanceKHR") || vr != VK_SUCCESS)
                { std::fprintf(stderr, "[arxr] the runtime's Vulkan instance failed (VkResult %d)\n", int(vr)); return VK_NULL_HANDLE; }
                g.vkInst = vi;
                return vi;
            }
        } g_instFactory;

        // OpenXR pose / matrix helpers (column-major m[col][row])
        void quatToMat(const XrQuaternionf &q, float r[3][3])
        {
            const float x = q.x, y = q.y, z = q.z, w = q.w;
            r[0][0] = 1 - 2 * (y * y + z * z); r[0][1] = 2 * (x * y + z * w);     r[0][2] = 2 * (x * z - y * w);
            r[1][0] = 2 * (x * y - z * w);     r[1][1] = 1 - 2 * (x * x + z * z); r[1][2] = 2 * (y * z + x * w);
            r[2][0] = 2 * (x * z + y * w);     r[2][1] = 2 * (y * z - x * w);     r[2][2] = 1 - 2 * (x * x + y * y);
        }
        void poseToMat(const XrPosef &p, float m[4][4])   // local -> parent
        {
            float r[3][3]; quatToMat(p.orientation, r);
            for (int c = 0; c < 3; ++c) { for (int k = 0; k < 3; ++k) m[c][k] = r[c][k]; m[c][3] = 0; }
            m[3][0] = p.position.x; m[3][1] = p.position.y; m[3][2] = p.position.z; m[3][3] = 1;
        }
        void poseToViewMat(const XrPosef &p, float m[4][4])   // parent -> local (inverse of a rigid pose)
        {
            float r[3][3]; quatToMat(p.orientation, r);
            for (int c = 0; c < 3; ++c) for (int k = 0; k < 3; ++k) m[c][k] = r[k][c];
            for (int c = 0; c < 3; ++c) m[c][3] = 0;
            const float t[3] = { p.position.x, p.position.y, p.position.z };
            for (int k = 0; k < 3; ++k) m[3][k] = -(r[k][0] * t[0] + r[k][1] * t[1] + r[k][2] * t[2]);
            m[3][3] = 1;
        }
        void mul(const float a[4][4], const float b[4][4], float o[4][4])
        {
            float t[4][4];
            for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) { float s = 0; for (int k = 0; k < 4; ++k) s += a[k][r] * b[c][k]; t[c][r] = s; }
            std::memcpy(o, t, sizeof(t));
        }

        // [arroomid] a UUID as text (canonical order), for the log
        std::string uuidText(const XrUuidEXT &u)
        {
            char t[40]; const uint8_t *b = u.data;
            std::snprintf(t, sizeof(t), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                          b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            return t;
        }
        bool sameUuid(const XrUuidEXT &a, const XrUuidEXT &b) { return !std::memcmp(&a, &b, sizeof(a)); }

        // .NET Guid text ("47fe64e5-0936-22dd-...") -> both byte orders (System.Guid keeps the first three groups
        // little-endian; the canonical order is big-endian): the anchor is asked for under both
        bool uuidFromText(const char *s, uint8_t canon[16], uint8_t dotnet[16])
        {
            uint8_t b[16]; int n = 0;
            for (const char *p = s; *p && n < 16; )
            {
                if (*p == '-') { ++p; continue; }
                auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
                const int hi = hex(p[0]), lo = p[1] ? hex(p[1]) : -1; if (hi < 0 || lo < 0) return false;
                b[n++] = uint8_t(hi * 16 + lo); p += 2;
            }
            if (n != 16) return false;
            std::memcpy(canon, b, 16);
            static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
            for (int i = 0; i < 16; ++i) dotnet[i] = b[order[i]];
            return true;
        }
        void startAnchorQuery()
        {
            if (!g.haveQuery || g.queried || !arRoomAnchor()[0]) return;
            uint8_t a[16], b[16];
            if (!uuidFromText(arRoomAnchor(), a, b)) { std::fprintf(stderr, "[arxr] the scan's anchor id '%s' is not a UUID\n", arRoomAnchor()); g.queried = true; return; }
            static XrUuidEXT uu[2]; std::memcpy(uu[0].data, a, 16); std::memcpy(uu[1].data, b, 16);
            static XrSpaceStorageLocationFilterInfoFB loc{ XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB };
            loc.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
            static XrSpaceUuidFilterInfoFB filter{ XR_TYPE_SPACE_UUID_FILTER_INFO_FB };
            filter.next = &loc; filter.uuidCount = 2; filter.uuids = uu;
            XrSpaceQueryInfoFB qi{ XR_TYPE_SPACE_QUERY_INFO_FB };
            qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB; qi.maxResultCount = 8; qi.timeout = XR_INFINITE_DURATION;
            qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB *>(&filter);
            if (check(g.querySpaces(g.session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB *>(&qi), &g.query), "xrQuerySpacesFB (scan anchor)"))
                std::fprintf(stderr, "[arxr] asking the headset for the scan anchor %s\n", arRoomAnchor());
            g.queried = true;
        }
        // [aroutdoor] Outdoor mode chosen at the start (placeOutdoorZone below)
        bool outdoorMode() { static const bool s = [](){ const char *v = std::getenv("PS2X_AR_OUTDOOR"); return v && v[0] == '1'; }(); return s; }
        // ---- [arlayout] Space Setup room -> extra collision triangles (room space)
        void enableLocatable(XrSpace s)
        {
            XrSpaceComponentStatusFB st{ XR_TYPE_SPACE_COMPONENT_STATUS_FB };
            if (g.getStatus && XR_SUCCEEDED(g.getStatus(s, XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, &st)) && !st.enabled && !st.changePending && g.setStatus)
            {
                XrSpaceComponentStatusSetInfoFB si{ XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB };
                si.componentType = XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB; si.enabled = XR_TRUE; si.timeout = XR_INFINITE_DURATION;
                XrAsyncRequestIdFB rid = 0; g.setStatus(s, &si, &rid);
            }
        }
        void startLayoutQuery()
        {
            if (outdoorMode()) return;   // [aroutdoor] no Space Setup room outdoors: the play area instead
            if (!g.haveScene || g.layoutStage != 0 || !g.viewsValid) return;   // placed through whatever room frame the view uses (anchor or not)
            if (std::chrono::steady_clock::now() < g.layoutRetryAt) return;   // (a retry after an empty answer waits)
            static XrSpaceStorageLocationFilterInfoFB loc{ XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB };
            loc.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
            static XrSpaceComponentFilterInfoFB filter{ XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB };
            filter.next = &loc; filter.componentType = XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB;
            XrSpaceQueryInfoFB qi{ XR_TYPE_SPACE_QUERY_INFO_FB };
            qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB; qi.maxResultCount = 32; qi.timeout = XR_INFINITE_DURATION;   // (every saved room)
            qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB *>(&filter);
            if (check(g.querySpaces(g.session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB *>(&qi), &g.layoutQuery), "xrQuerySpacesFB (room layout)"))
            { g.layoutStage = 1; std::fprintf(stderr, "[arlayout] asking the headset for its Space Setup room\n"); }
            else g.layoutStage = 4;
        }
        // [arhold] a new session: the room's Space Setup anchors are asked for again by their ids (in memory only)
        void startReanchor()
        {
            if (!g.reanchorPending || g.reanchorQuery || !g.haveQuery || !g.querySpaces || std::chrono::steady_clock::now() < g.reanchorAt) return;
            static std::vector<XrUuidEXT> ids; ids.clear();
            for (const auto &r : g.roomRefs) if (!r.space) ids.push_back(r.uuid);
            if (ids.empty()) { g.reanchorPending = false; return; }
            static XrSpaceStorageLocationFilterInfoFB loc{ XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB };
            loc.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
            static XrSpaceUuidFilterInfoFB filter{ XR_TYPE_SPACE_UUID_FILTER_INFO_FB };
            filter.next = &loc; filter.uuidCount = uint32_t(ids.size()); filter.uuids = ids.data();
            XrSpaceQueryInfoFB qi{ XR_TYPE_SPACE_QUERY_INFO_FB };
            qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB; qi.maxResultCount = uint32_t(ids.size()); qi.timeout = XR_INFINITE_DURATION;
            qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB *>(&filter);
            if (check(g.querySpaces(g.session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB *>(&qi), &g.reanchorQuery), "xrQuerySpacesFB (room anchors again)"))
                std::fprintf(stderr, "[aranchor] new session: asking the headset for the room's %zu anchors again\n", ids.size());
            else
            {
                g.reanchorQuery = 0; g.reanchorAt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                if (++g.reanchorTries >= 5) { g.reanchorPending = false; std::fprintf(stderr, "[aranchor] WARNING new session: the room's anchors cannot be asked for -- the room stays where it was and can sit off the real walls (press Stop, then Start, to read it anew)\n"); }
            }
        }
        const char *stamp();   // below (the log's clock time)
        // [arroomid] a new Link session mid-game: which rooms does the headset hold now? (compared in roomCheckResults)
        void startRoomCheck()
        {
            if (!g.roomCheckPending || g.roomCheckQuery || !g.haveScene || !g.querySpaces || !g.viewsValid || std::chrono::steady_clock::now() < g.roomCheckAt) return;
            static XrSpaceStorageLocationFilterInfoFB loc{ XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB };
            loc.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
            static XrSpaceComponentFilterInfoFB filter{ XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB };
            filter.next = &loc; filter.componentType = XR_SPACE_COMPONENT_TYPE_ROOM_LAYOUT_FB;
            XrSpaceQueryInfoFB qi{ XR_TYPE_SPACE_QUERY_INFO_FB };
            qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB; qi.maxResultCount = 32; qi.timeout = XR_INFINITE_DURATION;
            qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB *>(&filter);
            g.roomCheckGot = false;
            if (check(g.querySpaces(g.session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB *>(&qi), &g.roomCheckQuery), "xrQuerySpacesFB (room check)"))
                std::fprintf(stderr, "[arroomid] new session: asking the headset whether the room is still the same\n");
            else
            {
                g.roomCheckQuery = 0; g.roomCheckAt = std::chrono::steady_clock::now() + std::chrono::seconds(3);
                if (++g.roomCheckTries >= 5) { g.roomCheckPending = false; std::fprintf(stderr, "[arroomid] new session: the room check cannot be asked -- the room stays as it was read\n"); }
            }
        }
        // The room in use is gone, or a room the headset did not have before appeared (Space Setup redone while the game
        // ran): the game restarts itself and reads the room anew -- otherwise the fight stays on the old room's walls,
        // off the real ones. Rooms only missing from the answer (the room in use still there) are not a change.
        void roomCheckResults(XrAsyncRequestIdFB id)
        {
            XrSpaceQueryResultsFB res{ XR_TYPE_SPACE_QUERY_RESULTS_FB };
            if (!check(g.retrieve(g.session, id, &res), "xrRetrieveSpaceQueryResultsFB (room check, count)") || !res.resultCountOutput) return;
            std::vector<XrSpaceQueryResultFB> r(res.resultCountOutput, { });
            res.resultCapacityInput = uint32_t(r.size()); res.results = r.data();
            if (!check(g.retrieve(g.session, id, &res), "xrRetrieveSpaceQueryResultsFB (room check)") || !res.resultCountOutput) return;
            g.roomCheckGot = true;
            bool inUseThere = false; std::string added;
            for (const auto &q : r)
            {
                if (sameUuid(q.uuid, g.roomInUse)) inUseThere = true;
                bool known = false; for (const auto &u : g.roomSet) if (sameUuid(u, q.uuid)) { known = true; break; }
                if (!known) { if (!added.empty()) added += ", "; added += uuidText(q.uuid); }
            }
            if (inUseThere && added.empty())
            {
                g.roomCheckPending = false;
                std::fprintf(stderr, "[arroomid] new session: the same room (%s) -- kept\n", uuidText(g.roomInUse).c_str());
                return;
            }
            std::fprintf(stderr, "[arroomid] %s new session: the ROOM CHANGED (%s%s%s) -- the game restarts to read it\n", stamp(),
                         inUseThere ? "" : "the room in use is gone", (!inUseThere && !added.empty()) ? "; " : "",
                         added.empty() ? "" : ("new: " + added).c_str());
            std::fflush(stderr);
            status("Your Quest has a new room -- the game restarts to use it.");
            closeForExit();
            if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-restart.flag"; if (FILE *fp = std::fopen(f.c_str(), "w")) std::fclose(fp); }
            ps2xRestartArranged();   // [artile] started from the tile: a new copy of itself
            ps2xHardExit(42);
        }
        void layoutResults(XrAsyncRequestIdFB id)
        {
            XrSpaceQueryResultsFB res{ XR_TYPE_SPACE_QUERY_RESULTS_FB };
            if (!check(g.retrieve(g.session, id, &res), "xrRetrieveSpaceQueryResultsFB (layout count)") || !res.resultCountOutput) return;
            std::vector<XrSpaceQueryResultFB> r(res.resultCountOutput, { });
            res.resultCapacityInput = uint32_t(r.size()); res.results = r.data();
            if (!check(g.retrieve(g.session, id, &res), "xrRetrieveSpaceQueryResultsFB (layout)")) return;
            if (id == g.layoutQuery && g.layoutStage == 1)
            {   // the room: its floor, ceiling and wall ids -> ask for those planes
                g.roomCount = uint32_t(r.size()); g.roomPick = 0; g.roomFinal = g.roomCount == 1;
                if (g.roomCount > 1)
                {   // the first room not tried yet; all tried -> the one nearest the player, taken as it is
                    auto same = [](const XrUuidEXT &a, const XrUuidEXT &b) { return !std::memcmp(&a, &b, sizeof(a)); };
                    int pick = -1;
                    for (size_t i = 0; i < r.size() && pick < 0; ++i)
                    {
                        bool tried = false; for (const auto &u : g.roomsTried) if (same(u, r[i].uuid)) { tried = true; break; }
                        if (!tried) pick = int(i);
                    }
                    if (pick < 0 && !(g.nearestDist < 1e9f))
                    {   // all tried and not one located (after a headset restart the player's own room can need more than
                        // its one window, review 31.10.): around once more -- each such try costs a layoutTries, so it ends
                        g.roomsTried.clear(); pick = 0; g.roomsTried.push_back(r[0].uuid);
                    }
                    else if (pick < 0)
                    {
                        g.roomFinal = true; pick = 0;
                        for (size_t i = 0; i < r.size(); ++i) if (same(r[i].uuid, g.nearestRoom)) { pick = int(i); break; }
                    }
                    else g.roomsTried.push_back(r[size_t(pick)].uuid);
                    g.roomPick = uint32_t(pick);
                    std::fprintf(stderr, "[arlayout] the headset holds %u Space Setup rooms -- %s room %u\n", g.roomCount, g.roomFinal ? "none holds the player: the nearest," : "trying", g.roomPick + 1);
                }
                const XrSpace room = r[g.roomPick].space;
                g.roomSet.clear(); for (const auto &q : r) g.roomSet.push_back(q.uuid);
                g.roomInUse = r[g.roomPick].uuid; g.haveRoomInUse = true;
                {   // [arroomid] the room's id: a rescan / another room shows up here as a new id
                    std::string all; for (const auto &u : g.roomSet) { if (!all.empty()) all += ", "; all += uuidText(u); }
                    std::fprintf(stderr, "[arroomid] room %s (%u of %u on the headset: %s)\n", uuidText(g.roomInUse).c_str(), g.roomPick + 1, g.roomCount, all.c_str());
                }
                XrRoomLayoutFB rl{ XR_TYPE_ROOM_LAYOUT_FB };
                if (!check(g.getRoomLayout(g.session, room, &rl), "xrGetSpaceRoomLayoutFB (count)")) { g.layoutStage = 4; return; }
                std::vector<XrUuidEXT> walls(rl.wallUuidCountOutput);
                rl.wallUuidCapacityInput = uint32_t(walls.size()); rl.wallUuids = walls.data();
                if (!check(g.getRoomLayout(g.session, room, &rl), "xrGetSpaceRoomLayoutFB")) { g.layoutStage = 4; return; }
                static std::vector<XrUuidEXT> ids; ids.clear();
                const XrUuidEXT zero{};
                if (std::memcmp(&rl.floorUuid, &zero, sizeof(zero))) ids.push_back(rl.floorUuid);
                if (std::memcmp(&rl.ceilingUuid, &zero, sizeof(zero))) ids.push_back(rl.ceilingUuid);
                for (const auto &w : walls) ids.push_back(w);
                std::fprintf(stderr, "[arlayout] Space Setup room: %u walls%s%s\n", unsigned(walls.size()), std::memcmp(&rl.floorUuid, &zero, sizeof(zero)) ? ", floor" : "", std::memcmp(&rl.ceilingUuid, &zero, sizeof(zero)) ? ", ceiling" : "");
                if (g.getContainer)
                {   // [arfurn] everything else the room holds: the furniture (and the room mesh) -- loaded with the planes
                    XrSpaceContainerFB sc{ XR_TYPE_SPACE_CONTAINER_FB };
                    if (XR_SUCCEEDED(g.getContainer(g.session, room, &sc)) && sc.uuidCountOutput)
                    {
                        std::vector<XrUuidEXT> all(sc.uuidCountOutput); sc.uuidCapacityInput = uint32_t(all.size()); sc.uuids = all.data();
                        if (XR_SUCCEEDED(g.getContainer(g.session, room, &sc)))
                        {
                            size_t added = 0;
                            for (const auto &u : all)
                            {
                                bool known = false; for (const auto &k : ids) if (!std::memcmp(&k, &u, sizeof(u))) { known = true; break; }
                                if (!known) { ids.push_back(u); ++added; }
                            }
                            std::fprintf(stderr, "[arfurn] the room holds %u objects; %zu besides walls / floor / ceiling (furniture, the mesh)\n", sc.uuidCountOutput, added);
                        }
                    }
                }
                if (ids.empty()) { g.layoutStage = 4; return; }
                static XrSpaceStorageLocationFilterInfoFB loc{ XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB };
                loc.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
                static XrSpaceUuidFilterInfoFB filter{ XR_TYPE_SPACE_UUID_FILTER_INFO_FB };
                filter.next = &loc; filter.uuidCount = uint32_t(ids.size()); filter.uuids = ids.data();
                XrSpaceQueryInfoFB qi{ XR_TYPE_SPACE_QUERY_INFO_FB };
                qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB; qi.maxResultCount = uint32_t(ids.size()); qi.timeout = XR_INFINITE_DURATION;
                qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB *>(&filter);
                g.layoutStage = check(g.querySpaces(g.session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB *>(&qi), &g.planeQuery), "xrQuerySpacesFB (room planes)") ? 2 : 4;
            }
            else if (id == g.planeQuery && g.layoutStage == 2)
            {
                for (const auto &q : r) { g.planes.push_back(q.space); g.planeUuids.push_back(q.uuid); enableLocatable(q.space); }
                g.layoutStage = 3; g.layoutWaitFrames = 0;
                std::fprintf(stderr, "[arlayout] %u room planes loaded\n", unsigned(r.size()));
            }
        }
        // ---- [armesh] probe: every stored anchor with a triangle mesh component (the Space Setup's global mesh)
        void startMeshQuery()
        {
            if (!g.haveMesh || g.meshStage != 0 || g.layoutStage != 4 || outdoorMode()) return;   // ([aroutdoor] an indoor room's mesh has no place outdoors)   // after the planes: one query at a time
            static XrSpaceStorageLocationFilterInfoFB loc{ XR_TYPE_SPACE_STORAGE_LOCATION_FILTER_INFO_FB };
            loc.location = XR_SPACE_STORAGE_LOCATION_LOCAL_FB;
            static XrSpaceComponentFilterInfoFB filter{ XR_TYPE_SPACE_COMPONENT_FILTER_INFO_FB };
            filter.next = &loc; filter.componentType = XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META;
            XrSpaceQueryInfoFB qi{ XR_TYPE_SPACE_QUERY_INFO_FB };
            qi.queryAction = XR_SPACE_QUERY_ACTION_LOAD_FB; qi.maxResultCount = 16; qi.timeout = XR_INFINITE_DURATION;
            qi.filter = reinterpret_cast<const XrSpaceFilterInfoBaseHeaderFB *>(&filter);
            g.meshStage = check(g.querySpaces(g.session, reinterpret_cast<const XrSpaceQueryInfoBaseHeaderFB *>(&qi), &g.meshQuery), "xrQuerySpacesFB (room mesh)") ? 1 : 3;
            if (g.meshStage == 1) std::fprintf(stderr, "[armesh] asking the headset for anchors with a triangle mesh\n");
        }
        void meshResults(XrAsyncRequestIdFB id)
        {
            XrSpaceQueryResultsFB res{ XR_TYPE_SPACE_QUERY_RESULTS_FB };
            if (!check(g.retrieve(g.session, id, &res), "xrRetrieveSpaceQueryResultsFB (mesh count)") || !res.resultCountOutput) return;
            std::vector<XrSpaceQueryResultFB> r(res.resultCountOutput, { });
            res.resultCapacityInput = uint32_t(r.size()); res.results = r.data();
            if (!check(g.retrieve(g.session, id, &res), "xrRetrieveSpaceQueryResultsFB (mesh)")) return;
            for (const auto &q : r)
            {
                g.meshSpaces.push_back(q.space); enableLocatable(q.space);
                XrSpaceComponentStatusFB st{ XR_TYPE_SPACE_COMPONENT_STATUS_FB };
                const bool got = g.getStatus && XR_SUCCEEDED(g.getStatus(q.space, XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META, &st));
                if (got && !st.enabled && !st.changePending && g.setStatus)
                {
                    XrSpaceComponentStatusSetInfoFB si{ XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB };
                    si.componentType = XR_SPACE_COMPONENT_TYPE_TRIANGLE_MESH_META; si.enabled = XR_TRUE; si.timeout = XR_INFINITE_DURATION;
                    XrAsyncRequestIdFB rid = 0; check(g.setStatus(q.space, &si, &rid), "xrSetSpaceComponentStatusFB (triangle mesh)");
                }
                char u[40] = {}; const uint8_t *b = q.uuid.data;
                std::snprintf(u, sizeof(u), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
                std::fprintf(stderr, "[armesh]   anchor %s: mesh component %s (enabled %d)\n", u, got ? "present" : "status unreadable", got ? int(st.enabled) : -1);
            }
            g.meshStage = 2; g.meshFrames = 0;
            std::fprintf(stderr, "[armesh] %u anchor%s with a triangle mesh\n", unsigned(r.size()), r.size() == 1 ? "" : "s");
        }

        // ---- [arhold] rigid-transform helpers (column-major m[col][row]; R(row, col) = m[col][row], as quatToMat writes it)
        void invertAffine(const float m[4][4], float o[4][4]);
        double steadySec() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
        const char *stamp() { std::time_t t = std::time(nullptr); std::tm tm{}; localtime_s(&tm, &t); static char b[16]; std::strftime(b, sizeof(b), "%H:%M:%S", &tm); return b; }
        XrQuaternionf matToQuat(const float m[4][4])
        {
            XrQuaternionf q{};
            const float r00 = m[0][0], r11 = m[1][1], r22 = m[2][2], tr = r00 + r11 + r22;
            if (tr > 0.0f) { const float s = 2.0f * std::sqrt(1.0f + tr); q.w = 0.25f * s; q.x = (m[1][2] - m[2][1]) / s; q.y = (m[2][0] - m[0][2]) / s; q.z = (m[0][1] - m[1][0]) / s; }
            else if (r00 > r11 && r00 > r22) { const float s = 2.0f * std::sqrt(1.0f + r00 - r11 - r22); q.x = 0.25f * s; q.y = (m[1][0] + m[0][1]) / s; q.z = (m[2][0] + m[0][2]) / s; q.w = (m[1][2] - m[2][1]) / s; }
            else if (r11 > r22) { const float s = 2.0f * std::sqrt(1.0f + r11 - r00 - r22); q.y = 0.25f * s; q.x = (m[1][0] + m[0][1]) / s; q.z = (m[2][1] + m[1][2]) / s; q.w = (m[2][0] - m[0][2]) / s; }
            else { const float s = 2.0f * std::sqrt(1.0f + r22 - r00 - r11); q.z = 0.25f * s; q.x = (m[2][0] + m[0][2]) / s; q.y = (m[2][1] + m[1][2]) / s; q.w = (m[0][1] - m[1][0]) / s; }
            const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w); if (l > 0.0f) { q.x /= l; q.y /= l; q.z /= l; q.w /= l; }
            return q;
        }
        XrQuaternionf qmul(const XrQuaternionf &a, const XrQuaternionf &b)
        {
            return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                     a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
        }
        XrQuaternionf qconj(const XrQuaternionf &a) { return { -a.x, -a.y, -a.z, a.w }; }
        float qangleDeg(const XrQuaternionf &q) { return 2.0f * std::acos(std::min(1.0f, std::fabs(q.w))) * 57.29578f; }
        float relAngleDeg(const float a[4][4], const float b[4][4]) { return qangleDeg(qmul(matToQuat(a), qconj(matToQuat(b)))); }
        void applyPt(const float m[4][4], const float p[3], float o[3]) { for (int k = 0; k < 3; ++k) o[k] = m[0][k] * p[0] + m[1][k] * p[1] + m[2][k] * p[2] + m[3][k]; }
        float dist3(const float a[3], const float b[3]) { const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2]; return std::sqrt(x * x + y * y + z * z); }
        void rigidFrom(const XrQuaternionf &q, const float t[3], float m[4][4])
        {
            float r[3][3]; quatToMat(q, r);
            for (int c = 0; c < 3; ++c) { for (int k = 0; k < 3; ++k) m[c][k] = r[c][k]; m[c][3] = 0.0f; }
            m[3][0] = t[0]; m[3][1] = t[1]; m[3][2] = t[2]; m[3][3] = 1.0f;
        }
        XrQuaternionf qslerpFromIdentity(const XrQuaternionf &q0, float s)   // identity -> q (the short way), s in 0..1
        {
            XrQuaternionf q = q0; if (q.w < 0.0f) { q.x = -q.x; q.y = -q.y; q.z = -q.z; q.w = -q.w; }
            const float th = std::acos(std::min(1.0f, q.w)), sn = std::sin(th);
            if (sn < 1e-5f) return { q.x * s, q.y * s, q.z * s, 1.0f };
            const float a = std::sin((1.0f - s) * th) / sn, b = std::sin(s * th) / sn;
            XrQuaternionf r{ b * q.x, b * q.y, b * q.z, a + b * q.w };
            const float l = std::sqrt(r.x * r.x + r.y * r.y + r.z * r.z + r.w * r.w); r.x /= l; r.y /= l; r.z /= l; r.w /= l;
            return r;
        }
        // the two room points the alignment is judged at: the arena's centre (where the fighters are) and the head
        void judgePoints(float pA[3], float pH[3], bool &haveH)
        {
            pA[0] = pA[1] = pA[2] = 0.0f; haveH = false;
            float g2r[4][4]; if (arRoomGameToRoom(g2r)) { pA[0] = g2r[3][0]; pA[1] = g2r[3][1]; pA[2] = g2r[3][2]; }
            if (g.headValid && !g.head.empty() && g.haveLive)
            {
                float inv[4][4]; invertAffine(g.liveRoomToStage, inv);
                const XrVector3f &h = g.head.back().p; const float hs[3] = { h.x, h.y, h.z };
                applyPt(inv, hs, pH); haveH = true;
            }
        }
        // how far two room -> stage maps put the judged points apart (metres, the larger of the two)
        float pointShift(const float a[4][4], const float b[4][4])
        {
            float pA[3], pH[3]; bool haveH; judgePoints(pA, pH, haveH);
            float x[3], y[3]; applyPt(a, pA, x); applyPt(b, pA, y); float d = dist3(x, y);
            if (haveH) { applyPt(a, pH, x); applyPt(b, pH, y); d = std::max(d, dist3(x, y)); }
            return d;
        }
        // [arhold] the room as the Space Setup anchors put it at time t: every locatable anchor gives a room -> stage map;
        // the one closest to all the others is the reference, the anchors within 0.5 deg / 3 cm of it (at the arena and
        // the head) are averaged. false: no anchor located, or no consensus (fewer than 3 or half of the located ones)
        bool roomCandidate(XrTime t, float out[4][4], int &nIn, int &nLoc)
        {
            nIn = nLoc = 0;
            if (!t || g.roomRefs.empty()) return false;
            float pA[3], pH[3]; bool haveH; judgePoints(pA, pH, haveH);
            struct C { float m[4][4]; XrQuaternionf q; float a[3], h[3]; };
            static std::vector<C> c; c.clear();
            for (const auto &r : g.roomRefs)
            {
                if (!r.space) continue;
                XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
                if (!XR_SUCCEEDED(xrLocateSpace(r.space, g.stage, t, &loc)) ||
                    !(loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) continue;
                C k; float refToStage[4][4]; poseToMat(loc.pose, refToStage); mul(refToStage, r.roomToRef, k.m);
                k.q = matToQuat(k.m); applyPt(k.m, pA, k.a); if (haveH) applyPt(k.m, pH, k.h);
                c.push_back(k);
            }
            nLoc = int(c.size());
            if (!nLoc) return false;
            auto apart = [&](const C &x, const C &y, float &ang, float &d)
            { ang = qangleDeg(qmul(x.q, qconj(y.q))); d = dist3(x.a, y.a); if (haveH) d = std::max(d, dist3(x.h, y.h)); };
            size_t best = 0; float bestS = 1e30f;
            for (size_t i = 0; i < c.size(); ++i)
            {
                float s = 0.0f;
                for (size_t j = 0; j < c.size(); ++j) { float ang, d; apart(c[i], c[j], ang, d); s += ang / 0.5f + d / 0.03f; }
                if (s < bestS) { bestS = s; best = i; }
            }
            XrQuaternionf qs{ 0, 0, 0, 0 }; float ts[3] = {}; int n = 0;
            for (const C &k : c)
            {
                float ang, d; apart(k, c[best], ang, d);
                if (ang > 0.5f || d > 0.03f) continue;
                const float dot = k.q.x * c[best].q.x + k.q.y * c[best].q.y + k.q.z * c[best].q.z + k.q.w * c[best].q.w, sg = dot < 0.0f ? -1.0f : 1.0f;
                qs.x += sg * k.q.x; qs.y += sg * k.q.y; qs.z += sg * k.q.z; qs.w += sg * k.q.w;
                for (int i = 0; i < 3; ++i) ts[i] += k.m[3][i];
                ++n;
            }
            nIn = n;
            const float l = std::sqrt(qs.x * qs.x + qs.y * qs.y + qs.z * qs.z + qs.w * qs.w);
            if (!n || !(l > 0.0f)) return false;
            qs.x /= l; qs.y /= l; qs.z /= l; qs.w /= l; for (float &v : ts) v /= float(n);
            rigidFrom(qs, ts, out);
            const int need = nLoc >= 3 ? std::max(3, (nLoc + 1) / 2) : nLoc;
            return nIn >= need;
        }
        // [arhold] the head itself (the VIEW space at the PC's now -- not the views, which Link predicts up to 0.25 s ahead):
        // the last ~1.5 s, continuous (a gap of more than 0.15 s starts over: unseen motion must not count as stillness)
        void trackHead()
        {
            if (!g.viewSpace || !g.nowXr) { g.headValid = false; g.head.clear(); return; }
            XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
            const bool ok = XR_SUCCEEDED(xrLocateSpace(g.viewSpace, g.stage, g.nowXr, &loc)) &&
                            (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT);
            const double t = steadySec();
            if (!ok || (g.headLastT >= 0.0 && t - g.headLastT > 0.15)) g.head.clear();
            g.headValid = ok; if (!ok) { g.headLastT = -1.0; return; }
            g.headLastT = t;
            g.head.push_back({ t, loc.pose.position, loc.pose.orientation });
            size_t drop = 0; while (drop < g.head.size() && t - g.head[drop].t > 1.5) ++drop;
            if (drop) g.head.erase(g.head.begin(), g.head.begin() + drop);
        }
        // how much the head turned / moved within the last 'win' seconds (against its newest pose); false: not seen that long
        bool headRange(double win, float &deg, float &m)
        {
            deg = 0.0f; m = 0.0f;
            if (!g.headValid || g.head.empty() || g.head.back().t - g.head.front().t < win) return false;
            const State::HeadSample &nw = g.head.back();
            const float np[3] = { nw.p.x, nw.p.y, nw.p.z };
            for (auto it = g.head.rbegin(); it != g.head.rend() && nw.t - it->t <= win; ++it)
            {
                deg = std::max(deg, qangleDeg(qmul(it->q, qconj(nw.q))));
                const float p[3] = { it->p.x, it->p.y, it->p.z }; m = std::max(m, dist3(p, np));
            }
            return true;
        }
        void processMesh()
        {
            if (g.meshStage != 2) return;
            if (++g.meshFrames < 90u) return;   // ~1 s for the components to switch on
            if (!g.roomT) return;   // [arhold] no clock this frame: the next one
            size_t verts = 0, tris = 0; int ok = 0;
            // into room space through the room -> stage map the Space Setup anchors give at the SAME time the mesh is located
            // at ([arhold]: whatever Link adds to a locate then cancels); no anchors (a scan without Space Setup): as applied
            float stageToRoom[4][4] = {};
            float sameTime[4][4]; int nIn = 0, nLoc = 0;
            const bool haveSame = !g.roomRefs.empty() && roomCandidate(g.roomT, sameTime, nIn, nLoc);
            if (!g.roomRefs.empty() && !haveSame)
            {
                if (g.meshFrames < 990u) return;   // (~10 s more for the anchors)
                std::fprintf(stderr, "[armesh] the mesh is not used: the room's anchors were not located at its time (%d of %zu, %d agreeing)\n", nLoc, g.roomRefs.size(), nIn);
                g.meshStage = 3; return;
            }
            if (g.haveFrozen)
            {
                const auto &rs = haveSame ? sameTime : g.haveLive ? g.liveRoomToStage : g.frozenRoomToStage;
                for (int c = 0; c < 3; ++c) for (int r = 0; r < 3; ++r) stageToRoom[c][r] = rs[r][c];
                for (int r = 0; r < 3; ++r) stageToRoom[3][r] = -(rs[r][0] * rs[3][0] + rs[r][1] * rs[3][1] + rs[r][2] * rs[3][2]);
                stageToRoom[3][3] = 1;
            }
            std::vector<float> roomTris;
            for (XrSpace s : g.meshSpaces)
            {
                XrSpaceTriangleMeshGetInfoMETA gi{ XR_TYPE_SPACE_TRIANGLE_MESH_GET_INFO_META };
                XrSpaceTriangleMeshMETA m{ XR_TYPE_SPACE_TRIANGLE_MESH_META };
                if (!check(g.getTriMesh(s, &gi, &m), "xrGetSpaceTriangleMeshMETA (count)")) continue;
                std::vector<XrVector3f> v(m.vertexCountOutput); std::vector<uint32_t> idx(m.indexCountOutput);
                m.vertexCapacityInput = uint32_t(v.size()); m.vertices = v.data(); m.indexCapacityInput = uint32_t(idx.size()); m.indices = idx.data();
                if (!check(g.getTriMesh(s, &gi, &m), "xrGetSpaceTriangleMeshMETA")) continue;
                XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
                const bool located = XR_SUCCEEDED(xrLocateSpace(s, g.stage, g.roomT, &loc)) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
                float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f };
                for (const auto &p : v) { const float q[3] = { p.x, p.y, p.z }; for (int k = 0; k < 3; ++k) { mn[k] = std::min(mn[k], q[k]); mx[k] = std::max(mx[k], q[k]); } }
                if (roomLog()) std::fprintf(stderr, "[armesh]   mesh: %u vertices, %u triangles, extent %.2f x %.2f x %.2f m, located %d\n", m.vertexCountOutput, m.indexCountOutput / 3,
                             v.empty() ? 0.0f : mx[0] - mn[0], v.empty() ? 0.0f : mx[1] - mn[1], v.empty() ? 0.0f : mx[2] - mn[2], int(located));
                verts += m.vertexCountOutput; tris += m.indexCountOutput / 3; ++ok;
                if (g.haveFrozen && located && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
                {
                    float meshToStage[4][4], meshToRoom[4][4]; poseToMat(loc.pose, meshToStage); mul(stageToRoom, meshToStage, meshToRoom);
                    roomTris.reserve(roomTris.size() + idx.size() * 3);
                    for (uint32_t i : idx)
                    {
                        if (i >= v.size()) { roomTris.resize(roomTris.size() - roomTris.size() % 9); break; }
                        const XrVector3f &p = v[i];
                        for (int k = 0; k < 3; ++k) roomTris.push_back(meshToRoom[0][k] * p.x + meshToRoom[1][k] * p.y + meshToRoom[2][k] * p.z + meshToRoom[3][k]);
                    }
                }
            }
            if (!roomTris.empty())
            {
                arRoomAddMesh(roomTris.data(), roomTris.size() / 9);
                // The player's room stays in memory: nothing of it goes to disk unless asked for. PS2X_AR_SAVEMESH=1
                // (desktop tests): ar-roommesh.bin next to the
                // runner, room-space floats, 9 per triangle, read back with PS2X_AR_MESH=<file>.
                static const bool s_saveMesh = [](){ const char *v = std::getenv("PS2X_AR_SAVEMESH"); return v && v[0] == '1'; }();
                if (s_saveMesh)
                    if (const char *xd = ps2xExeDirC())
                        if (FILE *fp = std::fopen((std::string(xd) + "/ar-roommesh.bin").c_str(), "wb")) { std::fwrite(roomTris.data(), sizeof(float), roomTris.size(), fp); std::fclose(fp); }
            }
            else if (tris) std::fprintf(stderr, "[armesh] the mesh is not used: %s\n", g.haveFrozen ? "its anchor was not located" : "the Space Setup room was not placed");
            std::fprintf(stderr, "[armesh] RESULT: %s -- %d of %zu mesh anchors read, %zu vertices, %zu triangles\n",
                         tris ? "Link DOES pass the room mesh" : "no room mesh came over Link", ok, g.meshSpaces.size(), verts, tris);
            g.meshStage = 3;
        }
        // once every plane is locatable: each plane's rectangle (local xy, +z = the room side) as two triangles in room
        // space (y up, the scan's frame), counter-clockwise from the room side like the scan's own triangles
        bool stageFromGame(float out[4][4]);
        void invertAffine(const float m[4][4], float o[4][4]);
        // [arlayout] is (px, pz) inside the room whose Space Setup planes are 'tris' (room metres, 9 floats a triangle)?
        // The walls' foot lines (the vertical triangles, merged per plane, as their extent along it), four rays and the
        // majority's parity (an open niche breaks one ray); 'dist' = to the nearest foot line.
        bool insideRoom(const std::vector<float> &tris, float px, float py, float pz, float &dist)
        {
            struct Acc { float nx, nz, d, t0, t1; };
            std::vector<Acc> acc;
            float lowY = 1e9f, highY = -1e9f;   // floor and ceiling: a room on the floor above or below does not hold the player
            for (size_t t = 0; t + 8 < tris.size(); t += 9)
            {
                const float *a = &tris[t];
                const float ux = a[3] - a[0], uy = a[4] - a[1], uz = a[5] - a[2], vx = a[6] - a[0], vy = a[7] - a[1], vz = a[8] - a[2];
                const float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                const float lh = std::sqrt(nx * nx + nz * nz), l = std::sqrt(nx * nx + ny * ny + nz * nz);
                if (l > 1e-6f && std::fabs(ny) > 0.5f * l) { for (int k = 0; k < 3; ++k) { lowY = std::min(lowY, a[3 * k + 1]); highY = std::max(highY, a[3 * k + 1]); } continue; }   // floor / ceiling
                if (!(lh > 1e-6f)) continue;
                const float hx = nx / lh, hz = nz / lh, d = hx * a[0] + hz * a[2];
                float t0 = 1e9f, t1 = -1e9f;
                for (int k = 0; k < 3; ++k) { const float u = -hz * a[3 * k] + hx * a[3 * k + 2]; t0 = std::min(t0, u); t1 = std::max(t1, u); }
                bool merged = false;
                for (Acc &q : acc)
                    if (std::fabs(q.nx - hx) < 0.02f && std::fabs(q.nz - hz) < 0.02f && std::fabs(q.d - d) < 0.03f) { q.t0 = std::min(q.t0, t0); q.t1 = std::max(q.t1, t1); merged = true; break; }
                if (!merged) acc.push_back({ hx, hz, d, t0, t1 });
            }
            dist = 1e9f;
            if (acc.size() < 3) return false;
            struct Seg { float ax, az, bx, bz; };
            std::vector<Seg> segs;
            for (const Acc &q : acc) segs.push_back({ q.nx * q.d - q.nz * q.t0, q.nz * q.d + q.nx * q.t0, q.nx * q.d - q.nz * q.t1, q.nz * q.d + q.nx * q.t1 });
            for (const Seg &s : segs)
            {
                const float vx = s.bx - s.ax, vz = s.bz - s.az, l2 = vx * vx + vz * vz;
                float u = l2 > 1e-9f ? ((px - s.ax) * vx + (pz - s.az) * vz) / l2 : 0.0f; u = std::max(0.0f, std::min(1.0f, u));
                const float dx = px - (s.ax + u * vx), dz = pz - (s.az + u * vz); dist = std::min(dist, std::sqrt(dx * dx + dz * dz));
            }
            static const float kDir[4][2] = { { 1.0f, 0.013f }, { -0.011f, 1.0f }, { -1.0f, -0.017f }, { 0.019f, -1.0f } };
            int votes = 0;
            for (const auto &dv : kDir)
            {
                int hits = 0;
                for (const Seg &s : segs)
                {
                    const float ex = s.bx - s.ax, ez = s.bz - s.az, den = dv[0] * ez - dv[1] * ex;
                    if (std::fabs(den) < 1e-9f) continue;
                    const float wx = s.ax - px, wz = s.az - pz;
                    const float tr = (wx * ez - wz * ex) / den, ts = (wx * dv[1] - wz * dv[0]) / den;
                    if (tr > 0.0f && ts >= 0.0f && ts <= 1.0f) ++hits;
                }
                votes += hits & 1;
            }
            if (highY > lowY + 1.0f && (py < lowY - 0.3f || py > highY + 0.3f)) return false;   // (only with a floor and a ceiling)
            return votes >= 3;
        }
        // ---- [aroutdoor] Outdoor mode (PS2X_AR_OUTDOOR=1, AETHER AR window Mode: Outdoor)
        // Outdoors there is no Space Setup room (a yard, a garage, a park), and a room from indoors would put walls where
        // there are none. So the game makes a play area of its own: a square on the Quest's floor (the STAGE space's
        // y = 0, the floor the Quest asked for when its boundary was drawn -- not guessed), in front of the player, with
        // invisible edges and top. They are the fight's walls (the fighters stay inside) but hide nothing: the fighters
        // never leave the area, and a wall hides only what is well behind it ([arocc]). It is NOT the Quest's boundary
        // -- that stays on and is Meta's (start-ar.ps1 never pauses it in this mode). Sized from the fighters (about 5 x
        // their height, 3 to 10 m; PS2X_AR_ZONE_M=<m> sets it), it grows / shrinks with them, and Menu held 3 s moves it
        // in front of the player again (instead of the room scan).
        float outdoorSide(float fighterM)
        {
            static const float s_m = [](){ const char *v = std::getenv("PS2X_AR_ZONE_M"); return v && v[0] ? float(std::atof(v)) : 0.0f; }();
            const float want = s_m > 0.0f ? s_m : 5.0f * fighterM;
            return std::max(3.0f, std::min(10.0f, std::max(want, 5.0f * fighterM)));   // (never smaller than the fighters need)
        }
        void placeOutdoorZone()
        {
            if (!outdoorMode() || !g.viewsValid) return;
            const float hM = arRoomFighterHeightM();
            const float side = outdoorSide(hM), top = std::max(2.5f, std::min(6.0f, 3.0f * hM));
            const bool resized = g.outHave && std::fabs(side - g.outSide) > 0.05f;
            if (g.outHave && !g.outMove && !resized) return;
            if (!g.stageIsFloor)
            {   // LOCAL space: its y = 0 is where the head was, not the ground -- no floor to stand the fight on
                std::fprintf(stderr, "[aroutdoor] no STAGE space from the runtime: the Quest's floor is unknown\n");
                fail("Outdoor mode needs to know where the ground is, and your Quest did not say. In the headset, set up a boundary "
                     "here (Settings > Boundary: Stationary or Roomscale -- confirm the floor when it asks) and press Start again. "
                     "Or choose Mode: Room or Screen.");
            }
            float sg[4][4], g2r[4][4], r2g[4][4], roomToStage[4][4];
            if (g.haveFrozen) std::memcpy(roomToStage, g.frozenRoomToStage, sizeof(roomToStage));
            else { if (!stageFromGame(sg) || !arRoomGameToRoom(g2r)) return; invertAffine(g2r, r2g); mul(sg, r2g, roomToStage); }
            float stageToRoom[4][4] = {};
            for (int c = 0; c < 3; ++c) for (int r = 0; r < 3; ++r) stageToRoom[c][r] = roomToStage[r][c];
            for (int r = 0; r < 3; ++r) stageToRoom[3][r] = -(roomToStage[r][0] * roomToStage[3][0] + roomToStage[r][1] * roomToStage[3][1] + roomToStage[r][2] * roomToStage[3][2]);
            stageToRoom[3][3] = 1;
            const bool moving = !g.outHave || g.outMove;
            if (moving)
            {   // in front of the player: the player 0.5 m inside the near edge, looking along the area
                const XrVector3f &h = g.views[0].pose.position; const XrQuaternionf &q = g.views[0].pose.orientation;
                // the head's forward (-z) flattened onto the floor
                float fx = -(2.0f * (q.x * q.z + q.w * q.y)), fz = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
                const float l = std::sqrt(fx * fx + fz * fz);
                if (l > 0.2f) { fx /= l; fz /= l; } else { fx = g.outF[0]; fz = g.outF[1]; }   // (looking straight down: the last one)
                g.outF[0] = fx; g.outF[1] = fz;
                g.outC[0] = h.x + fx * (side * 0.5f - 0.5f); g.outC[1] = h.z + fz * (side * 0.5f - 0.5f);
            }
            const float fx = g.outF[0], fz = g.outF[1], rx = -fz, rz = fx, a = side * 0.5f;
            const float cx = g.outC[0], cz = g.outC[1];
            // stage-space corners of the floor square (y = 0), and the quads: floor (up), 4 edges (facing in), top (down)
            const float cor[4][2] = { { cx - rx * a - fx * a, cz - rz * a - fz * a }, { cx + rx * a - fx * a, cz + rz * a - fz * a },
                                      { cx + rx * a + fx * a, cz + rz * a + fz * a }, { cx - rx * a + fx * a, cz - rz * a + fz * a } };
            std::vector<float> tris;
            auto quad = [&](const float p[4][3], const float in[3]) {
                // wound counter-clockwise seen from inside the area (the room code's rule): turned round if not
                float e1[3], e2[3], n[3]; for (int k = 0; k < 3; ++k) { e1[k] = p[1][k] - p[0][k]; e2[k] = p[2][k] - p[0][k]; }
                n[0] = e1[1] * e2[2] - e1[2] * e2[1]; n[1] = e1[2] * e2[0] - e1[0] * e2[2]; n[2] = e1[0] * e2[1] - e1[1] * e2[0];
                const bool flip = n[0] * in[0] + n[1] * in[1] + n[2] * in[2] < 0.0f;
                const int ord[6] = { 0, 1, 2, 0, 2, 3 }, rev[6] = { 0, 2, 1, 0, 3, 2 };
                for (int i = 0; i < 6; ++i)
                {
                    const float *v = p[flip ? rev[i] : ord[i]];
                    for (int k = 0; k < 3; ++k) tris.push_back(stageToRoom[0][k] * v[0] + stageToRoom[1][k] * v[1] + stageToRoom[2][k] * v[2] + stageToRoom[3][k]);
                }
            };
            {   const float p[4][3] = { { cor[0][0], 0, cor[0][1] }, { cor[1][0], 0, cor[1][1] }, { cor[2][0], 0, cor[2][1] }, { cor[3][0], 0, cor[3][1] } };
                const float up[3] = { 0, 1, 0 }; quad(p, up); }
            {   const float p[4][3] = { { cor[0][0], top, cor[0][1] }, { cor[1][0], top, cor[1][1] }, { cor[2][0], top, cor[2][1] }, { cor[3][0], top, cor[3][1] } };
                const float dn[3] = { 0, -1, 0 }; quad(p, dn); }
            for (int i = 0; i < 4; ++i)
            {
                const float *u = cor[i], *w = cor[(i + 1) % 4];
                const float p[4][3] = { { u[0], 0, u[1] }, { w[0], 0, w[1] }, { w[0], top, w[1] }, { u[0], top, u[1] } };
                const float in[3] = { cx - (u[0] + w[0]) * 0.5f, 0, cz - (u[1] + w[1]) * 0.5f };
                quad(p, in);
            }
            if (!g.haveFrozen)
            {
                std::memcpy(g.frozenRoomToStage, roomToStage, sizeof(roomToStage)); g.haveFrozen = true;
                std::memcpy(g.liveRoomToStage, roomToStage, sizeof(roomToStage)); std::memcpy(g.roomTarget, roomToStage, sizeof(roomToStage)); g.haveLive = true;
                g.havePend = g.gliding = false; g.nextWatch = 0.0; g.lastTakeT = -1.0; g.reanchorPending = false; g.roomRefs.clear();
            }
            // a new place: the fight is placed anew there (both fighters to their start points); a new size only: built
            // again around the same fight
            if (moving && g.outHave) arRoomReplaceLayout(tris.data(), tris.size() / 9); else arRoomAddLayout(tris.data(), tris.size() / 9);
            arRoomAddFurniture(nullptr, 0);
            std::fprintf(stderr, "[aroutdoor] %s play area: %.1f x %.1f m, %.1f m high, on the Quest's floor, centre stage (%.2f %.2f), facing (%.2f %.2f) -- fighters %.0f cm\n",
                         !g.outHave ? "the" : moving ? "moved the" : "resized the", side, side, top, cx, cz, fx, fz, hM * 100.0f);
            if (!g.outHave)
                status("Outdoor mode: the fight is in a play area in front of you -- the Quest's own boundary stays on. To move it: hold Menu for 3 s where you want it.");
            else if (moving)
                status("Outdoor mode: the play area moved in front of you.");
            g.outHave = true; g.outMove = false; g.outSide = side; g.outH = hM;
            g.layoutStage = 4;
            if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-layout.ready"; if (FILE *fp = std::fopen(f.c_str(), "w")) std::fclose(fp); }
        }
        void processPlanes()
        {
            if (g.layoutStage != 3) return;
            if (!g.roomFinal && g.roomCount > 1 && !g.viewsValid) return;   // (several rooms: decided with a head pose -- not every frame's full log meanwhile)
            if (!g.roomT) return;   // [arhold] every plane is located at the room time (inside Link's anchor cache): none this frame
            ++g.layoutWaitFrames;
            // room -> stage exactly as the view maps it (anchor, frozen, or the fallback frame): the walls then land
            // on the real walls whether or not the scan's anchor was found (22.10.: not found -> no walls at all)
            float sg[4][4], g2r[4][4], r2g[4][4], roomToStage[4][4];
            if (!stageFromGame(sg) || !arRoomGameToRoom(g2r)) return;
            invertAffine(g2r, r2g); mul(sg, r2g, roomToStage);
            // stage -> room: the transpose rotation of a rigid transform
            float stageToRoom[4][4] = {};
            for (int c = 0; c < 3; ++c) for (int r = 0; r < 3; ++r) stageToRoom[c][r] = roomToStage[r][c];
            for (int r = 0; r < 3; ++r) stageToRoom[3][r] = -(roomToStage[r][0] * roomToStage[3][0] + roomToStage[r][1] * roomToStage[3][1] + roomToStage[r][2] * roomToStage[3][2]);
            stageToRoom[3][3] = 1;
            std::vector<float> tris; int ready = 0;
            {   // wait (up to ~10 s) until every plane reports a pose
                int n = 0;
                for (XrSpace s : g.planes)
                {
                    XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
                    if (XR_SUCCEEDED(xrLocateSpace(s, g.stage, g.roomT, &loc)) && (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) ++n;
                }
                if (n < int(g.planes.size()) && g.layoutWaitFrames < 900u) return;
            }
            std::vector<float> furn;   // [arfurn] per box: 4 footprint corners (x, z), bottom, top -- room metres
            for (XrSpace s : g.planes)
            {
                XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
                XrRect2Df box{};
                {   // [arfurn] a furniture box (3D): its 8 corners into the room
                    XrSpaceComponentStatusFB st{ XR_TYPE_SPACE_COMPONENT_STATUS_FB }; XrRect3DfFB b3{};
                    if (g.getBox3D && g.getStatus && XR_SUCCEEDED(g.getStatus(s, XR_SPACE_COMPONENT_TYPE_BOUNDED_3D_FB, &st)) && st.enabled &&
                        XR_SUCCEEDED(g.getBox3D(g.session, s, &b3)) && XR_SUCCEEDED(xrLocateSpace(s, g.stage, g.roomT, &loc)) &&
                        (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
                    {
                        float toStage[4][4], toRoom[4][4]; poseToMat(loc.pose, toStage); mul(stageToRoom, toStage, toRoom);
                        float c[8][3], lo = 1e9f, hi = -1e9f;
                        for (int i = 0; i < 8; ++i)
                        {
                            const float lx = b3.offset.x + ((i & 1) ? b3.extent.width : 0.0f), ly = b3.offset.y + ((i & 2) ? b3.extent.height : 0.0f), lz = b3.offset.z + ((i & 4) ? b3.extent.depth : 0.0f);
                            for (int k = 0; k < 3; ++k) c[i][k] = toRoom[0][k] * lx + toRoom[1][k] * ly + toRoom[2][k] * lz + toRoom[3][k];
                            lo = std::min(lo, c[i][1]); hi = std::max(hi, c[i][1]);
                        }
                        // the footprint: the four corners on the lower side (an upright box: which local axis is up does not matter)
                        int idx[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
                        std::sort(idx, idx + 8, [&](int p, int q) { return c[p][1] < c[q][1]; });
                        float fx[4], fz[4], mx = 0, mz = 0;
                        for (int i = 0; i < 4; ++i) { fx[i] = c[idx[i]][0]; fz[i] = c[idx[i]][2]; mx += fx[i] * 0.25f; mz += fz[i] * 0.25f; }
                        int ord[4] = { 0, 1, 2, 3 };   // around the middle, so the four make a quad
                        std::sort(ord, ord + 4, [&](int p, int q) { return std::atan2(fz[p] - mz, fx[p] - mx) < std::atan2(fz[q] - mz, fx[q] - mx); });
                        for (int i = 0; i < 4; ++i) { furn.push_back(fx[ord[i]]); furn.push_back(fz[ord[i]]); }
                        furn.push_back(lo); furn.push_back(hi);
                        char lab[256] = "?";
                        if (g.getLabels) { XrSemanticLabelsFB sl{ XR_TYPE_SEMANTIC_LABELS_FB }; sl.bufferCapacityInput = sizeof(lab) - 1; sl.buffer = lab; if (XR_SUCCEEDED(g.getLabels(g.session, s, &sl))) lab[std::min<uint32_t>(sl.bufferCountOutput, sizeof(lab) - 1)] = 0; }
                        if (roomLog()) std::fprintf(stderr, "[arfurn]   %s: %.2f x %.2f x %.2f m, %.2f .. %.2f m high, at room (%.2f %.2f)\n", lab, b3.extent.width, b3.extent.height, b3.extent.depth, lo, hi, mx, mz); else std::fprintf(stderr, "[arfurn]   %s\n", lab);
                        // what the box is for the fight's place: 1 a table (first choice), 2 maybe a top to stand on
                        // (chosen when there is no table, only if it is table-high and big enough for both start
                        // points), 0 other / none. Link supplies broad default labels such as DESK, COUCH and OTHER.
                        furn.push_back((std::strstr(lab, "DESK") || std::strstr(lab, "TABLE")) ? 1.0f :
                                       (std::strstr(lab, "BED") || std::strstr(lab, "STORAGE") || std::strstr(lab, "OTHER")) ? 2.0f : 0.0f);
                        continue;   // (its 2D face, if any, is not a wall of the room)
                    }
                }
                if (!XR_SUCCEEDED(xrLocateSpace(s, g.stage, g.roomT, &loc)) ||
                    !(loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) ||
                    !XR_SUCCEEDED(g.getBox2D(g.session, s, &box))) continue;
                ++ready;
                float planeToStage[4][4], planeToRoom[4][4]; poseToMat(loc.pose, planeToStage); mul(stageToRoom, planeToStage, planeToRoom);
                const float x0 = box.offset.x, y0 = box.offset.y, x1 = x0 + box.extent.width, y1 = y0 + box.extent.height;
                const float corner[4][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y1 } };
                float p[4][3];
                for (int i = 0; i < 4; ++i) for (int k = 0; k < 3; ++k) p[i][k] = planeToRoom[0][k] * corner[i][0] + planeToRoom[1][k] * corner[i][1] + planeToRoom[3][k];
                for (int i : { 0, 1, 2, 0, 2, 3 }) for (int k = 0; k < 3; ++k) tris.push_back(p[i][k]);
                if (roomLog()) std::fprintf(stderr, "[arlayout]   plane %.2f x %.2f m at room (%.2f %.2f %.2f), facing (%.2f %.2f %.2f)\n", box.extent.width, box.extent.height,
                             (p[0][0] + p[2][0]) * 0.5f, (p[0][1] + p[2][1]) * 0.5f, (p[0][2] + p[2][2]) * 0.5f, planeToRoom[2][0], planeToRoom[2][1], planeToRoom[2][2]);
            }
            std::fprintf(stderr, "[arlayout] %d of %u room planes placed (%zu triangles) -> into the collision room\n", ready, unsigned(g.planes.size()), tris.size() / 9);
            if (!tris.empty() && !g.roomFinal)
            {   // several rooms: this one only if the player stands in it -- inside its walls' outline (review 31.10.: a
                // box around a room turned against the stage reached ~1.5 m into the room next door). Not in it: the next
                // room; after all of them, the nearest (stage 1). No head pose this frame: decide on the next one.
                if (!g.viewsValid) return;
                const XrVector3f &h = g.views[0].pose.position; float hr[3];
                for (int k = 0; k < 3; ++k) hr[k] = stageToRoom[0][k] * h.x + stageToRoom[1][k] * h.y + stageToRoom[2][k] * h.z + stageToRoom[3][k];
                float dist = 1e9f;
                const bool inside = insideRoom(tris, hr[0], hr[1], hr[2], dist);
                std::fprintf(stderr, "[arlayout] room %u of %u: the player is %s it (%.2f m from its nearest wall)\n", g.roomPick + 1, g.roomCount, inside ? "in" : "NOT in", dist);
                if (!inside)
                {
                    if (dist < g.nearestDist) { g.nearestDist = dist; g.nearestRoom = g.roomsTried.empty() ? XrUuidEXT{} : g.roomsTried.back(); }
                    g.planes.clear(); g.planeUuids.clear(); g.layoutStage = 0; return;
                }
            }
            else if (!tris.empty() && g.roomCount == 1)
            {   // [arwhere] ONE Space Setup room: it was taken without a look (23.11.: the player moved to another place, set
                // up nothing there, and the fight was laid out in the room left behind -- walls and desk where there are
                // none). The headset never scans by itself; the game cannot open Space Setup over Link (no
                // XR_FB_scene_capture), so it says so instead of fitting a room the player is not in (no silent fallback,
                // [arfail]). Outside its walls by more than 1 m only: a doorway or a slightly drifted Space Setup still
                // plays. PS2X_AR_ANY_ROOM=1 takes the room wherever the player is.
                static const bool s_anyRoom = [](){ const char *v = std::getenv("PS2X_AR_ANY_ROOM"); return v && v[0] == '1'; }();
                if (!g.viewsValid) return;   // (no head pose this frame: decided on the next one)
                const XrVector3f &h = g.views[0].pose.position; float hr[3];
                for (int k = 0; k < 3; ++k) hr[k] = stageToRoom[0][k] * h.x + stageToRoom[1][k] * h.y + stageToRoom[2][k] * h.z + stageToRoom[3][k];
                float dist = 1e9f;
                const bool inside = insideRoom(tris, hr[0], hr[1], hr[2], dist);
                std::fprintf(stderr, "[arwhere] the one Space Setup room: the player is %s it (%.2f m from its nearest wall)\n", inside ? "in" : "NOT in", dist);
                if (!inside && dist > 1.0f && !s_anyRoom)
                    fail("You are not in the room your headset has set up (it still holds the place where you played before). "
                         "In the headset: Settings > Physical space > Space setup -- set up the room you are in now (walls, desk / "
                         "table). Then press Start again (or choose Mode: Screen to play without the room).");
            }
            if (tris.empty() && g.layoutTries < 8)
            {   // not one plane located (23.10.: 0 of 10 after a headset restart, the next run all 10): ask again
                ++g.layoutTries; g.planes.clear(); g.planeUuids.clear(); g.layoutStage = 0;
                std::fprintf(stderr, "[arlayout] no plane located yet -- asking for the room again (%d)\n", g.layoutTries);
                // [arroomlost] 27.11.: the Quest kept a saved room it could not find around the player (0 of 10 planes, two
                // runs in a row) and the game went on silently with the flat game screen -- "no fighters in my room".
                // The window says it from the 2nd try; after the last one the game stops and says what to do.
                if (g.layoutTries == 2)
                    status("Your Quest has a saved room but cannot find it around you yet -- look around the room with the lights on. Still nothing? Set up the room you are in: in the headset, Settings > Physical space > Space setup.");
                return;
            }
            if (tris.empty() && needRoom() && !arScreenMode())
            {
                std::fprintf(stderr, "[arfail] the Space Setup room's planes were never located (%d tries)\n", g.layoutTries);
                fail("Your Quest has a saved room, but it cannot find it around you (the room may be from another place, or the headset lost track of it after waking up). "
                     "Look around the room with the lights on and press Start again. If it happens again, set up the room you are in: in the headset, Settings > Physical space > Space setup "
                     "(or turn on Options > Scan the room before each game). Or choose Mode: Screen to play without the room.");
            }
            if (!tris.empty())
            {
                std::memcpy(g.frozenRoomToStage, roomToStage, sizeof(roomToStage)); g.haveFrozen = true; arRoomAddLayout(tris.data(), tris.size() / 9);
                {   // [arroomid] the room's shape in short (room space): another room reads differently here
                    float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };
                    for (size_t i = 0; i + 2 < tris.size(); i += 3)
                        for (int k = 0; k < 3; ++k) { lo[k] = std::min(lo[k], tris[i + k]); hi[k] = std::max(hi[k], tris[i + k]); }
                    std::fprintf(stderr, "[arroomid] room %s shape: %.2f x %.2f m, %.2f m high, %zu triangles, %zu furniture boxes\n",
                                 g.haveRoomInUse ? uuidText(g.roomInUse).c_str() : "(no id)", hi[0] - lo[0], hi[2] - lo[2], hi[1] - lo[1], tris.size() / 9, furn.size() / 11);
                }
                // the furniture after the walls (release review 31.10.): handed over first, a frame could build a room of
                // furniture tops only, and its made-up centre became the arena's for the real room -- the fight in the air
                arRoomAddFurniture(furn.data(), furn.size() / 11); std::fprintf(stderr, "[arfurn] %zu furniture boxes from the Space Setup\n", furn.size() / 11);
                // [aranchor] the room relative to each located Space Setup anchor (same room time as the planes above, so
                // whatever Link adds to a locate cancels): followRoom() watches where they put it ([arhold])
                g.roomRefs.clear();
                for (size_t i = 0; i < g.planes.size(); ++i)
                {
                    const XrSpace s = g.planes[i];
                    XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
                    if (!XR_SUCCEEDED(xrLocateSpace(s, g.stage, g.roomT, &loc)) ||
                        !(loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) || !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) continue;
                    State::RoomRef r{}; r.space = s; if (i < g.planeUuids.size()) r.uuid = g.planeUuids[i];
                    float refToStage[4][4], stageToRef[4][4]; poseToMat(loc.pose, refToStage); invertAffine(refToStage, stageToRef);
                    mul(stageToRef, roomToStage, r.roomToRef);
                    g.roomRefs.push_back(r);
                }
                // [arhold] the applied room starts as read; it changes only by a take-over
                std::memcpy(g.liveRoomToStage, roomToStage, sizeof(roomToStage)); std::memcpy(g.roomTarget, roomToStage, sizeof(roomToStage)); g.haveLive = true;
                g.havePend = g.gliding = false; g.nextWatch = 0.0; g.lastTakeT = -1.0; g.reanchorPending = false;
                std::fprintf(stderr, "[aranchor] the room is held where it was read; %zu Space Setup anchors watch it (it moves only when they agree, steadily, on another place)\n", g.roomRefs.size());
                // the room is read and frozen in stage space: from now on the headset's boundary may go (start-ar.ps1
                // pauses it when this file appears -- paused BEFORE, it kept the room from loading at all, 22.10.)
                if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-layout.ready"; if (FILE *fp = std::fopen(f.c_str(), "w")) std::fclose(fp); }
            }
            g.layoutStage = 4;
        }

        // [arhold] PS2X_AR_ROOMTEST=1 (self-test, never set by start-ar.ps1): 20 s after the room read, what the anchors report
        // is turned about the head -- 10 s of a swing like a head turn's (40 deg at 0.7 Hz), three 30-deg plateaus of 0.4 s,
        // then a lasting 16 deg / 0.25 m step for 6 s, then back. Expect: no take-over for the swing and the plateaus, one for
        // the step, one back (with the go-back warning). Works with the headset lying still.
        void roomTestOffset(double tau, float &yawDeg, float &shiftM)
        {
            yawDeg = 0.0f; shiftM = 0.0f;
            if (tau < 20.0) return;
            const double u = tau - 20.0;
            if (u < 10.0) { yawDeg = float(40.0 * std::sin(2.0 * 3.14159265 * 0.7 * u)); return; }
            if (u < 16.0) { const double v = std::fmod(u - 10.0, 2.0); if (v < 0.4) yawDeg = 30.0f; return; }
            if (u >= 18.0 && u < 24.0) { yawDeg = 16.0f; shiftM = 0.25f; }
        }

        // [arhold] the room's anchors are watched ten times a second; what they report is TAKEN OVER (the applied room glides
        // there in 0.4 s, logged) only when (1) a consensus of them agrees, (2) it differs from the applied room by more than
        // 0.5 deg or 1.5 cm at the arena / the head, (3) it stays the same for 0.5 s, and (4) the head was still meanwhile
        // (turned < 1 deg, moved < 2 cm in the last 0.8 s) -- or the difference is far larger than the head's motion could
        // explain (a real shift: the boundary paused, a recentre, a new session). A head turn can never move the room.
        // Replaces the per-frame following of 28.10. (which shook the room with every head turn, 01.11.).
        void followRoom()
        {
            const double t = steadySec();
            if (g.gliding)
            {
                const float s = float(std::min(1.0, (t - g.glideT0) / 0.4)), w = s * s * (3.0f - 2.0f * s);
                if (s >= 1.0f) { std::memcpy(g.liveRoomToStage, g.roomTarget, sizeof(g.roomTarget)); g.gliding = false; }
                else
                {   // about the arena's centre: rotate by a share of the change there, move the rest in a straight line
                    const XrQuaternionf qs = qslerpFromIdentity(g.glideRot, w), qf = matToQuat(g.glideFrom);
                    float m[4][4]; float r[3][3]; quatToMat(qs, r);
                    float tr[3]; const float f3[3] = { g.glideFrom[3][0] - g.glidePivot[0], g.glideFrom[3][1] - g.glidePivot[1], g.glideFrom[3][2] - g.glidePivot[2] };
                    for (int k = 0; k < 3; ++k) tr[k] = g.glidePivot[k] + w * g.glideRest[k] + r[0][k] * f3[0] + r[1][k] * f3[1] + r[2][k] * f3[2];
                    rigidFrom(qmul(qs, qf), tr, m);
                    std::memcpy(g.liveRoomToStage, m, sizeof(m));
                }
                return;   // (no decision while it glides)
            }
            if (!g.haveFrozen || g.roomRefs.empty() || g.reanchorPending) return;
            if (t < g.nextWatch) return;
            g.nextWatch = t + 0.1;
            static struct { uint32_t reads = 0, still = 0, noCons = 0, moving = 0, taken = 0; float movMaxDeg = 0, movMaxM = 0; double locUsMax = 0; std::vector<float> movDeg; double since = 0, lastStill = 0; } st;
            if (st.since == 0.0) { st.since = t; st.lastStill = t; }
            if (!g.roomT) return;   // no clock this frame: held
            const auto tl0 = std::chrono::steady_clock::now();
            float cand[4][4]; int nIn = 0, nLoc = 0;
            const bool cons = roomCandidate(g.roomT, cand, nIn, nLoc);
            st.locUsMax = std::max(st.locUsMax, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - tl0).count());
            static bool s_lost = false;
            if (!nLoc) { if (!s_lost) { s_lost = true; std::fprintf(stderr, "[aranchor] %s no room anchor locatable -- the room stays where it was\n", stamp()); } return; }
            if (s_lost) { s_lost = false; std::fprintf(stderr, "[aranchor] %s the room's anchors are located again\n", stamp()); }
            ++st.reads;
            if (!cons) { ++st.noCons; g.havePend = false; return; }
            {   // [arhold] PS2X_AR_ROOMTEST
                static const bool s_test = [](){ const char *v = std::getenv("PS2X_AR_ROOMTEST"); return v && v[0] == '1'; }();
                static double s_readAt = 0.0; if (s_readAt == 0.0) s_readAt = t;
                float yaw = 0.0f, sh = 0.0f;
                if (s_test) roomTestOffset(t - s_readAt, yaw, sh);
                if (yaw != 0.0f || sh != 0.0f)
                {   // about the head (else the arena), like Link's head-coupled error; the step also moves sideways
                    float piv[3] = { cand[3][0], cand[3][1], cand[3][2] };
                    if (g.headValid && !g.head.empty()) { piv[0] = g.head.back().p.x; piv[1] = g.head.back().p.y; piv[2] = g.head.back().p.z; }
                    const float a = yaw * 0.01745329f, ca = std::cos(a), sa = std::sin(a);
                    float rot[4][4] = { { ca, 0, -sa, 0 }, { 0, 1, 0, 0 }, { sa, 0, ca, 0 }, { 0, 0, 0, 1 } };   // about stage +y
                    for (int k = 0; k < 3; ++k) rot[3][k] = piv[k] - (rot[0][k] * piv[0] + rot[1][k] * piv[1] + rot[2][k] * piv[2]);
                    rot[3][0] += sh;
                    float o[4][4]; mul(rot, cand, o); std::memcpy(cand, o, sizeof(o));
                }
            }
            const float dA = relAngleDeg(cand, g.roomTarget), dP = pointShift(cand, g.roomTarget);
            float hDeg = 0.0f, hM = 0.0f; const bool seen = headRange(0.8, hDeg, hM);
            const bool still = seen && hDeg <= 1.0f && hM <= 0.02f;
            float arm = 1.5f;   // how far the judged points are from the head (m): the head's turn moves them that much more
            {
                float pA[3], pH[3]; bool haveH; judgePoints(pA, pH, haveH);
                if (haveH) { float a[3]; applyPt(g.roomTarget, pA, a); const XrVector3f &h = g.head.back().p; const float hs[3] = { h.x, h.y, h.z }; arm = std::max(0.3f, dist3(a, hs)); }
            }
            const float headErr = hM + hDeg * 0.01745329f * arm;
            const bool big = seen && (dA >= 3.0f * hDeg + 0.5f || dP >= 3.0f * headErr + 0.02f);
            if (still) { ++st.still; st.lastStill = t; }
            if (dA <= 0.5f && dP <= 0.015f) { g.havePend = false; }   // where it is: nothing to do
            else if (!still && !big)
            {   // what a moving head makes Link report: never applied (counted for the 10-s line)
                ++st.moving; st.movMaxDeg = std::max(st.movMaxDeg, dA); st.movMaxM = std::max(st.movMaxM, dP);
                if (st.movDeg.size() < 4096) st.movDeg.push_back(dA);
                g.havePend = false;
            }
            else
            {
                const float tolDeg = still ? 0.3f : std::max(0.3f, hDeg), tolM = still ? 0.01f : 0.01f + headErr;
                if (!g.havePend || relAngleDeg(cand, g.pend) > tolDeg || pointShift(cand, g.pend) > tolM)
                { std::memcpy(g.pend, cand, sizeof(cand)); g.pendSince = t; g.havePend = true; }
                else if (t - g.pendSince >= 0.5)
                {   // TAKE OVER
                    if (g.lastTakeT >= 0.0 && t - g.lastTakeT < 10.0 && relAngleDeg(cand, g.prevTarget) <= 0.5f && pointShift(cand, g.prevTarget) <= 0.015f)
                        std::fprintf(stderr, "[aranchor] WARNING %s the room went back within %.0f s to where it was -- a reading that was not real was taken over (Link's anchors stale or delayed?)\n", stamp(), t - g.lastTakeT);
                    std::memcpy(g.prevTarget, g.roomTarget, sizeof(g.roomTarget)); g.lastTakeT = t;
                    std::memcpy(g.glideFrom, g.liveRoomToStage, sizeof(g.liveRoomToStage)); std::memcpy(g.roomTarget, cand, sizeof(cand));
                    {   // the glide: about the arena's centre as it is now
                        float pA[3], pH[3]; bool haveH; judgePoints(pA, pH, haveH);
                        float from[3], to[3]; applyPt(g.glideFrom, pA, from); applyPt(g.roomTarget, pA, to);
                        for (int k = 0; k < 3; ++k) { g.glidePivot[k] = from[k]; g.glideRest[k] = to[k] - from[k]; }
                        g.glideRot = qmul(matToQuat(g.roomTarget), qconj(matToQuat(g.glideFrom)));
                    }
                    g.glideT0 = t; g.gliding = true; g.havePend = false; ++st.taken;
                    const auto &f = g.frozenRoomToStage;
                    const float dRead = std::sqrt((cand[3][0] - f[3][0]) * (cand[3][0] - f[3][0]) + (cand[3][1] - f[3][1]) * (cand[3][1] - f[3][1]) + (cand[3][2] - f[3][2]) * (cand[3][2] - f[3][2]));
                    std::fprintf(stderr, "[aranchor] %s the room moved %.1f deg / %.2f m (at the arena and the head) -- taken over (%s, steady %.1f s, %d of %d anchors agree; %.2f m, %.1f deg from where it was read)\n",
                                 stamp(), dA, dP, still ? "head still" : "far more than the head moved", t - g.pendSince, nIn, nLoc, dRead, relAngleDeg(cand, f));
                }
            }
            if (t - st.since >= 10.0)
            {
                float med = 0.0f;
                if (!st.movDeg.empty()) { std::nth_element(st.movDeg.begin(), st.movDeg.begin() + st.movDeg.size() / 2, st.movDeg.end()); med = st.movDeg[st.movDeg.size() / 2]; }
                std::fprintf(stderr, "[aranchor] 10 s: %u readings, head still in %u%%, %u without a consensus; while the head moved they put the room up to %.1f deg / %.2f m off (median %.1f deg) -- not applied; %u taken over; anchors read %.2f s in the past, %d of %zu located, %.0f us\n",
                             st.reads, st.reads ? 100u * st.still / st.reads : 0u, st.noCons, st.movMaxDeg, st.movMaxM, med, st.taken,
                             g.roomT && g.nowXr ? double(g.nowXr - g.roomT) / 1e9 : 0.0, nLoc, g.roomRefs.size(), st.locUsMax);
                if (t - st.lastStill > 30.0 && med > 2.0f)
                    std::fprintf(stderr, "[aranchor] %s the head has not been still for 30 s while the anchors put the room %.1f deg off -- it is held where it was until a calm moment\n", stamp(), med);
                const double keep = st.lastStill;
                st = {}; st.since = t; st.lastStill = keep;
            }
        }

        void pollEvents()
        {
            XrEventDataBuffer ev{ XR_TYPE_EVENT_DATA_BUFFER };
            while (xrPollEvent(g.inst, &ev) == XR_SUCCESS)
            {
                if (ev.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
                {
                    const auto &e = *reinterpret_cast<const XrEventDataSessionStateChanged *>(&ev);
                    g.sstate = e.state;
                    std::fprintf(stderr, "[arxr] session state %d\n", int(e.state));
                    if (e.state == XR_SESSION_STATE_READY)
                    {
                        XrSessionBeginInfo bi{ XR_TYPE_SESSION_BEGIN_INFO }; bi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                        g.running = check(xrBeginSession(g.session, &bi), "xrBeginSession");
                    }
                    else if (e.state == XR_SESSION_STATE_STOPPING) { xrEndSession(g.session); g.running = false; }
                    else if (e.state == XR_SESSION_STATE_EXITING && [](){ const char *v = std::getenv("PS2X_AR_QUIT_ON_EXIT"); return !(v && v[0] == '0'); }())
                    {   // [arquit] EXITING = the player quit in the headset (Quest menu > Quit). The OpenXR spec: the app
                        // "should end its XR experience and not automatically restart it". It used to be taken for a lost
                        // session and recreated 2 s later, so the game could not be left from the headset (log 23.11.: six
                        // times in one session). LOSS_PENDING (Link really dropped) still recreates, below.
                        // PS2X_AR_QUIT_ON_EXIT=0 brings the old behaviour back. Closed like the rescan's exit: session first
                        // (one left open hung in the kernel), then code 0 -- start-ar.ps1 says "the game has ended".
                        std::fprintf(stderr, "[arquit] the headset asked the game to quit (session EXITING) -- leaving\n"); std::fflush(stderr);
                        closeForExit();
                        ps2xHardExit(0);
                    }
                    else if (e.state == XR_SESSION_STATE_EXITING || e.state == XR_SESSION_STATE_LOSS_PENDING) g.running = false;
                }
                else if (ev.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_RESULTS_AVAILABLE_FB)
                {
                    const auto &e = *reinterpret_cast<const XrEventDataSpaceQueryResultsAvailableFB *>(&ev);
                    if (g.reanchorQuery && e.requestId == g.reanchorQuery)
                    {   // [arhold] the room's anchors in the new session: bound again to what they held (first: a request id of the
                        // old session's room read can be the same number)
                        XrSpaceQueryResultsFB res{ XR_TYPE_SPACE_QUERY_RESULTS_FB };
                        size_t found = 0;
                        if (check(g.retrieve(g.session, e.requestId, &res), "xrRetrieveSpaceQueryResultsFB (anchors again, count)") && res.resultCountOutput)
                        {
                            std::vector<XrSpaceQueryResultFB> r(res.resultCountOutput, { });
                            res.resultCapacityInput = uint32_t(r.size()); res.results = r.data();
                            if (check(g.retrieve(g.session, e.requestId, &res), "xrRetrieveSpaceQueryResultsFB (anchors again)"))
                                for (const auto &q : r)
                                    for (auto &ref : g.roomRefs)
                                        if (!ref.space && !std::memcmp(&ref.uuid, &q.uuid, sizeof(q.uuid))) { ref.space = q.space; enableLocatable(q.space); ++found; break; }
                        }
                        if (found)
                        {
                            g.reanchorPending = false; g.nextWatch = 0.0; g.head.clear();
                            std::fprintf(stderr, "[aranchor] %s new session: %zu of %zu room anchors found again -- they put the room back on the real walls (at the first calm moment)\n", stamp(), found, g.roomRefs.size());
                        }
                        ev = { XR_TYPE_EVENT_DATA_BUFFER }; continue;
                    }
                    if (g.roomCheckQuery && e.requestId == g.roomCheckQuery) { roomCheckResults(e.requestId); ev = { XR_TYPE_EVENT_DATA_BUFFER }; continue; }   // [arroomid] (first: an old session's id can repeat)
                    if (g.layoutStage && (e.requestId == g.layoutQuery || e.requestId == g.planeQuery)) { layoutResults(e.requestId); ev = { XR_TYPE_EVENT_DATA_BUFFER }; continue; }
                    if (g.meshStage == 1 && e.requestId == g.meshQuery) { meshResults(e.requestId); ev = { XR_TYPE_EVENT_DATA_BUFFER }; continue; }
                    XrSpaceQueryResultsFB res{ XR_TYPE_SPACE_QUERY_RESULTS_FB };
                    if (check(g.retrieve(g.session, e.requestId, &res), "xrRetrieveSpaceQueryResultsFB (count)") && res.resultCountOutput)
                    {
                        std::vector<XrSpaceQueryResultFB> r(res.resultCountOutput, { });
                        res.resultCapacityInput = uint32_t(r.size()); res.results = r.data();
                        if (check(g.retrieve(g.session, e.requestId, &res), "xrRetrieveSpaceQueryResultsFB") && res.resultCountOutput)
                        {
                            g.anchor = r[0].space;
                            std::fprintf(stderr, "[arxr] scan anchor found (%u result%s)\n", res.resultCountOutput, res.resultCountOutput == 1 ? "" : "s");
                            // a loaded anchor reports a pose only once its LOCATABLE component is on
                            XrSpaceComponentStatusFB st{ XR_TYPE_SPACE_COMPONENT_STATUS_FB };
                            if (g.getStatus && XR_SUCCEEDED(g.getStatus(g.anchor, XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB, &st)) && !st.enabled && !st.changePending && g.setStatus)
                            {
                                XrSpaceComponentStatusSetInfoFB si{ XR_TYPE_SPACE_COMPONENT_STATUS_SET_INFO_FB };
                                si.componentType = XR_SPACE_COMPONENT_TYPE_LOCATABLE_FB; si.enabled = XR_TRUE; si.timeout = XR_INFINITE_DURATION;
                                XrAsyncRequestIdFB rid = 0;
                                if (check(g.setStatus(g.anchor, &si, &rid), "xrSetSpaceComponentStatusFB (locatable)")) std::fprintf(stderr, "[arxr] enabling the anchor's locatable component\n");
                            }
                            else std::fprintf(stderr, "[arxr] anchor locatable component: enabled %d pending %d\n", int(st.enabled), int(st.changePending));
                        }
                    }
                    else std::fprintf(stderr, "[arxr] the headset does not know the scan anchor %s -- rescan the room in Mario Tabletop\n", arRoomAnchor());
                }
                else if (ev.type == XR_TYPE_EVENT_DATA_SPACE_QUERY_COMPLETE_FB)
                {
                    const auto &e = *reinterpret_cast<const XrEventDataSpaceQueryCompleteFB *>(&ev);
                    if (g.reanchorQuery && e.requestId == g.reanchorQuery)
                    {
                        g.reanchorQuery = 0;
                        if (g.reanchorPending)
                        {   // nothing came back: again a few times, then said loudly (the room stays as it was)
                            if (++g.reanchorTries < 5) { std::fprintf(stderr, "[aranchor] new session: the room's anchors did not come (%d) -- asking again\n", int(e.result)); g.reanchorAt = std::chrono::steady_clock::now() + std::chrono::seconds(3); }
                            else
                            {
                                g.reanchorPending = false;
                                std::fprintf(stderr, "[aranchor] %s WARNING new session: the headset did not give the room's anchors back -- the room stays where it was and can sit off the real walls (press Stop, then Start, to read it anew)\n", stamp());
                            }
                        }
                        ev = { XR_TYPE_EVENT_DATA_BUFFER }; continue;
                    }
                    if (g.roomCheckQuery && e.requestId == g.roomCheckQuery)
                    {   // [arroomid] the check ended: no rooms in the answer (the headset still finding itself) -> again a few times
                        g.roomCheckQuery = 0;
                        if (g.roomCheckPending && !g.roomCheckGot)
                        {
                            if (++g.roomCheckTries < 10) { std::fprintf(stderr, "[arroomid] new session: no rooms in the answer yet (%d) -- asking again\n", int(e.result)); g.roomCheckAt = std::chrono::steady_clock::now() + std::chrono::seconds(3); }
                            else { g.roomCheckPending = false; std::fprintf(stderr, "[arroomid] new session: the headset named no rooms -- the room stays as it was read\n"); }
                        }
                        ev = { XR_TYPE_EVENT_DATA_BUFFER }; continue;
                    }
                    if (g.layoutStage == 1 && e.requestId == g.layoutQuery)
                    {   // no room came back (yet): ask again, then give up loudly. [arroomwait] 27.11.: after the headset woke
                        // up it answered "no room" for half a minute and gave its saved room two minutes later (it was still
                        // finding where it is) -- 4 tries 3 s apart ended the start with "No room came from the headset".
                        // Now about 90 s (30 tries), and the window says what is going on after the first miss.
                        if (g.noRoomTries == 0) status("Your Quest is still finding your room -- look around the room for a moment (the game waits for it).");
                        if (++g.noRoomTries < 30) { std::fprintf(stderr, "[arlayout] no Space Setup room in the answer (%d) -- asking again (%d)\n", int(e.result), g.noRoomTries); g.layoutStage = 0; g.layoutRetryAt = std::chrono::steady_clock::now() + std::chrono::seconds(3); }
                        else { std::fprintf(stderr, "[arlayout] the headset reports NO Space Setup room: the scan's gaps stay open (run Space Setup on the Quest)\n"); g.layoutStage = 4; }
                    }
                    else if (e.requestId == g.planeQuery && g.layoutStage == 2)
                    {   // the planes' query ended with no planes delivered: it hung the room read for good (release audit
                        // 31.10.) -- ask for the room again, like the plane-location retry
                        if (++g.layoutTries < 8) { std::fprintf(stderr, "[arlayout] the room's planes did not come (%d) -- asking again\n", int(e.result)); g.planes.clear(); g.planeUuids.clear(); g.layoutStage = 0; g.layoutRetryAt = std::chrono::steady_clock::now() + std::chrono::seconds(3); }
                        else { std::fprintf(stderr, "[arlayout] the room's planes never came\n"); g.layoutStage = 4; }
                    }
                    else if (e.requestId == g.layoutQuery || e.requestId == g.planeQuery) {}
                    else if (e.requestId == g.meshQuery)
                    {   // complete: if no results came first, the headset has no mesh anchor (or Link does not pass it)
                        if (g.meshStage == 1) { std::fprintf(stderr, "[armesh] RESULT: the query found NO anchor with a triangle mesh over Link (%d)\n", int(e.result)); g.meshStage = 3; }
                    }
                    else if (!g.anchor && ++g.queryTries < 5) { std::fprintf(stderr, "[arxr] anchor query complete without a match (%d) -- retrying\n", int(e.result)); g.queried = false; }
                }
                else if (ev.type == XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING)
                {   // [arhold] the runtime moves a reference space (a recentre, a new boundary): logged; the head's stillness
                    // starts over, so the anchors' next calm reading decides (the room is not moved by this event itself)
                    const auto &e = *reinterpret_cast<const XrEventDataReferenceSpaceChangePending *>(&ev);
                    const char *ty = e.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ? "STAGE" : e.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_LOCAL ? "LOCAL" : e.referenceSpaceType == XR_REFERENCE_SPACE_TYPE_VIEW ? "VIEW" : "other";
                    const XrVector3f &p = e.poseInPreviousSpace.position;
                    std::fprintf(stderr, "[arxr] %s the runtime announces a %s space change (pose %s, %.2f m, %.1f deg)\n", stamp(), ty, e.poseValid ? "given" : "not given",
                                 std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z), qangleDeg(e.poseInPreviousSpace.orientation));
                    g.head.clear();
                }
                else if (ev.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
                {   // anything else: each kind once (what Link sends is not documented)
                    static std::vector<int> s_seen;
                    if (std::find(s_seen.begin(), s_seen.end(), int(ev.type)) == s_seen.end()) { s_seen.push_back(int(ev.type)); std::fprintf(stderr, "[arxr] runtime event %d (first of its kind, not used)\n", int(ev.type)); }
                }
                ev = { XR_TYPE_EVENT_DATA_BUFFER };
            }
        }
    }

    namespace
    {
        // [arpad] Pad.cpp's hook: the controllers' pad while the session has focus and the fight's spot is placed
        bool xrPad(int, uint16_t *buttons, uint8_t *lx, uint8_t *ly, uint8_t *rx, uint8_t *ry)
        {
            std::lock_guard<std::mutex> l(g.padMx);
            if (!g.padLive) return false;
            *buttons = g.padButtons; *lx = g.padAxes[0]; *ly = g.padAxes[1]; *rx = g.padAxes[2]; *ry = g.padAxes[3];
            return true;
        }
        // [arplace] Touch controllers through OpenXR actions
        bool attachInput();
        void setupInput()
        {
            if (g.actions) { g.inputOk = attachInput(); return; }   // a new session: the instance's actions, attached again
            XrActionSetCreateInfo ai{ XR_TYPE_ACTION_SET_CREATE_INFO };
            std::strcpy(ai.actionSetName, "arena"); std::strcpy(ai.localizedActionSetName, "Arena");
            if (!check(xrCreateActionSet(g.inst, &ai, &g.actions), "xrCreateActionSet")) return;
            xrStringToPath(g.inst, "/user/hand/left", &g.hand[0]); xrStringToPath(g.inst, "/user/hand/right", &g.hand[1]);
            auto make = [](const char *name, const char *label, XrActionType type, XrAction &out)
            {
                XrActionCreateInfo ci{ XR_TYPE_ACTION_CREATE_INFO };
                std::strcpy(ci.actionName, name); std::strcpy(ci.localizedActionName, label);
                ci.actionType = type; ci.countSubactionPaths = 2; ci.subactionPaths = g.hand;
                return check(xrCreateAction(g.actions, &ci, &out), "xrCreateAction");
            };
            if (!make("aim", "Aim", XR_ACTION_TYPE_POSE_INPUT, g.aAim) || !make("place", "Place the fight", XR_ACTION_TYPE_BOOLEAN_INPUT, g.aSelect) ||
                !make("replace", "Choose the spot again", XR_ACTION_TYPE_BOOLEAN_INPUT, g.aReplace) ||
                !make("grip", "Grip", XR_ACTION_TYPE_BOOLEAN_INPUT, g.aGrip) || !make("stick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, g.aStick)) return;
            {   // the face buttons and the menu button exist on one hand each: no subaction paths
                auto make1 = [](const char *name, const char *label, XrAction &out)
                {
                    XrActionCreateInfo ci{ XR_TYPE_ACTION_CREATE_INFO };
                    std::strcpy(ci.actionName, name); std::strcpy(ci.localizedActionName, label); ci.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
                    return check(xrCreateAction(g.actions, &ci, &out), "xrCreateAction");
                };
                if (!make1("btn_a", "Cross", g.aBtn[0]) || !make1("btn_b", "Circle", g.aBtn[1]) || !make1("btn_x", "Square", g.aBtn[2]) ||
                    !make1("btn_y", "Triangle", g.aBtn[3]) || !make1("btn_menu", "Start", g.aBtn[4])) return;
            }
            struct Bind { XrAction a; const char *path; };
            const Bind binds[] = {
                { g.aAim, "/user/hand/left/input/aim/pose" }, { g.aAim, "/user/hand/right/input/aim/pose" },
                { g.aSelect, "/user/hand/left/input/trigger/value" }, { g.aSelect, "/user/hand/right/input/trigger/value" },
                { g.aReplace, "/user/hand/left/input/thumbstick/click" }, { g.aReplace, "/user/hand/right/input/thumbstick/click" },
                { g.aGrip, "/user/hand/left/input/squeeze/value" }, { g.aGrip, "/user/hand/right/input/squeeze/value" },
                { g.aStick, "/user/hand/left/input/thumbstick" }, { g.aStick, "/user/hand/right/input/thumbstick" },
                { g.aBtn[0], "/user/hand/right/input/a/click" }, { g.aBtn[1], "/user/hand/right/input/b/click" },
                { g.aBtn[2], "/user/hand/left/input/x/click" }, { g.aBtn[3], "/user/hand/left/input/y/click" },
                { g.aBtn[4], "/user/hand/left/input/menu/click" } };
            constexpr int kBinds = int(sizeof(binds) / sizeof(binds[0]));
            XrActionSuggestedBinding b[kBinds];
            for (int i = 0; i < kBinds; ++i) { b[i].action = binds[i].a; xrStringToPath(g.inst, binds[i].path, &b[i].binding); }
            XrInteractionProfileSuggestedBinding sb{ XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
            xrStringToPath(g.inst, "/interaction_profiles/oculus/touch_controller", &sb.interactionProfile);
            sb.countSuggestedBindings = kBinds; sb.suggestedBindings = b;
            if (!check(xrSuggestInteractionProfileBindings(g.inst, &sb), "xrSuggestInteractionProfileBindings")) return;
            g.inputOk = attachInput();
            if (g.inputOk) ps2xExtraPad = &xrPad;   // [arpad] player 1's pad from now on (Pad.cpp asks every pad read)
        }
        // the action set onto the (current) session, and the aim spaces in it
        bool attachInput()
        {
            XrSessionActionSetsAttachInfo at{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO }; at.countActionSets = 1; at.actionSets = &g.actions;
            if (!check(xrAttachSessionActionSets(g.session, &at), "xrAttachSessionActionSets")) return false;
            for (int h = 0; h < 2; ++h)
            {
                XrActionSpaceCreateInfo si{ XR_TYPE_ACTION_SPACE_CREATE_INFO }; si.action = g.aAim; si.subactionPath = g.hand[h]; si.poseInActionSpace.orientation.w = 1;
                if (!check(xrCreateActionSpace(g.session, &si, &g.aimSpace[h]), "xrCreateActionSpace")) return false;
            }
            return true;
        }

        // game -> stage (the inverse of the eye's view; used by eyeVP and to bring the controller ray into game space)
        bool stageFromGame(float out[4][4])
        {
            float gameToRoom[4][4];
            if (!arRoomGameToRoom(gameToRoom)) return false;
            float roomToAnchor[4][4] = {};
            if (arRoomAnchorZUp()) { roomToAnchor[0][0] = 1; roomToAnchor[1][2] = 1; roomToAnchor[2][1] = -1; roomToAnchor[3][3] = 1; }
            else { for (int k = 0; k < 4; ++k) roomToAnchor[k][k] = 1; }
            float roomToStage[4][4];
            if (g.haveLive) std::memcpy(roomToStage, g.liveRoomToStage, sizeof(roomToStage));
            else if (g.haveFrozen) std::memcpy(roomToStage, g.frozenRoomToStage, sizeof(roomToStage));
            else if (g.anchorValid) { float anchorToStage[4][4]; poseToMat(g.anchorPose, anchorToStage); mul(anchorToStage, roomToAnchor, roomToStage); }
            else
            {   // the anchor not located (yet): the room keeps the stage's axes, the arena centre 0.8 m ahead of and 0.5 m
                // below the head at the first frame, so the fight is at least in front of the player
                static float s_t[3]; static bool s_have = false;
                if (!s_have)
                {
                    const XrVector3f &hp = g.views[0].pose.position;
                    s_t[0] = hp.x - gameToRoom[3][0]; s_t[1] = hp.y - 0.5f - gameToRoom[3][1]; s_t[2] = hp.z - 0.8f - gameToRoom[3][2];
                    s_have = true;
                    std::fprintf(stderr, "[arxr] scan anchor not located: the desk is placed 0.8 m ahead, 0.5 m below the head (real walls will NOT line up)\n");
                }
                for (int c = 0; c < 4; ++c) for (int r = 0; r < 4; ++r) roomToStage[c][r] = c == r ? 1.0f : 0.0f;
                roomToStage[3][0] = s_t[0]; roomToStage[3][1] = s_t[1]; roomToStage[3][2] = s_t[2];
            }
            mul(roomToStage, gameToRoom, out);
            return true;
        }
        // inverse of an affine matrix (rotation * uniform scale + translation)
        void invertAffine(const float m[4][4], float o[4][4])
        {
            const float a = m[0][0], b = m[1][0], c = m[2][0], d = m[0][1], e = m[1][1], f = m[2][1], gg = m[0][2], h = m[1][2], i = m[2][2];
            const float det = a * (e * i - f * h) - b * (d * i - f * gg) + c * (d * h - e * gg);
            const float id = det != 0.0f ? 1.0f / det : 0.0f;
            float r[3][3] = { { (e * i - f * h) * id, (c * h - b * i) * id, (b * f - c * e) * id },
                              { (f * gg - d * i) * id, (a * i - c * gg) * id, (c * d - a * f) * id },
                              { (d * h - e * gg) * id, (b * gg - a * h) * id, (a * e - b * d) * id } };   // r[row][col]
            for (int col = 0; col < 3; ++col) for (int row = 0; row < 3; ++row) o[col][row] = r[row][col];
            for (int row = 0; row < 3; ++row) o[3][row] = -(r[row][0] * m[3][0] + r[row][1] * m[3][1] + r[row][2] * m[3][2]);
            o[0][3] = o[1][3] = o[2][3] = 0.0f; o[3][3] = 1.0f;
        }

        void updatePlacement()
        {
            static const bool s_auto = [](){ const char *v = std::getenv("PS2X_AR_AUTOPLACE"); return v && v[0] == '1'; }();
            bool selectNow[2] = {}, replaceNow[2] = {};
            bool aimActive[2] = {};
            if (g.inputOk && g.sstate == XR_SESSION_STATE_FOCUSED)
            {
                XrActiveActionSet as{ g.actions, XR_NULL_PATH };
                XrActionsSyncInfo si{ XR_TYPE_ACTIONS_SYNC_INFO }; si.countActiveActionSets = 1; si.activeActionSets = &as;
                if (XR_SUCCEEDED(xrSyncActions(g.session, &si)))
                {
                    bool grip[2] = {}; float stick[2][2] = {};
                    for (int h = 0; h < 2; ++h)
                    {
                        XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO }; gi.subactionPath = g.hand[h];
                        XrActionStatePose ps{ XR_TYPE_ACTION_STATE_POSE };
                        gi.action = g.aAim;
                        if (XR_SUCCEEDED(xrGetActionStatePose(g.session, &gi, &ps))) aimActive[h] = ps.isActive;
                        XrActionStateBoolean st{ XR_TYPE_ACTION_STATE_BOOLEAN };
                        gi.action = g.aSelect; if (XR_SUCCEEDED(xrGetActionStateBoolean(g.session, &gi, &st)) && st.isActive) selectNow[h] = st.currentState;
                        st = { XR_TYPE_ACTION_STATE_BOOLEAN };
                        gi.action = g.aReplace; if (XR_SUCCEEDED(xrGetActionStateBoolean(g.session, &gi, &st)) && st.isActive) replaceNow[h] = st.currentState;
                        st = { XR_TYPE_ACTION_STATE_BOOLEAN };
                        gi.action = g.aGrip; if (XR_SUCCEEDED(xrGetActionStateBoolean(g.session, &gi, &st)) && st.isActive) grip[h] = st.currentState;
                        XrActionStateVector2f sv{ XR_TYPE_ACTION_STATE_VECTOR2F };
                        gi.action = g.aStick; if (XR_SUCCEEDED(xrGetActionStateVector2f(g.session, &gi, &sv)) && sv.isActive) { stick[h][0] = sv.currentState.x; stick[h][1] = sv.currentState.y; }
                    }
                    bool btn[5] = {};
                    for (int k = 0; k < 5; ++k)
                    {
                        XrActionStateGetInfo gi{ XR_TYPE_ACTION_STATE_GET_INFO }; gi.action = g.aBtn[k];
                        XrActionStateBoolean st{ XR_TYPE_ACTION_STATE_BOOLEAN };
                        if (XR_SUCCEEDED(xrGetActionStateBoolean(g.session, &gi, &st)) && st.isActive) btn[k] = st.currentState;
                    }
                    {   // [arrescan] both grips + both triggers held for 2 s: scan the room anew. The game writes the
                        // flag and leaves with code 43; start-ar.ps1 opens the AETHER Room Scan app on the headset,
                        // waits for the new scan, and starts the game again with it.
                        // a long press (3 s) of the menu button ALONE (left controller): not with a grip held -- grips +
                        // menu is the room <-> screen toggle -- and not the right stick click, which fired it by accident
                        // in fights (release audit 31.10.). start-ar.ps1 then stops and says how to update Space Setup.
                        // [arquit] menu + both triggers for 3 s: quit the game from the headset (code 0: start-ar.ps1 then
                        // says the game has ended). The triggers keep this apart from the rescan below.
                        static auto s_quitSince = std::chrono::steady_clock::time_point{};
                        const bool quitHeld = btn[4] && selectNow[0] && selectNow[1] && !grip[0] && !grip[1];
                        if (!quitHeld) s_quitSince = {};
                        else if (s_quitSince == std::chrono::steady_clock::time_point{}) s_quitSince = std::chrono::steady_clock::now();
                        else if (std::chrono::steady_clock::now() - s_quitSince > std::chrono::seconds(3))
                        {
                            std::fprintf(stderr, "[arquit] QUIT asked (menu + both triggers held): leaving\n"); std::fflush(stderr);
                            closeForExit();   // (the session first, as for the rescan)
                            ps2xHardExit(0);
                        }
                        // [arresize] Menu held + right stick up / down: the fighters one step bigger / smaller along the size list
                        // (20 cm .. 1.8 m, 12 steps -- kSizesCm), applied at once through the room rebuild. One step per push: the stick goes
                        // back to the middle before the next. A Menu hold that resized never becomes the 3 s room rescan below
                        // (that one ends the game) -- only letting go of Menu arms it again.
                        static int s_sizeDir = 0;
                        if (!btn[4]) g.resizedThisHold = false;
                        const int sizeDir = (btn[4] && !grip[0] && !grip[1] && !selectNow[0] && !selectNow[1])
                                                ? (stick[1][1] > 0.7f ? 1 : stick[1][1] < -0.7f ? -1 : 0) : 0;
                        if (sizeDir != 0 && sizeDir != s_sizeDir)
                        {
                            arRoomStepSize(sizeDir); g.resizedThisHold = true;
                            std::fprintf(stderr, "[arresize] headset: Menu + right stick %s\n", sizeDir > 0 ? "up (bigger)" : "down (smaller)");
                        }
                        s_sizeDir = sizeDir;
                        static auto s_since = std::chrono::steady_clock::time_point{};
                        const bool held = btn[4] && !grip[0] && !grip[1] && !selectNow[0] && !selectNow[1] && !g.resizedThisHold && sizeDir == 0;
                        static bool s_moved = false;   // [aroutdoor] one move per hold
                        if (!held) { s_since = {}; s_moved = false; }
                        else if (s_since == std::chrono::steady_clock::time_point{}) s_since = std::chrono::steady_clock::now();
                        else if (outdoorMode() && std::chrono::steady_clock::now() - s_since > std::chrono::seconds(3))
                        {   // [aroutdoor] no room to scan outdoors: the play area moves in front of the player (no restart)
                            if (!s_moved) { s_moved = true; g.outMove = true; std::fprintf(stderr, "[aroutdoor] long press: moving the play area in front of the player\n"); }
                        }
                        else if (std::chrono::steady_clock::now() - s_since > std::chrono::seconds(3))
                        {
                            std::fprintf(stderr, "[arrescan] RESCAN asked (long press): leaving for the room scan\n"); std::fflush(stderr);
                            // the session must go first: a process that leaves with it open hangs in the kernel
                            // (unkillable; it happened here on 22.10., the stale instance kept Link's session)
                            closeForExit();   // (not shutdown(): its GPU wait inside this frame never returned)
                            // the flag only now: start-ar.ps1 kills the game 8 s after it appears (review 31.10.)
                            if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-rescan.flag"; if (FILE *fp = std::fopen(f.c_str(), "w")) std::fclose(fp); }
                            // [artile] started from the headset's tile there is no start script to take over: it is started
                            // here (hidden) with -ScanNow -- it opens the AETHER Room Scan on the headset, brings Link back when
                            // the scan is done and starts the game again with the new room. A room change from the headset alone
                            // (27.11.: "move the game around -- another room").
                            if (!ps2xLauncherAlive())
                                if (const char *xd = ps2xExeDirC())
                                {
                                    const std::string cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" +
                                                            std::string(xd) + "\\..\\..\\ar\\start-ar.ps1\" -ScanNow";
                                    const bool ok = ps2xRunHidden(cmd.c_str());
                                    std::fprintf(stderr, "[artile] no start script: %s it for the room scan (%s)\n", ok ? "started" : "could NOT start", cmd.c_str()); std::fflush(stderr);
                                }
                            ps2xHardExit(43);
                        }
                    }
                    {   // [arstick] in a fight the left stick is relative to the PLAYER'S head, not to the game's camera
                        // (which sits behind the player's fighter): the stick vector is turned by the angle between the
                        // game camera's forward and the head's forward in game space, both horizontal. The camera's
                        // forward sign is settled with the fighters (the camera looks from player 1 towards player 2).
                        // [arblast] NOT while the left grip (L2) is held: L2 + a direction is a command -- Blast 1, Blast 2,
                        // the Ultimate (L2 + down + triangle) -- that the game reads off the stick as on the pad, never a
                        // move. Turned by the head, "down" seen from the side of the arena reached the game as left or
                        // right, and L2 + triangle alone is Blast 2 (Goku: the Kamehameha instead of the Spirit Bomb).
                        // ... and while the left grip is held, the RIGHT stick gives that direction too (when the left one
                        // rests): on a Quest controller the left stick and Y are under the same thumb, so L2 + down + triangle
                        // could not be pressed with one hand -- now it is left grip + right stick down + Y. The right stick
                        // itself still reaches the game unchanged.
                        if (grip[0] && stick[0][0] * stick[0][0] + stick[0][1] * stick[0][1] < 0.09f && stick[1][0] * stick[1][0] + stick[1][1] * stick[1][1] >= 0.25f)
                        { stick[0][0] = stick[1][0]; stick[0][1] = stick[1][1]; }
                        float fc[3], rc[3], p1[3], p2[3];
                        if (arFightActive() && !grip[0] && arcamScreenAxes(fc, rc) && arRoomFighterPos(0, p1) && arRoomFighterPos(1, p2) && (stick[0][0] != 0.0f || stick[0][1] != 0.0f))
                        {
                            const float dx = p2[0] - p1[0], dz = p2[2] - p1[2];
                            if (fc[0] * dx + fc[2] * dz < 0.0f) { fc[0] = -fc[0]; fc[2] = -fc[2]; }
                            float sg[4][4], gs[4][4];
                            if (stageFromGame(sg))
                            {
                                invertAffine(sg, gs);
                                const XrPosef &hp = g.views[0].pose; float r[3][3]; quatToMat(hp.orientation, r);
                                const float ds[3] = { -r[2][0], -r[2][1], -r[2][2] };   // the head's -z in stage space
                                float fh[3] = { gs[0][0] * ds[0] + gs[1][0] * ds[1] + gs[2][0] * ds[2], 0.0f, gs[0][2] * ds[0] + gs[1][2] * ds[1] + gs[2][2] * ds[2] };
                                const float lh = std::sqrt(fh[0] * fh[0] + fh[2] * fh[2]);
                                if (lh > 1e-4f)
                                {
                                    fh[0] /= lh; fh[2] /= lh;
                                    // the camera's handedness: the rotation that takes its forward to its right, applied to the head's forward
                                    const float c = fc[0] * rc[0] + fc[2] * rc[2], s = fc[0] * rc[2] - fc[2] * rc[0];
                                    const float rh[2] = { c * fh[0] - s * fh[2], s * fh[0] + c * fh[2] };
                                    // wanted direction in game space = stick in the head's frame; back into the camera's frame
                                    const float dxw = stick[0][1] * fh[0] + stick[0][0] * rh[0], dzw = stick[0][1] * fh[2] + stick[0][0] * rh[1];
                                    stick[0][0] = dxw * rc[0] + dzw * rc[2];
                                    stick[0][1] = dxw * fc[0] + dzw * fc[2];
                                }
                            }
                        }
                    }
                    // PS2 pad, active-low: SELECT 0, L3 1, R3 2, START 3, UP 4, RIGHT 5, DOWN 6, LEFT 7, L2 8, R2 9,
                    // L1 10, R1 11, TRIANGLE 12, CIRCLE 13, CROSS 14, SQUARE 15. A/B/X/Y = cross/circle/square/triangle,
                    // triggers = L1/R1, grips = L2/R2, sticks = analog sticks (left also as d-pad when pushed far, for
                    // the menus), stick clicks = L3/R3, menu = START.
                    {   // [arscreen] both grips held + the menu button: room <-> screen. With both grips held the menu button
                        // is ours, not START (it would pause the game)
                        static bool s_comboWas = false;
                        const bool both = grip[0] && grip[1], combo = both && btn[4];
                        if (combo && !s_comboWas)
                        {
                            const bool on = !g_arScreen.load(); g_arScreen.store(on);
                            std::fprintf(stderr, "[arscreen] %s\n", on ? "screen mode: the whole game on the floating screen" : "room mode again");
                        }
                        s_comboWas = combo;
                        if (both) btn[4] = false;
                    }
                    uint16_t pressed = 0;
                    auto set = [&](bool on, int bit) { if (on) pressed |= uint16_t(1u << bit); };
                    set(replaceNow[0], 1); set(replaceNow[1], 2);
                    {   // [arresize] START from the Menu button, kept back while Menu might be the size control (Menu + right
                        // stick): pressed on a menu or the character select START could confirm or start the match. A tap
                        // still gives START (a short pulse when it is let go); held, START comes after 0.2 s -- unless the
                        // stick resized in that time, then the game gets no START for that hold. A pause in a fight works
                        // as before (0.2 s later at most).
                        static bool s_menuWas = false, s_pending = false, s_startOn = false;
                        static std::chrono::steady_clock::time_point s_down{}, s_pulseUntil{};
                        const auto tn = std::chrono::steady_clock::now();
                        if (btn[4] && !s_menuWas) { s_down = tn; s_pending = true; s_startOn = false; }
                        if (btn[4] && s_pending)
                        {
                            if (g.resizedThisHold) s_pending = false;   // a resize in this hold: no START
                            else if (tn - s_down >= std::chrono::milliseconds(200)) { s_pending = false; s_startOn = true; }
                        }
                        if (!btn[4] && s_menuWas)
                        {
                            if (s_pending) s_pulseUntil = tn + std::chrono::milliseconds(150);   // a tap: START once
                            s_pending = false; s_startOn = false;
                        }
                        s_menuWas = btn[4];
                        set((btn[4] && s_startOn) || tn < s_pulseUntil, 3);
                    }
                    // [arpadfight] a fight runs -- in EVERY mode. arFightActive() is the room's question (the fighters in the
                    // room) and says no on the screen, and the pad asked it: in screen mode a fight got the menus' stick, a
                    // D-pad that pulses after half a second (110 of every 280 ms) and no analog axes. The fighter moved in
                    // jerks, and L2 + down + triangle mostly arrived without its "down" -- Blast 2 instead of the Ultimate
                    // (Manuel, 14.11., screen mode: "only the Kamehameha"). The result word ([arover]) tells a fight
                    // in every mode; the room additionally needs its two fighters.
                    const bool inFight = arRoomFightLive() && (arScreenMode() || arRoomFighterCount() >= 2u);
                    {   // [armenu] The left stick drives menus as discrete D-pad input. Keep one direction until the
                        // stick returns through its dead band, so diagonal hand movement cannot alternate menu axes.
                        // [armenudrift] 27.11.: the character select's names kept changing by themselves. A Quest stick under
                        // a resting thumb (or a little drift) sat past the old 0.5 / 0.3 marks often enough to step the
                        // cursor. Menus now want a firm push (0.6 to start, 0.35 to keep it) and repeat only after 0.6 s;
                        // the fight keeps its own analog stick, untouched.
                        static int s_dir = -1; static std::chrono::steady_clock::time_point s_since{};
                        const float x = stick[0][0], y = stick[0][1], ax = std::fabs(x), ay = std::fabs(y);
                        const float enter = inFight ? 0.5f : 0.6f, keep = inFight ? 0.3f : 0.35f;
                        const int strong = std::max(ax, ay) >= enter ? (ay >= ax ? (y > 0.0f ? 4 : 6) : (x > 0.0f ? 5 : 7)) : -1;
                        int want = -1;
                        if (s_dir >= 0)
                        {
                            const bool vert = s_dir == 4 || s_dir == 6;
                            const float along = vert ? (s_dir == 4 ? y : -y) : (s_dir == 5 ? x : -x);   // in the held direction
                            if (along >= keep) want = s_dir;
                            else if (strong >= 0 && strong != s_dir) want = strong;
                        }
                        else want = strong;
                        const auto now = std::chrono::steady_clock::now();
                        if (want != s_dir)
                        {
                            s_dir = want; s_since = now;
                            // what the menus get from the stick (rate-limited): a cursor that moves by itself shows here
                            static int s_logged = 0;
                            if (!inFight && s_dir >= 0 && s_logged < 400)
                            {
                                ++s_logged;
                                std::fprintf(stderr, "[armenupad] menu %s from the left stick (%.2f %.2f)\n",
                                             s_dir == 4 ? "UP" : s_dir == 6 ? "DOWN" : s_dir == 5 ? "RIGHT" : "LEFT", x, y);
                            }
                        }
                        if (s_dir >= 0)
                        {
                            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - s_since).count();
                            set(inFight || ms < 600 || (ms - 600) % 280 < 110, s_dir);
                        }
                    }
                    // [arplace] a trigger pull that sets the fight's spot is ours, not L1 / R1: pulled while aiming at a
                    // place the ray accepts, it stays away from the game until it is let go (1.0.16: a spot set during
                    // the boot reached the game as R1 and the quick start hung before the opening movie)
                    static bool s_trigOurs[2] = { false, false };
                    for (int h = 0; h < 2; ++h)
                    {
                        if (!selectNow[h]) s_trigOurs[h] = false;
                        else if (!g.selectWas[h] && g.placing && g.hitValid) s_trigOurs[h] = true;
                    }
                    set(grip[0], 8); set(grip[1], 9); set(selectNow[0] && !s_trigOurs[0], 10); set(selectNow[1] && !s_trigOurs[1], 11);
                    set(btn[3], 12); set(btn[1], 13); set(btn[0], 14); set(btn[2], 15);
                    // [armenudrift] a dead zone: a resting thumb / a little drift reads as the middle (the PS2 pad's own
                    // sticks rest at 128); past it the full range is kept, so a fight's movement feels the same
                    auto axis = [](float v) {
                        const float a = std::fabs(v), dz = 0.15f;
                        const float s = a <= dz ? 0.0f : std::copysign((a - dz) / (1.0f - dz), v);
                        return uint8_t(std::clamp(128.0f + s * 127.0f, 0.0f, 255.0f));
                    };
                    // [arresize] Menu held + the right stick is the size control: the game does not get that stick then
                    const bool sizeCombo = btn[4] && !grip[0] && !grip[1];
                    std::lock_guard<std::mutex> l(g.padMx);
                    {   // the first 40 changes of what is pressed (to see the controller reach the game)
                        static uint16_t s_last = 0; static int s_n = 0;
                        if (pressed != s_last) { s_last = pressed; if (pressed && s_n++ < 40) std::fprintf(stderr, "[arpad] pressed 0x%04x (stick L %.2f %.2f)\n", pressed, stick[0][0], stick[0][1]); }
                    }
                    g.padButtons = uint16_t(~pressed);
                    g.padAxes[0] = axis(inFight ? stick[0][0] : 0.0f); g.padAxes[1] = axis(inFight ? -stick[0][1] : 0.0f);
                    g.padAxes[2] = axis(sizeCombo ? 0.0f : stick[1][0]); g.padAxes[3] = axis(sizeCombo ? 0.0f : -stick[1][1]);
                    g.padLive = true;   // the pad is never blocked by the placement (22.10.: it locked the menus)
                }
            }
            else { std::lock_guard<std::mutex> l(g.padMx); g.padLive = false; }
            bool selectEdge = false;
            // choose the spot again: a SHORT right-stick click (released within 1 s) while no fight runs (in the
            // fight that click is R3; a long press is the room rescan), or both sticks pressed in
            static auto s_r3Down = std::chrono::steady_clock::time_point{};
            bool replaceEdge = replaceNow[0] && replaceNow[1] && !(g.replaceWas[0] && g.replaceWas[1]);
            if (replaceNow[1] && !g.replaceWas[1]) s_r3Down = std::chrono::steady_clock::now();
            if (!replaceNow[1] && g.replaceWas[1] && s_r3Down != std::chrono::steady_clock::time_point{} &&
                std::chrono::steady_clock::now() - s_r3Down < std::chrono::seconds(1) && !arFightActive()) replaceEdge = true;
            for (int h = 0; h < 2; ++h)
            {
                if (selectNow[h] && !g.selectWas[h]) { selectEdge = true; g.activeHand = h; }
                g.selectWas[h] = selectNow[h]; g.replaceWas[h] = replaceNow[h];
            }
            // the aiming that is on from the start ends when the first fight begins on the automatic spot: the trigger is
            // also L1 / R1, and a player who never aimed moved the arena mid-round with them (review 01.11.). Choosing
            // again (both sticks in) still works in a fight.
            static bool s_fromStart = true;
            if (replaceEdge) s_fromStart = false;
            if (g.placing && s_fromStart && arFightActive())
            {
                g.placing = false; g.rayValid = g.hitValid = false; s_fromStart = false;
                std::fprintf(stderr, "[arplace] the fight began on the automatic spot -- aiming ends (both sticks in: choose again)\n");
            }
            if (!g.placing)
            {
                if (replaceEdge) { g.placing = true; std::fprintf(stderr, "[arplace] choosing the spot again\n"); }
                else { g.rayValid = g.hitValid = false; return; }
            }
            // No gaze fallback in normal play: without an active controller pose there is no placement pointer.
            XrPosef pose{}; bool have = false;
            const bool gaze = s_auto;
            if (s_auto)
            {
                pose = g.views[0].pose;
                const XrVector3f &a = g.views[0].pose.position, &b = g.views[1].pose.position;
                pose.position = { (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f, (a.z + b.z) * 0.5f };
                have = true;
            }
            else if (g.inputOk && g.sstate == XR_SESSION_STATE_FOCUSED)
                for (int k = 0; k < 2 && !have; ++k)
                {
                    const int h = k == 0 ? g.activeHand : 1 - g.activeHand;
                    if (!aimActive[h]) continue;
                    XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
                    if (XR_SUCCEEDED(xrLocateSpace(g.aimSpace[h], g.stage, g.frame.predictedDisplayTime, &loc)) &&
                        (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) &&
                        (loc.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT))
                    { pose = loc.pose; have = true; if (h != g.activeHand) g.activeHand = h; }
                }
            if (!have)
            {
                g.rayValid = g.hitValid = g.hitFloor = false;
                return;
            }
            float sg[4][4], gs[4][4];
            if (!stageFromGame(sg)) { g.rayValid = g.hitValid = false; return; }
            invertAffine(sg, gs);
            float r[3][3]; quatToMat(pose.orientation, r);
            const float ps[3] = { pose.position.x, pose.position.y, pose.position.z }, ds[3] = { -r[2][0], -r[2][1], -r[2][2] };   // -z forward
            for (int k = 0; k < 3; ++k)
            {
                g.rayO[k] = gs[0][k] * ps[0] + gs[1][k] * ps[1] + gs[2][k] * ps[2] + gs[3][k];
                g.rayD[k] = gs[0][k] * ds[0] + gs[1][k] * ds[1] + gs[2][k] * ds[2];
            }
            const float l = std::sqrt(g.rayD[0] * g.rayD[0] + g.rayD[1] * g.rayD[1] + g.rayD[2] * g.rayD[2]);   // = scale (units per m)
            if (!(l > 0.0f)) return;
            for (float &v : g.rayD) v /= l;
            int fl = 0;
            g.rayValid = true;
            g.hitValid = arRoomRaycast(g.rayO, g.rayD, 8.0f * l, g.hit, &fl);
            g.hitFloor = g.hitValid && fl;
            if (g.hitValid && !fl)
            {   // a cable, an edge, scan noise: the standable surface straight below the hit counts (21.10.: almost every
                // spot on the desk was refused). Start 2 cm back along the ray, look down up to 1.5 m (game down = +y).
                const float o2[3] = { g.hit[0] - g.rayD[0] * 0.02f * l, g.hit[1] - g.rayD[1] * 0.02f * l, g.hit[2] - g.rayD[2] * 0.02f * l };
                const float down[3] = { 0.0f, 1.0f, 0.0f };
                float h2[3]; int f2 = 0;
                if (arRoomRaycast(o2, down, 1.5f * l, h2, &f2) && f2) { std::memcpy(g.hit, h2, sizeof(h2)); g.hitFloor = true; }
            }
            // the room must be on the real walls before a spot counts: until the Space Setup room is read and the scan
            // fitted to it, the anchor alone can be tens of centimetres off (21.10.: 0.65 m after a headset restart)
            // ... but never for longer than 8 s of a focused session: with the guardian paused the room layout never
            // came (22.10.) and nothing could be placed at all
            static auto s_focusSince = std::chrono::steady_clock::time_point{};
            if (g.sstate != XR_SESSION_STATE_FOCUSED) s_focusSince = {};
            else if (s_focusSince == std::chrono::steady_clock::time_point{}) s_focusSince = std::chrono::steady_clock::now();
            const bool waitedEnough = s_focusSince != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() - s_focusSince > std::chrono::seconds(8);
            {   // PS2X_AR_TESTPICK=<s> (headset self-test only): <s> seconds into the focused session, one pick of the arena
                // centre as it is (game origin) -- the room rebuild a trigger pull starts, with nobody at the controller
                static const float s_testPick = [](){ const char *v = std::getenv("PS2X_AR_TESTPICK"); return v && v[0] ? float(std::atof(v)) : 0.0f; }();
                static bool s_testDone = false;
                if (s_testPick > 0.0f && !s_testDone && s_focusSince != std::chrono::steady_clock::time_point{} &&
                    std::chrono::duration<float>(std::chrono::steady_clock::now() - s_focusSince).count() > s_testPick)
                {
                    s_testDone = true;
                    const float origin[3] = { 0.0f, 0.0f, 0.0f };
                    arRoomRequestCentre(origin);
                    g.placing = false; g.rayValid = g.hitValid = false; s_fromStart = false;
                    std::fprintf(stderr, "[arplace] test pick (PS2X_AR_TESTPICK): the arena centre as it is\n");
                    return;
                }
            }
            // [arportal] the portal's cut only on the located room: without the Space Setup walls the world had no bounds
            // and the portal came out far too big -- no stand-in frame for it
            const bool roomSettled = arRoomPortalMode() ? g.haveFrozen : (g.haveFrozen || g.layoutStage == 4 || !g.haveScene || waitedEnough);
            if (!roomSettled) g.hitFloor = false;
            {
                static uint32_t s_n = 0;
                if (s_n++ % 600u == 0u)
                    std::fprintf(stderr, "[arplace] aiming (%s): %s at game (%.1f %.1f %.1f)\n", gaze ? "head gaze" : "controller",
                                 !g.hitValid ? "no surface" : g.hitFloor ? "floor/table" : "wall", g.hit[0], g.hit[1], g.hit[2]);
            }
            g.rayLen = g.hitValid ? std::sqrt((g.hit[0] - g.rayO[0]) * (g.hit[0] - g.rayO[0]) + (g.hit[1] - g.rayO[1]) * (g.hit[1] - g.rayO[1]) + (g.hit[2] - g.rayO[2]) * (g.hit[2] - g.rayO[2])) : 2.0f * l;
            // (PS2X_AR_AUTOPLACE=1 in the portal mode: the gaze's floor hit is taken as soon as there is one -- a test aid,
            //  also without a located anchor)
            const bool confirm = s_auto ? (g.anchorValid || arRoomPortalMode()) : selectEdge;
            if (confirm && g.hitFloor)
            {
                if (arRoomPortalMode()) arRoomRequestPortal(g.hit, g.rayD);   // [arportal] the trigger picks the cut, not the fight's centre
                else arRoomRequestCentre(g.hit);
                g.placing = false; g.rayValid = g.hitValid = false; s_fromStart = false;
                std::fprintf(stderr, "[arplace] %s chosen (%s): game (%.1f %.1f %.1f)\n", arRoomPortalMode() ? "portal cut" : "spawn point", gaze ? "head gaze" : g.activeHand ? "right controller" : "left controller", g.hit[0], g.hit[1], g.hit[2]);
            }
            else if (confirm && selectEdge)
                std::fprintf(stderr, roomSettled ? "[arplace] not a floor or table there -- point at a flat surface\n"
                                                 : "[arplace] the room is still being lined up with the Space Setup walls -- a moment\n");
        }
    }

    size_t placementGeometry(float *xyz, size_t maxVerts, float rgba[4])
    {
        if (!g.placing || !g.rayValid) return 0;
        float s = 59.0f; { float m[4][4]; if (arRoomGameToRoom(m)) s = 1.0f / std::fabs(m[1][1]); }
        size_t n = 0;
        auto put = [&](float x, float y, float z) { if (n < maxVerts) { xyz[n * 3] = x; xyz[n * 3 + 1] = y; xyz[n * 3 + 2] = z; ++n; } };
        // One closed ray body avoids the two offset silhouettes of crossed billboards in the headset.
        const float *o = g.rayO, *d = g.rayD;
        float u[3] = { -d[2], 0.0f, d[0] }; { float l = std::sqrt(u[0] * u[0] + u[2] * u[2]); if (l < 1e-4f) { u[0] = 1; u[2] = 0; l = 1; } u[0] /= l; u[2] /= l; }
        const float v[3] = { d[1] * u[2] - d[2] * u[1], d[2] * u[0] - d[0] * u[2], d[0] * u[1] - d[1] * u[0] };
        const float r = 0.0015f * s, t0 = 0.05f * s, t1 = g.rayLen;
        float base[6][3], tip[6][3];
        for (int i = 0; i < 6; ++i)
        {
            const float a = 6.2831853f * i / 6.0f;
            for (int k = 0; k < 3; ++k)
            {
                const float radial = std::cos(a) * u[k] + std::sin(a) * v[k];
                base[i][k] = o[k] + d[k] * t0 + radial * r;
                tip[i][k] = o[k] + d[k] * t1 + radial * r;
            }
        }
        for (int i = 0; i < 6; ++i)
        {
            const int j = (i + 1) % 6;
            put(base[i][0], base[i][1], base[i][2]); put(base[j][0], base[j][1], base[j][2]); put(tip[j][0], tip[j][1], tip[j][2]);
            put(base[i][0], base[i][1], base[i][2]); put(tip[j][0], tip[j][1], tip[j][2]); put(tip[i][0], tip[i][1], tip[i][2]);
        }
        if (g.hitValid && arRoomPortalMode())
        {   // [arportal] the cut as a doorway outline: a line on the floor across the ray (3 m), two posts and a lintel at
            // 2.2 m -- the plane the room is split at, the world opens behind it (away from the player)
            float t[3] = { -d[2], 0.0f, d[0] }; { const float l = std::sqrt(t[0] * t[0] + t[2] * t[2]); if (l < 1e-4f) { t[0] = 1; t[2] = 0; } else { t[0] /= l; t[2] /= l; } }
            const float *h = g.hit; const float half = 1.5f * s, top = -2.2f * s, lift = -0.003f * s, wl = 0.006f * s;   // game up = -y
            auto bar = [&](const float a[3], const float b[3])
            {   // two crossed thin quads from a to b
                float dd[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }; const float l = std::sqrt(dd[0] * dd[0] + dd[1] * dd[1] + dd[2] * dd[2]); if (l < 1e-6f) return;
                for (float &x : dd) x /= l;
                float e1[3] = { -dd[2], 0.0f, dd[0] }; { float m = std::sqrt(e1[0] * e1[0] + e1[2] * e1[2]); if (m < 1e-4f) { e1[0] = 1; e1[1] = 0; e1[2] = 0; m = 1; } e1[0] /= m; e1[2] /= m; }
                const float e2[3] = { dd[1] * e1[2] - dd[2] * e1[1], dd[2] * e1[0] - dd[0] * e1[2], dd[0] * e1[1] - dd[1] * e1[0] };
                for (const float *ax : { static_cast<const float *>(e1), e2 })
                {
                    put(a[0] - ax[0] * wl, a[1] - ax[1] * wl, a[2] - ax[2] * wl); put(a[0] + ax[0] * wl, a[1] + ax[1] * wl, a[2] + ax[2] * wl); put(b[0] + ax[0] * wl, b[1] + ax[1] * wl, b[2] + ax[2] * wl);
                    put(a[0] - ax[0] * wl, a[1] - ax[1] * wl, a[2] - ax[2] * wl); put(b[0] + ax[0] * wl, b[1] + ax[1] * wl, b[2] + ax[2] * wl); put(b[0] - ax[0] * wl, b[1] - ax[1] * wl, b[2] - ax[2] * wl);
                }
            };
            const float l0[3] = { h[0] - t[0] * half, h[1] + lift, h[2] - t[2] * half }, l1[3] = { h[0] + t[0] * half, h[1] + lift, h[2] + t[2] * half };
            const float u0[3] = { l0[0], h[1] + top, l0[2] }, u1[3] = { l1[0], h[1] + top, l1[2] };
            bar(l0, l1); bar(l0, u0); bar(l1, u1); bar(u0, u1);
            // an arrow on the floor into the world: which side opens
            const float dn[3] = { d[0], 0.0f, d[2] }; const float dl = std::sqrt(dn[0] * dn[0] + dn[2] * dn[2]);
            if (dl > 1e-4f)
            {
                const float f[3] = { dn[0] / dl, 0.0f, dn[2] / dl };
                const float a0[3] = { h[0] - f[0] * 0.25f * s, h[1] + lift, h[2] - f[2] * 0.25f * s }, a1[3] = { h[0] + f[0] * 0.35f * s, h[1] + lift, h[2] + f[2] * 0.35f * s };
                const float w0[3] = { a1[0] - f[0] * 0.15f * s - t[0] * 0.12f * s, h[1] + lift, a1[2] - f[2] * 0.15f * s - t[2] * 0.12f * s };
                const float w1[3] = { a1[0] - f[0] * 0.15f * s + t[0] * 0.12f * s, h[1] + lift, a1[2] - f[2] * 0.15f * s + t[2] * 0.12f * s };
                bar(a0, a1); bar(a1, w0); bar(a1, w1);
            }
        }
        else if (g.hitValid)
        {   // a flat ring on the surface (5-7 cm), lifted 2 mm so it does not z-fight the real table
            const float r0 = 0.05f * s, r1 = 0.07f * s, lift = -0.002f * s;   // game up = -y
            constexpr int kSeg = 32;
            for (int i = 0; i < kSeg; ++i)
            {
                const float a0 = 6.2831853f * i / kSeg, a1 = 6.2831853f * (i + 1) / kSeg;
                const float c0 = std::cos(a0), s0 = std::sin(a0), c1 = std::cos(a1), s1 = std::sin(a1);
                const float *h = g.hit; const float y = h[1] + lift;
                put(h[0] + c0 * r0, y, h[2] + s0 * r0); put(h[0] + c0 * r1, y, h[2] + s0 * r1); put(h[0] + c1 * r1, y, h[2] + s1 * r1);
                put(h[0] + c0 * r0, y, h[2] + s0 * r0); put(h[0] + c1 * r1, y, h[2] + s1 * r1); put(h[0] + c1 * r0, y, h[2] + s1 * r0);
            }
        }
        // cyan = a spot the fighters can stand on, red = a wall or nothing
        if (g.hitFloor) { rgba[0] = 0.2f; rgba[1] = 0.9f; rgba[2] = 1.0f; rgba[3] = 0.9f; }
        else { rgba[0] = 1.0f; rgba[1] = 0.25f; rgba[2] = 0.2f; rgba[3] = 0.8f; }
        return n;
    }

    void shutdown()
    {
        if (!g.inst) return;
        std::fprintf(stderr, "[arxr] shutting the headset session down\n"); std::fflush(stderr);
        g.ok = false;
        // [arexit] The GPU wait on a thread with a time limit, then the session closed the way closeForExit() closes it:
        // the window closed (Stop in the AETHER AR window) can end run() inside a frame, a command buffer open, and
        // Granite's wait_idle then waits on itself forever (21.10.). The game hung right here, Stop killed it after 4 s with
        // the session still open, and that left an unkillable process holding ~1 GB and the headset's Link session (15.11.,
        // after every headset test).
        if (g.dev) { if (!within(3, []() { g.dev->wait_idle(); })) std::fprintf(stderr, "[arxr] the GPU did not go idle in 3 s -- the session is closed all the same\n"); }
        closeForExit();
        g.session = XR_NULL_HANDLE; g.inst = XR_NULL_HANDLE;
        std::fprintf(stderr, "[arxr] headset session closed\n"); std::fflush(stderr);
    }

    // [arfail] No silent fallback (the owner's rule; release audit 31.10.: without the headset or the room the game ran
    // on in the PC window or on the floating screen, and nothing said why). What the player has to do goes, as one
    // sentence, to <exeDir>/ar-error.txt -- start-ar.ps1 and the AETHER AR window show it --, the session closes and the
    // game ends with code 44. While it waits for the headset, <exeDir>/ar-status.txt says so.
    namespace msg
    {
        // (the PC app is "Meta Horizon Link" today -- formerly Meta Quest Link; its settings keep the old toggle names)
        const char *kRuntime = "The PC's OpenXR runtime is not Meta Quest Link. Open the Meta Horizon Link app on the PC (formerly Meta Quest Link): Settings > General > OpenXR Runtime > set Meta Quest Link as active. Then press Start again.";
        const char *kNoRuntime = "No OpenXR runtime on this PC. Install the Meta Horizon Link app (meta.com/quest/setup), set it as the OpenXR runtime (Settings > General), then press Start again.";
        const char *kNoHeadset = "The headset did not connect. Put it on, start Link in it (Quick Settings > Link, or Air Link), then press Start again. (Waiting with the headset on? Turn on the light -- the headset cannot track in the dark.)";
        const char *kNoPassthrough = "Link does not pass the headset's camera view (passthrough) to the PC. In the Meta Horizon Link app on the PC: Settings > Beta > turn on 'Developer runtime features' and 'Passthrough over Meta Quest Link'. Then press Start again.";
        const char *kNoScene = "Link does not pass your room to the PC. In the Meta Horizon Link app on the PC: Settings > Beta > turn on 'Developer runtime features' and 'Spatial data over Meta Quest Link'. Then press Start again.";
        const char *kNoRoom = "No room came from the headset. In the headset: Settings > Physical space > Space setup -- set up this room (walls, desk / table, couch). In the Meta Horizon Link app on the PC: Settings > Beta > 'Spatial data over Meta Quest Link' must be on. Then press Start again (or choose Mode: Screen to play without the room).";
        const char *kLinkClock = "The Meta Horizon Link app on this PC lacks a function the game needs (the PC clock for the headset's room). Update the Meta Horizon Link app, check that it is the active OpenXR runtime (Settings > General), then press Start again.";
        const char *kLink = "Link did not give the game a headset session. Turn Link off and on in the headset (or restart the headset and the Meta Horizon Link app on the PC), then press Start again.";
        const char *kRenderer = "The game could not start its graphics on the graphics card Link uses. Update your graphics driver, restart the Meta Horizon Link app on the PC, then press Start again. If it happens again, press Report a problem in the AETHER AR window and email the ZIP it saves on your desktop to contact@aether-xr.com.";
    }
    void status(const char *m)
    {
        std::fprintf(stderr, "[arstatus] %s\n", m); std::fflush(stderr);
        if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-status.txt"; if (FILE *fp = std::fopen(f.c_str(), "w")) { std::fputs(m, fp); std::fclose(fp); } }
    }
    [[noreturn]] void fail(const char *m)
    {
        std::fprintf(stderr, "[arfail] %s\n", m); std::fflush(stderr);
        if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-error.txt"; if (FILE *fp = std::fopen(f.c_str(), "w")) { std::fputs(m, fp); std::fclose(fp); } }
        // the session must close before the process goes (one left open hung in the kernel, 20.10.) -- on its own thread
        // with a time limit, and without the GPU wait shutdown() does (inside a frame it waited on itself, 21.10.)
        closeForExit();
#if defined(_WIN32)
        // no start script that shows the text (started from the Link app library via ar.env, or its window was closed):
        // the game shows it itself (release review 31.10.). AETHER_AR_LAUNCHER = the start script's process id.
        const bool launcherAlive = [](){
            const char *v = std::getenv("AETHER_AR_LAUNCHER"); const unsigned long pid = v ? std::strtoul(v, nullptr, 10) : 0ul;
            if (!pid) return false;
            void *h = OpenProcess(0x00100000ul /*SYNCHRONIZE*/, 0, pid); if (!h) return false;
            const bool alive = WaitForSingleObject(h, 0) == 0x102ul /*WAIT_TIMEOUT*/; CloseHandle(h); return alive;
        }();
        if (!launcherAlive) MessageBoxA(nullptr, m, "AETHER AR", 0x30u /*MB_ICONWARNING*/ | 0x40000u /*MB_TOPMOST*/ | 0x10000u /*MB_SETFOREGROUND*/);
#endif
        ps2xHardExit(44);
    }
    // the room is needed: room mode at the start (not the screen mode) and no detailed scan named
    bool needRoom()
    {
        static const bool s = [](){
            const char *sc = std::getenv("PS2X_AR_SCREEN"); if (sc && sc[0] == '1') return false;
            const char *scan = std::getenv("PS2X_AR_SCAN"); return !(scan && scan[0] && std::strcmp(scan, "none") != 0);
        }();
        return s;
    }

    // [arfail] the native renderer could not start on the runtime's GPU: without it the headset gets no picture and the
    // captured frames pile up unread (60 MB/s until the process ran out of memory, crash test 10.11.) -- so the game ends
    // with the reason instead
    [[noreturn]] void failRenderer(const char *why)
    {
        std::fprintf(stderr, "[arxr] native renderer unavailable: %s\n", why ? why : "?");
        fail(msg::kRenderer);
    }

    bool wanted() { static const bool s = [](){ const char *v = std::getenv("PS2X_AR_XR"); return v && v[0] == '1'; }(); return s; }

    bool preVulkan()
    {
        if (g.tried) return g.ok;
        g.tried = true;
        if (!wanted()) return false;
        // an earlier run's [arfail] text goes: a start from the Link app library has no start script to clear it, and
        // the AETHER AR window showed a long-fixed problem (review 31.10.)
        if (const char *xd = ps2xExeDirC()) std::remove((std::string(xd) + "/ar-error.txt").c_str());
        std::vector<XrExtensionProperties> props;
        auto has = [&](const char *e) { for (const auto &p : props) if (!std::strcmp(p.extensionName, e)) return true; return false; };
        auto readExtensions = [&]()
        {
            uint32_t n = 0;
            if (!XR_SUCCEEDED(xrEnumerateInstanceExtensionProperties(nullptr, 0, &n, nullptr)) || n == 0) fail(msg::kNoRuntime);   // [arfail]
            props.assign(n, XrExtensionProperties{ XR_TYPE_EXTENSION_PROPERTIES });
            xrEnumerateInstanceExtensionProperties(nullptr, n, &n, props.data());
            props.resize(n);
            g.havePassthrough = has(XR_FB_PASSTHROUGH_EXTENSION_NAME);
            g.haveQuery = has(XR_FB_SPATIAL_ENTITY_EXTENSION_NAME) && has(XR_FB_SPATIAL_ENTITY_QUERY_EXTENSION_NAME);
            g.haveScene = g.haveQuery && has(XR_FB_SCENE_EXTENSION_NAME);
            g.haveMesh = g.haveScene && has(XR_META_SPATIAL_ENTITY_MESH_EXTENSION_NAME);
        };
        readExtensions();
        if (!has(XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME)) { std::fprintf(stderr, "[arxr] the OpenXR runtime has no Vulkan (is Meta Quest Link the active runtime?)\n"); fail(msg::kRuntime); }
        if (!g.havePassthrough || (needRoom() && !g.haveScene))
        {   // [arlinkwait] Link offers passthrough and the room only while a headset is connected (probe 27.11.: 36 extensions
            // without the headset, 91 with it). Started before Link had the headset, the game took the short list for
            // "passthrough is off in the Link settings" and stopped with that advice (23.11. and 24.11.). So: wait for the
            // headset on a bare instance (Vulkan only -- an instance's extensions are fixed when it is made), give Link a
            // few seconds to add the rest, and only then decide. The real instance is made below with the full list.
            std::fprintf(stderr, "[arlinkwait] the runtime offers %zu extensions, passthrough %s, room %s: waiting for Link to connect the headset\n",
                         props.size(), g.havePassthrough ? "yes" : "no", g.haveScene ? "yes" : "no");
            const char *vkOnly = XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME;
            XrInstanceCreateInfo pci{ XR_TYPE_INSTANCE_CREATE_INFO };
            std::strcpy(pci.applicationInfo.applicationName, "AETHER AR");
            std::strcpy(pci.applicationInfo.engineName, "BT3-Recomp");
            pci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
            pci.enabledExtensionCount = 1; pci.enabledExtensionNames = &vkOnly;
            XrInstance probe = XR_NULL_HANDLE;
            if (!check(xrCreateInstance(&pci, &probe), "xrCreateInstance (waiting for the headset)")) fail(msg::kNoRuntime);
            XrSystemGetInfo psi{ XR_TYPE_SYSTEM_GET_INFO }; psi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            XrSystemId psys = XR_NULL_SYSTEM_ID;
            const auto t0 = std::chrono::steady_clock::now(); bool said = false;
            for (;;)
            {
                const XrResult r = xrGetSystem(probe, &psi, &psys);
                if (XR_SUCCEEDED(r)) break;
                if (r != XR_ERROR_FORM_FACTOR_UNAVAILABLE || std::chrono::steady_clock::now() - t0 > std::chrono::minutes(5))
                {
                    check(r, "xrGetSystem (waiting for the headset)");
                    within(6, [probe]() { xrDestroyInstance(probe); });
                    fail(msg::kNoHeadset);
                }
                if (!said) { said = true; status("Waiting for the headset: put it on and start Link in it (Quick Settings > Link, or Air Link). Still waiting with the headset on? Turn on the light -- the headset cannot track in the dark."); }
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            within(6, [probe]() { xrDestroyInstance(probe); });
            // the headset is there: Link adds passthrough and the room within moments of it
            for (int i = 0; i < 20 && (!g.havePassthrough || (needRoom() && !g.haveScene)); ++i)
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                readExtensions();
            }
            std::fprintf(stderr, "[arlinkwait] headset connected after %.0f s: %zu extensions, passthrough %s, room %s\n",
                         std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), props.size(),
                         g.havePassthrough ? "yes" : "no", g.haveScene ? "yes" : "no");
            if (said) status("The headset is there -- starting.");
        }
        std::vector<const char *> ext{ XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME };
        if (g.havePassthrough) ext.push_back(XR_FB_PASSTHROUGH_EXTENSION_NAME);
        if (g.haveQuery) { ext.push_back(XR_FB_SPATIAL_ENTITY_EXTENSION_NAME); ext.push_back(XR_FB_SPATIAL_ENTITY_QUERY_EXTENSION_NAME); if (has(XR_FB_SPATIAL_ENTITY_STORAGE_EXTENSION_NAME)) ext.push_back(XR_FB_SPATIAL_ENTITY_STORAGE_EXTENSION_NAME); }
        if (g.haveScene) ext.push_back(XR_FB_SCENE_EXTENSION_NAME);
        if (g.haveScene && has(XR_FB_SPATIAL_ENTITY_CONTAINER_EXTENSION_NAME)) ext.push_back(XR_FB_SPATIAL_ENTITY_CONTAINER_EXTENSION_NAME);   // [arfurn]
        if (g.haveMesh) ext.push_back(XR_META_SPATIAL_ENTITY_MESH_EXTENSION_NAME);
        // [arhold] the PC clock in XrTime: the room's anchors are located at a time Link has them for (now minus a margin),
        // the head's stillness at now. Required -- without it the room shakes with every head turn (01.11.); no fallback.
        if (!has("XR_KHR_win32_convert_performance_counter_time")) { std::fprintf(stderr, "[arxr] the OpenXR runtime has no XR_KHR_win32_convert_performance_counter_time\n"); fail(msg::kLinkClock); }
        ext.push_back("XR_KHR_win32_convert_performance_counter_time");
        {   // [armesh] which room-mesh extensions this runtime (Link) offers at all
            std::string m;
            for (const auto &p : props) if (std::strstr(p.extensionName, "mesh") || std::strstr(p.extensionName, "scene")) { m += ' '; m += p.extensionName; }
            std::fprintf(stderr, "[armesh] runtime offers:%s\n", m.empty() ? " (no mesh / scene extension)" : m.c_str());
        }
        XrInstanceCreateInfo ci{ XR_TYPE_INSTANCE_CREATE_INFO };
        std::strcpy(ci.applicationInfo.applicationName, "AETHER AR");
        std::strcpy(ci.applicationInfo.engineName, "BT3-Recomp");
        ci.applicationInfo.apiVersion = XR_MAKE_VERSION(1, 0, 34);
        ci.enabledExtensionCount = uint32_t(ext.size()); ci.enabledExtensionNames = ext.data();
        if (!check(xrCreateInstance(&ci, &g.inst), "xrCreateInstance")) fail(msg::kNoRuntime);
        {   // [arfail] the runtime must be Meta's (another one -- SteamVR, Virtual Desktop -- has no passthrough, no room)
            XrInstanceProperties ip{ XR_TYPE_INSTANCE_PROPERTIES }; xrGetInstanceProperties(g.inst, &ip);
            if (!std::strstr(ip.runtimeName, "Oculus") && !std::strstr(ip.runtimeName, "Meta")) { std::fprintf(stderr, "[arxr] runtime '%s'\n", ip.runtimeName); fail(msg::kRuntime); }
            if (!g.havePassthrough) fail(msg::kNoPassthrough);
            if (needRoom() && !g.haveScene) fail(msg::kNoScene);
        }
        XrSystemGetInfo si{ XR_TYPE_SYSTEM_GET_INFO }; si.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        {   // [arfail] no headset yet (Link not started, headset asleep): wait for it with a visible status, 5 minutes
            const auto t0 = std::chrono::steady_clock::now(); bool said = false;
            for (;;)
            {
                const XrResult r = xrGetSystem(g.inst, &si, &g.system);
                if (XR_SUCCEEDED(r)) break;
                if (r != XR_ERROR_FORM_FACTOR_UNAVAILABLE || std::chrono::steady_clock::now() - t0 > std::chrono::minutes(5)) { check(r, "xrGetSystem"); fail(msg::kNoHeadset); }
                if (!said) { said = true; status("Waiting for the headset: put it on and start Link in it (Quick Settings > Link, or Air Link). Still waiting with the headset on? Turn on the light -- the headset cannot track in the dark."); }
                std::this_thread::sleep_for(std::chrono::seconds(1));
            }
            if (said) status("The headset is there -- starting.");
        }
        if (!load("xrGetVulkanGraphicsRequirements2KHR", g.getReq) || !load("xrCreateVulkanInstanceKHR", g.createInst) ||
            !load("xrGetVulkanGraphicsDevice2KHR", g.getGpu) || !load("xrCreateVulkanDeviceKHR", g.createDev))
        { std::fprintf(stderr, "[arxr] XR_KHR_vulkan_enable2 entry points missing\n"); fail(msg::kLink); }   // [arfail] (it ran on in the PC window)
        if (!load("xrConvertWin32PerformanceCounterToTimeKHR", g.qpcToTime)) { std::fprintf(stderr, "[arxr] xrConvertWin32PerformanceCounterToTimeKHR missing\n"); fail(msg::kLinkClock); }
        if (g.havePassthrough && !(load("xrCreatePassthroughFB", g.ptCreate) && load("xrCreatePassthroughLayerFB", g.ptLayerCreate) && load("xrPassthroughStartFB", g.ptStart) && load("xrPassthroughLayerResumeFB", g.ptResume))) g.havePassthrough = false;
        if (g.haveQuery && !(load("xrQuerySpacesFB", g.querySpaces) && load("xrRetrieveSpaceQueryResultsFB", g.retrieve))) g.haveQuery = false;
        if (g.haveQuery) { load("xrSetSpaceComponentStatusFB", g.setStatus); load("xrGetSpaceComponentStatusFB", g.getStatus); }
        if (g.haveScene && !(load("xrGetSpaceRoomLayoutFB", g.getRoomLayout) && load("xrGetSpaceBoundingBox2DFB", g.getBox2D))) g.haveScene = false;
        if (g.haveMesh && !load("xrGetSpaceTriangleMeshMETA", g.getTriMesh)) g.haveMesh = false;
        if (g.haveScene) { load("xrGetSpaceContainerFB", g.getContainer); load("xrGetSpaceBoundingBox3DFB", g.getBox3D); load("xrGetSpaceSemanticLabelsFB", g.getLabels); }
        // [arfail] the extensions were there, but their functions did not load: the same answer as no extension (release
        // review 31.10.: the room read then never started, and room mode ran on without a room and without a word)
        if (!g.haveQuery) g.haveScene = false;
        if (!g.havePassthrough) fail(msg::kNoPassthrough);
        if (needRoom() && !g.haveScene) fail(msg::kNoScene);
        std::fprintf(stderr, "[arfurn] Space Setup objects: container %s, 3D boxes %s, labels %s\n", g.getContainer ? "yes" : "no", g.getBox3D ? "yes" : "no", g.getLabels ? "yes" : "no");
        std::fprintf(stderr, "[armesh] room mesh extension %s\n", g.haveMesh ? "enabled" : "NOT available");
        XrGraphicsRequirementsVulkan2KHR req{ XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR };
        check(g.getReq(g.inst, g.system, &req), "xrGetVulkanGraphicsRequirements2KHR");
        XrInstanceProperties ip{ XR_TYPE_INSTANCE_PROPERTIES }; xrGetInstanceProperties(g.inst, &ip);
        std::fprintf(stderr, "[arxr] OpenXR runtime %s %u.%u.%u: passthrough %s, anchor query %s, room layout %s\n", ip.runtimeName,
                     XR_VERSION_MAJOR(ip.runtimeVersion), XR_VERSION_MINOR(ip.runtimeVersion), XR_VERSION_PATCH(ip.runtimeVersion),
                     g.havePassthrough ? "yes" : "NO", g.haveQuery ? "yes" : "NO", g.haveScene ? "yes" : "NO");
        g.ok = true;
        return true;
    }

    Vulkan::InstanceFactory *instanceFactory() { return g.ok ? &g_instFactory : nullptr; }

    VkPhysicalDevice physicalDevice(VkInstance inst)
    {
        XrVulkanGraphicsDeviceGetInfoKHR gi{ XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR }; gi.systemId = g.system; gi.vulkanInstance = inst;
        VkPhysicalDevice gpu = VK_NULL_HANDLE;
        if (!check(g.getGpu(g.inst, &gi, &gpu), "xrGetVulkanGraphicsDevice2KHR")) return VK_NULL_HANDLE;
        g.gpu = gpu;
        return gpu;
    }

    VkDevice createDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info)
    {
        XrVulkanDeviceCreateInfoKHR ci{ XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR };
        ci.systemId = g.system; ci.pfnGetInstanceProcAddr = Vulkan::Context::get_instance_proc_addr();
        ci.vulkanPhysicalDevice = gpu; ci.vulkanCreateInfo = info;
        VkDevice dev = VK_NULL_HANDLE; VkResult vr = VK_SUCCESS;
        if (!check(g.createDev(g.inst, &ci, &dev, &vr), "xrCreateVulkanDeviceKHR") || vr != VK_SUCCESS)
        { std::fprintf(stderr, "[arxr] the runtime's Vulkan device failed (VkResult %d)\n", int(vr)); return VK_NULL_HANDLE; }
        g.vkDev = dev;
        return dev;
    }

    // the session and everything that belongs to it (spaces, swapchains, passthrough); also used to start over
    bool createSessionObjects()
    {
        Vulkan::Device &dev = *g.dev;
        XrGraphicsBindingVulkan2KHR gb{ XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR };
        gb.instance = g.vkInst; gb.physicalDevice = g.gpu; gb.device = g.vkDev;
        gb.queueFamilyIndex = dev.get_queue_info().family_indices[Vulkan::QUEUE_INDEX_GRAPHICS]; gb.queueIndex = 0;
        XrSessionCreateInfo sci{ XR_TYPE_SESSION_CREATE_INFO }; sci.next = &gb; sci.systemId = g.system;
        g.lastCreate = xrCreateSession(g.inst, &sci, &g.session);
        if (!check(g.lastCreate, "xrCreateSession")) { g.session = XR_NULL_HANDLE; return false; }
        XrReferenceSpaceCreateInfo rs{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE; rs.poseInReferenceSpace.orientation.w = 1;
        g.stageIsFloor = XR_SUCCEEDED(xrCreateReferenceSpace(g.session, &rs, &g.stage));
        if (!g.stageIsFloor)
        { rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; if (!check(xrCreateReferenceSpace(g.session, &rs, &g.stage), "xrCreateReferenceSpace")) return false; }
        {   // [arhold] the head (VIEW space): its real pose at the PC's now tells whether it is still
            XrReferenceSpaceCreateInfo vs{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO }; vs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW; vs.poseInReferenceSpace.orientation.w = 1;
            if (!check(xrCreateReferenceSpace(g.session, &vs, &g.viewSpace), "xrCreateReferenceSpace (view)")) g.viewSpace = XR_NULL_HANDLE;
        }
        uint32_t nv = 2;
        if (!check(xrEnumerateViewConfigurationViews(g.inst, g.system, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &nv, g.cfg), "xrEnumerateViewConfigurationViews")) return false;
        uint32_t nf = 0; xrEnumerateSwapchainFormats(g.session, 0, &nf, nullptr);
        std::vector<int64_t> fm(nf); xrEnumerateSwapchainFormats(g.session, nf, &nf, fm.data());
        // sRGB storage, written through a UNORM view: the game's colours are display-referred bytes already
        int64_t fmt = 0; VkFormat view = VK_FORMAT_UNDEFINED;
        for (int64_t want : { int64_t(VK_FORMAT_R8G8B8A8_SRGB), int64_t(VK_FORMAT_B8G8R8A8_SRGB) })
            if (std::find(fm.begin(), fm.end(), want) != fm.end()) { fmt = want; break; }
        if (!fmt) { std::fprintf(stderr, "[arxr] no 8-bit sRGB swapchain format\n"); return false; }
        view = fmt == VK_FORMAT_R8G8B8A8_SRGB ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;
        g.scFormat = fmt; g.scView = view;
        for (int e = 0; e < 2; ++e)
        {
            g.w[e] = g.cfg[e].recommendedImageRectWidth; g.h[e] = g.cfg[e].recommendedImageRectHeight;
            XrSwapchainCreateInfo ci{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
            ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
            ci.format = fmt; ci.sampleCount = 1; ci.width = g.w[e]; ci.height = g.h[e]; ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
            if (!check(xrCreateSwapchain(g.session, &ci, &g.sc[e]), "xrCreateSwapchain")) return false;
            uint32_t ni = 0; xrEnumerateSwapchainImages(g.sc[e], 0, &ni, nullptr);
            std::vector<XrSwapchainImageVulkan2KHR> im(ni, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
            xrEnumerateSwapchainImages(g.sc[e], ni, &ni, reinterpret_cast<XrSwapchainImageBaseHeader *>(im.data()));
            for (const auto &i : im)
            {
                // wrap_image makes no view (the swapchain path builds its own): one UNORM view per image, made here
                Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::render_target(g.w[e], g.h[e], VkFormat(fmt));
                info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
                info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                info.misc |= Vulkan::IMAGE_MISC_MUTABLE_SRGB_BIT;
                g.img[e].push_back(dev.wrap_image(info, i.image));
                Vulkan::ImageViewCreateInfo vi; vi.image = g.img[e].back().get(); vi.format = view; vi.view_type = VK_IMAGE_VIEW_TYPE_2D; vi.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                g.views_[e].push_back(dev.create_image_view(vi));
            }
        }
        if (g.havePassthrough)
        {
            XrPassthroughCreateInfoFB pc{ XR_TYPE_PASSTHROUGH_CREATE_INFO_FB }; pc.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB;
            XrPassthroughLayerCreateInfoFB lc{ XR_TYPE_PASSTHROUGH_LAYER_CREATE_INFO_FB };
            if (check(g.ptCreate(g.session, &pc, &g.passthrough), "xrCreatePassthroughFB"))
            {
                lc.passthrough = g.passthrough; lc.flags = XR_PASSTHROUGH_IS_RUNNING_AT_CREATION_BIT_FB; lc.purpose = XR_PASSTHROUGH_LAYER_PURPOSE_RECONSTRUCTION_FB;
                if (!check(g.ptLayerCreate(g.session, &lc, &g.ptLayer), "xrCreatePassthroughLayerFB")) g.ptLayer = XR_NULL_HANDLE;
                else
                {   // full camera opacity, set explicitly like the Cyberpunk portal (21.10.: without it the room stayed black over Link)
                    PFN_xrPassthroughLayerSetStyleFB setStyle = nullptr;
                    if (load("xrPassthroughLayerSetStyleFB", setStyle))
                    { XrPassthroughStyleFB st{ XR_TYPE_PASSTHROUGH_STYLE_FB }; st.textureOpacityFactor = 1.0f; check(setStyle(g.ptLayer, &st), "xrPassthroughLayerSetStyleFB"); }
                }
            }
        }
        setupInput();
        std::fprintf(stderr, "[arxr] session up: %ux%u per eye, swapchain format %lld, passthrough %s, controllers %s\n", g.w[0], g.h[0], (long long)fmt, g.ptLayer ? "on" : "OFF", g.inputOk ? "on" : "OFF");
        return true;
    }

    // [arxr] Start over with a new session. Over Link a session that was stopped (headset in standby, taken off) was
    // not always handed back: it stayed IDLE with the headset on and the player saw black (21.10., three times).
    // A new session is what a restart of the game did, and that always came up. Destroying the session frees its
    // children (spaces, swapchains, passthrough); the Granite wrappers of the swapchain images go first.
    void recreateSession()
    {
        std::fprintf(stderr, "[arxr] the headset session did not come back (state %d) -- starting a new one\n", int(g.sstate));
        // the GPU idle through the raw device: Granite's wait_idle() inside the renderer's frame (a command buffer is
        // open) waited on itself and hung the game (21.10.); the wrappers below defer their own destruction
        std::fprintf(stderr, "[arxr]   recreate: GPU idle\n"); std::fflush(stderr);
        if (g.dev && g.vkDev) { g.dev->external_queue_lock(); g.dev->get_device_table().vkDeviceWaitIdle(g.dev->get_device()); g.dev->external_queue_unlock(); }
        std::fprintf(stderr, "[arxr]   recreate: dropping the swapchain wrappers\n"); std::fflush(stderr);
        g.menuViews.clear(); g.menuImg.clear(); g.menuSc = XR_NULL_HANDLE; g.menuW = g.menuH = 0; g.menuLastShown = 0; g.menuHasImage = false;
        for (int e = 0; e < 2; ++e) { g.views_[e].clear(); g.img[e].clear(); g.sc[e] = XR_NULL_HANDLE; }
        if (g.running) xrEndSession(g.session);
        std::fprintf(stderr, "[arxr]   recreate: destroying the session\n"); std::fflush(stderr);
        {   // xrDestroySession never returned over Link (21.10., twice) and froze the whole game: it runs on its own
            // thread with a 6 s watchdog. If it does not come back, the process restarts itself (flag file +
            // exit code 42; start-ar.ps1 starts it again, and the fast boot makes that short).
            const XrSession old = g.session;
            auto done = std::make_shared<std::atomic<bool>>(false);
            std::thread([old, done]() { xrDestroySession(old); done->store(true); }).detach();
            const auto t0 = std::chrono::steady_clock::now();
            while (!done->load() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(6)) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            if (!done->load())
            {
                std::fprintf(stderr, "[arxr] RESTART: the runtime hangs in xrDestroySession -- the game restarts itself\n"); std::fflush(stderr);
                if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-restart.flag"; if (FILE *fp = std::fopen(f.c_str(), "w")) std::fclose(fp); }
                ps2xRestartArranged();   // [artile] started from the tile: a new copy of itself
                ps2xHardExit(42);
            }
        }
        std::fprintf(stderr, "[arxr]   recreate: session destroyed, making a new one\n"); std::fflush(stderr);
        g.session = XR_NULL_HANDLE; g.stage = XR_NULL_HANDLE; g.passthrough = XR_NULL_HANDLE; g.ptLayer = XR_NULL_HANDLE;
        g.aimSpace[0] = g.aimSpace[1] = XR_NULL_HANDLE; g.anchor = XR_NULL_HANDLE; g.planes.clear(); g.planeUuids.clear();
        // the old session's spaces are gone. [arhold] The room stays as it was applied (the target, not a glide's middle)
        // until the new session finds its anchors again by their ids (each keeps where the room is relative to it, which
        // does not depend on the session) -- a new session can come with a new stage (Link re-centres it), and then the
        // anchors' first calm reading puts the room back on the real walls
        g.viewSpace = XR_NULL_HANDLE; g.head.clear(); g.headValid = false; g.gliding = false; g.havePend = false;
        if (g.haveLive)
        {
            std::memcpy(g.frozenRoomToStage, g.roomTarget, sizeof(g.roomTarget)); std::memcpy(g.liveRoomToStage, g.roomTarget, sizeof(g.roomTarget));
            for (auto &r : g.roomRefs) r.space = XR_NULL_HANDLE;
            g.reanchorPending = !g.roomRefs.empty(); g.reanchorQuery = 0; g.reanchorTries = 0; g.reanchorAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        }
        else g.roomRefs.clear();
        // [arroomid] a room in use: the new session asks whether it is still the headset's room (Space Setup can have been
        // redone while Link was away)
        g.roomCheckPending = g.haveFrozen && g.haveRoomInUse; g.roomCheckQuery = 0; g.roomCheckTries = 0; g.roomCheckGot = false;
        g.roomCheckAt = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        g.running = false; g.inFrame = false; g.viewsValid = false; g.sstate = XR_SESSION_STATE_UNKNOWN;
        g.queried = false; g.queryTries = 0; g.anchorValid = false; g.locateFails = 0;
        if (g.layoutStage != 4) { g.layoutStage = 0; g.layoutTries = 0; g.noRoomTries = 0; g.roomReadSec = 0.0; g.roomsTried.clear(); g.nearestDist = 1e9f; g.roomFinal = false; }   // a room read already stays (the fit is frozen in stage space); a new session reads it anew
        g.inputOk = false;
        { std::lock_guard<std::mutex> l(g.padMx); g.padLive = false; }
        if (!createSessionObjects())
        {   // [arfail] the headset stayed dark until the PC was restarted (release audit 31.10.): the game restarts
            // itself instead (flag + code 42; start-ar.ps1 starts it again and waits for the headset)
            std::fprintf(stderr, "[arxr] new session FAILED -- the game restarts itself\n"); std::fflush(stderr);
            if (const char *xd = ps2xExeDirC()) { std::string f = std::string(xd) + "/ar-restart.flag"; if (FILE *fp = std::fopen(f.c_str(), "w")) std::fclose(fp); }
            if (g.inst) { const XrInstance inst = g.inst; within(6, [inst]() { xrDestroyInstance(inst); }); }   // (with the time limit, like the session above)
            ps2xRestartArranged();   // [artile] started from the tile: a new copy of itself
            ps2xHardExit(42);
        }
    }

    bool postDevice(Vulkan::Device &dev)
    {
        if (!g.ok) return false;
        g.ok = false;
        g.dev = &dev;
        // [arfail] no session: tried three times, 2 s apart (Link can refuse one while it is still starting, right after it
        // reports the headset); what is left of a half-made one goes first. Then the reason decides the message: no
        // headset, or Link itself (release review 31.10.: every failure said "put the headset on").
        for (int attempt = 1; !createSessionObjects(); ++attempt)
        {
            std::fprintf(stderr, "[arxr] no headset session (try %d, result %d)\n", attempt, int(g.lastCreate)); std::fflush(stderr);
            for (int e = 0; e < 2; ++e) { g.views_[e].clear(); g.img[e].clear(); g.sc[e] = XR_NULL_HANDLE; }
            if (g.session)
            {
                const XrSession old = g.session; g.session = XR_NULL_HANDLE;   // (fail() must not destroy it a second time)
                if (!within(6, [old]() { xrDestroySession(old); })) fail(msg::kLink);
            }
            g.session = XR_NULL_HANDLE; g.stage = XR_NULL_HANDLE; g.passthrough = XR_NULL_HANDLE; g.ptLayer = XR_NULL_HANDLE;
            g.aimSpace[0] = g.aimSpace[1] = XR_NULL_HANDLE; g.inputOk = false;
            if (attempt >= 3) fail(g.lastCreate == XR_ERROR_FORM_FACTOR_UNAVAILABLE || g.lastCreate == XR_ERROR_SYSTEM_INVALID ? msg::kNoHeadset : msg::kLink);
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        if (!g.ptLayer) fail(msg::kNoPassthrough);              // [arfail] black around the fighters otherwise
        g.ok = true;
        // A process that exits with its XR session open hung in the kernel on the way out (unkillable, measured 20.10.
        // twice): end the session and destroy the instance (which frees every XR object) before the process goes.
        std::atexit([]() { shutdown(); });   // (main ends with std::_Exit, which skips this: it calls shutdown() itself)
        return true;
    }

    bool beginFrame()
    {
        if (!g.ok) return false;
        pollEvents();
            {   // A lost session is replaced after 2 s. A single idle (headset asleep / taken off) gets 30 s to resume.
                // PS2X_AR_RECREATE=0 leaves everything to the runtime.
            static auto s_idleSince = std::chrono::steady_clock::time_point{}, s_lastNew = std::chrono::steady_clock::time_point{};
            static bool s_wasRunning = false;
            static const bool s_off = [](){ const char *v = std::getenv("PS2X_AR_RECREATE"); return v && v[0] == '0'; }();
            if (s_off) s_wasRunning = false;
            const auto now = std::chrono::steady_clock::now();
            const bool lost = g.sstate == XR_SESSION_STATE_LOSS_PENDING || g.sstate == XR_SESSION_STATE_EXITING;
            if (g.running && !lost) { s_wasRunning = true; s_idleSince = {}; }
            else if (!s_off && (s_wasRunning || lost))
            {
                if (s_idleSince == std::chrono::steady_clock::time_point{})
                {
                    s_idleSince = now;
                }
                const auto wait = lost ? std::chrono::seconds(2) : std::chrono::seconds(30);
                const auto cooldown = std::chrono::seconds(12);
                if (now - s_idleSince > wait && now - s_lastNew > cooldown)
                { s_lastNew = now; s_idleSince = {}; s_wasRunning = false; recreateSession(); }
            }
            // a first session that never starts (review 31.10.: Link did not hand it over, the headset stayed black and
            // nothing was ever retried): one new session after 90 s
            static const auto s_first = now; static bool s_everRan = false, s_freshTried = false;
            if (g.running) s_everRan = true;
            else if (!s_off && !s_everRan && !s_freshTried && now - s_first > std::chrono::seconds(90))
            { s_freshTried = true; s_lastNew = now; std::fprintf(stderr, "[arxr] the first session never started -- a new one\n"); recreateSession(); }
            // [arfail] while there is no running session the window says so (start-ar.ps1 relays it, and holds back
            // 'Playing'); back again: said too
            static auto s_downSince = std::chrono::steady_clock::time_point{}; static bool s_saidDown = false;
            if (g.running) { s_downSince = {}; if (s_saidDown) { s_saidDown = false; status("The headset is there -- starting."); } }
            else
            {
                if (s_downSince == std::chrono::steady_clock::time_point{}) s_downSince = now;
                if (!s_saidDown && now - s_downSince > std::chrono::seconds(3))
                { s_saidDown = true; status("Waiting for the headset: put it on and start Link in it (Quick Settings > Link, or Air Link). Still waiting with the headset on? Turn on the light -- the headset cannot track in the dark."); }
            }
        }
        if (!g.running) return false;
        {   // [arfail] room mode needs the room. The read asks again by itself (an empty answer after 3 s, the room 4 times,
            // the planes up to 8 times with ~10 s of locating each); when it is over with no room (no Space Setup, or Link
            // does not pass it), or has run 3 minutes, the game says so and stops -- it went on quietly on the floating
            // screen before (release audit 31.10.). The 3 minutes count only while the headset is worn and tracked, and
            // start over with a new session (release review 31.10.: a headset taken off during the read, put back on
            // later, ended the game at once).
            static auto s_last = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            const double dt = std::min(0.25, std::chrono::duration<double>(now - s_last).count()); s_last = now;
            if (needRoom() && !g.haveFrozen)
            {
                if (g.layoutStage == 4) { std::fprintf(stderr, "[arfail] the room read is over and no room came\n"); fail(msg::kNoRoom); }
                if (g.layoutStage != 0 && g.viewsValid) g.roomReadSec += dt;
                if (g.roomReadSec > 180.0) { std::fprintf(stderr, "[arfail] the room read hangs\n"); fail(msg::kNoRoom); }
            }
        }
        startAnchorQuery();
        XrFrameWaitInfo wi{ XR_TYPE_FRAME_WAIT_INFO };
        g.frame = { XR_TYPE_FRAME_STATE };
        if (!check(xrWaitFrame(g.session, &wi, &g.frame), "xrWaitFrame")) return false;
        XrFrameBeginInfo bi{ XR_TYPE_FRAME_BEGIN_INFO };
        if (!check(xrBeginFrame(g.session, &bi), "xrBeginFrame")) return false;
        g.inFrame = true; g.viewsValid = false; g.released[0] = g.released[1] = false;
        {   // [arhold] the PC's now in XrTime. The room's anchors and planes are located at the ROOM TIME = now minus a margin
            // that Link's anchor cache holds (asked for at the predicted display time they came back head-coupled, 01.11.).
            // PS2X_AR_ANCHOR_AGE=<s> (tests): the margin, 0..2 s; 0 = the predicted display time (the old way).
            static const XrDuration s_age = [](){ const char *v = std::getenv("PS2X_AR_ANCHOR_AGE"); double s = v && v[0] ? std::atof(v) : 0.3; s = std::max(0.0, std::min(2.0, s)); return XrDuration(s * 1e9); }();
            long long qpc = 0; XrTime now = 0; XrResult cr = XR_ERROR_FUNCTION_UNSUPPORTED;
#if defined(_WIN32)
            QueryPerformanceCounter(reinterpret_cast<union ::_LARGE_INTEGER *>(&qpc));
            if (g.qpcToTime) cr = g.qpcToTime(g.inst, reinterpret_cast<const union ::_LARGE_INTEGER *>(&qpc), &now);
#endif
            if (XR_SUCCEEDED(cr) && now > 0) { g.nowXr = now; g.clockFailFrames = 0; }
            else
            {   // the room is held meanwhile; a clock that keeps failing ends the game with its own message (not "no room")
                g.nowXr = 0;
                if (++g.clockFailFrames % 300 == 1) std::fprintf(stderr, "[arxr] the PC clock could not be converted (%d) -- the room is held\n", int(cr));
                if (g.clockFailFrames > 300) { std::fprintf(stderr, "[arfail] the PC clock conversion keeps failing\n"); fail(msg::kLinkClock); }
            }
            g.roomT = !g.nowXr ? 0 : s_age == 0 ? g.frame.predictedDisplayTime : g.nowXr - s_age;
            if (g.nowXr && g.frame.predictedDisplayTime)
            {   // [arpace] how far ahead Link predicts this frame: normally tens of ms; on 01.11. it ran up to ~1 s ahead and the
                // headset got 24 of 72 frames -- a judder no room code can fix, so it is said loudly
                const double lead = double(g.frame.predictedDisplayTime - g.nowXr) / 1e6;
                static bool s_said = false;
                if (!s_said) { s_said = true; std::fprintf(stderr, "[arxr] PC clock on: this frame is predicted %.0f ms ahead; the room's anchors are read %.2f s in the past\n", lead, double(s_age) / 1e9); }
                g.leadSum += lead; g.leadMax = std::max(g.leadMax, lead); ++g.leadN;
                if (g.leadBaseN < 600u) { g.leadBase += lead; ++g.leadBaseN; }
                else
                {
                    const double base = g.leadBase / double(g.leadBaseN);
                    static auto s_warned = std::chrono::steady_clock::time_point{};
                    const auto tn = std::chrono::steady_clock::now();
                    if (lead > std::max(250.0, 2.0 * base) && tn - s_warned > std::chrono::seconds(10))
                    { s_warned = tn; std::fprintf(stderr, "[arxr] %s LINK PACING: this frame is predicted %.0f ms ahead (normal here: %.0f ms) -- Link is falling behind; the picture lags and judders\n", stamp(), lead, base); }
                }
            }
        }
        static auto s_trackingSince = std::chrono::steady_clock::time_point{};
        static bool s_trackingWarned = false;
        auto noteTracking = [&](bool valid, XrResult locateResult, uint32_t viewCount, XrViewStateFlags flags)
        {
            const auto now = std::chrono::steady_clock::now();
            if (!valid)
            {
                if (s_trackingSince == std::chrono::steady_clock::time_point{}) s_trackingSince = now;
                if (!s_trackingWarned && now - s_trackingSince > std::chrono::seconds(3))
                {
                    s_trackingWarned = true;
                    std::fprintf(stderr, "[arxr] waiting for headset tracking: shouldRender=%u, locateViews=%d, views=%u, flags=0x%llx\n",
                                 unsigned(g.frame.shouldRender), int(locateResult), viewCount, (unsigned long long)flags);
                    status("Waiting for headset tracking. Put the headset on, face into the lit room, and let it finish locating.");
                }
                return;
            }
            if (s_trackingWarned)
            {
                const double waited = std::chrono::duration<double>(now - s_trackingSince).count();
                std::fprintf(stderr, "[arxr] headset tracking recovered after %.1f s\n", waited);
                status("The headset is there -- starting.");
            }
            s_trackingSince = {}; s_trackingWarned = false;
        };
        if (!g.frame.shouldRender) { noteTracking(false, XR_SUCCESS, 0, 0); return true; }
        XrViewLocateInfo li{ XR_TYPE_VIEW_LOCATE_INFO }; li.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        li.displayTime = g.frame.predictedDisplayTime; li.space = g.stage;
        XrViewState vs{ XR_TYPE_VIEW_STATE }; uint32_t n = 0;
        g.views[0] = { XR_TYPE_VIEW }; g.views[1] = { XR_TYPE_VIEW };
        const XrResult viewsResult = xrLocateViews(g.session, &li, &vs, 2, &n, g.views);
        g.viewsValid = XR_SUCCEEDED(viewsResult) && n == 2 &&
                       (vs.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) &&
                       (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT);
        noteTracking(g.viewsValid, viewsResult, n, vs.viewStateFlags);
        trackHead();
        startReanchor(); startRoomCheck();
        if (g.anchor)
        {
            XrSpaceLocation loc{ XR_TYPE_SPACE_LOCATION };
            if (XR_SUCCEEDED(xrLocateSpace(g.anchor, g.stage, g.roomT, &loc)) &&
                (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) && (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
            { if (!g.anchorValid && roomLog()) std::fprintf(stderr, "[arxr] scan anchor located at (%.2f %.2f %.2f)\n", loc.pose.position.x, loc.pose.position.y, loc.pose.position.z); g.anchorPose = loc.pose; g.anchorValid = true; }
            else if (!g.anchorValid && (++g.locateFails % 300) == 1) std::fprintf(stderr, "[arxr] scan anchor not locatable yet (flags 0x%llx)\n", (unsigned long long)loc.locationFlags);
        }
        followRoom();
        startLayoutQuery(); processPlanes(); placeOutdoorZone(); startMeshQuery(); processMesh();
        if (g.viewsValid) updatePlacement();
        return g.viewsValid;
    }

    bool eyeVP(int eye, float vp[4][4])
    {
        if (!g.viewsValid) return false;
        // game -> room -> anchor-local (room = (ax, az, -ay)) -> stage (the located anchor; see stageFromGame)
        float a[4][4];
        if (!stageFromGame(a)) return false;
        float view[4][4]; poseToViewMat(g.views[eye].pose, view);
        // OpenXR view space (x right, y up, -z forward) -> clip: x right, y DOWN, z = near, w = distance (reverse-Z)
        const XrFovf &f = g.views[eye].fov;
        const float tl = std::tan(f.angleLeft), tr = std::tan(f.angleRight), tu = std::tan(f.angleUp), td = std::tan(f.angleDown);
        constexpr float kNear = 0.03f;
        float P[4][4] = {};
        P[0][0] = 2.0f / (tr - tl); P[2][0] = (tr + tl) / (tr - tl);
        P[1][1] = -2.0f / (tu - td); P[2][1] = -(tu + td) / (tu - td);
        P[3][2] = kNear;
        P[2][3] = -1.0f;
        float c[4][4];
        mul(view, a, c);
        mul(P, c, vp);
        if (eye == 0)
        {   // every ~600 frames: the head and the anchor in stage space, and where the desk point (game origin) lands on screen
            static uint32_t s_n = 0;
            if (++s_n % 600u == 1u)
            {
                const XrVector3f &hp = g.views[0].pose.position;
                const XrQuaternionf &hq = g.views[0].pose.orientation;
                float o[4]; for (int r = 0; r < 4; ++r) o[r] = vp[3][r];   // vp * (0,0,0,1)
                {   // the head in the scan's room frame (metres, y up): where the scan thinks the headset is
                    float gs[4][4], g2r[4][4]; invertAffine(a, gs);
                    if (arRoomGameToRoom(g2r))
                    {
                        float gp[3], rp[3];
                        for (int k = 0; k < 3; ++k) gp[k] = gs[0][k] * hp.x + gs[1][k] * hp.y + gs[2][k] * hp.z + gs[3][k];
                        for (int k = 0; k < 3; ++k) rp[k] = g2r[0][k] * gp[0] + g2r[1][k] * gp[1] + g2r[2][k] * gp[2] + g2r[3][k];
                        if (roomLog()) std::fprintf(stderr, "[arxr] head in the scan's room frame: (%.2f %.2f %.2f) m\n", rp[0], rp[1], rp[2]);
                    }
                }
                if (roomLog()) std::fprintf(stderr, "[arxr] head (%.2f %.2f %.2f) q(%.2f %.2f %.2f %.2f); anchor %s (%.2f %.2f %.2f); desk point ndc (%.2f %.2f) w %.2f\n",
                             hp.x, hp.y, hp.z, hq.x, hq.y, hq.z, hq.w, g.anchorValid ? "located" : "NOT located",
                             g.anchorPose.position.x, g.anchorPose.position.y, g.anchorPose.position.z,
                             o[3] != 0.0f ? o[0] / o[3] : 0.0f, o[3] != 0.0f ? o[1] / o[3] : 0.0f, o[3]);
            }
        }
        return true;
    }

    Vulkan::ImageView *acquireEye(int eye, uint32_t &w, uint32_t &h)
    {
        if (!g.inFrame || !g.frame.shouldRender || !g.viewsValid) return nullptr;
        XrSwapchainImageAcquireInfo ai{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        if (!check(xrAcquireSwapchainImage(g.sc[eye], &ai, &g.cur[eye]), "xrAcquireSwapchainImage")) return nullptr;
        XrSwapchainImageWaitInfo wi{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = XR_INFINITE_DURATION;
        if (!check(xrWaitSwapchainImage(g.sc[eye], &wi), "xrWaitSwapchainImage")) return nullptr;
        w = g.w[eye]; h = g.h[eye];
        return g.views_[eye][g.cur[eye]].get();
    }
    void releaseEye(int eye)
    {
        XrSwapchainImageReleaseInfo ri{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        g.dev->external_queue_lock();
        if (check(xrReleaseSwapchainImage(g.sc[eye], &ri), "xrReleaseSwapchainImage")) g.released[eye] = true;
        g.dev->external_queue_unlock();
    }

    // [armenu] the floating game screen: a swapchain of the game's output size, made on first use
    Vulkan::ImageView *acquireMenu(uint32_t w, uint32_t h, bool hud)
    {
        if (!g.inFrame || !g.frame.shouldRender || !g.viewsValid || !g.dev) return nullptr;
        if (hud != g.menuHud) { g.menuHud = hud; g.menuLastShown = 0; g.menuHasImage = false; }   // place the other panel anew
        // the swapchain is sized in steps of 64 px and the shown rect inside it is the requested size: the HUD region
        // wobbles by a pixel (511/512) and recreated the swapchain every other frame (21.10.)
        g.menuRectW = w; g.menuRectH = h;
        w = (w + 63u) & ~63u; h = (h + 63u) & ~63u;
        if (!g.menuSc || g.menuW != w || g.menuH != h)
        {
            if (g.menuSc) { g.menuViews.clear(); g.menuImg.clear(); xrDestroySwapchain(g.menuSc); g.menuSc = XR_NULL_HANDLE; }
            g.menuHasImage = false;
            XrSwapchainCreateInfo ci{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
            ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_MUTABLE_FORMAT_BIT;
            ci.format = g.scFormat; ci.sampleCount = 1; ci.width = w; ci.height = h; ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
            if (!check(xrCreateSwapchain(g.session, &ci, &g.menuSc), "xrCreateSwapchain (menu screen)")) { g.menuSc = XR_NULL_HANDLE; return nullptr; }
            uint32_t ni = 0; xrEnumerateSwapchainImages(g.menuSc, 0, &ni, nullptr);
            std::vector<XrSwapchainImageVulkan2KHR> im(ni, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
            xrEnumerateSwapchainImages(g.menuSc, ni, &ni, reinterpret_cast<XrSwapchainImageBaseHeader *>(im.data()));
            for (const auto &i : im)
            {
                Vulkan::ImageCreateInfo info = Vulkan::ImageCreateInfo::render_target(w, h, VkFormat(g.scFormat));
                info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT; info.initial_layout = VK_IMAGE_LAYOUT_UNDEFINED;
                info.misc |= Vulkan::IMAGE_MISC_MUTABLE_SRGB_BIT;
                g.menuImg.push_back(g.dev->wrap_image(info, i.image));
                Vulkan::ImageViewCreateInfo vi; vi.image = g.menuImg.back().get(); vi.format = g.scView; vi.view_type = VK_IMAGE_VIEW_TYPE_2D; vi.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
                g.menuViews.push_back(g.dev->create_image_view(vi));
            }
            g.menuW = w; g.menuH = h;
            std::fprintf(stderr, "[armenu] game screen %ux%u in the headset\n", w, h);
        }
        // placed in front of the player: 1.3 m ahead along the horizontal gaze, 10 cm below the eyes, facing the player;
        // anew when it comes back (after a fight, at the start) and whenever the gaze has turned more than 40 degrees
        // or the player has moved more than 0.6 m away from where it was placed (it follows, lazily)
        const XrPosef &hp = g.views[0].pose; const XrVector3f &a = g.views[0].pose.position, &b = g.views[1].pose.position;
        float r[3][3]; quatToMat(hp.orientation, r);
        float fx = -r[2][0], fz = -r[2][2]; const float fl = std::sqrt(fx * fx + fz * fz); if (fl > 1e-3f) { fx /= fl; fz /= fl; } else { fx = 0; fz = -1; }
        const auto tnow = std::chrono::steady_clock::now();
        if (!hud)
        {   // keep the game screen world-locked; only a mode transition gives it a new position
            if (g.menuLastShown == 0)
            {
                static int s_said = 0;
                if (s_said++ < 6) std::fprintf(stderr, "[armenu] game screen placed: head (%.2f %.2f %.2f) gaze (%.2f %.2f)\n", a.x, a.y, a.z, fx, fz);
                // 1.3 m ahead, a little below the eyes
                g.menuPose.position = { (a.x + b.x) * 0.5f + fx * 1.3f, (a.y + b.y) * 0.5f - 0.1f, (a.z + b.z) * 0.5f + fz * 1.3f };
                const float yaw = std::atan2(-fx, -fz);   // the quad's +z (its front) towards the player
                g.menuPose.orientation = { 0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f) };
            }
        }
        else
        {   // the fight's HUD stands between the player and the fight, not wherever the player looks (review 01.11.: a
            // fight beside or behind them showed only health bars in front of them) -- the direction from the head to the
            // arena in the HELD room ([arhold]), the last one while the player leans over the arena. 1.2 m out, 0.3 m above
            // the eyes (the bars sit in the panel's top band). [arhud] It stays where it is while it is seen; only when the
            // player has walked or turned away from it for 0.4 s does it glide (at most 180 deg/s, 1.5 m/s) to its new
            // place -- re-placed with every swing of the room it jumped
            const float mx = (a.x + b.x) * 0.5f, my = (a.y + b.y) * 0.5f, mz = (a.z + b.z) * 0.5f;
            float sg[4][4];
            if (stageFromGame(sg))
            {
                const float dx = sg[3][0] - mx, dz = sg[3][2] - mz, dl = std::sqrt(dx * dx + dz * dz);
                if (dl > 0.2f) { g.hudDir[0] = dx / dl; g.hudDir[1] = dz / dl; g.haveHudDir = true; }
            }
            if (g.haveHudDir) { fx = g.hudDir[0]; fz = g.hudDir[1]; }
            const float yT = my + 0.3f;
            if (g.menuLastShown == 0)
            {   // (it appears: at its place at once)
                g.hudGlide = false; g.hudOffSince = {};
                static int s_said = 0;
                if (s_said++ < 6) std::fprintf(stderr, "[armenu] HUD panel placed: head (%.2f %.2f %.2f) towards the arena (%.2f %.2f)\n", a.x, a.y, a.z, fx, fz);
                g.menuPose.position = { mx + fx * 1.2f, yT, mz + fz * 1.2f };
                const float yaw = std::atan2(-fx, -fz);
                g.menuPose.orientation = { 0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f) };
            }
            else
            {
                const float px = g.menuPose.position.x - mx, pz = g.menuPose.position.z - mz, pl = std::sqrt(px * px + pz * pz);
                const float cosA = pl > 1e-3f ? (px * fx + pz * fz) / pl : 1.0f;
                const bool off = cosA < 0.766f || std::fabs(pl - 1.2f) > 0.6f;
                if (!g.hudGlide)
                {
                    if (!off) g.hudOffSince = {};
                    else if (g.hudOffSince == std::chrono::steady_clock::time_point{}) g.hudOffSince = tnow;
                    else if (tnow - g.hudOffSince > std::chrono::milliseconds(400)) { g.hudGlide = true; ++g.hudGlides; }
                }
                if (g.hudGlide)
                {   // around the head: the angle, the distance and the height each approach their target
                    auto wrap = [](float v) { while (v > 3.14159265f) v -= 6.2831853f; while (v < -3.14159265f) v += 6.2831853f; return v; };
                    const float dt = std::max(0.0f, std::min(0.1f, std::chrono::duration<float>(tnow - g.hudStepAt).count()));
                    const float k = 1.0f - std::exp(-dt / 0.2f), maxTurn = 3.14159265f * dt, maxMove = 1.5f * dt;
                    float phi = std::atan2(px, pz), rr = std::max(0.3f, pl), y = g.menuPose.position.y;
                    const float phiT = std::atan2(fx, fz);
                    phi += std::max(-maxTurn, std::min(maxTurn, wrap(phiT - phi) * k));
                    rr = std::max(0.3f, rr + std::max(-maxMove, std::min(maxMove, (1.2f - rr) * k)));
                    y += std::max(-maxMove, std::min(maxMove, (yT - y) * k));
                    g.menuPose.position = { mx + std::sin(phi) * rr, y, mz + std::cos(phi) * rr };
                    const float yaw = std::atan2(-std::sin(phi), -std::cos(phi));
                    g.menuPose.orientation = { 0.0f, std::sin(yaw * 0.5f), 0.0f, std::cos(yaw * 0.5f) };
                    if (std::fabs(wrap(phiT - phi)) < 0.035f && std::fabs(rr - 1.2f) < 0.02f && std::fabs(y - yT) < 0.02f) { g.hudGlide = false; g.hudOffSince = {}; }
                }
            }
            g.hudStepAt = tnow;
        }
        g.menuLastShown = g.frame.predictedDisplayTime;
        XrSwapchainImageAcquireInfo ai{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        if (!check(xrAcquireSwapchainImage(g.menuSc, &ai, &g.menuCur), "xrAcquireSwapchainImage (menu)")) return nullptr;
        XrSwapchainImageWaitInfo wi{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO }; wi.timeout = XR_INFINITE_DURATION;
        if (!check(xrWaitSwapchainImage(g.menuSc, &wi), "xrWaitSwapchainImage (menu)")) return nullptr;
        return g.menuViews[g.menuCur].get();
    }
    void releaseMenu()
    {
        XrSwapchainImageReleaseInfo ri{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
        g.dev->external_queue_lock();
        if (check(xrReleaseSwapchainImage(g.menuSc, &ri), "xrReleaseSwapchainImage (menu)"))
        { g.menuReleased = true; g.menuHasImage = true; if (g.menuHud) g.hudReleasedAt = std::chrono::steady_clock::now(); }
        g.dev->external_queue_unlock();
    }
    // [arhud] the HUD panel was shown within the last quarter second (ps2_seamvk.cpp: a single fight frame without the
    // fighters does not switch to the game screen -- it blinked, and the panel was placed anew). [arblink] In a fighter
    // gap (the game draws no fighters, the game screen waits 2 s before it comes) the panel stays up to 2.1 s: it went
    // after a quarter second and came back with the fighters -- the HUD blinked with every gap.
    bool hudShownRecently()
    {
        const auto keep = std::chrono::milliseconds(g.fighterGap ? 2100 : 250);
        return g.menuHud && g.hudReleasedAt != std::chrono::steady_clock::time_point{} &&
               std::chrono::steady_clock::now() - g.hudReleasedAt < keep;
    }
    void setFighterGap(bool gap) { g.fighterGap = gap; }

    void endFrame()
    {
        if (!g.inFrame) return;
        g.inFrame = false;
        XrCompositionLayerQuad menu{ XR_TYPE_COMPOSITION_LAYER_QUAD };
        // [arhud] a fight frame without a new HUD image (the game drew none this frame): the panel stays, with the image it
        // had (OpenXR shows a swapchain's last released image) -- it blinked out before
        const bool keepHud = !g.menuReleased && g.menuSc && g.menuHasImage && hudShownRecently() && arFightActive();
        const bool keepScreen = !g.menuReleased && g.menuSc && g.menuHasImage && !g.menuHud && !arFightActive();
        const bool showMenu = g.menuReleased || keepHud || keepScreen;
        if (keepHud) ++g.hudKept;
        if (showMenu)
        {
            menu.space = g.stage; menu.eyeVisibility = XR_EYE_VISIBILITY_BOTH; menu.pose = g.menuPose;
            menu.subImage.swapchain = g.menuSc; menu.subImage.imageRect = { { 0, 0 }, { int32_t(g.menuRectW), int32_t(g.menuRectH) } };
            if (g.menuHud) { menu.size = { 0.8f, 0.8f * float(g.menuRectH) / float(std::max(1u, g.menuRectW)) }; menu.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT; }
            else menu.size = { 1.2f, 0.9f };   // 4:3, the PS2 picture
        }
        XrCompositionLayerProjectionView pv[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
        for (int e = 0; e < 2; ++e)
        {
            pv[e].pose = g.views[e].pose; pv[e].fov = g.views[e].fov;
            pv[e].subImage.swapchain = g.sc[e]; pv[e].subImage.imageRect = { { 0, 0 }, { int32_t(g.w[e]), int32_t(g.h[e]) } };
        }
        XrCompositionLayerProjection proj{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
        proj.space = g.stage; proj.viewCount = 2; proj.views = pv;
        // premultiplied (the default): with UNPREMULTIPLIED_ALPHA_BIT Link's compositor covered the quad layer behind the
        // (transparent) eye images while the headset still showed the room through them (21.10.)
        proj.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        XrCompositionLayerPassthroughFB pt{ XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB }; pt.layerHandle = g.ptLayer;
        const XrCompositionLayerBaseHeader *layers[3]; uint32_t nl = 0;
        if (g.ptLayer) layers[nl++] = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&pt);
        // the fighters only when both eyes were drawn this frame (menus, loading: no AR scene -> the room alone)
        static const int s_quadTest = [](){ const char *v = std::getenv("PS2X_AR_QUADTEST"); return v && v[0] ? std::atoi(v) : 0; }();   // 2: no eye layer at all
        const bool withProj = g.frame.shouldRender && g.viewsValid && g.released[0] && g.released[1] && s_quadTest != 2;
        if (withProj) layers[nl++] = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&proj);
        // the game screen / HUD panel on top of the eye images (under them it was invisible over Link, 21.10.)
        if (showMenu)
        {
            layers[nl++] = reinterpret_cast<const XrCompositionLayerBaseHeader *>(&menu);
            static int s_said = 0;
            if (s_said++ < 3) std::fprintf(stderr, "[armenu] layer: pos (%.2f %.2f %.2f) q (%.2f %.2f %.2f %.2f) size %.2fx%.2f rect %dx%d flags %u, %u layers\n",
                                           menu.pose.position.x, menu.pose.position.y, menu.pose.position.z, menu.pose.orientation.x, menu.pose.orientation.y, menu.pose.orientation.z, menu.pose.orientation.w,
                                           menu.size.width, menu.size.height, menu.subImage.imageRect.extent.width, menu.subImage.imageRect.extent.height, unsigned(menu.layerFlags), nl);
        }
        g.menuReleased = false;
        {   // how many frames actually carry the fighters (every ~10 s)
            static uint32_t s_total = 0, s_with = 0, s_noViews = 0, s_noEyes = 0;
            ++s_total; if (withProj) ++s_with; else if (!g.viewsValid) ++s_noViews; else ++s_noEyes;
            if (s_total % 720u == 0u)
            {
                std::fprintf(stderr, "[arxr] frames: %u with the AR layer, %u without views, %u without eye images (of %u); predicted %.0f ms ahead (max %.0f); HUD panel %u glides, kept in %u frames without a new image\n",
                             s_with, s_noViews, s_noEyes, s_total, g.leadN ? g.leadSum / double(g.leadN) : 0.0, g.leadMax, g.hudGlides, g.hudKept);
                s_total = s_with = s_noViews = s_noEyes = 0; g.leadSum = g.leadMax = 0.0; g.leadN = 0; g.hudGlides = g.hudKept = 0;
            }
        }
        XrFrameEndInfo ei{ XR_TYPE_FRAME_END_INFO };
        ei.displayTime = g.frame.predictedDisplayTime; ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        ei.layerCount = nl; ei.layers = layers;
        g.dev->external_queue_lock();
        check(xrEndFrame(g.session, &ei), "xrEndFrame");
        g.dev->external_queue_unlock();
    }
}
#endif

#if defined(PS2X_HAVE_ARXR)
extern "C" void ps2xArXrShutdown() { arxr::shutdown(); }   // main.cpp, before std::_Exit
// [arexit] the headset session closed WITHOUT the GPU wait, for an exit from inside the game's own frame (game_overrides'
// [afstoc] restart). A process that leaves with the session open hangs in the kernel and keeps Link (23.11.: the
// [afstoc] restart left one with 1 thread and 1.4 GB that no Start could get past).
extern "C" void ps2xArXrCloseForExit() { arxr::closeForExit(); }
#endif
