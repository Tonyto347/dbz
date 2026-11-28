// [arxr] The AR headset output: OpenXR over Meta Quest Link, Vulkan through Granite, passthrough behind the fighters.
//
// Off unless PS2X_AR_XR=1. Then the native renderer's Vulkan instance and device are created by the OpenXR runtime
// (XR_KHR_vulkan_enable2), the session runs on the renderer thread, and every game frame is drawn once per eye through
// that eye's camera into the eye's swapchain image, with Quest passthrough composited behind it (XR_FB_passthrough).
// Game space is tied to the room by the same mapping the room collision uses (ar_room_collision.cpp): game -> room
// (the Mario scan's anchor-local frame) -> stage (the anchor located over Link by its UUID) -> eye.
#pragma once
#include <cstddef>
#include <cstdint>

#if defined(PS2X_HAVE_ARXR)
#include "context.hpp"
#include "device.hpp"
#include "image.hpp"

namespace arxr
{
    bool wanted();                                   // PS2X_AR_XR=1
    // before the Vulkan context: the XR instance and system; false = run without the headset
    bool preVulkan();
    Vulkan::InstanceFactory *instanceFactory();      // the Vulkan instance through xrCreateVulkanInstanceKHR
    VkPhysicalDevice physicalDevice(VkInstance inst); // the GPU the runtime renders with
    VkDevice createDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *ci);   // through xrCreateVulkanDeviceKHR
    // after the device: session, spaces, passthrough, swapchains (wrapped as Granite images)
    bool postDevice(Vulkan::Device &dev);
    // [arfail] the native renderer could not start on the runtime's GPU: the reason to the launcher, exit code 44
    [[noreturn]] void failRenderer(const char *why);

    // Per renderer frame. beginFrame waits for the runtime's frame slot and locates the eyes; it returns false when the
    // session is not presenting (the desktop window keeps working). eyeVP: game space -> clip (x right, y DOWN, reverse-Z:
    // z = near, w = distance), the AR camera's convention.
    bool beginFrame();
    bool eyeVP(int eye, float vp[4][4]);
    Vulkan::ImageView *acquireEye(int eye, uint32_t &w, uint32_t &h);   // the eye's swapchain image (UNORM view), colour attachment
    void releaseEye(int eye);
    void endFrame();                                 // passthrough + the projection layer (source alpha)
    // [armenu] the game's own screen as a floating quad (menus, character select) while no fight is in the room:
    // render the composed frame into the returned view, submit, then releaseMenu() before endFrame
    Vulkan::ImageView *acquireMenu(uint32_t w, uint32_t h, bool hud);   // hud: the fight's HUD panel (alpha-blended, higher, smaller)
    void releaseMenu();
    bool hudShownRecently();                         // [arhud] the fight's HUD panel was shown within the last 0.25 s (2.1 s in a fighter gap)
    void setFighterGap(bool gap);                    // [arblink] this frame: a fight runs, the game drew no fighters, the room stays
    // [arplace] Choosing the spawn point: at start (and after a thumbstick click) a controller ray picks a spot on the
    // scanned room; the trigger puts the arena centre there. placementGeometry fills a game-space triangle soup (ray +
    // ring) and its premultiplied colour for this frame; 0 = nothing to draw (placement done).
    size_t placementGeometry(float *xyz, size_t maxVerts, float rgba[4]);
    // End the session and free the instance before the process goes: a process that exits with its XR swapchains alive
    // hangs in the kernel (one thread left, unkillable). main.cpp ends with std::_Exit, so it calls this explicitly.
    void shutdown();
}
#endif

// From ar_room_collision.cpp: game space -> room space (metres, y up, the scan's anchor frame turned z-up -> y-up).
// False until the room scan is loaded.
bool arRoomGameToRoom(float m[4][4]);
// The scan's anchor UUID (the Mario file's text) and whether the anchor frame is z-up (the default) or y-up.
const char *arRoomAnchor();
bool arRoomAnchorZUp();
// [arplace] nearest room surface along a game-space ray (*floor = 1 for a standable one); move the arena centre there
bool arRoomRaycast(const float o[3], const float d[3], float maxT, float hit[3], int *floor);
void arRoomRequestCentre(const float gameHit[3]);
// [arresize] the fighters' size while the game runs (the room is rebuilt, no session restart): one step bigger (+1) /
// smaller (-1) along the AETHER AR window's list, or a size in cm
void arRoomStepSize(int dir);
void arRoomRequestSizeCm(int cm);
// [arlayout] the headset's Space Setup walls / floor / ceiling, room-space triangles (xyz x3 each), added to the scan
void arRoomAddLayout(const float *roomTris, size_t count);
// [aroutdoor] the same, for a room somewhere else (Outdoor mode's play area moved): the fight is placed anew in it and
// both fighters go back to their start points
void arRoomReplaceLayout(const float *roomTris, size_t count);
// [arsize] how tall the fighters stand now, in metres
float arRoomFighterHeightM();
// [armesh] the headset's own room mesh (Space Setup scan, read over Link), room space like the layout: without a
// detailed scan (PS2X_AR_SCAN) it is the room -- its flat tops and floor, and the arena's placement surface
void arRoomAddMesh(const float *roomTris, size_t count);
// [arfurn] the Space Setup's furniture boxes (room space): per box 4 footprint corners (x, z) in order, bottom, top,
// a code (11 floats): 1 table, 2 other furniture, 0 other / none
void arRoomAddFurniture(const float *boxes, size_t count);
// [arportal] RETIRED 27.10. (arRoomPortalMode() is always false, see ar_room_collision.cpp): the room was cut in two at
// a picked floor line, the arena itself behind it (life-size). The pick: a floor point and the ray's direction.
// arRoomPortalGeom: game space p[3], n[3] (into the world), t[3] (along the cut), u0, u1, h (game units), generation.
bool arRoomPortalMode();
void arRoomRequestPortal(const float gameHit[3], const float gameDir[3]);
bool arRoomPortalGeom(float out[13]);
