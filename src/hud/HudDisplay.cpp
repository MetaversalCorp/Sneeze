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

#include "HudDisplay.h"
#include "ui/Ui_Picture.h"
#include "viewport/Viewport.h"
#include <anari/anari.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#define ANARI_RENDERER_TYPE ANARI_DATA_TYPE_DEFINE(514)
#undef ANARI_RENDERER

using namespace SNEEZE;

static constexpr float CAMERA_FOVY      = 40.0f * static_cast<float> (ECLIPS3::PI) / 180.0f;   // fixed: the tab's Zoom is the scene's
static constexpr float CAMERA_NEAR      = 0.1f;
static constexpr float CAMERA_FAR       = 10.0f;
static constexpr float PANEL_DISTANCE   = 4.0f;    // metres in front of the camera
static constexpr float OBJECT_DISTANCE  = 2.0f;
static constexpr float OBJECT_MARGIN    = 0.08f;   // metres kept clear of the HUD's edges
static constexpr float OBJECT_SIZE      = 0.14f;
static constexpr float OBJECT_REACH     = 0.13f;   // metres from its centre to its farthest corner, rounded up
static constexpr float OBJECT_TILT      = -25.0f * static_cast<float> (ECLIPS3::PI) / 180.0f;   // leans its top toward the camera
static constexpr float OBJECT_TURN      = 0.6f;    // radians per second
static constexpr float LIGHT_IRRADIANCE = 0.9f;
static constexpr float AMBIENT_RADIANCE = 0.3f;
static constexpr int   RETIRE_FRAMES    = 4;       // one in two may be prepared and not rendered

HUD::DISPLAY::DISPLAY (HUD* pHud, anari::api::Device* pDevice) :
   m_pHud             (pHud),
   m_pDevice          (pDevice),
   m_pWorld           (nullptr),
   m_pCamera          (nullptr),
   m_pRenderer        (nullptr),
   m_pGeometry_Panel  (nullptr),
   m_pInstance_Object (nullptr),
   m_pInstanceArray   (nullptr),
   m_nWidth           (0),
   m_nHeight          (0),
   m_nFrame           (0)
{
   Geometry_Create ();
   Object_Create   ();
   World_Create    ();

   // Nothing is drawn on it, so it is transparent until the first picture.
   Panel_Create (1, 1);
}

HUD::DISPLAY::~DISPLAY ()
{
   if (m_pInstanceArray)
      anariRelease (m_pDevice, m_pInstanceArray);

   for (RETIRED& Retired : m_aRetired)
      Release (Retired.apObject);

   Release (m_Panel.apObject);

   for (IMAGE& Image : m_aImage)
      anariRelease (m_pDevice, Image.pSampler);

   Release (m_apObject);
}

void HUD::DISPLAY::Release (std::vector<anari::api::Object*>& apObject)
{
   for (size_t n = apObject.size (); n > 0; n--)
      anariRelease (m_pDevice, apObject[n - 1]);

   apObject.clear ();
}

void HUD::DISPLAY::Update (int nWidth, int nHeight)
{
   m_nFrame++;

   while (!m_aRetired.empty ()  &&  m_nFrame - m_aRetired.front ().nFrame >= RETIRE_FRAMES)
   {
      Release (m_aRetired.front ().apObject);
      m_aRetired.erase (m_aRetired.begin ());
   }

   if (nWidth > 0  &&  nHeight > 0  &&  (nWidth != m_nWidth  ||  nHeight != m_nHeight))
   {
      float fAspect = static_cast<float> (nWidth) / static_cast<float> (nHeight);

      m_nWidth  = nWidth;
      m_nHeight = nHeight;

      anariSetParameter (m_pDevice, m_pCamera, "aspect", ANARI_FLOAT32, &fAspect);
      anariCommitParameters (m_pDevice, m_pCamera);
   }

   std::shared_ptr<const DEP::UI_PICTURE> pPicture = m_pHud->Picture ();

   if (pPicture  &&  pPicture != m_pPicture)
   {
      m_pPicture = pPicture;
      Picture_Show ();
   }

   if (m_nHeight > 0)
   {
      Panel_Place  ();
      Object_Place ();
   }

   // The world holds the same instances every frame, and setting a parameter to
   // the value it has is no change, so it is unset first: that is what makes
   // the world take up the instances' new transforms.
   anariUnsetParameter (m_pDevice, m_pWorld, "instance");
   anariSetParameter (m_pDevice, m_pWorld, "instance", ANARI_ARRAY1D, &m_pInstanceArray);
   anariCommitParameters (m_pDevice, m_pWorld);
}

void HUD::DISPLAY::Attach (anari::api::Frame* pFrame)
{
   anariSetParameter (m_pDevice, pFrame, "overlay.world",    ANARI_WORLD,         &m_pWorld);
   anariSetParameter (m_pDevice, pFrame, "overlay.camera",   ANARI_CAMERA,        &m_pCamera);
   anariSetParameter (m_pDevice, pFrame, "overlay.renderer", ANARI_RENDERER_TYPE, &m_pRenderer);
}

void HUD::DISPLAY::Detach (anari::api::Frame* pFrame)
{
   anariUnsetParameter (m_pDevice, pFrame, "overlay.world");
   anariUnsetParameter (m_pDevice, pFrame, "overlay.camera");
   anariUnsetParameter (m_pDevice, pFrame, "overlay.renderer");
}

void HUD::DISPLAY::Empty ()
{
   anariUnsetParameter (m_pDevice, m_pWorld, "instance");
   anariUnsetParameter (m_pDevice, m_pWorld, "light");
   anariCommitParameters (m_pDevice, m_pWorld);
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

// An array holding a copy of pSource, so the source can go away.
anari::api::Array1D* HUD::DISPLAY::Array_New (std::vector<anari::api::Object*>& apObject, const void* pSource, int eType, size_t nElementSize, size_t nCount)
{
   ANARIArray1D pArray = anariNewArray1D (m_pDevice, nullptr, nullptr, nullptr, eType, nCount);

   std::memcpy (anariMapArray (m_pDevice, pArray), pSource, nElementSize * nCount);
   anariUnmapArray (m_pDevice, pArray);

   apObject.push_back (pArray);

   return pArray;
}

anari::api::Instance* HUD::DISPLAY::Instance_New (std::vector<anari::api::Object*>& apObject, anari::api::Object* pGeometry, anari::api::Object* pMaterial)
{
   ANARISurface pSurface = anariNewSurface (m_pDevice);
   apObject.push_back (pSurface);
   anariSetParameter (m_pDevice, pSurface, "geometry", ANARI_GEOMETRY, &pGeometry);
   anariSetParameter (m_pDevice, pSurface, "material", ANARI_MATERIAL, &pMaterial);
   anariCommitParameters (m_pDevice, pSurface);

   ANARIArray1D pSurfaceArray = Array_New (apObject, &pSurface, ANARI_SURFACE, sizeof (pSurface), 1);

   ANARIGroup pGroup = anariNewGroup (m_pDevice);
   apObject.push_back (pGroup);
   anariSetParameter (m_pDevice, pGroup, "surface", ANARI_ARRAY1D, &pSurfaceArray);
   anariCommitParameters (m_pDevice, pGroup);

   ANARIInstance pInstance = anariNewInstance (m_pDevice, "transform");
   apObject.push_back (pInstance);
   anariSetParameter (m_pDevice, pInstance, "group", ANARI_GROUP, &pGroup);
   anariCommitParameters (m_pDevice, pInstance);

   return pInstance;
}

// A unit square facing +Z, showing an image upright: Halogen shows an image's
// first row, its top, at v = 1.
void HUD::DISPLAY::Geometry_Create ()
{
   const float    afPosition[12] = { -0.5f, -0.5f, 0.0f,   0.5f, -0.5f, 0.0f,   0.5f, 0.5f, 0.0f,   -0.5f, 0.5f, 0.0f, };
   const float    afNormal[12]   = {  0.0f,  0.0f, 1.0f,   0.0f,  0.0f, 1.0f,   0.0f, 0.0f, 1.0f,    0.0f, 0.0f, 1.0f, };
   const float    afTexCoord[8]  = {  0.0f,  0.0f,         1.0f,  0.0f,         1.0f, 1.0f,          0.0f, 1.0f,       };
   const uint32_t anIndex[6]     = { 0, 1, 2,   0, 2, 3, };

   ANARIArray1D pPosition = Array_New (m_apObject, afPosition, ANARI_FLOAT32_VEC3, sizeof (float) * 3, 4);
   ANARIArray1D pNormal   = Array_New (m_apObject, afNormal,   ANARI_FLOAT32_VEC3, sizeof (float) * 3, 4);
   ANARIArray1D pTexCoord = Array_New (m_apObject, afTexCoord, ANARI_FLOAT32_VEC2, sizeof (float) * 2, 4);
   ANARIArray1D pIndex    = Array_New (m_apObject, anIndex,    ANARI_UINT32_VEC3,  sizeof (uint32_t) * 3, 2);

   ANARIGeometry pGeometry = anariNewGeometry (m_pDevice, "triangle");
   m_apObject.push_back (pGeometry);
   anariSetParameter (m_pDevice, pGeometry, "vertex.position",   ANARI_ARRAY1D, &pPosition);
   anariSetParameter (m_pDevice, pGeometry, "vertex.normal",     ANARI_ARRAY1D, &pNormal);
   anariSetParameter (m_pDevice, pGeometry, "vertex.attribute0", ANARI_ARRAY1D, &pTexCoord);
   anariSetParameter (m_pDevice, pGeometry, "primitive.index",   ANARI_ARRAY1D, &pIndex);
   anariCommitParameters (m_pDevice, pGeometry);

   m_pGeometry_Panel = pGeometry;
}

// A lit unit cube.
void HUD::DISPLAY::Object_Create ()
{
   UV_SPHERE Box;
   GenerateUnitBox (Box);

   ANARIArray1D pPosition = Array_New (m_apObject, Box.aPositions.data (), ANARI_FLOAT32_VEC3, sizeof (float) * 3, Box.aPositions.size () / 3);
   ANARIArray1D pNormal   = Array_New (m_apObject, Box.aNormals.data (),   ANARI_FLOAT32_VEC3, sizeof (float) * 3, Box.aNormals.size () / 3);
   ANARIArray1D pIndex    = Array_New (m_apObject, Box.aIndices.data (),   ANARI_UINT32_VEC3,  sizeof (uint32_t) * 3, Box.aIndices.size () / 3);

   ANARIGeometry pGeometry = anariNewGeometry (m_pDevice, "triangle");
   m_apObject.push_back (pGeometry);
   anariSetParameter (m_pDevice, pGeometry, "vertex.position", ANARI_ARRAY1D, &pPosition);
   anariSetParameter (m_pDevice, pGeometry, "vertex.normal",   ANARI_ARRAY1D, &pNormal);
   anariSetParameter (m_pDevice, pGeometry, "primitive.index", ANARI_ARRAY1D, &pIndex);
   anariCommitParameters (m_pDevice, pGeometry);

   const float afColor[4] = { 0.95f, 0.45f, 0.10f, 1.0f, };
   const float fMetallic  = 0.0f;
   const float fRoughness = 0.5f;

   ANARIMaterial pMaterial = anariNewMaterial (m_pDevice, "physicallyBased");
   m_apObject.push_back (pMaterial);
   anariSetParameter (m_pDevice, pMaterial, "baseColor", ANARI_FLOAT32_VEC4, afColor);
   anariSetParameter (m_pDevice, pMaterial, "metallic",  ANARI_FLOAT32,      &fMetallic);
   anariSetParameter (m_pDevice, pMaterial, "roughness", ANARI_FLOAT32,      &fRoughness);
   anariCommitParameters (m_pDevice, pMaterial);

   m_pInstance_Object = Instance_New (m_apObject, pGeometry, pMaterial);
}

void HUD::DISPLAY::World_Create ()
{
   const float afLightDirection[3] = { 0.70f, -0.40f, -0.60f, };   // from over the viewer's left shoulder
   const float afWhite[3]          = { 1.0f, 1.0f, 1.0f, };
   const float afClear[4]          = { 0.0f, 0.0f, 0.0f, 0.0f, };
   const float afEye[3]            = { 0.0f, 0.0f, 0.0f, };
   const float afForward[3]        = { 1.0f, 0.0f, 0.0f, };
   const float afUp[3]             = { 0.0f, 0.0f, 1.0f, };

   ANARILight pLight = anariNewLight (m_pDevice, "directional");
   m_apObject.push_back (pLight);
   anariSetParameter (m_pDevice, pLight, "direction",  ANARI_FLOAT32_VEC3, afLightDirection);
   anariSetParameter (m_pDevice, pLight, "color",      ANARI_FLOAT32_VEC3, afWhite);
   anariSetParameter (m_pDevice, pLight, "irradiance", ANARI_FLOAT32,      &LIGHT_IRRADIANCE);
   anariCommitParameters (m_pDevice, pLight);

   ANARIArray1D pLightArray = Array_New (m_apObject, &pLight, ANARI_LIGHT, sizeof (pLight), 1);

   m_pWorld = anariNewWorld (m_pDevice);
   m_apObject.push_back (m_pWorld);
   anariSetParameter (m_pDevice, m_pWorld, "light",    ANARI_ARRAY1D, &pLightArray);
   anariCommitParameters (m_pDevice, m_pWorld);

   m_pCamera = anariNewCamera (m_pDevice, "perspective");
   m_apObject.push_back (m_pCamera);
   anariSetParameter (m_pDevice, m_pCamera, "position",  ANARI_FLOAT32_VEC3, afEye);
   anariSetParameter (m_pDevice, m_pCamera, "direction", ANARI_FLOAT32_VEC3, afForward);
   anariSetParameter (m_pDevice, m_pCamera, "up",        ANARI_FLOAT32_VEC3, afUp);
   anariSetParameter (m_pDevice, m_pCamera, "fovy",      ANARI_FLOAT32,      &CAMERA_FOVY);
   anariSetParameter (m_pDevice, m_pCamera, "near",      ANARI_FLOAT32,      &CAMERA_NEAR);
   anariSetParameter (m_pDevice, m_pCamera, "far",       ANARI_FLOAT32,      &CAMERA_FAR);
   anariCommitParameters (m_pDevice, m_pCamera);

   m_pRenderer = anariNewRenderer (m_pDevice, "default");
   m_apObject.push_back (m_pRenderer);
   anariSetParameter (m_pDevice, m_pRenderer, "background",      ANARI_FLOAT32_VEC4, afClear);
   anariSetParameter (m_pDevice, m_pRenderer, "ambientColor",    ANARI_FLOAT32_VEC3, afWhite);
   anariSetParameter (m_pDevice, m_pRenderer, "ambientRadiance", ANARI_FLOAT32,      &AMBIENT_RADIANCE);
   anariCommitParameters (m_pDevice, m_pRenderer);
}

// ---------------------------------------------------------------------------
// Picture
// ---------------------------------------------------------------------------

// A new panel in place of the last. Every size gets a canvas and a material of
// its own, because Halogen cannot change either while something in a world is
// drawn with it.
void HUD::DISPLAY::Panel_Create (int nWidth, int nHeight)
{
   if (!m_Panel.apObject.empty ())
   {
      m_aRetired.emplace_back ();
      m_aRetired.back ().nFrame   = m_nFrame;
      m_aRetired.back ().apObject = std::move (m_Panel.apObject);
   }

   m_Panel         = PANEL ();
   m_Panel.nWidth  = nWidth;
   m_Panel.nHeight = nHeight;

   const uint32_t anSize[2] = { static_cast<uint32_t> (nWidth), static_cast<uint32_t> (nHeight), };

   ANARISampler pSampler = anariNewSampler (m_pDevice, "canvas");
   m_Panel.apObject.push_back (pSampler);
   anariSetParameter (m_pDevice, pSampler, "size", ANARI_UINT32_VEC2, anSize);
   anariCommitParameters (m_pDevice, pSampler);

   ANARIMaterial pMaterial = anariNewMaterial (m_pDevice, "unlit");
   m_Panel.apObject.push_back (pMaterial);
   anariSetParameter (m_pDevice, pMaterial, "color", ANARI_SAMPLER, &pSampler);
   anariCommitParameters (m_pDevice, pMaterial);

   m_Panel.pSampler  = pSampler;
   m_Panel.pInstance = Instance_New (m_Panel.apObject, m_pGeometry_Panel, pMaterial);

   Instance_Update ();
}

// The array of what the world draws, which Update hands to it.
void HUD::DISPLAY::Instance_Update ()
{
   std::vector<anari::api::Object*> apArray;
   ANARIInstance                    apInstance[2] = { m_Panel.pInstance, m_pInstance_Object, };

   if (m_pInstanceArray)
      anariRelease (m_pDevice, m_pInstanceArray);

   m_pInstanceArray = Array_New (apArray, apInstance, ANARI_INSTANCE, sizeof (apInstance[0]), 2);
}

anari::api::Object* HUD::DISPLAY::Image_New (const DEP::UI_IMAGE& Image)
{
   const uint8_t bMipmap = 0;

   ANARIArray2D pImage = anariNewArray2D (m_pDevice, nullptr, nullptr, nullptr, ANARI_UFIXED8_VEC4, Image.nWidth, Image.nHeight);
   std::memcpy (anariMapArray (m_pDevice, pImage), Image.aPixel.data (), Image.aPixel.size ());
   anariUnmapArray (m_pDevice, pImage);

   ANARISampler pSampler = anariNewSampler (m_pDevice, "image2D");
   anariSetParameter (m_pDevice, pSampler, "image",      ANARI_ARRAY2D, &pImage);
   anariSetParameter (m_pDevice, pSampler, "filter",     ANARI_STRING,  "linear");
   anariSetParameter (m_pDevice, pSampler, "mipmap",     ANARI_BOOL,    &bMipmap);
   anariSetParameter (m_pDevice, pSampler, "colorSpace", ANARI_STRING,  "linear");
   anariSetParameter (m_pDevice, pSampler, "wrapMode1",  ANARI_STRING,  "clampToEdge");
   anariSetParameter (m_pDevice, pSampler, "wrapMode2",  ANARI_STRING,  "clampToEdge");
   anariCommitParameters (m_pDevice, pSampler);

   anariRelease (m_pDevice, pImage);

   return pSampler;
}

void HUD::DISPLAY::Canvas_Array (const char* szParameter, const void* pSource, int eType, size_t nElementSize, size_t nCount)
{
   std::vector<anari::api::Object*> apArray;

   if (nCount > 0)
   {
      ANARIArray1D pArray = Array_New (apArray, pSource, eType, nElementSize, nCount);

      anariSetParameter (m_pDevice, m_Panel.pSampler, szParameter, ANARI_ARRAY1D, &pArray);
      Release (apArray);
   }
   else
      anariUnsetParameter (m_pDevice, m_Panel.pSampler, szParameter);
}

void HUD::DISPLAY::Picture_Show ()
{
   const DEP::UI_PICTURE&    Picture = *m_pPicture;
   std::vector<IMAGE>        aImage;
   std::vector<ANARISampler> apSampler;

   if (Picture.nWidth != m_Panel.nWidth  ||  Picture.nHeight != m_Panel.nHeight)
      Panel_Create (Picture.nWidth, Picture.nHeight);

   // An image never changes, so one the last picture drew with is kept as it is.
   for (const std::shared_ptr<const DEP::UI_IMAGE>& pImage : Picture.apImage)
   {
      auto it = std::find_if (m_aImage.begin (), m_aImage.end (), [&] (const IMAGE& Image) { return Image.pImage == pImage; });

      IMAGE Image;
      Image.pImage   = pImage;
      Image.pSampler = (it != m_aImage.end ()) ? it->pSampler : Image_New (*pImage);

      if (it != m_aImage.end ())
         m_aImage.erase (it);

      aImage.push_back (Image);
      apSampler.push_back (static_cast<ANARISampler> (Image.pSampler));
   }

   Canvas_Array ("vertex.position",   Picture.aPosition.data (), ANARI_FLOAT32_VEC2, sizeof (float)   * 2, Picture.aPosition.size () / 2);
   Canvas_Array ("vertex.attribute0", Picture.aTexCoord.data (), ANARI_FLOAT32_VEC2, sizeof (float)   * 2, Picture.aTexCoord.size () / 2);
   Canvas_Array ("vertex.color",      Picture.aColor.data (),    ANARI_UFIXED8_VEC4, sizeof (uint8_t) * 4, Picture.aColor.size ()    / 4);
   Canvas_Array ("primitive.index",   Picture.aIndex.data (),    ANARI_UINT32,       sizeof (uint32_t),    Picture.aIndex.size ());
   Canvas_Array ("command",           Picture.aCommand.data (),  ANARI_INT32,        sizeof (int32_t),     Picture.aCommand.size () * sizeof (DEP::UI_PICTURE::COMMAND) / sizeof (int32_t));
   Canvas_Array ("image",             apSampler.data (),         ANARI_SAMPLER,      sizeof (ANARISampler), apSampler.size ());
   anariCommitParameters (m_pDevice, m_Panel.pSampler);

   for (IMAGE& Image : m_aImage)
      anariRelease (m_pDevice, Image.pSampler);

   m_aImage = std::move (aImage);
}

// ---------------------------------------------------------------------------
// Placement
// ---------------------------------------------------------------------------

// What one of the frame's pixels covers at this distance, metres.
float HUD::DISPLAY::Pixel_Size (float fDistance) const
{
   return 2.0f * fDistance * std::tan (CAMERA_FOVY * 0.5f) / static_cast<float> (m_nHeight);
}

// Centered, and turned to face the camera: its X to the viewer's right, its Y up.
void HUD::DISPLAY::Panel_Place ()
{
   float fWidth  = Pixel_Size (PANEL_DISTANCE) * static_cast<float> (m_Panel.nWidth);
   float fHeight = Pixel_Size (PANEL_DISTANCE) * static_cast<float> (m_Panel.nHeight);

   const float afTransform[16] =
   {
       0.0f,           -fWidth, 0.0f,    0.0f,
       0.0f,            0.0f,   fHeight, 0.0f,
      -1.0f,            0.0f,   0.0f,    0.0f,
       PANEL_DISTANCE,  0.0f,   0.0f,    1.0f,
   };

   anariSetParameter (m_pDevice, m_Panel.pInstance, "transform", ANARI_FLOAT32_MAT4, afTransform);
   anariCommitParameters (m_pDevice, m_Panel.pInstance);
}

// In the lower right corner of the HUD's rectangle, turning about its own Z,
// which leans toward the camera. It is a sample, and shown with the others.
void HUD::DISPLAY::Object_Place ()
{
   bool  bSample = m_pHud->IsSample ();
   int   nWidth  = m_pPicture ? m_Panel.nWidth  : m_nWidth;
   int   nHeight = m_pPicture ? m_Panel.nHeight : m_nHeight;
   float fY      = -(Pixel_Size (OBJECT_DISTANCE) * static_cast<float> (nWidth)  * 0.5f - OBJECT_MARGIN - OBJECT_REACH);
   float fZ      = -(Pixel_Size (OBJECT_DISTANCE) * static_cast<float> (nHeight) * 0.5f - OBJECT_MARGIN - OBJECT_REACH);

   float fAngle    = static_cast<float> (std::fmod (m_pHud->Elapsed () * OBJECT_TURN, 2.0 * ECLIPS3::PI));
   float fCos      = std::cos (fAngle)      * OBJECT_SIZE;
   float fSin      = std::sin (fAngle)      * OBJECT_SIZE;
   float fCos_Tilt = std::cos (OBJECT_TILT);
   float fSin_Tilt = std::sin (OBJECT_TILT);

   const float afTransform[16] =
   {
       fCos_Tilt * fCos,        fSin, -fSin_Tilt * fCos,        0.0f,
      -fCos_Tilt * fSin,        fCos,  fSin_Tilt * fSin,        0.0f,
       fSin_Tilt * OBJECT_SIZE, 0.0f,  fCos_Tilt * OBJECT_SIZE, 0.0f,
       bSample ? OBJECT_DISTANCE : -OBJECT_DISTANCE, fY, fZ,    1.0f,     // behind the camera when it is not shown
   };

   anariSetParameter (m_pDevice, m_pInstance_Object, "transform", ANARI_FLOAT32_MAT4, afTransform);
   anariCommitParameters (m_pDevice, m_pInstance_Object);

   if (bSample)
      Object_Outline (afTransform);
   else
      m_pHud->Solid ({});
}

// Tells the HUD where the object is on screen: the convex outline of its eight
// corners, found by going around them once along the bottom and once along the
// top.
void HUD::DISPLAY::Object_Outline (const float* afTransform)
{
   std::vector<std::pair<float, float>> aPoint;
   std::vector<std::pair<float, float>> aOutline;
   std::vector<float>                   afOutline;
   float                                fScale = 1.0f / Pixel_Size (1.0f);

   for (int n = 0; n < 8; n++)
   {
      float afCorner[3] = { (n & 1) ? 0.5f : -0.5f, (n & 2) ? 0.5f : -0.5f, (n & 4) ? 0.5f : -0.5f, };
      float afPoint[3];

      for (int nAxis = 0; nAxis < 3; nAxis++)
         afPoint[nAxis] = afTransform[nAxis] * afCorner[0] + afTransform[4 + nAxis] * afCorner[1] + afTransform[8 + nAxis] * afCorner[2] + afTransform[12 + nAxis];

      aPoint.emplace_back (m_nWidth * 0.5f - afPoint[1] / afPoint[0] * fScale, m_nHeight * 0.5f - afPoint[2] / afPoint[0] * fScale);
   }

   std::sort (aPoint.begin (), aPoint.end ());

   for (int nPass = 0; nPass < 2; nPass++)
   {
      size_t nFirst = aOutline.size ();

      for (const std::pair<float, float>& Point : aPoint)
      {
         auto Turn = [&] ()
         {
            const std::pair<float, float>& A = aOutline[aOutline.size () - 2];
            const std::pair<float, float>& B = aOutline.back ();

            return (B.first - A.first) * (Point.second - A.second) - (B.second - A.second) * (Point.first - A.first);
         };

         while (aOutline.size () >= nFirst + 2  &&  Turn () <= 0.0f)
            aOutline.pop_back ();

         aOutline.push_back (Point);
      }

      // The last corner of this pass is the first of the next.
      aOutline.pop_back ();
      std::reverse (aPoint.begin (), aPoint.end ());
   }

   for (const std::pair<float, float>& Point : aOutline)
      afOutline.insert (afOutline.end (), { Point.first, Point.second });

   m_pHud->Solid (afOutline);
}
