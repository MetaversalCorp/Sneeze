// Copyright 2026 Metaversal Corporation
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//
// Real OpenXR implementation. Compiled when SNEEZE_ENABLE_XR is ON. The
// SDL-only / no-XR build picks XrRuntime_Stub.cpp instead.

#include <Sneeze.h>
#include "xr/XrRuntime.h"

#if defined(__ANDROID__)
#define XR_USE_PLATFORM_ANDROID 1
#define XR_USE_GRAPHICS_API_VULKAN 1
#include <jni.h>
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#endif

#include <openxr/openxr.h>

#if defined(__ANDROID__)
#include <openxr/openxr_platform.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace SNEEZE { namespace DEP {

namespace {

XrPosef IdentityPose ()
{
   XrPosef Pose = {};
   Pose.orientation.w = 1.0f;
   return Pose;
}

// Head-locked chrome in VIEW space (+Y up). The app overrides this each tick.
// Defaults sit in the upper field so the bar is not on the horizon.
constexpr float kChromeViewX    = 0.02f;
constexpr float kChromeViewY    = 0.30f;
constexpr float kChromeViewZ    = -1.15f;
constexpr float kChromeWidthM   = 1.05f;
constexpr float kChromeHeightM  = 0.12f;
constexpr float kStickDeadzone  = 0.18f;
constexpr float kSnapYaw        = 0.785398163f;

void RotateQuat (const XrQuaternionf& q, float x, float y, float z, float& ox, float& oy, float& oz)
{
   const float qx = q.x, qy = q.y, qz = q.z, qw = q.w;
   const float ix =  qw * x + qy * z - qz * y;
   const float iy =  qw * y + qz * x - qx * z;
   const float iz =  qw * z + qx * y - qy * x;
   const float iw = -qx * x - qy * y - qz * z;
   ox = ix * qw + iw * -qx + iy * -qz - iz * -qy;
   oy = iy * qw + iw * -qy + iz * -qx - ix * -qz;
   oz = iz * qw + iw * -qz + ix * -qy - iy * -qx;
}

XrQuaternionf MulQuat (const XrQuaternionf& a, const XrQuaternionf& b)
{
   XrQuaternionf q;
   q.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
   q.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
   q.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
   q.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
   return q;
}

void ConvertPoseToSneeze (const XrPosef& Pose, float aPosition[3], float aDirection[3], float aUp[3])
{
   aPosition[0] =  Pose.position.x;
   aPosition[1] = -Pose.position.z;
   aPosition[2] =  Pose.position.y;

   float fx, fy, fz, ux, uy, uz;
   RotateQuat (Pose.orientation, 0.0f, 0.0f, -1.0f, fx, fy, fz);
   RotateQuat (Pose.orientation, 0.0f, 1.0f,  0.0f, ux, uy, uz);

   aDirection[0] =  fx;
   aDirection[1] = -fz;
   aDirection[2] =  fy;

   aUp[0] =  ux;
   aUp[1] = -uz;
   aUp[2] =  uy;
}

} // namespace

class XR_RUNTIME::Impl
{
public:
   ENGINE*     m_pEngine    = nullptr;
   XrInstance  hInstance    = XR_NULL_HANDLE;
   bool        bHasRuntime  = false;
   std::string sRuntimeName;

#if defined(__ANDROID__)
   XrSystemId              hSystem           = XR_NULL_SYSTEM_ID;
   XrSession               hSession          = XR_NULL_HANDLE;
   XrSpace                 hSpace            = XR_NULL_HANDLE;
   XrSpace                 hViewSpace        = XR_NULL_HANDLE;
   XrSwapchain             hSwapchain[2]     = { XR_NULL_HANDLE, XR_NULL_HANDLE };
   XrSwapchain             hChromeSwapchain  = XR_NULL_HANDLE;
   int32_t                 nWidth            = 0;
   int32_t                 nHeight           = 0;
   int32_t                 nChromeWidth      = 512;
   int32_t                 nChromeHeight     = 64;
   int64_t                 nVkFormat         = 0;
   uint32_t                nViewCount        = 0;
   XrFrameState            FrameState        = { XR_TYPE_FRAME_STATE };
   bool                    bSessionReady     = false;
   bool                    bSessionRunning   = false;
   bool                    bFrameWaited      = false;
   bool                    bShouldRender     = false;
   XrView                  aView[2]          = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
   XrViewStateFlags        nViewStateFlags   = 0;
   std::vector<XrSwapchainImageVulkan2KHR> aImage[2];
   std::vector<XrSwapchainImageVulkan2KHR> aChromeImage;
   uint32_t                nAcquired[2]      = { 0, 0 };
   bool                    bAcquired[2]      = { false, false };
   XrCompositionLayerProjectionView aProjView[2] = {};
   VkDevice                hVkDevice         = VK_NULL_HANDLE;
   VkPhysicalDevice        hVkPhysical       = VK_NULL_HANDLE;
   VkQueue                 hVkQueue          = VK_NULL_HANDLE;
   uint32_t                nQueueFamily      = 0;
   XrActionSet             hActionSet        = XR_NULL_HANDLE;
   XrAction                hUrlFocus         = XR_NULL_HANDLE;
   XrAction                hAim              = XR_NULL_HANDLE;
   XrAction                hTrigger          = XR_NULL_HANDLE;
   XrAction                hSelect           = XR_NULL_HANDLE;
   XrAction                hStick            = XR_NULL_HANDLE;
   XrAction                hSqueeze          = XR_NULL_HANDLE;
   XrSpace                 hAimSpace[2]      = { XR_NULL_HANDLE, XR_NULL_HANDLE };
   XrPath                  aHandPath[2]      = { XR_NULL_PATH, XR_NULL_PATH };
   XrSwapchain             hPointerSwapchain = XR_NULL_HANDLE;
   std::vector<XrSwapchainImageVulkan2KHR> aPointerImage;
   std::vector<uint8_t>    aPointerReady;
   bool                    bHandActive[2]    = { false, false };
   XrPosef                 aHandPose[2]      = {};
   bool                    bTriggerHeld[2]   = { false, false };
   std::atomic<bool>       bChromeHover      { false };
   std::atomic<bool>       bUrlFocus         { false };
   std::atomic<bool>       bPassthrough      { false };
   bool                    bAlphaBlend       = false;
   float                   dChromeX          = kChromeViewX;
   float                   dChromeY          = kChromeViewY;
   float                   dChromeZ          = kChromeViewZ;
   float                   dChromeW          = kChromeWidthM;
   float                   dChromeH          = kChromeHeightM;
   bool                    bChromeClick      = false;
   float                   dChromeClickU     = 0.0f;
   float                   dChromeClickV     = 0.0f;
   float                   dChromeHoverU     = 0.0f;
   float                   dChromeHoverV     = 0.0f;
   float                   aStick[2][2]      = {};
   float                   aSqueeze[2]       = {};
   float                   aHeadF[3]         = { 1.0f, 0.0f, 0.0f };
   float                   aHeadPos[3]       = {};
   bool                    bHeadOri          = false;
   bool                    bHeadPos          = false;
   float                   aCtrlF[3]         = { 1.0f, 0.0f, 0.0f };
   bool                    bCtrlFwd          = false;
   float                   dSnapYaw          = 0.0f;
   bool                    bSnapLatched      = false;

   std::mutex              mxChrome;
   std::vector<uint8_t>    aChromePixels;
   int                     nChromePixelW     = 0;
   int                     nChromePixelH     = 0;
   bool                    bChromeDirty      = false;
   VkCommandPool           hCmdPool          = VK_NULL_HANDLE;
   VkCommandBuffer         hCmd              = VK_NULL_HANDLE;
   VkBuffer                hStaging          = VK_NULL_HANDLE;
   VkDeviceMemory          hStagingMem       = VK_NULL_HANDLE;
   VkDeviceSize            nStagingSize      = 0;

   PFN_xrGetVulkanGraphicsRequirements2KHR pfnGetVkReqs         = nullptr;
   PFN_xrCreateVulkanInstanceKHR           pfnCreateVkInstance  = nullptr;
   PFN_xrCreateVulkanDeviceKHR             pfnCreateVkDevice    = nullptr;
   PFN_xrGetVulkanGraphicsDevice2KHR       pfnGetVkDevice       = nullptr;
   XR_VULKAN_CREATE                        VulkanCreate         = {};
   bool                                    bGraphicsPrepared    = false;

   static PFN_vkGetInstanceProcAddr VkGetInstanceProcAddr ()
   {
      static PFN_vkGetInstanceProcAddr s_pfn = nullptr;
      if (!s_pfn)
      {
         void* pLib = dlopen ("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
         if (pLib)
            s_pfn = reinterpret_cast<PFN_vkGetInstanceProcAddr> (dlsym (pLib, "vkGetInstanceProcAddr"));
      }
      return s_pfn;
   }

   static uint64_t HookCreateInstance (void* pUser, const void* pInfo)
   {
      uint64_t nInstance = 0;
      Impl* pImpl = static_cast<Impl*> (pUser);
      if (pImpl  &&  pImpl->pfnCreateVkInstance  &&  pInfo)
      {
         XrVulkanInstanceCreateInfoKHR XrInfo = { XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR };
         XrInfo.systemId              = pImpl->hSystem;
         XrInfo.pfnGetInstanceProcAddr = VkGetInstanceProcAddr ();
         XrInfo.vulkanCreateInfo      = static_cast<const VkInstanceCreateInfo*> (pInfo);

         VkInstance hInst = VK_NULL_HANDLE;
         VkResult nVk = VK_ERROR_INITIALIZATION_FAILED;
         XrResult nXr = pImpl->pfnCreateVkInstance (pImpl->hInstance, &XrInfo, &hInst, &nVk);
         if (XR_FAILED (nXr)  ||  nVk != VK_SUCCESS)
         {
            pImpl->Log (IENGINE::kLOGLEVEL_Error,
               "xrCreateVulkanInstanceKHR failed (xr=" + std::to_string (nXr)
               + " vk=" + std::to_string (nVk) + ")");
         }
         else
            nInstance = static_cast<uint64_t> (reinterpret_cast<uintptr_t> (hInst));
      }
      return nInstance;
   }

   static uint64_t HookSelectPhysicalDevice (void* pUser, uint64_t nInstance)
   {
      uint64_t nPhysical = 0;
      Impl* pImpl = static_cast<Impl*> (pUser);
      if (pImpl  &&  pImpl->pfnGetVkDevice  &&  nInstance != 0)
      {
         XrVulkanGraphicsDeviceGetInfoKHR Info = { XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR };
         Info.systemId      = pImpl->hSystem;
         Info.vulkanInstance = reinterpret_cast<VkInstance> (static_cast<uintptr_t> (nInstance));
         VkPhysicalDevice hPhys = VK_NULL_HANDLE;
         if (XR_FAILED (pImpl->pfnGetVkDevice (pImpl->hInstance, &Info, &hPhys)))
            pImpl->Log (IENGINE::kLOGLEVEL_Error, "xrGetVulkanGraphicsDevice2KHR failed");
         else
            nPhysical = static_cast<uint64_t> (reinterpret_cast<uintptr_t> (hPhys));
      }
      return nPhysical;
   }

   static uint64_t HookCreateDevice (void* pUser, const void* pInfo, uint64_t nPhysicalDevice)
   {
      uint64_t nDevice = 0;
      Impl* pImpl = static_cast<Impl*> (pUser);
      if (pImpl  &&  pImpl->pfnCreateVkDevice  &&  pInfo  &&  nPhysicalDevice != 0)
      {
         XrVulkanDeviceCreateInfoKHR XrInfo = { XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR };
         XrInfo.systemId               = pImpl->hSystem;
         XrInfo.pfnGetInstanceProcAddr = VkGetInstanceProcAddr ();
         XrInfo.vulkanPhysicalDevice   = reinterpret_cast<VkPhysicalDevice> (static_cast<uintptr_t> (nPhysicalDevice));
         XrInfo.vulkanCreateInfo       = static_cast<const VkDeviceCreateInfo*> (pInfo);

         VkDevice hDev = VK_NULL_HANDLE;
         VkResult nVk = VK_ERROR_INITIALIZATION_FAILED;
         XrResult nXr = pImpl->pfnCreateVkDevice (pImpl->hInstance, &XrInfo, &hDev, &nVk);
         if (XR_FAILED (nXr)  ||  nVk != VK_SUCCESS)
         {
            pImpl->Log (IENGINE::kLOGLEVEL_Error,
               "xrCreateVulkanDeviceKHR failed (xr=" + std::to_string (nXr)
               + " vk=" + std::to_string (nVk) + ")");
         }
         else
            nDevice = static_cast<uint64_t> (reinterpret_cast<uintptr_t> (hDev));
      }
      return nDevice;
   }

   bool PrepareGraphics ()
   {
      bool bOk = bGraphicsPrepared;

      if (!bOk  &&  hInstance != XR_NULL_HANDLE)
      {
         XrSystemGetInfo SysInfo = { XR_TYPE_SYSTEM_GET_INFO };
         SysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
         if (XR_FAILED (xrGetSystem (hInstance, &SysInfo, &hSystem)))
            Log (IENGINE::kLOGLEVEL_Error, "xrGetSystem failed (no HMD)");
         else if (!pfnGetVkReqs)
            Log (IENGINE::kLOGLEVEL_Error, "Vulkan2 graphics requirements entry missing");
         else
         {
            XrGraphicsRequirementsVulkan2KHR Reqs = { XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR };
            pfnGetVkReqs (hInstance, hSystem, &Reqs);

            xrGetInstanceProcAddr (hInstance, "xrCreateVulkanInstanceKHR",
               reinterpret_cast<PFN_xrVoidFunction*> (&pfnCreateVkInstance));
            xrGetInstanceProcAddr (hInstance, "xrCreateVulkanDeviceKHR",
               reinterpret_cast<PFN_xrVoidFunction*> (&pfnCreateVkDevice));
            xrGetInstanceProcAddr (hInstance, "xrGetVulkanGraphicsDevice2KHR",
               reinterpret_cast<PFN_xrVoidFunction*> (&pfnGetVkDevice));

            if (!pfnCreateVkInstance  ||  !pfnCreateVkDevice  ||  !pfnGetVkDevice)
               Log (IENGINE::kLOGLEVEL_Error, "Vulkan2 create-instance/device entry points missing");
            else
            {
               VulkanCreate.pUser                  = this;
               VulkanCreate.fnCreateInstance       = &HookCreateInstance;
               VulkanCreate.fnSelectPhysicalDevice = &HookSelectPhysicalDevice;
               VulkanCreate.fnCreateDevice         = &HookCreateDevice;
               bGraphicsPrepared = true;
               bOk = true;
               Log (IENGINE::kLOGLEVEL_Info, "Vulkan2 graphics prepared for Filament");
            }
         }
      }

      return bOk;
   }

   void Log (IENGINE::eLOGLEVEL Level, const std::string& sMessage)
   {
      m_pEngine->Log (Level, "XR_RUNTIME", sMessage);
   }

   void ReleaseGpuHelpers ()
   {
      if (hCmdPool != VK_NULL_HANDLE  &&  hVkDevice != VK_NULL_HANDLE)
      {
         vkDestroyCommandPool (hVkDevice, hCmdPool, nullptr);
         hCmdPool = VK_NULL_HANDLE;
         hCmd = VK_NULL_HANDLE;
      }
      if (hStaging != VK_NULL_HANDLE  &&  hVkDevice != VK_NULL_HANDLE)
      {
         vkDestroyBuffer (hVkDevice, hStaging, nullptr);
         hStaging = VK_NULL_HANDLE;
      }
      if (hStagingMem != VK_NULL_HANDLE  &&  hVkDevice != VK_NULL_HANDLE)
      {
         vkFreeMemory (hVkDevice, hStagingMem, nullptr);
         hStagingMem = VK_NULL_HANDLE;
      }
      nStagingSize = 0;
   }

   void DestroySession ()
   {
      if (bFrameWaited  &&  hSession != XR_NULL_HANDLE)
      {
         XrFrameEndInfo EndInfo = { XR_TYPE_FRAME_END_INFO };
         EndInfo.displayTime          = FrameState.predictedDisplayTime;
         EndInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
         EndInfo.layerCount           = 0;
         EndInfo.layers               = nullptr;
         if (EndInfo.displayTime != 0)
            xrEndFrame (hSession, &EndInfo);
         bFrameWaited = false;
      }

      if (hSession != XR_NULL_HANDLE  &&  bSessionRunning)
      {
         xrRequestExitSession (hSession);
         for (int nTry = 0; nTry < 90; nTry++)
         {
            PollEvents ();
            if (!bSessionRunning)
               break;

            XrFrameWaitInfo WaitInfo = { XR_TYPE_FRAME_WAIT_INFO };
            FrameState = { XR_TYPE_FRAME_STATE };
            if (XR_FAILED (xrWaitFrame (hSession, &WaitInfo, &FrameState)))
               break;

            XrFrameBeginInfo BeginInfo = { XR_TYPE_FRAME_BEGIN_INFO };
            xrBeginFrame (hSession, &BeginInfo);

            XrFrameEndInfo Drain = { XR_TYPE_FRAME_END_INFO };
            Drain.displayTime          = FrameState.predictedDisplayTime;
            Drain.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
            Drain.layerCount           = 0;
            Drain.layers               = nullptr;
            xrEndFrame (hSession, &Drain);
         }
         if (bSessionRunning)
         {
            xrEndSession (hSession);
            bSessionRunning = false;
         }
      }

      for (int nEye = 0; nEye < 2; nEye++)
      {
         if (hSwapchain[nEye] != XR_NULL_HANDLE)
         {
            xrDestroySwapchain (hSwapchain[nEye]);
            hSwapchain[nEye] = XR_NULL_HANDLE;
         }
         aImage[nEye].clear ();
      }
      if (hChromeSwapchain != XR_NULL_HANDLE)
      {
         xrDestroySwapchain (hChromeSwapchain);
         hChromeSwapchain = XR_NULL_HANDLE;
      }
      aChromeImage.clear ();
      if (hPointerSwapchain != XR_NULL_HANDLE)
      {
         xrDestroySwapchain (hPointerSwapchain);
         hPointerSwapchain = XR_NULL_HANDLE;
      }
      aPointerImage.clear ();
      aPointerReady.clear ();
      for (int nHand = 0; nHand < 2; nHand++)
      {
         if (hAimSpace[nHand] != XR_NULL_HANDLE)
         {
            xrDestroySpace (hAimSpace[nHand]);
            hAimSpace[nHand] = XR_NULL_HANDLE;
         }
         bHandActive[nHand] = false;
      }
      if (hAim != XR_NULL_HANDLE)
      {
         xrDestroyAction (hAim);
         hAim = XR_NULL_HANDLE;
      }
      if (hTrigger != XR_NULL_HANDLE)
      {
         xrDestroyAction (hTrigger);
         hTrigger = XR_NULL_HANDLE;
      }
      if (hSelect != XR_NULL_HANDLE)
      {
         xrDestroyAction (hSelect);
         hSelect = XR_NULL_HANDLE;
      }
      if (hStick != XR_NULL_HANDLE)
      {
         xrDestroyAction (hStick);
         hStick = XR_NULL_HANDLE;
      }
      if (hViewSpace != XR_NULL_HANDLE)
      {
         xrDestroySpace (hViewSpace);
         hViewSpace = XR_NULL_HANDLE;
      }
      if (hSpace != XR_NULL_HANDLE)
      {
         xrDestroySpace (hSpace);
         hSpace = XR_NULL_HANDLE;
      }
      if (hUrlFocus != XR_NULL_HANDLE)
      {
         xrDestroyAction (hUrlFocus);
         hUrlFocus = XR_NULL_HANDLE;
      }
      if (hActionSet != XR_NULL_HANDLE)
      {
         xrDestroyActionSet (hActionSet);
         hActionSet = XR_NULL_HANDLE;
      }
      if (hSession != XR_NULL_HANDLE)
      {
         xrDestroySession (hSession);
         hSession = XR_NULL_HANDLE;
      }
      bSessionReady = false;
      bSessionRunning = false;
      hSystem = XR_NULL_SYSTEM_ID;
   }

   bool CreateInstance ()
   {
      bool bOk = false;

#ifdef _WIN32
      _putenv_s ("XR_LOADER_DEBUG", "none");
#else
      setenv ("XR_LOADER_DEBUG", "none", 1);
#endif

      IENGINE* pHost = m_pEngine->Host ();
      void* pVm       = pHost ? pHost->XrAndroidVm ()       : nullptr;
      void* pActivity = pHost ? pHost->XrAndroidActivity () : nullptr;

      if (!pVm  ||  !pActivity)
         Log (IENGINE::kLOGLEVEL_Warning, "Android VM/activity not available; OpenXR instance deferred");
      else
      {
      PFN_xrInitializeLoaderKHR pfnInitLoader = nullptr;
      xrGetInstanceProcAddr (XR_NULL_HANDLE, "xrInitializeLoaderKHR",
         reinterpret_cast<PFN_xrVoidFunction*> (&pfnInitLoader));
      if (!pfnInitLoader)
         Log (IENGINE::kLOGLEVEL_Warning, "xrInitializeLoaderKHR not found");
      else
      {
      XrLoaderInitInfoAndroidKHR LoaderInfo = { XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR };
      LoaderInfo.applicationVM      = pVm;
      LoaderInfo.applicationContext = pActivity;
      XrResult nLoader = pfnInitLoader (
         reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*> (&LoaderInfo));
      if (XR_FAILED (nLoader))
         Log (IENGINE::kLOGLEVEL_Warning, "xrInitializeLoaderKHR failed (code " + std::to_string (nLoader) + ")");
      else
      {
      const char* asWanted[2] = {
         XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
         XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME
      };
      const char* asExt[2] = {};
      uint32_t nExt = 0;

      uint32_t nAvail = 0;
      xrEnumerateInstanceExtensionProperties (nullptr, 0, &nAvail, nullptr);
      std::vector<XrExtensionProperties> aAvail (nAvail, { XR_TYPE_EXTENSION_PROPERTIES });
      if (nAvail > 0)
         xrEnumerateInstanceExtensionProperties (nullptr, nAvail, &nAvail, aAvail.data ());

      for (uint32_t nWant = 0; nWant < 2; nWant++)
      {
         for (uint32_t nHave = 0; nHave < nAvail; nHave++)
         {
            if (std::strcmp (aAvail[nHave].extensionName, asWanted[nWant]) == 0)
            {
               asExt[nExt++] = asWanted[nWant];
               break;
            }
         }
      }

      XrInstanceCreateInfoAndroidKHR AndroidInfo = { XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR };
      AndroidInfo.applicationVM       = pVm;
      AndroidInfo.applicationActivity = pActivity;

      if (nExt < 2)
      {
         Log (IENGINE::kLOGLEVEL_Warning, "Required OpenXR Android/Vulkan2 extensions not advertised");
      }
      else
      {
         XrApplicationInfo AppInfo = {};
         std::strncpy (AppInfo.applicationName, "Rubidium", XR_MAX_APPLICATION_NAME_SIZE);
         AppInfo.applicationName[XR_MAX_APPLICATION_NAME_SIZE - 1] = '\0';
         AppInfo.applicationVersion = 1;
         std::strncpy (AppInfo.engineName, "MBE", XR_MAX_ENGINE_NAME_SIZE);
         AppInfo.engineName[XR_MAX_ENGINE_NAME_SIZE - 1] = '\0';
         AppInfo.engineVersion = 1;
         AppInfo.apiVersion    = XR_API_VERSION_1_0;

         XrInstanceCreateInfo CreateInfo = { XR_TYPE_INSTANCE_CREATE_INFO };
         CreateInfo.next                  = &AndroidInfo;
         CreateInfo.applicationInfo       = AppInfo;
         CreateInfo.enabledExtensionCount = nExt;
         CreateInfo.enabledExtensionNames = asExt;

         XrResult nResult = xrCreateInstance (&CreateInfo, &hInstance);
         if (XR_FAILED (nResult))
         {
            Log (IENGINE::kLOGLEVEL_Warning, "xrCreateInstance failed (code " + std::to_string (nResult) + ")");
         }
         else
         {
            bHasRuntime = true;
            XrInstanceProperties Props = { XR_TYPE_INSTANCE_PROPERTIES };
            if (XR_SUCCEEDED (xrGetInstanceProperties (hInstance, &Props)))
            {
               sRuntimeName = Props.runtimeName;
               Log (IENGINE::kLOGLEVEL_Info, std::string ("OpenXR runtime: ") + Props.runtimeName);
            }
            xrGetInstanceProcAddr (hInstance, "xrGetVulkanGraphicsRequirements2KHR",
               reinterpret_cast<PFN_xrVoidFunction*> (&pfnGetVkReqs));
            bOk = true;
         }
      }
      }
      }
      }

      return bOk;
   }

   bool CreateSwapchains ()
   {
      bool bOk = false;

      uint32_t nViewCap = 0;
      xrEnumerateViewConfigurationViews (hInstance, hSystem, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &nViewCap, nullptr);
      std::vector<XrViewConfigurationView> aViewCfg (nViewCap, { XR_TYPE_VIEW_CONFIGURATION_VIEW });
      xrEnumerateViewConfigurationViews (hInstance, hSystem, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, nViewCap, &nViewCap, aViewCfg.data ());

      if (nViewCap >= 2)
      {
         // Recommended per-eye rect (Quest 3 ~1680x1760). Even dimensions keep
         // Vulkan images happy if a runtime reports an odd size.
         const uint32_t nRecW = aViewCfg[0].recommendedImageRectWidth;
         const uint32_t nRecH = aViewCfg[0].recommendedImageRectHeight;
         nWidth  = static_cast<int32_t> (nRecW) & ~1;
         nHeight = static_cast<int32_t> (nRecH) & ~1;
         if (nWidth < 64)
            nWidth = 64;
         if (nHeight < 64)
            nHeight = 64;
         nViewCount = 2;

         uint32_t nBlend = 0;
         xrEnumerateEnvironmentBlendModes (hInstance, hSystem, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 0, &nBlend, nullptr);
         if (nBlend > 0)
         {
            std::vector<XrEnvironmentBlendMode> aBlend (nBlend);
            xrEnumerateEnvironmentBlendModes (hInstance, hSystem, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, nBlend, &nBlend, aBlend.data ());
            for (XrEnvironmentBlendMode eMode : aBlend)
            {
               if (eMode == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND)
                  bAlphaBlend = true;
            }
         }
         Log (IENGINE::kLOGLEVEL_Info, std::string ("Passthrough blend ") + (bAlphaBlend ? "available" : "not advertised"));

         Log (IENGINE::kLOGLEVEL_Info,
            "Swapchain " + std::to_string (nWidth) + "x" + std::to_string (nHeight)
            + " (recommended " + std::to_string (nRecW) + "x" + std::to_string (nRecH) + ")");

         uint32_t nFmtCount = 0;
         xrEnumerateSwapchainFormats (hSession, 0, &nFmtCount, nullptr);
         std::vector<int64_t> aFmt (nFmtCount);
         xrEnumerateSwapchainFormats (hSession, nFmtCount, &nFmtCount, aFmt.data ());

         nVkFormat = VK_FORMAT_R8G8B8A8_SRGB;
         bool bFound = false;
         for (int64_t nFmt : aFmt)
         {
            if (nFmt == VK_FORMAT_R8G8B8A8_SRGB)
            {
               nVkFormat = nFmt;
               bFound = true;
            }
         }
         if (!bFound  &&  nFmtCount > 0)
            nVkFormat = aFmt[0];

         bOk = true;
         for (uint32_t nEye = 0; nEye < 2 && bOk; nEye++)
         {
            XrSwapchainCreateInfo SwapInfo = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
            SwapInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT
               | XR_SWAPCHAIN_USAGE_SAMPLED_BIT
               | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT
               | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            SwapInfo.format     = nVkFormat;
            SwapInfo.sampleCount = 1;
            SwapInfo.width      = static_cast<uint32_t> (nWidth);
            SwapInfo.height     = static_cast<uint32_t> (nHeight);
            SwapInfo.faceCount  = 1;
            SwapInfo.arraySize  = 1;
            SwapInfo.mipCount   = 1;

            if (XR_FAILED (xrCreateSwapchain (hSession, &SwapInfo, &hSwapchain[nEye])))
               bOk = false;
            else
            {
               uint32_t nImg = 0;
               xrEnumerateSwapchainImages (hSwapchain[nEye], 0, &nImg, nullptr);
               aImage[nEye].resize (nImg, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
               xrEnumerateSwapchainImages (hSwapchain[nEye], nImg, &nImg,
                  reinterpret_cast<XrSwapchainImageBaseHeader*> (aImage[nEye].data ()));
            }
         }

         if (bOk)
         {
            XrSwapchainCreateInfo ChromeInfo = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
            ChromeInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT
               | XR_SWAPCHAIN_USAGE_SAMPLED_BIT
               | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
            ChromeInfo.format     = nVkFormat;
            ChromeInfo.sampleCount = 1;
            ChromeInfo.width      = static_cast<uint32_t> (nChromeWidth);
            ChromeInfo.height     = static_cast<uint32_t> (nChromeHeight);
            ChromeInfo.faceCount  = 1;
            ChromeInfo.arraySize  = 1;
            ChromeInfo.mipCount   = 1;
            if (XR_SUCCEEDED (xrCreateSwapchain (hSession, &ChromeInfo, &hChromeSwapchain)))
            {
               uint32_t nImg = 0;
               xrEnumerateSwapchainImages (hChromeSwapchain, 0, &nImg, nullptr);
               aChromeImage.resize (nImg, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
               xrEnumerateSwapchainImages (hChromeSwapchain, nImg, &nImg,
                  reinterpret_cast<XrSwapchainImageBaseHeader*> (aChromeImage.data ()));
            }

            XrSwapchainCreateInfo PointerInfo = ChromeInfo;
            PointerInfo.width  = 8;
            PointerInfo.height = 8;
            if (XR_SUCCEEDED (xrCreateSwapchain (hSession, &PointerInfo, &hPointerSwapchain)))
            {
               uint32_t nImg = 0;
               xrEnumerateSwapchainImages (hPointerSwapchain, 0, &nImg, nullptr);
               aPointerImage.resize (nImg, { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR });
               xrEnumerateSwapchainImages (hPointerSwapchain, nImg, &nImg,
                  reinterpret_cast<XrSwapchainImageBaseHeader*> (aPointerImage.data ()));
               aPointerReady.assign (nImg, 0);
            }
         }
      }

      return bOk;
   }

   bool SuggestProfile (const char* szProfile, const XrActionSuggestedBinding* aBind, uint32_t nCount)
   {
      bool bOk = false;
      XrPath pProfile = XR_NULL_PATH;
      if (XR_SUCCEEDED (xrStringToPath (hInstance, szProfile, &pProfile)))
      {
         XrInteractionProfileSuggestedBinding Suggest = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
         Suggest.interactionProfile     = pProfile;
         Suggest.suggestedBindings      = aBind;
         Suggest.countSuggestedBindings = nCount;
         XrResult nResult = xrSuggestInteractionProfileBindings (hInstance, &Suggest);
         if (XR_SUCCEEDED (nResult))
         {
            Log (IENGINE::kLOGLEVEL_Info, std::string ("Controller profile: ") + szProfile);
            bOk = true;
         }
         else
         {
            char szResult[XR_MAX_RESULT_STRING_SIZE] = {};
            xrResultToString (hInstance, nResult, szResult);
            Log (IENGINE::kLOGLEVEL_Warning,
               std::string ("Controller profile failed (") + szProfile + "): " + szResult);
         }
      }
      return bOk;
   }

   bool RayHitsChrome (const XrPosef& Pose, float dCx, float dCy, float dCz, float dW, float dH, float& dU, float& dV) const
   {
      bool bHit = false;
      dU = 0.0f;
      dV = 0.0f;
      float fx, fy, fz;
      RotateQuat (Pose.orientation, 0.0f, 0.0f, -1.0f, fx, fy, fz);
      if (std::fabs (fz) > 1e-5f  &&  dW > 1e-4f  &&  dH > 1e-4f)
      {
         float dT = (dCz - Pose.position.z) / fz;
         if (dT > 0.0f)
         {
            float dHitX = Pose.position.x + fx * dT;
            float dHitY = Pose.position.y + fy * dT;
            float dLocalX = dHitX - dCx;
            float dLocalY = dHitY - dCy;
            if (std::fabs (dLocalX) <= dW * 0.5f
             && std::fabs (dLocalY) <= dH * 0.5f)
            {
               dU = dLocalX / dW + 0.5f;
               dV = 0.5f - dLocalY / dH;
               bHit = true;
            }
         }
      }
      return bHit;
   }

   static float StickAxis (float dValue)
   {
      float dOut = 0.0f;
      if (dValue > kStickDeadzone)
         dOut = (dValue - kStickDeadzone) / (1.0f - kStickDeadzone);
      else if (dValue < -kStickDeadzone)
         dOut = (dValue + kStickDeadzone) / (1.0f - kStickDeadzone);
      if (dOut > 1.0f)
         dOut = 1.0f;
      if (dOut < -1.0f)
         dOut = -1.0f;
      return dOut;
   }

   bool CreateActions ()
   {
      bool bOk = false;
      XrActionSetCreateInfo SetInfo = { XR_TYPE_ACTION_SET_CREATE_INFO };
      std::strncpy (SetInfo.actionSetName, "sneeze", XR_MAX_ACTION_SET_NAME_SIZE);
      std::strncpy (SetInfo.localizedActionSetName, "Sneeze", XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE);
      if (XR_SUCCEEDED (xrCreateActionSet (hInstance, &SetInfo, &hActionSet)))
      {
         xrStringToPath (hInstance, "/user/hand/left",  &aHandPath[0]);
         xrStringToPath (hInstance, "/user/hand/right", &aHandPath[1]);

         XrActionCreateInfo ActInfo = { XR_TYPE_ACTION_CREATE_INFO };
         ActInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
         std::strncpy (ActInfo.actionName, "url_focus", XR_MAX_ACTION_NAME_SIZE);
         std::strncpy (ActInfo.localizedActionName, "URL Focus", XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
         xrCreateAction (hActionSet, &ActInfo, &hUrlFocus);

         ActInfo.countSubactionPaths = 2;
         ActInfo.subactionPaths      = aHandPath;
         ActInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
         std::strncpy (ActInfo.actionName, "aim", XR_MAX_ACTION_NAME_SIZE);
         std::strncpy (ActInfo.localizedActionName, "Aim", XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
         xrCreateAction (hActionSet, &ActInfo, &hAim);

         ActInfo.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
         std::strncpy (ActInfo.actionName, "trigger", XR_MAX_ACTION_NAME_SIZE);
         std::strncpy (ActInfo.localizedActionName, "Trigger", XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
         xrCreateAction (hActionSet, &ActInfo, &hTrigger);

         ActInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
         std::strncpy (ActInfo.actionName, "select", XR_MAX_ACTION_NAME_SIZE);
         std::strncpy (ActInfo.localizedActionName, "Select", XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
         xrCreateAction (hActionSet, &ActInfo, &hSelect);

         ActInfo.actionType = XR_ACTION_TYPE_VECTOR2F_INPUT;
         std::strncpy (ActInfo.actionName, "stick", XR_MAX_ACTION_NAME_SIZE);
         std::strncpy (ActInfo.localizedActionName, "Stick", XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
         xrCreateAction (hActionSet, &ActInfo, &hStick);

         ActInfo.actionType = XR_ACTION_TYPE_FLOAT_INPUT;
         std::strncpy (ActInfo.actionName, "squeeze", XR_MAX_ACTION_NAME_SIZE);
         std::strncpy (ActInfo.localizedActionName, "Squeeze", XR_MAX_LOCALIZED_ACTION_NAME_SIZE);
         xrCreateAction (hActionSet, &ActInfo, &hSqueeze);

         XrPath pAimL = XR_NULL_PATH, pAimR = XR_NULL_PATH;
         XrPath pTrigL = XR_NULL_PATH, pTrigR = XR_NULL_PATH;
         XrPath pSelL = XR_NULL_PATH, pSelR = XR_NULL_PATH;
         XrPath pA = XR_NULL_PATH, pX = XR_NULL_PATH, pMenu = XR_NULL_PATH;
         xrStringToPath (hInstance, "/user/hand/left/input/aim/pose", &pAimL);
         xrStringToPath (hInstance, "/user/hand/right/input/aim/pose", &pAimR);
         xrStringToPath (hInstance, "/user/hand/left/input/trigger/value", &pTrigL);
         xrStringToPath (hInstance, "/user/hand/right/input/trigger/value", &pTrigR);
         xrStringToPath (hInstance, "/user/hand/left/input/select/click", &pSelL);
         xrStringToPath (hInstance, "/user/hand/right/input/select/click", &pSelR);
         xrStringToPath (hInstance, "/user/hand/right/input/a/click", &pA);
         xrStringToPath (hInstance, "/user/hand/left/input/x/click", &pX);
         xrStringToPath (hInstance, "/user/hand/left/input/menu/click", &pMenu);
         XrPath pStickL = XR_NULL_PATH, pStickR = XR_NULL_PATH;
         xrStringToPath (hInstance, "/user/hand/left/input/thumbstick", &pStickL);
         xrStringToPath (hInstance, "/user/hand/right/input/thumbstick", &pStickR);
         XrPath pSqueezeL = XR_NULL_PATH, pSqueezeR = XR_NULL_PATH;
         xrStringToPath (hInstance, "/user/hand/left/input/squeeze/value", &pSqueezeL);
         xrStringToPath (hInstance, "/user/hand/right/input/squeeze/value", &pSqueezeR);

         XrActionSuggestedBinding aTouch[] = {
            { hAim, pAimL }, { hAim, pAimR },
            { hTrigger, pTrigL }, { hTrigger, pTrigR },
            { hUrlFocus, pA }, { hUrlFocus, pX }, { hUrlFocus, pMenu },
            { hStick, pStickL }, { hStick, pStickR },
            { hSqueeze, pSqueezeL }, { hSqueeze, pSqueezeR },
         };
         XrActionSuggestedBinding aSimple[] = {
            { hAim, pAimL }, { hAim, pAimR },
            { hSelect, pSelL }, { hSelect, pSelR }
         };

         // Suggest every profile we support. The runtime binds the one that
         // matches the hardware; skipping oculus after a successful plus
         // suggest leaves Quest 2/3 with no bindings.
         const uint32_t nTouch = static_cast<uint32_t> (sizeof (aTouch) / sizeof (aTouch[0]));
         SuggestProfile ("/interaction_profiles/meta/touch_controller_plus", aTouch, nTouch);
         SuggestProfile ("/interaction_profiles/meta/touch_plus_controller", aTouch, nTouch);
         SuggestProfile ("/interaction_profiles/oculus/touch_controller", aTouch, nTouch);
         SuggestProfile ("/interaction_profiles/facebook/touch_controller_pro", aTouch, nTouch);
         SuggestProfile ("/interaction_profiles/khr/simple_controller", aSimple, 4);

         if (hAim != XR_NULL_HANDLE)
         {
            for (int nHand = 0; nHand < 2; nHand++)
            {
               XrActionSpaceCreateInfo SpaceInfo = { XR_TYPE_ACTION_SPACE_CREATE_INFO };
               SpaceInfo.action            = hAim;
               SpaceInfo.subactionPath     = aHandPath[nHand];
               SpaceInfo.poseInActionSpace = IdentityPose ();
               xrCreateActionSpace (hSession, &SpaceInfo, &hAimSpace[nHand]);
            }
         }

         XrSessionActionSetsAttachInfo Attach = { XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
         Attach.countActionSets = 1;
         Attach.actionSets      = &hActionSet;
         if (XR_SUCCEEDED (xrAttachSessionActionSets (hSession, &Attach)))
            bOk = true;
         else
            Log (IENGINE::kLOGLEVEL_Error, "xrAttachSessionActionSets failed");
      }
      else
         Log (IENGINE::kLOGLEVEL_Error, "xrCreateActionSet failed");

      return bOk;
   }

   void PollActions ()
   {
      if (hActionSet == XR_NULL_HANDLE  ||  !bSessionRunning)
         return;

      XrActiveActionSet Active = { hActionSet, XR_NULL_PATH };
      XrActionsSyncInfo Sync = { XR_TYPE_ACTIONS_SYNC_INFO };
      Sync.countActiveActionSets = 1;
      Sync.activeActionSets = &Active;
      if (XR_FAILED (xrSyncActions (hSession, &Sync)))
         return;

      XrActionStateGetInfo GetInfo = { XR_TYPE_ACTION_STATE_GET_INFO };
      GetInfo.action = hUrlFocus;
      XrActionStateBoolean State = { XR_TYPE_ACTION_STATE_BOOLEAN };
      if (hUrlFocus != XR_NULL_HANDLE
       &&  XR_SUCCEEDED (xrGetActionStateBoolean (hSession, &GetInfo, &State)))
      {
         if (State.isActive  &&  State.changedSinceLastSync  &&  State.currentState)
            bUrlFocus.store (true);
      }

      bool bHoverAny = false;
      float dHoverU = 0.0f;
      float dHoverV = 0.0f;
      bool bClickHit = false;
      float dClickU = 0.0f;
      float dClickV = 0.0f;
      XrTime tmLocate = FrameState.predictedDisplayTime;
      if (tmLocate == 0)
      {
         bChromeHover.store (false);
         return;
      }

      float dCx, dCy, dCz, dW, dH;
      {
         std::lock_guard<std::mutex> lock (mxChrome);
         dCx = dChromeX;
         dCy = dChromeY;
         dCz = dChromeZ;
         dW  = dChromeW;
         dH  = dChromeH;
      }

      bHeadOri = false;
      bHeadPos = false;
      {
         XrSpaceLocation Head = { XR_TYPE_SPACE_LOCATION };
         if (hViewSpace != XR_NULL_HANDLE
          &&  XR_SUCCEEDED (xrLocateSpace (hViewSpace, hSpace, tmLocate, &Head))
          &&  (Head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0)
         {
            float aPos[3], aDir[3], aUp[3];
            ConvertPoseToSneeze (Head.pose, aPos, aDir, aUp);
            aHeadF[0] = aDir[0];
            aHeadF[1] = aDir[1];
            aHeadF[2] = aDir[2];
            bHeadOri = true;
            if ((Head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0)
            {
               aHeadPos[0] = aPos[0];
               aHeadPos[1] = aPos[1];
               aHeadPos[2] = aPos[2];
               bHeadPos = true;
            }
         }
      }

      bCtrlFwd = false;
      if (hAimSpace[0] != XR_NULL_HANDLE  &&  hSpace != XR_NULL_HANDLE)
      {
         XrSpaceLocation Ctrl = { XR_TYPE_SPACE_LOCATION };
         if (XR_SUCCEEDED (xrLocateSpace (hAimSpace[0], hSpace, tmLocate, &Ctrl))
          &&  (Ctrl.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0)
         {
            float aPos[3], aDir[3], aUp[3];
            ConvertPoseToSneeze (Ctrl.pose, aPos, aDir, aUp);
            aCtrlF[0] = aDir[0];
            aCtrlF[1] = aDir[1];
            aCtrlF[2] = aDir[2];
            bCtrlFwd = true;
         }
      }

      for (int nHand = 0; nHand < 2; nHand++)
      {
         GetInfo.action = hStick;
         GetInfo.subactionPath = aHandPath[nHand];
         XrActionStateVector2f Stick = { XR_TYPE_ACTION_STATE_VECTOR2F };
         aStick[nHand][0] = 0.0f;
         aStick[nHand][1] = 0.0f;
         if (hStick != XR_NULL_HANDLE
          &&  XR_SUCCEEDED (xrGetActionStateVector2f (hSession, &GetInfo, &Stick))
          &&  Stick.isActive)
         {
            aStick[nHand][0] = StickAxis (Stick.currentState.x);
            aStick[nHand][1] = StickAxis (Stick.currentState.y);
         }

         GetInfo.action = hSqueeze;
         XrActionStateFloat Squeeze = { XR_TYPE_ACTION_STATE_FLOAT };
         aSqueeze[nHand] = 0.0f;
         if (hSqueeze != XR_NULL_HANDLE
          &&  XR_SUCCEEDED (xrGetActionStateFloat (hSession, &GetInfo, &Squeeze))
          &&  Squeeze.isActive)
            aSqueeze[nHand] = std::max (0.0f, std::min (1.0f, Squeeze.currentState));

         bHandActive[nHand] = false;
         if (hAimSpace[nHand] == XR_NULL_HANDLE)
            continue;

         XrSpaceLocation Location = { XR_TYPE_SPACE_LOCATION };
         if (XR_FAILED (xrLocateSpace (hAimSpace[nHand], hViewSpace, tmLocate, &Location)))
            continue;
         if ((Location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) == 0
          ||  (Location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) == 0)
            continue;

         aHandPose[nHand]   = Location.pose;
         bHandActive[nHand] = true;
         static bool s_bLoggedHand = false;
         if (!s_bLoggedHand)
         {
            s_bLoggedHand = true;
            Log (IENGINE::kLOGLEVEL_Info, "Controller aim pose active");
         }
         float dU = 0.0f;
         float dV = 0.0f;
         bool bHover = RayHitsChrome (Location.pose, dCx, dCy, dCz, dW, dH, dU, dV);
         if (bHover)
         {
            bHoverAny = true;
            dHoverU = dU;
            dHoverV = dV;
         }

         bool bClick = false;
         GetInfo.action         = hTrigger;
         GetInfo.subactionPath  = aHandPath[nHand];
         XrActionStateFloat Trigger = { XR_TYPE_ACTION_STATE_FLOAT };
         bool bHeld = false;
         if (hTrigger != XR_NULL_HANDLE
          &&  XR_SUCCEEDED (xrGetActionStateFloat (hSession, &GetInfo, &Trigger))
          &&  Trigger.isActive)
            bHeld = (Trigger.currentState > 0.7f);

         GetInfo.action = hSelect;
         XrActionStateBoolean Select = { XR_TYPE_ACTION_STATE_BOOLEAN };
         if (hSelect != XR_NULL_HANDLE
          &&  XR_SUCCEEDED (xrGetActionStateBoolean (hSession, &GetInfo, &Select))
          &&  Select.isActive
          &&  Select.changedSinceLastSync
          &&  Select.currentState)
            bClick = true;

         if (bHeld  &&  !bTriggerHeld[nHand])
            bClick = true;
         bTriggerHeld[nHand] = bHeld;

         if (bClick  &&  bHover)
         {
            bClickHit = true;
            dClickU = dU;
            dClickV = dV;
         }
      }

      float dTurn = aStick[1][0];
      if (bSnapLatched)
      {
         if (std::fabs (dTurn) < 0.35f)
            bSnapLatched = false;
      }
      else if (dTurn > 0.55f)
      {
         dSnapYaw = kSnapYaw;
         bSnapLatched = true;
      }
      else if (dTurn < -0.55f)
      {
         dSnapYaw = -kSnapYaw;
         bSnapLatched = true;
      }

      bChromeHover.store (bHoverAny);
      {
         std::lock_guard<std::mutex> lock (mxChrome);
         dChromeHoverU = dHoverU;
         dChromeHoverV = dHoverV;
         if (bClickHit)
         {
            bChromeClick  = true;
            dChromeClickU = dClickU;
            dChromeClickV = dClickV;
         }
      }
   }

   void PollEvents ()
   {
      XrEventDataBuffer Event = { XR_TYPE_EVENT_DATA_BUFFER };
      while (xrPollEvent (hInstance, &Event) == XR_SUCCESS)
      {
         if (Event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)
         {
            auto* pChanged = reinterpret_cast<XrEventDataSessionStateChanged*> (&Event);
            const char* szState = "OTHER";
            if (pChanged->state == XR_SESSION_STATE_IDLE)
               szState = "IDLE";
            else if (pChanged->state == XR_SESSION_STATE_READY)
               szState = "READY";
            else if (pChanged->state == XR_SESSION_STATE_SYNCHRONIZED)
               szState = "SYNCHRONIZED";
            else if (pChanged->state == XR_SESSION_STATE_VISIBLE)
               szState = "VISIBLE";
            else if (pChanged->state == XR_SESSION_STATE_FOCUSED)
               szState = "FOCUSED";
            else if (pChanged->state == XR_SESSION_STATE_STOPPING)
               szState = "STOPPING";
            else if (pChanged->state == XR_SESSION_STATE_EXITING)
               szState = "EXITING";
            else if (pChanged->state == XR_SESSION_STATE_LOSS_PENDING)
               szState = "LOSS_PENDING";
            Log (IENGINE::kLOGLEVEL_Info, std::string ("Session state: ") + szState);

            if (pChanged->state == XR_SESSION_STATE_READY)
            {
               XrSessionBeginInfo Begin = { XR_TYPE_SESSION_BEGIN_INFO };
               Begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
               if (XR_SUCCEEDED (xrBeginSession (hSession, &Begin)))
                  bSessionRunning = true;
               else
                  Log (IENGINE::kLOGLEVEL_Error, "xrBeginSession failed");
            }
            else if (pChanged->state == XR_SESSION_STATE_STOPPING)
            {
               xrEndSession (hSession);
               bSessionRunning = false;
            }
            else if (pChanged->state == XR_SESSION_STATE_EXITING
                  ||  pChanged->state == XR_SESSION_STATE_LOSS_PENDING)
            {
               bSessionRunning = false;
               bSessionReady = false;
            }
         }
         Event = { XR_TYPE_EVENT_DATA_BUFFER };
      }
   }

   bool EnsureChromeUpload (VkDeviceSize nBytes)
   {
      bool bOk = (hCmd != VK_NULL_HANDLE  &&  nStagingSize >= nBytes);

      if (!bOk  &&  hVkDevice != VK_NULL_HANDLE  &&  hVkPhysical != VK_NULL_HANDLE)
      {
         if (hCmdPool == VK_NULL_HANDLE)
         {
            VkCommandPoolCreateInfo PoolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
            PoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            PoolInfo.queueFamilyIndex = nQueueFamily;
            if (vkCreateCommandPool (hVkDevice, &PoolInfo, nullptr, &hCmdPool) == VK_SUCCESS)
            {
               VkCommandBufferAllocateInfo Alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
               Alloc.commandPool = hCmdPool;
               Alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
               Alloc.commandBufferCount = 1;
               vkAllocateCommandBuffers (hVkDevice, &Alloc, &hCmd);
            }
         }

         if (hStaging == VK_NULL_HANDLE  ||  nStagingSize < nBytes)
         {
            if (hStaging != VK_NULL_HANDLE)
            {
               vkDestroyBuffer (hVkDevice, hStaging, nullptr);
               hStaging = VK_NULL_HANDLE;
            }
            if (hStagingMem != VK_NULL_HANDLE)
            {
               vkFreeMemory (hVkDevice, hStagingMem, nullptr);
               hStagingMem = VK_NULL_HANDLE;
            }

            VkBufferCreateInfo Buf = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            Buf.size = nBytes;
            Buf.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            Buf.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            if (vkCreateBuffer (hVkDevice, &Buf, nullptr, &hStaging) == VK_SUCCESS)
            {
               VkMemoryRequirements Req = {};
               vkGetBufferMemoryRequirements (hVkDevice, hStaging, &Req);
               VkPhysicalDeviceMemoryProperties Mem = {};
               vkGetPhysicalDeviceMemoryProperties (hVkPhysical, &Mem);
               uint32_t nType = 0xFFFFFFFFu;
               for (uint32_t i = 0; i < Mem.memoryTypeCount; i++)
               {
                  if ((Req.memoryTypeBits & (1u << i))
                   && (Mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
                   && (Mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                     nType = i;
               }
               if (nType != 0xFFFFFFFFu)
               {
                  VkMemoryAllocateInfo Ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                  Ai.allocationSize = Req.size;
                  Ai.memoryTypeIndex = nType;
                  if (vkAllocateMemory (hVkDevice, &Ai, nullptr, &hStagingMem) == VK_SUCCESS)
                  {
                     vkBindBufferMemory (hVkDevice, hStaging, hStagingMem, 0);
                     nStagingSize = nBytes;
                  }
               }
            }
         }

         bOk = (hCmd != VK_NULL_HANDLE  &&  hStaging != VK_NULL_HANDLE  &&  nStagingSize >= nBytes);
      }

      return bOk;
   }

   void UploadChrome (VkImage hImage)
   {
      std::vector<uint8_t> aCopy;
      int nW = 0, nH = 0;
      {
         std::lock_guard<std::mutex> lock (mxChrome);
         if (bChromeDirty  &&  !aChromePixels.empty ())
         {
            aCopy = aChromePixels;
            nW = nChromePixelW;
            nH = nChromePixelH;
            bChromeDirty = false;
         }
      }

      if (hImage != VK_NULL_HANDLE  &&  !aCopy.empty ()  &&  nW > 0  &&  nH > 0
       &&  EnsureChromeUpload (static_cast<VkDeviceSize> (aCopy.size ()))
       &&  hVkQueue != VK_NULL_HANDLE)
      {
         void* pMap = nullptr;
         if (vkMapMemory (hVkDevice, hStagingMem, 0, aCopy.size (), 0, &pMap) == VK_SUCCESS)
         {
            std::memcpy (pMap, aCopy.data (), aCopy.size ());
            vkUnmapMemory (hVkDevice, hStagingMem);

            vkQueueWaitIdle (hVkQueue);
            vkResetCommandBuffer (hCmd, 0);

            VkCommandBufferBeginInfo Begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            Begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer (hCmd, &Begin);

            VkImageMemoryBarrier ToDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            ToDst.srcAccessMask = 0;
            ToDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            ToDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ToDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            ToDst.image = hImage;
            ToDst.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            ToDst.subresourceRange.levelCount = 1;
            ToDst.subresourceRange.layerCount = 1;
            vkCmdPipelineBarrier (hCmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ToDst);

            VkBufferImageCopy Region = {};
            Region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            Region.imageSubresource.layerCount = 1;
            Region.imageExtent = { static_cast<uint32_t> (nW), static_cast<uint32_t> (nH), 1 };
            vkCmdCopyBufferToImage (hCmd, hStaging, hImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &Region);

            VkImageMemoryBarrier ToRead = ToDst;
            ToRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            ToRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            ToRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            ToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            vkCmdPipelineBarrier (hCmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ToRead);

            vkEndCommandBuffer (hCmd);

            VkSubmitInfo Submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
            Submit.commandBufferCount = 1;
            Submit.pCommandBuffers = &hCmd;
            vkQueueSubmit (hVkQueue, 1, &Submit, VK_NULL_HANDLE);
            vkQueueWaitIdle (hVkQueue);
         }
      }
   }

   void UploadRgba (VkImage hImage, const uint8_t* pRgba, int nW, int nH)
   {
      if (hImage == VK_NULL_HANDLE  ||  !pRgba  ||  nW <= 0  ||  nH <= 0)
         return;
      const size_t nBytes = static_cast<size_t> (nW) * static_cast<size_t> (nH) * 4u;
      if (!EnsureChromeUpload (static_cast<VkDeviceSize> (nBytes))  ||  hVkQueue == VK_NULL_HANDLE)
         return;
      void* pMap = nullptr;
      if (vkMapMemory (hVkDevice, hStagingMem, 0, nBytes, 0, &pMap) != VK_SUCCESS)
         return;
      std::memcpy (pMap, pRgba, nBytes);
      vkUnmapMemory (hVkDevice, hStagingMem);
      vkQueueWaitIdle (hVkQueue);
      vkResetCommandBuffer (hCmd, 0);
      VkCommandBufferBeginInfo Begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
      Begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer (hCmd, &Begin);
      VkImageMemoryBarrier ToDst = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      ToDst.srcAccessMask = 0;
      ToDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      ToDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      ToDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      ToDst.image = hImage;
      ToDst.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      ToDst.subresourceRange.levelCount = 1;
      ToDst.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier (hCmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ToDst);
      VkBufferImageCopy Region = {};
      Region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      Region.imageSubresource.layerCount = 1;
      Region.imageExtent = { static_cast<uint32_t> (nW), static_cast<uint32_t> (nH), 1 };
      vkCmdCopyBufferToImage (hCmd, hStaging, hImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &Region);
      VkImageMemoryBarrier ToRead = ToDst;
      ToRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      ToRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      ToRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      ToRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      vkCmdPipelineBarrier (hCmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ToRead);
      vkEndCommandBuffer (hCmd);
      VkSubmitInfo Submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
      Submit.commandBufferCount = 1;
      Submit.pCommandBuffers = &hCmd;
      vkQueueSubmit (hVkQueue, 1, &Submit, VK_NULL_HANDLE);
      vkQueueWaitIdle (hVkQueue);
   }
#endif
};

XR_RUNTIME::XR_RUNTIME (ENGINE* pEngine) : m_pImpl (new Impl ())
{
   m_pImpl->m_pEngine = pEngine;
}

XR_RUNTIME::~XR_RUNTIME ()
{
#if defined(__ANDROID__)
   m_pImpl->ReleaseGpuHelpers ();
   m_pImpl->DestroySession ();
#endif
   if (m_pImpl->hInstance != XR_NULL_HANDLE)
   {
      xrDestroyInstance (m_pImpl->hInstance);
      m_pImpl->hInstance = XR_NULL_HANDLE;
   }
   delete m_pImpl;
}

bool XR_RUNTIME::Initialize ()
{
   bool bOk = true;

#if defined(__ANDROID__)
   // Instance first so Filament can wrap vkCreateInstance with
   // xrCreateVulkanInstanceKHR. No SDL window is created on Quest, so this
   // no longer races ANativeWindow.
   m_pImpl->CreateInstance ();
   if (m_pImpl->bHasRuntime)
      m_pImpl->PrepareGraphics ();
   bOk = true;
#else
#ifdef _WIN32
   _putenv_s ("XR_LOADER_DEBUG", "none");
#else
   setenv ("XR_LOADER_DEBUG", "none", 1);
#endif

   XrApplicationInfo pAppInfo = {};
   std::strncpy (pAppInfo.applicationName, "Sneeze", XR_MAX_APPLICATION_NAME_SIZE);
   pAppInfo.applicationVersion = 1;
   std::strncpy (pAppInfo.engineName, "MBE", XR_MAX_ENGINE_NAME_SIZE);
   pAppInfo.engineVersion = 1;
   pAppInfo.apiVersion    = XR_API_VERSION_1_0;

   XrInstanceCreateInfo pCreateInfo = { XR_TYPE_INSTANCE_CREATE_INFO };
   pCreateInfo.applicationInfo        = pAppInfo;
   pCreateInfo.enabledApiLayerCount   = 0;
   pCreateInfo.enabledExtensionCount  = 0;

   XrResult nResult = xrCreateInstance (&pCreateInfo, &m_pImpl->hInstance);
   if (XR_FAILED (nResult))
   {
      m_pImpl->bHasRuntime = false;
      m_pImpl->m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "XR_RUNTIME",
         "OpenXR loader initialized - no XR runtime detected (code " + std::to_string (nResult) + ")");
      m_pImpl->m_pEngine->Log (IENGINE::kLOGLEVEL_Warning, "XR_RUNTIME",
         "This is normal on machines without a VR/AR headset or runtime installed.");
   }
   else
   {
      m_pImpl->bHasRuntime = true;

      XrInstanceProperties pProps = { XR_TYPE_INSTANCE_PROPERTIES };
      if (XR_SUCCEEDED (xrGetInstanceProperties (m_pImpl->hInstance, &pProps)))
      {
         m_pImpl->sRuntimeName = pProps.runtimeName;
         m_pImpl->m_pEngine->Log (IENGINE::kLOGLEVEL_Info, "XR_RUNTIME",
            "OpenXR " + std::to_string (XR_VERSION_MAJOR (XR_CURRENT_API_VERSION)) + "."
            + std::to_string (XR_VERSION_MINOR (XR_CURRENT_API_VERSION)) + "."
            + std::to_string (XR_VERSION_PATCH (XR_CURRENT_API_VERSION))
            + " initialized - runtime: " + pProps.runtimeName
            + " (v" + std::to_string (XR_VERSION_MAJOR (pProps.runtimeVersion)) + "."
            + std::to_string (XR_VERSION_MINOR (pProps.runtimeVersion)) + "."
            + std::to_string (XR_VERSION_PATCH (pProps.runtimeVersion)) + ")");
      }
   }
#endif

   return bOk;
}

bool XR_RUNTIME::HasRuntime () const          { return m_pImpl->bHasRuntime;   }
std::string XR_RUNTIME::GetRuntimeName () const { return m_pImpl->sRuntimeName; }

bool XR_RUNTIME::WantsSession () const
{
   bool bWant = false;
#if defined(__ANDROID__)
   bWant = true;
#endif
   return bWant;
}

bool XR_RUNTIME::PrepareGraphics ()
{
   bool bOk = false;
#if defined(__ANDROID__)
   bOk = m_pImpl->PrepareGraphics ();
#endif
   return bOk;
}

const XR_RUNTIME::XR_VULKAN_CREATE* XR_RUNTIME::VulkanCreateHooks () const
{
   const XR_VULKAN_CREATE* pHooks = nullptr;
#if defined(__ANDROID__)
   if (m_pImpl->VulkanCreate.fnCreateInstance)
      pHooks = &m_pImpl->VulkanCreate;
#endif
   return pHooks;
}

bool XR_RUNTIME::BindGraphics (uint64_t nInstance, uint64_t nPhysicalDevice, uint64_t nDevice,
                               uint64_t nQueue, uint32_t nQueueFamily, uint32_t nQueueIndex)
{
   bool bOk = false;

#if defined(__ANDROID__)
   if (m_pImpl->hSession != XR_NULL_HANDLE)
      bOk = true;
   else
   {
      if (m_pImpl->hInstance == XR_NULL_HANDLE)
         m_pImpl->CreateInstance ();

      if (m_pImpl->hInstance != XR_NULL_HANDLE)
      {
         if (!m_pImpl->pfnGetVkReqs)
         {
            xrGetInstanceProcAddr (m_pImpl->hInstance, "xrGetVulkanGraphicsRequirements2KHR",
               reinterpret_cast<PFN_xrVoidFunction*> (&m_pImpl->pfnGetVkReqs));
         }

         if (m_pImpl->pfnGetVkReqs)
         {
            XrSystemGetInfo SysInfo = { XR_TYPE_SYSTEM_GET_INFO };
            SysInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
            if (XR_SUCCEEDED (xrGetSystem (m_pImpl->hInstance, &SysInfo, &m_pImpl->hSystem)))
            {
               XrGraphicsRequirementsVulkan2KHR Reqs = { XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR };
               m_pImpl->pfnGetVkReqs (m_pImpl->hInstance, m_pImpl->hSystem, &Reqs);

               XrGraphicsBindingVulkan2KHR Binding = { XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR };
               Binding.instance         = reinterpret_cast<VkInstance> (static_cast<uintptr_t> (nInstance));
               Binding.physicalDevice   = reinterpret_cast<VkPhysicalDevice> (static_cast<uintptr_t> (nPhysicalDevice));
               Binding.device           = reinterpret_cast<VkDevice> (static_cast<uintptr_t> (nDevice));
               Binding.queueFamilyIndex = nQueueFamily;
               Binding.queueIndex       = nQueueIndex;

               m_pImpl->hVkDevice    = Binding.device;
               m_pImpl->hVkPhysical  = Binding.physicalDevice;
               m_pImpl->hVkQueue     = reinterpret_cast<VkQueue> (static_cast<uintptr_t> (nQueue));
               m_pImpl->nQueueFamily = nQueueFamily;

               XrSessionCreateInfo SessionInfo = { XR_TYPE_SESSION_CREATE_INFO };
               SessionInfo.next     = &Binding;
               SessionInfo.systemId = m_pImpl->hSystem;
               XrResult nSession = xrCreateSession (m_pImpl->hInstance, &SessionInfo, &m_pImpl->hSession);
               if (XR_FAILED (nSession))
               {
                  char szResult[XR_MAX_RESULT_STRING_SIZE] = {};
                  xrResultToString (m_pImpl->hInstance, nSession, szResult);
                  m_pImpl->Log (IENGINE::kLOGLEVEL_Error,
                     std::string ("xrCreateSession failed: ") + szResult
                     + " (" + std::to_string (nSession) + ")");
               }
               else
               {
                  XrReferenceSpaceCreateInfo SpaceInfo = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
                  SpaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
                  SpaceInfo.poseInReferenceSpace = IdentityPose ();
                  xrCreateReferenceSpace (m_pImpl->hSession, &SpaceInfo, &m_pImpl->hSpace);

                  SpaceInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
                  xrCreateReferenceSpace (m_pImpl->hSession, &SpaceInfo, &m_pImpl->hViewSpace);

                  m_pImpl->CreateActions ();
                  if (m_pImpl->CreateSwapchains ())
                  {
                     m_pImpl->bSessionReady = true;
                     bOk = true;
                     m_pImpl->Log (IENGINE::kLOGLEVEL_Info,
                        "Vulkan2 session ready (" + std::to_string (m_pImpl->nWidth) + "x"
                        + std::to_string (m_pImpl->nHeight) + " stereo)");
                  }
                  else
                     m_pImpl->Log (IENGINE::kLOGLEVEL_Error, "Failed to create stereo swapchains");
               }
            }
            else
               m_pImpl->Log (IENGINE::kLOGLEVEL_Error, "xrGetSystem failed (no HMD)");
         }
         else
            m_pImpl->Log (IENGINE::kLOGLEVEL_Error, "Vulkan2 graphics requirements entry missing");
      }
      else
         m_pImpl->Log (IENGINE::kLOGLEVEL_Error, "OpenXR instance or Vulkan2 extension missing");
   }
#else
   (void) nInstance; (void) nPhysicalDevice; (void) nDevice;
   (void) nQueue; (void) nQueueFamily; (void) nQueueIndex;
#endif

   return bOk;
}

void XR_RUNTIME::ReleaseGpuHelpers ()
{
#if defined(__ANDROID__)
   m_pImpl->ReleaseGpuHelpers ();
#endif
}

void XR_RUNTIME::UnbindGraphics ()
{
#if defined(__ANDROID__)
   m_pImpl->ReleaseGpuHelpers ();
   m_pImpl->DestroySession ();
   m_pImpl->hVkDevice   = VK_NULL_HANDLE;
   m_pImpl->hVkPhysical = VK_NULL_HANDLE;
   m_pImpl->hVkQueue    = VK_NULL_HANDLE;
   m_pImpl->Log (IENGINE::kLOGLEVEL_Info, "OpenXR session unbound");
#endif
}

bool XR_RUNTIME::HasSession () const
{
#if defined(__ANDROID__)
   return m_pImpl->bSessionReady;
#else
   return false;
#endif
}

int XR_RUNTIME::RecommendedWidth () const
{
#if defined(__ANDROID__)
   return m_pImpl->nWidth;
#else
   return 0;
#endif
}

int XR_RUNTIME::RecommendedHeight () const
{
#if defined(__ANDROID__)
   return m_pImpl->nHeight;
#else
   return 0;
#endif
}

bool XR_RUNTIME::WaitFrame ()
{
   bool bOk = false;

#if defined(__ANDROID__)
   if (m_pImpl->hSession != XR_NULL_HANDLE)
   {
      m_pImpl->PollEvents ();
      if (m_pImpl->bSessionRunning)
      {
         XrFrameWaitInfo WaitInfo = { XR_TYPE_FRAME_WAIT_INFO };
         m_pImpl->FrameState = { XR_TYPE_FRAME_STATE };
         if (XR_SUCCEEDED (xrWaitFrame (m_pImpl->hSession, &WaitInfo, &m_pImpl->FrameState)))
         {
            m_pImpl->bFrameWaited  = true;
            m_pImpl->bShouldRender = m_pImpl->FrameState.shouldRender;
            m_pImpl->PollActions ();
            bOk = true;
            static bool s_bLoggedWait = false;
            if (!s_bLoggedWait)
            {
               s_bLoggedWait = true;
               m_pImpl->Log (IENGINE::kLOGLEVEL_Info,
                  m_pImpl->bShouldRender ? "xrWaitFrame running (shouldRender)"
                                         : "xrWaitFrame running (skip GPU)");
            }
         }
      }
   }
#endif

   return bOk;
}

bool XR_RUNTIME::ShouldRender () const
{
#if defined(__ANDROID__)
   return m_pImpl->bShouldRender;
#else
   return false;
#endif
}

bool XR_RUNTIME::BeginFrame ()
{
   bool bOk = false;

#if defined(__ANDROID__)
   if (m_pImpl->bFrameWaited)
   {
      XrFrameBeginInfo BeginInfo = { XR_TYPE_FRAME_BEGIN_INFO };
      bOk = XR_SUCCEEDED (xrBeginFrame (m_pImpl->hSession, &BeginInfo));
   }
#endif

   return bOk;
}

int XR_RUNTIME::ViewCount () const
{
#if defined(__ANDROID__)
   return static_cast<int> (m_pImpl->nViewCount);
#else
   return 0;
#endif
}

bool XR_RUNTIME::AcquireView (int nEye, XR_VIEW& View)
{
   bool bOk = false;

#if defined(__ANDROID__)
   if (nEye >= 0  &&  nEye < 2  &&  m_pImpl->hSwapchain[nEye] != XR_NULL_HANDLE)
   {
      XrViewLocateInfo LocateInfo = { XR_TYPE_VIEW_LOCATE_INFO };
      LocateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
      LocateInfo.displayTime           = m_pImpl->FrameState.predictedDisplayTime;
      LocateInfo.space                 = m_pImpl->hSpace;
      XrViewState ViewState = { XR_TYPE_VIEW_STATE };
      uint32_t nLocated = 2;
      if (nEye == 0)
      {
         if (XR_SUCCEEDED (xrLocateViews (m_pImpl->hSession, &LocateInfo, &ViewState, 2, &nLocated, m_pImpl->aView)))
            m_pImpl->nViewStateFlags = ViewState.viewStateFlags;
         else
            m_pImpl->nViewStateFlags = 0;
      }

      XrSwapchainImageAcquireInfo AcquireInfo = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
      uint32_t nIx = 0;
      if (XR_SUCCEEDED (xrAcquireSwapchainImage (m_pImpl->hSwapchain[nEye], &AcquireInfo, &nIx))
       &&  nIx < m_pImpl->aImage[nEye].size ())
      {
         XrSwapchainImageWaitInfo WaitInfo = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
         WaitInfo.timeout = XR_INFINITE_DURATION;
         if (XR_SUCCEEDED (xrWaitSwapchainImage (m_pImpl->hSwapchain[nEye], &WaitInfo)))
         {
            m_pImpl->nAcquired[nEye] = nIx;
            m_pImpl->bAcquired[nEye] = true;

            ConvertPoseToSneeze (m_pImpl->aView[nEye].pose, View.aPosition, View.aDirection, View.aUp);

            View.bOrientationValid = (m_pImpl->nViewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0;
            View.bPositionValid    = (m_pImpl->nViewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;

            const XrFovf& Fov = m_pImpl->aView[nEye].fov;
            View.fAngleLeft  = Fov.angleLeft;
            View.fAngleRight = Fov.angleRight;
            View.fAngleUp    = Fov.angleUp;
            View.fAngleDown  = Fov.angleDown;
            View.fFovY   = Fov.angleUp - Fov.angleDown;
            const float dTanH = std::tan (Fov.angleRight) - std::tan (Fov.angleLeft);
            const float dTanV = std::tan (Fov.angleUp) - std::tan (Fov.angleDown);
            View.fAspect = (dTanV > 1e-6f) ? (dTanH / dTanV) : 1.0f;
            View.nImage    = static_cast<uint64_t> (reinterpret_cast<uintptr_t> (m_pImpl->aImage[nEye][nIx].image));
            View.nVkFormat = static_cast<uint32_t> (m_pImpl->nVkFormat);
            View.nWidth    = m_pImpl->nWidth;
            View.nHeight   = m_pImpl->nHeight;
            View.nSwapchainIx = nIx;

            m_pImpl->aProjView[nEye] = { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
            m_pImpl->aProjView[nEye].pose = m_pImpl->aView[nEye].pose;
            m_pImpl->aProjView[nEye].fov  = m_pImpl->aView[nEye].fov;
            m_pImpl->aProjView[nEye].subImage.swapchain = m_pImpl->hSwapchain[nEye];
            m_pImpl->aProjView[nEye].subImage.imageRect.offset = { 0, 0 };
            m_pImpl->aProjView[nEye].subImage.imageRect.extent = { m_pImpl->nWidth, m_pImpl->nHeight };

            bOk = true;
         }
      }
   }
#else
   (void) nEye; (void) View;
#endif

   return bOk;
}

void XR_RUNTIME::ReleaseView (int nEye)
{
#if defined(__ANDROID__)
   if (nEye >= 0  &&  nEye < 2  &&  m_pImpl->bAcquired[nEye])
   {
      XrSwapchainImageReleaseInfo ReleaseInfo = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
      xrReleaseSwapchainImage (m_pImpl->hSwapchain[nEye], &ReleaseInfo);
      m_pImpl->bAcquired[nEye] = false;
   }
#else
   (void) nEye;
#endif
}

void XR_RUNTIME::EndFrame ()
{
#if defined(__ANDROID__)
   if (!m_pImpl->bFrameWaited)
      return;

   float dChromeX, dChromeY, dChromeZ, dChromeW, dChromeH;
   {
      std::lock_guard<std::mutex> lock (m_pImpl->mxChrome);
      dChromeX = m_pImpl->dChromeX;
      dChromeY = m_pImpl->dChromeY;
      dChromeZ = m_pImpl->dChromeZ;
      dChromeW = m_pImpl->dChromeW;
      dChromeH = m_pImpl->dChromeH;
   }

   bool bPass = m_pImpl->bPassthrough.load ()  &&  m_pImpl->bAlphaBlend;

   XrCompositionLayerProjection Projection = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
   Projection.space = m_pImpl->hSpace;
   Projection.viewCount = 2;
   Projection.views = m_pImpl->aProjView;
   if (bPass)
      Projection.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;

   XrCompositionLayerQuad Quad = { XR_TYPE_COMPOSITION_LAYER_QUAD };
   Quad.space = m_pImpl->hViewSpace;
   Quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
   Quad.subImage.swapchain = m_pImpl->hChromeSwapchain;
   Quad.subImage.imageRect.offset = { 0, 0 };
   Quad.subImage.imageRect.extent = { m_pImpl->nChromeWidth, m_pImpl->nChromeHeight };
   Quad.pose = IdentityPose ();
   Quad.pose.position.x = dChromeX;
   Quad.pose.position.y = dChromeY;
   Quad.pose.position.z = dChromeZ;
   Quad.size.width  = dChromeW;
   Quad.size.height = dChromeH;
   Quad.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;

   XrCompositionLayerQuad aHandQuad[6] = {};
   const XrCompositionLayerBaseHeader* aLayer[8] = {};
   uint32_t nLayer = 0;
   if (m_pImpl->bShouldRender)
      aLayer[nLayer++] = reinterpret_cast<const XrCompositionLayerBaseHeader*> (&Projection);

   // The URL bar is the browser window on Quest. Submit it even when the
   // runtime asks us to skip the world, otherwise the headset stays black.
   if (m_pImpl->hChromeSwapchain != XR_NULL_HANDLE  &&  m_pImpl->hViewSpace != XR_NULL_HANDLE)
   {
      uint32_t nIx = 0;
      XrSwapchainImageAcquireInfo AcquireInfo = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
      if (XR_SUCCEEDED (xrAcquireSwapchainImage (m_pImpl->hChromeSwapchain, &AcquireInfo, &nIx)))
      {
         XrSwapchainImageWaitInfo WaitInfo = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
         WaitInfo.timeout = XR_INFINITE_DURATION;
         xrWaitSwapchainImage (m_pImpl->hChromeSwapchain, &WaitInfo);
         if (nIx < m_pImpl->aChromeImage.size ())
            m_pImpl->UploadChrome (m_pImpl->aChromeImage[nIx].image);
         XrSwapchainImageReleaseInfo ReleaseInfo = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
         xrReleaseSwapchainImage (m_pImpl->hChromeSwapchain, &ReleaseInfo);
         aLayer[nLayer++] = reinterpret_cast<const XrCompositionLayerBaseHeader*> (&Quad);
      }
   }

   if (m_pImpl->bShouldRender)
   {
      bool bAnyHand = m_pImpl->bHandActive[0]  ||  m_pImpl->bHandActive[1];
      if (bAnyHand
       &&  m_pImpl->hPointerSwapchain != XR_NULL_HANDLE  &&  m_pImpl->hViewSpace != XR_NULL_HANDLE)
      {
         uint32_t nIx = 0;
         XrSwapchainImageAcquireInfo AcquireInfo = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
         if (XR_SUCCEEDED (xrAcquireSwapchainImage (m_pImpl->hPointerSwapchain, &AcquireInfo, &nIx)))
         {
            XrSwapchainImageWaitInfo WaitInfo = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
            WaitInfo.timeout = XR_INFINITE_DURATION;
            xrWaitSwapchainImage (m_pImpl->hPointerSwapchain, &WaitInfo);
            if (nIx < m_pImpl->aPointerImage.size ())
            {
               if (nIx >= m_pImpl->aPointerReady.size ())
                  m_pImpl->aPointerReady.assign (m_pImpl->aPointerImage.size (), 0);
               if (!m_pImpl->aPointerReady[nIx])
               {
                  uint8_t aWhite[8 * 8 * 4];
                  std::memset (aWhite, 255, sizeof (aWhite));
                  m_pImpl->UploadRgba (m_pImpl->aPointerImage[nIx].image, aWhite, 8, 8);
                  m_pImpl->aPointerReady[nIx] = 1;
               }
            }
            XrSwapchainImageReleaseInfo ReleaseInfo = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            xrReleaseSwapchainImage (m_pImpl->hPointerSwapchain, &ReleaseInfo);

            XrQuaternionf qLay = { -0.70710678f, 0.0f, 0.0f, 0.70710678f };
            XrQuaternionf qCross = { 0.0f, 0.70710678f, 0.0f, 0.70710678f };
            int nHandQuad = 0;
            for (int nHand = 0; nHand < 2  &&  nHandQuad + 3 <= 6; nHand++)
            {
               if (!m_pImpl->bHandActive[nHand])
                  continue;

               XrCompositionLayerQuad& Tip = aHandQuad[nHandQuad++];
               Tip.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
               Tip.space = m_pImpl->hViewSpace;
               Tip.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
               Tip.subImage.swapchain = m_pImpl->hPointerSwapchain;
               Tip.subImage.imageRect.extent = { 8, 8 };
               Tip.pose = m_pImpl->aHandPose[nHand];
               Tip.size.width  = 0.03f;
               Tip.size.height = 0.03f;

               XrCompositionLayerQuad& Ray = aHandQuad[nHandQuad++];
               Ray = Tip;
               Ray.pose.orientation = MulQuat (m_pImpl->aHandPose[nHand].orientation, qLay);
               float fx, fy, fz;
               RotateQuat (m_pImpl->aHandPose[nHand].orientation, 0.0f, 0.0f, -1.0f, fx, fy, fz);
               Ray.pose.position.x += fx * 0.40f;
               Ray.pose.position.y += fy * 0.40f;
               Ray.pose.position.z += fz * 0.40f;
               Ray.size.width  = 0.012f;
               Ray.size.height = 0.80f;

               if (nHandQuad < 6)
               {
                  XrCompositionLayerQuad& Ray2 = aHandQuad[nHandQuad++];
                  Ray2 = Ray;
                  Ray2.pose.orientation = MulQuat (Ray.pose.orientation, qCross);
               }
            }
            for (int nQ = 0; nQ < nHandQuad  &&  nLayer < 8; nQ++)
               aLayer[nLayer++] = reinterpret_cast<const XrCompositionLayerBaseHeader*> (&aHandQuad[nQ]);
         }
      }
   }

   XrFrameEndInfo EndInfo = { XR_TYPE_FRAME_END_INFO };
   EndInfo.displayTime          = m_pImpl->FrameState.predictedDisplayTime;
   EndInfo.environmentBlendMode = bPass
      ? XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND
      : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
   EndInfo.layerCount           = nLayer;
   EndInfo.layers               = aLayer;
   xrEndFrame (m_pImpl->hSession, &EndInfo);
   m_pImpl->bFrameWaited = false;
#endif
}

bool XR_RUNTIME::ConsumeUrlFocus ()
{
#if defined(__ANDROID__)
   return m_pImpl->bUrlFocus.exchange (false);
#else
   return false;
#endif
}

bool XR_RUNTIME::ChromeHovered () const
{
#if defined(__ANDROID__)
   return m_pImpl->bChromeHover.load ();
#else
   return false;
#endif
}

void XR_RUNTIME::SetChromeLayout (float dCenterX, float dCenterY, float dCenterZ, float dWidthM, float dHeightM)
{
#if defined(__ANDROID__)
   std::lock_guard<std::mutex> lock (m_pImpl->mxChrome);
   m_pImpl->dChromeX = dCenterX;
   m_pImpl->dChromeY = dCenterY;
   m_pImpl->dChromeZ = dCenterZ;
   m_pImpl->dChromeW = dWidthM;
   m_pImpl->dChromeH = dHeightM;
#else
   (void) dCenterX; (void) dCenterY; (void) dCenterZ; (void) dWidthM; (void) dHeightM;
#endif
}

bool XR_RUNTIME::ConsumeChromeClick (float& dU, float& dV)
{
   bool bClick = false;
#if defined(__ANDROID__)
   std::lock_guard<std::mutex> lock (m_pImpl->mxChrome);
   bClick = m_pImpl->bChromeClick;
   if (bClick)
   {
      dU = m_pImpl->dChromeClickU;
      dV = m_pImpl->dChromeClickV;
      m_pImpl->bChromeClick = false;
   }
#else
   (void) dU; (void) dV;
#endif
   return bClick;
}

bool XR_RUNTIME::ChromePointer (float& dU, float& dV) const
{
   bool bHover = false;
#if defined(__ANDROID__)
   std::lock_guard<std::mutex> lock (m_pImpl->mxChrome);
   bHover = m_pImpl->bChromeHover.load ();
   dU = m_pImpl->dChromeHoverU;
   dV = m_pImpl->dChromeHoverV;
#else
   (void) dU; (void) dV;
#endif
   return bHover;
}

void XR_RUNTIME::Locomotion (float& dStrafe, float& dForward, float& dUp, float& dBoost, float aTrackFwd[3], bool& bTrackFwd, float aHeadPos[3], bool& bHeadPos, float& dYaw)
{
#if defined(__ANDROID__)
   dStrafe  = m_pImpl->aStick[0][0];
   dForward = m_pImpl->aStick[0][1];
   dUp      = m_pImpl->aStick[1][1];
   dBoost   = std::max (m_pImpl->aSqueeze[0], m_pImpl->aSqueeze[1]);
   bTrackFwd = m_pImpl->bCtrlFwd;
   if (!bTrackFwd  &&  m_pImpl->bHeadOri)
   {
      aTrackFwd[0] = m_pImpl->aHeadF[0];
      aTrackFwd[1] = m_pImpl->aHeadF[1];
      aTrackFwd[2] = m_pImpl->aHeadF[2];
      bTrackFwd = true;
   }
   else
   {
      aTrackFwd[0] = m_pImpl->aCtrlF[0];
      aTrackFwd[1] = m_pImpl->aCtrlF[1];
      aTrackFwd[2] = m_pImpl->aCtrlF[2];
   }
   bHeadPos = m_pImpl->bHeadPos;
   aHeadPos[0] = m_pImpl->aHeadPos[0];
   aHeadPos[1] = m_pImpl->aHeadPos[1];
   aHeadPos[2] = m_pImpl->aHeadPos[2];
   dYaw = m_pImpl->dSnapYaw;
   m_pImpl->dSnapYaw = 0.0f;
#else
   dStrafe = 0.0f;
   dForward = 0.0f;
   dUp = 0.0f;
   dBoost = 0.0f;
   aTrackFwd[0] = 0.0f;
   aTrackFwd[1] = 0.0f;
   aTrackFwd[2] = 0.0f;
   bTrackFwd = false;
   aHeadPos[0] = 0.0f;
   aHeadPos[1] = 0.0f;
   aHeadPos[2] = 0.0f;
   bHeadPos = false;
   dYaw = 0.0f;
#endif
}

void XR_RUNTIME::Passthrough (bool bEnable)
{
#if defined(__ANDROID__)
   m_pImpl->bPassthrough.store (bEnable);
#else
   (void) bEnable;
#endif
}

bool XR_RUNTIME::Passthrough () const
{
#if defined(__ANDROID__)
   return m_pImpl->bPassthrough.load ();
#else
   return false;
#endif
}

void XR_RUNTIME::SetChromePixels (const uint8_t* pRgba, int nWidth, int nHeight)
{
#if defined(__ANDROID__)
   if (pRgba  &&  nWidth > 0  &&  nHeight > 0)
   {
      std::lock_guard<std::mutex> lock (m_pImpl->mxChrome);
      m_pImpl->nChromePixelW = nWidth;
      m_pImpl->nChromePixelH = nHeight;
      m_pImpl->aChromePixels.assign (pRgba, pRgba + static_cast<size_t> (nWidth) * static_cast<size_t> (nHeight) * 4u);
      m_pImpl->bChromeDirty = true;
   }
#else
   (void) pRgba; (void) nWidth; (void) nHeight;
#endif
}

}} // namespace SNEEZE::DEP
