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

#include "Viewport.h"

#include <cmath>
#include <cstdint>
#include <cstring>

using namespace SNEEZE;
using namespace ECLIPS3;

namespace
{
   static constexpr double CUT_EPS = 1.0e-4;

   struct CUT_POINT
   {
      double dX = 0.0;
      double dY = 0.0;
      double dZ = 0.0;
      double dCutX = 0.0;
      double dCutY = 0.0;
      double dCutZ = 0.0;
      float  afNormal[3]   = {};
      float  afTexCoord[2] = {};
      float  afTexCoord1[2] = {};
      float  afTangent[4]  = {};
      float  afColor[4]    = {};
   };

   struct CUT_PLANE
   {
      double dA = 0.0;
      double dB = 0.0;
      double dC = 0.0;
      double dD = 0.0;
   };

   DMATRIX44 Mat4_Inverse (const DMATRIX44& m)
   {
      DMATRIX44 mInverse = DMATRIX44::Identity ();
      double    dA00 = m.adElement[0];
      double    dA01 = m.adElement[4];
      double    dA02 = m.adElement[8];
      double    dA10 = m.adElement[1];
      double    dA11 = m.adElement[5];
      double    dA12 = m.adElement[9];
      double    dA20 = m.adElement[2];
      double    dA21 = m.adElement[6];
      double    dA22 = m.adElement[10];
      double    dDet = dA00 * (dA11 * dA22 - dA12 * dA21) - dA01 * (dA10 * dA22 - dA12 * dA20) + dA02 * (dA10 * dA21 - dA11 * dA20);

      if (dDet > 1.0e-30  ||  dDet < -1.0e-30)
      {
         double dInvDet = 1.0 / dDet;
         double dTx = m.adElement[12];
         double dTy = m.adElement[13];
         double dTz = m.adElement[14];

         mInverse.adElement[0]  = (dA11 * dA22 - dA12 * dA21) * dInvDet;
         mInverse.adElement[1]  = (dA12 * dA20 - dA10 * dA22) * dInvDet;
         mInverse.adElement[2]  = (dA10 * dA21 - dA11 * dA20) * dInvDet;
         mInverse.adElement[4]  = (dA02 * dA21 - dA01 * dA22) * dInvDet;
         mInverse.adElement[5]  = (dA00 * dA22 - dA02 * dA20) * dInvDet;
         mInverse.adElement[6]  = (dA01 * dA20 - dA00 * dA21) * dInvDet;
         mInverse.adElement[8]  = (dA01 * dA12 - dA02 * dA11) * dInvDet;
         mInverse.adElement[9]  = (dA02 * dA10 - dA00 * dA12) * dInvDet;
         mInverse.adElement[10] = (dA00 * dA11 - dA01 * dA10) * dInvDet;
         mInverse.adElement[12] = -(mInverse.adElement[0] * dTx + mInverse.adElement[4] * dTy + mInverse.adElement[8]  * dTz);
         mInverse.adElement[13] = -(mInverse.adElement[1] * dTx + mInverse.adElement[5] * dTy + mInverse.adElement[9]  * dTz);
         mInverse.adElement[14] = -(mInverse.adElement[2] * dTx + mInverse.adElement[6] * dTy + mInverse.adElement[10] * dTz);
      }

      return mInverse;
   }

   void Point_Transform (const DMATRIX44& m, double dX, double dY, double dZ, double& dOutX, double& dOutY, double& dOutZ)
   {
      dOutX = m.adElement[0] * dX + m.adElement[4] * dY + m.adElement[8]  * dZ + m.adElement[12];
      dOutY = m.adElement[1] * dX + m.adElement[5] * dY + m.adElement[9]  * dZ + m.adElement[13];
      dOutZ = m.adElement[2] * dX + m.adElement[6] * dY + m.adElement[10] * dZ + m.adElement[14];
   }

   CUT_POINT Point_Lerp (const CUT_POINT& A, const CUT_POINT& B, double dT)
   {
      CUT_POINT P;
      int       i;

      P.dX    = A.dX    + (B.dX    - A.dX)    * dT;
      P.dY    = A.dY    + (B.dY    - A.dY)    * dT;
      P.dZ    = A.dZ    + (B.dZ    - A.dZ)    * dT;
      P.dCutX = A.dCutX + (B.dCutX - A.dCutX) * dT;
      P.dCutY = A.dCutY + (B.dCutY - A.dCutY) * dT;
      P.dCutZ = A.dCutZ + (B.dCutZ - A.dCutZ) * dT;

      for (i = 0; i < 3; i++)
         P.afNormal[i] = static_cast<float> (A.afNormal[i] + (B.afNormal[i] - A.afNormal[i]) * dT);
      for (i = 0; i < 2; i++)
      {
         P.afTexCoord[i]  = static_cast<float> (A.afTexCoord[i]  + (B.afTexCoord[i]  - A.afTexCoord[i])  * dT);
         P.afTexCoord1[i] = static_cast<float> (A.afTexCoord1[i] + (B.afTexCoord1[i] - A.afTexCoord1[i]) * dT);
      }
      for (i = 0; i < 4; i++)
      {
         P.afTangent[i] = static_cast<float> (A.afTangent[i] + (B.afTangent[i] - A.afTangent[i]) * dT);
         P.afColor[i]   = static_cast<float> (A.afColor[i]   + (B.afColor[i]   - A.afColor[i])   * dT);
      }

      return P;
   }

   double Plane_Side (const CUT_PLANE& Plane, const CUT_POINT& P)
   {
      return Plane.dA * P.dCutX + Plane.dB * P.dCutY + Plane.dC * P.dCutZ + Plane.dD;
   }

   void Poly_Clip (const std::vector<CUT_POINT>& aIn, const CUT_PLANE& Plane, bool bKeepInside, std::vector<CUT_POINT>& aOut)
   {
      aOut.clear ();

      if (!aIn.empty ())
      {
         CUT_POINT Prev = aIn.back ();
         double    dPrev = Plane_Side (Plane, Prev);
         bool      bPrev = bKeepInside ? (dPrev >= -CUT_EPS) : (dPrev <= CUT_EPS);

         for (const CUT_POINT& Cur : aIn)
         {
            double dCur = Plane_Side (Plane, Cur);
            bool   bCur = bKeepInside ? (dCur >= -CUT_EPS) : (dCur <= CUT_EPS);

            if (bCur != bPrev)
            {
               double dDen = dPrev - dCur;
               double dT   = (std::fabs (dDen) > 1.0e-18) ? (dPrev / dDen) : 0.0;

               if (dT < 0.0)
                  dT = 0.0;
               if (dT > 1.0)
                  dT = 1.0;

               aOut.push_back (Point_Lerp (Prev, Cur, dT));
            }

            if (bCur)
               aOut.push_back (Cur);

            Prev  = Cur;
            dPrev = dCur;
            bPrev = bCur;
         }
      }
   }

   double Ring_Area (const std::vector<double>& adRing)
   {
      double dArea = 0.0;
      size_t n     = adRing.size () / 2;
      size_t i;

      for (i = 0; i < n; i++)
      {
         size_t j = (i + 1) % n;

         dArea += adRing[i * 2] * adRing[j * 2 + 1] - adRing[j * 2] * adRing[i * 2 + 1];
      }

      return 0.5 * dArea;
   }

   void Ring_Planes (const std::vector<double>& adRing, std::vector<CUT_PLANE>& aPlane)
   {
      std::vector<double> adUse = adRing;
      size_t              n     = adUse.size () / 2;
      size_t              i;

      aPlane.clear ();

      if (Ring_Area (adUse) < 0.0)
      {
         for (i = 0; i < n / 2; i++)
         {
            size_t j = n - 1 - i;
            double dX = adUse[i * 2];
            double dY = adUse[i * 2 + 1];

            adUse[i * 2]     = adUse[j * 2];
            adUse[i * 2 + 1] = adUse[j * 2 + 1];
            adUse[j * 2]     = dX;
            adUse[j * 2 + 1] = dY;
         }
      }

      for (i = 0; i < n; i++)
      {
         size_t    j = (i + 1) % n;
         CUT_PLANE Plane;
         double    dEx = adUse[j * 2]     - adUse[i * 2];
         double    dEy = adUse[j * 2 + 1] - adUse[i * 2 + 1];

         Plane.dA = -dEy;
         Plane.dB =  dEx;
         Plane.dD = -(Plane.dA * adUse[i * 2] + Plane.dB * adUse[i * 2 + 1]);
         aPlane.push_back (Plane);
      }
   }

   void Prism_Planes (const NODE_CUT& Cut, const std::vector<double>& adRing, std::vector<CUT_PLANE>& aPlane)
   {
      CUT_PLANE Plane_Min;
      CUT_PLANE Plane_Max;

      Ring_Planes (adRing, aPlane);

      Plane_Min.dC =  1.0;
      Plane_Min.dD = -Cut.dMin;
      Plane_Max.dC = -1.0;
      Plane_Max.dD =  Cut.dMax;
      aPlane.push_back (Plane_Min);
      aPlane.push_back (Plane_Max);
   }

   void Poly_Inside (const std::vector<CUT_POINT>& aPoly, const std::vector<CUT_PLANE>& aPlane, std::vector<CUT_POINT>& aOut)
   {
      std::vector<CUT_POINT> aCur = aPoly;
      std::vector<CUT_POINT> aNext;

      for (const CUT_PLANE& Plane : aPlane)
      {
         Poly_Clip (aCur, Plane, true, aNext);
         aCur.swap (aNext);

         if (aCur.size () < 3)
            break;
      }

      aOut.swap (aCur);
   }

   void Poly_Outside (const std::vector<CUT_POINT>& aPoly, const std::vector<CUT_PLANE>& aPlane, std::vector<std::vector<CUT_POINT>>& aaKeep)
   {
      std::vector<CUT_POINT> aCur = aPoly;
      std::vector<CUT_POINT> aIn;
      std::vector<CUT_POINT> aOut;

      for (const CUT_PLANE& Plane : aPlane)
      {
         Poly_Clip (aCur, Plane, false, aOut);
         Poly_Clip (aCur, Plane, true,  aIn);

         if (aOut.size () >= 3)
            aaKeep.push_back (aOut);

         aCur.swap (aIn);

         if (aCur.size () < 3)
            break;
      }
   }

   uint32_t Vertex_Add (CUT_MESH& Out, const CUT_POINT& P, const MESH_DATA& Src)
   {
      uint32_t nIndex = static_cast<uint32_t> (Out.aPosition.size () / 3);

      Out.aPosition.push_back (static_cast<float> (P.dX));
      Out.aPosition.push_back (static_cast<float> (P.dY));
      Out.aPosition.push_back (static_cast<float> (P.dZ));

      if (Src.pfNormal)
      {
         Out.aNormal.push_back (P.afNormal[0]);
         Out.aNormal.push_back (P.afNormal[1]);
         Out.aNormal.push_back (P.afNormal[2]);
      }
      if (Src.pfTexCoord)
      {
         Out.aTexCoord.push_back (P.afTexCoord[0]);
         Out.aTexCoord.push_back (P.afTexCoord[1]);
      }
      if (Src.pfTexCoord1)
      {
         Out.aTexCoord1.push_back (P.afTexCoord1[0]);
         Out.aTexCoord1.push_back (P.afTexCoord1[1]);
      }
      if (Src.pfTangent)
      {
         Out.aTangent.push_back (P.afTangent[0]);
         Out.aTangent.push_back (P.afTangent[1]);
         Out.aTangent.push_back (P.afTangent[2]);
         Out.aTangent.push_back (P.afTangent[3]);
      }
      if (Src.pfColor)
      {
         Out.aColor.push_back (P.afColor[0]);
         Out.aColor.push_back (P.afColor[1]);
         Out.aColor.push_back (P.afColor[2]);
         Out.aColor.push_back (P.afColor[3]);
      }

      return nIndex;
   }

   void Poly_Emit (CUT_MESH& Out, const std::vector<CUT_POINT>& aPoly, const MESH_DATA& Src)
   {
      if (aPoly.size () >= 3)
      {
         uint32_t n0 = Vertex_Add (Out, aPoly[0], Src);
         size_t   i;

         for (i = 1; i + 1 < aPoly.size (); i++)
         {
            Out.aIndex.push_back (n0);
            Out.aIndex.push_back (Vertex_Add (Out, aPoly[i], Src));
            Out.aIndex.push_back (Vertex_Add (Out, aPoly[i + 1], Src));
         }
      }
   }

   void Point_Cut (CUT_POINT& P, const DMATRIX44& mWorld, const DMATRIX44& mCutInv)
   {
      double dWorldX;
      double dWorldY;
      double dWorldZ;

      Point_Transform (mWorld, P.dX, P.dY, P.dZ, dWorldX, dWorldY, dWorldZ);
      Point_Transform (mCutInv, dWorldX, dWorldY, dWorldZ, P.dCutX, P.dCutY, P.dCutZ);
   }

   CUT_POINT Vertex_Load (const MESH_DATA& Src, uint32_t nVertex, const DMATRIX44& mWorld, const DMATRIX44& mCutInv)
   {
      CUT_POINT P;
      int       i;

      P.dX = Src.pfPosition[nVertex * 3 + 0];
      P.dY = Src.pfPosition[nVertex * 3 + 1];
      P.dZ = Src.pfPosition[nVertex * 3 + 2];
      Point_Cut (P, mWorld, mCutInv);

      if (Src.pfNormal)
      {
         for (i = 0; i < 3; i++)
            P.afNormal[i] = Src.pfNormal[nVertex * 3 + i];
      }
      if (Src.pfTexCoord)
      {
         P.afTexCoord[0] = Src.pfTexCoord[nVertex * 2 + 0];
         P.afTexCoord[1] = Src.pfTexCoord[nVertex * 2 + 1];
      }
      if (Src.pfTexCoord1)
      {
         P.afTexCoord1[0] = Src.pfTexCoord1[nVertex * 2 + 0];
         P.afTexCoord1[1] = Src.pfTexCoord1[nVertex * 2 + 1];
      }
      if (Src.pfTangent)
      {
         for (i = 0; i < 4; i++)
            P.afTangent[i] = Src.pfTangent[nVertex * 4 + i];
      }
      if (Src.pfColor)
      {
         for (i = 0; i < 4; i++)
            P.afColor[i] = Src.pfColor[nVertex * 4 + i];
      }

      return P;
   }

   bool Prism_Touches (const MESH_DATA& Src, const DMATRIX44& mWorld, const CUT_PRISM& Prism)
   {
      bool   bTouch = true;
      double dMinX = 0.0;
      double dMinY = 0.0;
      double dMinZ = 0.0;
      double dMaxX = 0.0;
      double dMaxY = 0.0;
      double dMaxZ = 0.0;
      double dRingMinX = 0.0;
      double dRingMinY = 0.0;
      double dRingMaxX = 0.0;
      double dRingMaxY = 0.0;
      size_t nCorner;
      size_t i;

      if (Src.bBound  &&  Prism.Cut.adRing.size () >= 6)
      {
         DMATRIX44 mCutInv = Mat4_Inverse (Prism.mWorld);

         dRingMinX = dRingMaxX = Prism.Cut.adRing[0];
         dRingMinY = dRingMaxY = Prism.Cut.adRing[1];

         for (i = 1; i < Prism.Cut.adRing.size () / 2; i++)
         {
            double dX = Prism.Cut.adRing[i * 2];
            double dY = Prism.Cut.adRing[i * 2 + 1];

            if (dX < dRingMinX) dRingMinX = dX;
            if (dY < dRingMinY) dRingMinY = dY;
            if (dX > dRingMaxX) dRingMaxX = dX;
            if (dY > dRingMaxY) dRingMaxY = dY;
         }

         for (nCorner = 0; nCorner < 8; nCorner++)
         {
            double dX = (nCorner & 1) ? Src.aBoundMax[0] : Src.aBoundMin[0];
            double dY = (nCorner & 2) ? Src.aBoundMax[1] : Src.aBoundMin[1];
            double dZ = (nCorner & 4) ? Src.aBoundMax[2] : Src.aBoundMin[2];
            double dWorldX;
            double dWorldY;
            double dWorldZ;
            double dCutX;
            double dCutY;
            double dCutZ;

            Point_Transform (mWorld, dX, dY, dZ, dWorldX, dWorldY, dWorldZ);
            Point_Transform (mCutInv, dWorldX, dWorldY, dWorldZ, dCutX, dCutY, dCutZ);

            if (nCorner == 0)
            {
               dMinX = dMaxX = dCutX;
               dMinY = dMaxY = dCutY;
               dMinZ = dMaxZ = dCutZ;
            }
            else
            {
               if (dCutX < dMinX) dMinX = dCutX;
               if (dCutY < dMinY) dMinY = dCutY;
               if (dCutZ < dMinZ) dMinZ = dCutZ;
               if (dCutX > dMaxX) dMaxX = dCutX;
               if (dCutY > dMaxY) dMaxY = dCutY;
               if (dCutZ > dMaxZ) dMaxZ = dCutZ;
            }
         }

         bTouch = !(dMaxX < dRingMinX - CUT_EPS  ||  dMinX > dRingMaxX + CUT_EPS  ||  dMaxY < dRingMinY - CUT_EPS  ||  dMinY > dRingMaxY + CUT_EPS  ||  dMaxZ < Prism.Cut.dMin - CUT_EPS  ||  dMinZ > Prism.Cut.dMax + CUT_EPS);
      }

      return bTouch;
   }

   void Hash_Add (uint64_t& qw, uint64_t qwValue)
   {
      qw ^= qwValue + 0x9e3779b97f4a7c15ull + (qw << 6) + (qw >> 2);
   }

   void Hash_Double (uint64_t& qw, double dValue)
   {
      uint64_t qwBits = 0;

      memcpy (&qwBits, &dValue, sizeof (qwBits));
      Hash_Add (qw, qwBits);
   }
}

void SNEEZE::CUT_MESH::Bind ()
{
   Mesh.pfPosition    = aPosition.empty ()  ? nullptr : aPosition.data ();
   Mesh.pfNormal      = aNormal.empty ()    ? nullptr : aNormal.data ();
   Mesh.pfTexCoord    = aTexCoord.empty ()  ? nullptr : aTexCoord.data ();
   Mesh.pfTexCoord1   = aTexCoord1.empty () ? nullptr : aTexCoord1.data ();
   Mesh.pfTangent     = aTangent.empty ()   ? nullptr : aTangent.data ();
   Mesh.pfColor       = aColor.empty ()     ? nullptr : aColor.data ();
   Mesh.puIndex       = aIndex.empty ()     ? nullptr : aIndex.data ();
   Mesh.uCount_Vertex = static_cast<uint32_t> (aPosition.size () / 3);
   Mesh.uCount_Index  = static_cast<uint32_t> (aIndex.size ());
}

uint64_t SNEEZE::Cut_Key (const std::vector<CUT_PRISM>& aCut)
{
   uint64_t qw = 1469598103934665603ull;

   for (const CUT_PRISM& Prism : aCut)
   {
      Hash_Double (qw, Prism.Cut.dMin);
      Hash_Double (qw, Prism.Cut.dMax);

      for (double dValue : Prism.Cut.adRing)
         Hash_Double (qw, dValue);

      for (const std::vector<double>& adInner : Prism.Cut.aadRing_Inner)
      {
         for (double dValue : adInner)
            Hash_Double (qw, dValue);
      }
   }

   return qw;
}

void SNEEZE::Cut_Relative (const DMATRIX44& mWorld, const std::vector<CUT_PRISM>& aCut, std::vector<DMATRIX44>& aRelative)
{
   aRelative.clear ();
   aRelative.reserve (aCut.size ());

   for (const CUT_PRISM& Prism : aCut)
      aRelative.push_back (Mat4_Inverse (Prism.mWorld) * mWorld);
}

bool SNEEZE::Cut_Moved (const std::vector<DMATRIX44>& aWas, const std::vector<DMATRIX44>& aNow)
{
   bool   bMoved = aWas.size () != aNow.size ();
   size_t i;
   int    j;

   if (!bMoved)
   {
      for (i = 0; i < aNow.size (); i++)
      {
         for (j = 0; j < 16; j++)
         {
            double dTol = (j == 12  ||  j == 13  ||  j == 14) ? 1.0e-3 : 1.0e-6;

            if (std::fabs (aWas[i].adElement[j] - aNow[i].adElement[j]) > dTol)
               bMoved = true;
         }
      }
   }

   return bMoved;
}

bool SNEEZE::Cut_Mesh (const MESH_DATA& Src, const DMATRIX44& mWorld, const std::vector<CUT_PRISM>& aCut, CUT_MESH& Out)
{
   bool     bCut = false;
   uint32_t nTriangle;
   uint32_t nTriangle_Count = 0;

   Out = {};
   Out.Mesh = Src;

   if (Src.pfPosition  &&  Src.uCount_Vertex > 0  &&  Src.eTopology == DEP::GLTF_PRIMITIVE::kTRIANGLES  &&  Src.nSkin < 0)
   {
      if (Src.puIndex  &&  Src.uCount_Index >= 3)
         nTriangle_Count = Src.uCount_Index / 3;
      else
         nTriangle_Count = Src.uCount_Vertex / 3;

      for (const CUT_PRISM& Prism : aCut)
      {
         if (Prism.Cut.bCut  &&  Prism_Touches (Src, mWorld, Prism))
            bCut = true;
      }

      if (bCut)
      {
         bool bChanged = false;

         for (nTriangle = 0; nTriangle < nTriangle_Count; nTriangle++)
         {
            std::vector<std::vector<CUT_POINT>>  aaKeep;
            uint32_t                             nA;
            uint32_t                             nB;
            uint32_t                             nC;
            bool                                 bHit = false;

            if (Src.puIndex)
            {
               nA = Src.puIndex[nTriangle * 3 + 0];
               nB = Src.puIndex[nTriangle * 3 + 1];
               nC = Src.puIndex[nTriangle * 3 + 2];
            }
            else
            {
               nA = nTriangle * 3 + 0;
               nB = nTriangle * 3 + 1;
               nC = nTriangle * 3 + 2;
            }

            aaKeep.push_back ({ Vertex_Load (Src, nA, mWorld, DMATRIX44::Identity ()), Vertex_Load (Src, nB, mWorld, DMATRIX44::Identity ()), Vertex_Load (Src, nC, mWorld, DMATRIX44::Identity ()) });

            for (const CUT_PRISM& Prism : aCut)
            {
               if (Prism.Cut.bCut)
               {
                  DMATRIX44              mCutInv = Mat4_Inverse (Prism.mWorld);
                  std::vector<CUT_PLANE> aOuter;
                  std::vector<std::vector<CUT_POINT>> aaNext;

                  Prism_Planes (Prism.Cut, Prism.Cut.adRing, aOuter);

                  for (std::vector<CUT_POINT> aPiece : aaKeep)
                  {
                     std::vector<std::vector<CUT_POINT>> aaOutside;
                     std::vector<CUT_POINT>              aInside;

                     for (CUT_POINT& P : aPiece)
                        Point_Cut (P, mWorld, mCutInv);

                     Poly_Outside (aPiece, aOuter, aaOutside);
                     Poly_Inside (aPiece, aOuter, aInside);

                     if (!aInside.empty ())
                        bHit = true;

                     for (std::vector<CUT_POINT>& aOutside : aaOutside)
                        aaNext.push_back (std::move (aOutside));

                     for (const std::vector<double>& adInner : Prism.Cut.aadRing_Inner)
                     {
                        std::vector<CUT_PLANE> aInner;
                        std::vector<CUT_POINT> aRestore;

                        Prism_Planes (Prism.Cut, adInner, aInner);
                        Poly_Inside (aInside, aInner, aRestore);

                        if (aRestore.size () >= 3)
                           aaNext.push_back (std::move (aRestore));
                     }
                  }

                  aaKeep.swap (aaNext);
               }
            }

            if (bHit)
            {
               bChanged = true;

               for (const std::vector<CUT_POINT>& aPiece : aaKeep)
                  Poly_Emit (Out, aPiece, Src);
            }
            else
            {
               Out.aIndex.push_back (Vertex_Add (Out, Vertex_Load (Src, nA, mWorld, DMATRIX44::Identity ()), Src));
               Out.aIndex.push_back (Vertex_Add (Out, Vertex_Load (Src, nB, mWorld, DMATRIX44::Identity ()), Src));
               Out.aIndex.push_back (Vertex_Add (Out, Vertex_Load (Src, nC, mWorld, DMATRIX44::Identity ()), Src));
            }
         }

         bCut = bChanged;
      }
   }

   if (bCut)
   {
      size_t i;

      Out.bCut = true;
      Out.Bind ();
      Out.Mesh.bBound = false;

      for (i = 0; i + 2 < Out.aPosition.size (); i += 3)
      {
         if (!Out.Mesh.bBound)
         {
            Out.Mesh.aBoundMin[0] = Out.Mesh.aBoundMax[0] = Out.aPosition[i];
            Out.Mesh.aBoundMin[1] = Out.Mesh.aBoundMax[1] = Out.aPosition[i + 1];
            Out.Mesh.aBoundMin[2] = Out.Mesh.aBoundMax[2] = Out.aPosition[i + 2];
            Out.Mesh.bBound = true;
         }
         else
         {
            if (Out.aPosition[i]     < Out.Mesh.aBoundMin[0]) Out.Mesh.aBoundMin[0] = Out.aPosition[i];
            if (Out.aPosition[i + 1] < Out.Mesh.aBoundMin[1]) Out.Mesh.aBoundMin[1] = Out.aPosition[i + 1];
            if (Out.aPosition[i + 2] < Out.Mesh.aBoundMin[2]) Out.Mesh.aBoundMin[2] = Out.aPosition[i + 2];
            if (Out.aPosition[i]     > Out.Mesh.aBoundMax[0]) Out.Mesh.aBoundMax[0] = Out.aPosition[i];
            if (Out.aPosition[i + 1] > Out.Mesh.aBoundMax[1]) Out.Mesh.aBoundMax[1] = Out.aPosition[i + 1];
            if (Out.aPosition[i + 2] > Out.Mesh.aBoundMax[2]) Out.Mesh.aBoundMax[2] = Out.aPosition[i + 2];
         }
      }
   }
   else
      Out = {};

   return bCut;
}
