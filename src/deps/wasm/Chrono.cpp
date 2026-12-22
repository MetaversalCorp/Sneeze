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

#include "Chrono.h"

#include <Eclips3/Chrono.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <ratio>

#ifdef _WIN32
   #ifndef WIN32_LEAN_AND_MEAN
      #define WIN32_LEAN_AND_MEAN
   #endif
   #ifndef NOMINMAX
      #define NOMINMAX
   #endif
   #include <windows.h>
#endif

namespace SNEEZE
{
namespace DEP
{

static_assert (sizeof (SNEEZE_ABI_CALENDARTIME) == SNEEZE_ABI_CALENDARTIME_SIZE, "SNEEZE_ABI_CALENDARTIME wire size drift");
static_assert (sizeof (SNEEZE_ABI_MOMENT)       == SNEEZE_ABI_MOMENT_SIZE,       "SNEEZE_ABI_MOMENT wire size drift");
static_assert (sizeof (RETIRED_CIVIL)           == 12,                           "RETIRED_CIVIL wire size drift");
static_assert (sizeof (RETIRED_MOMENT)          == 44,                           "RETIRED_MOMENT wire size drift");

// 100 ns intervals between 1601-01-01 and 1970-01-01 (the NT/Unix gap).
static const int64_t EPOCH_DIFF_100NS = 116444736000000000LL;
static const int64_t HNS_PER_SECOND   = 10000000LL;             // 100 ns units per second
static const int64_t HNS_PER_TICK     = 156250LL;               // 100 ns per 1/64 s
static const int64_t HNS_PER_MS       = 10000LL;                // 100 ns per millisecond
static const int32_t ZONE_MAX         = 1439;                   // a zone lies within a day either way, minutes

// ---------------------------------------------------------------------------
// Integer division that rounds toward negative infinity (d > 0), and to the
// nearest, a half rounding up.
// ---------------------------------------------------------------------------

static int64_t FloorDiv (int64_t n, int64_t d)
{
   int64_t q = n / d;

   if ((n % d) != 0  &&  n < 0)
      q--;

   return q;
}

static int64_t FloorMod (int64_t n, int64_t d)
{
   return n - FloorDiv (n, d) * d;
}

static int64_t RoundDiv (int64_t n, int64_t d)
{
   return FloorDiv (n + d / 2, d);
}

// ---------------------------------------------------------------------------
// Nt_Now - the OS real-time clock in NT time, 100 ns units since 1601-01-01
// UTC (Windows FILETIME's native grain). POSIX shifts the Unix epoch by the gap.
// ---------------------------------------------------------------------------

#ifdef _WIN32
static int64_t Nt_Now ()
{
   FILETIME        FileTime;
   ULARGE_INTEGER  u;

   GetSystemTimePreciseAsFileTime (&FileTime);
   u.LowPart  = FileTime.dwLowDateTime;
   u.HighPart = FileTime.dwHighDateTime;

   return static_cast<int64_t> (u.QuadPart);
}
#else
static int64_t Nt_Now ()
{
   struct timespec ts;

   clock_gettime (CLOCK_REALTIME, &ts);

   return static_cast<int64_t> (ts.tv_sec) * HNS_PER_SECOND + static_cast<int64_t> (ts.tv_nsec) / 100 + EPOCH_DIFF_100NS;
}
#endif

// ---------------------------------------------------------------------------
// Broken-down-time wrappers (thread-safe variants; per-OS spelling).
// ---------------------------------------------------------------------------

static void GmTime (time_t t, struct tm& out)
{
#ifdef _WIN32
   gmtime_s (&out, &t);
#else
   gmtime_r (&t, &out);
#endif
}

static void LocalTime (time_t t, struct tm& out)
{
#ifdef _WIN32
   localtime_s (&out, &t);
#else
   localtime_r (&t, &out);
#endif
}

static time_t TimeGm (struct tm* pTm)
{
#ifdef _WIN32
   return _mkgmtime (pTm);
#else
   return timegm (pTm);
#endif
}

// Minutes east of UTC for the local zone at instant t. POSIX reads tm_gmtoff
// directly; Windows reinterprets the UTC wall-clock fields as local time and
// measures the shift (tm_isdst = -1 lets mktime resolve DST for that date).
static int32_t LocalOffsetMinutes (time_t t, const struct tm& gtm, const struct tm& ltm)
{
   int32_t nResult = 0;

#ifdef _WIN32
   struct tm g = gtm;
   g.tm_isdst  = -1;
   time_t tg   = mktime (&g);

   (void) ltm;

   if (tg != static_cast<time_t> (-1))
      nResult = static_cast<int32_t> ((t - tg) / 60);
#else
   (void) t;
   (void) gtm;
   nResult = static_cast<int32_t> (ltm.tm_gmtoff / 60);
#endif

   return nResult;
}

// The local offset at ut, minutes east of UTC; 0 where the OS has no answer.
static int16_t Zone_Local (int64_t ut)
{
   time_t t = static_cast<time_t> (FloorDiv (ut, 1000));

   struct tm gtm;
   struct tm ltm;

   memset (&gtm, 0, sizeof (gtm));
   memset (&ltm, 0, sizeof (ltm));

   GmTime    (t, gtm);
   LocalTime (t, ltm);

   int32_t nZone = LocalOffsetMinutes (t, gtm, ltm);

   if (nZone > ZONE_MAX  ||  nZone < -ZONE_MAX)
      nZone = 0;

   return static_cast<int16_t> (nZone);
}

// ---------------------------------------------------------------------------
// MOMENT fill - the single point where an instant becomes a fully populated
// MOMENT. utFloor is the millisecond the instant falls in and dwSub the 100 ns
// within it (0-9,999), which the civil breakdowns keep as their fraction; ut,
// wt, tt and mt are the four scalars.
// ---------------------------------------------------------------------------

static void Calendar_Copy (const ECLIPS3::CALENDARTIME& Source, SNEEZE_ABI_CALENDARTIME& Calendar)
{
   Calendar.nYear      = Source.nYear;
   Calendar.bMonth     = Source.bMonth;
   Calendar.bDay       = Source.bDay;
   Calendar.bHour      = Source.bHour;
   Calendar.bMinute    = Source.bMinute;
   Calendar.bSecond    = Source.bSecond;
   Calendar.bWeekday   = Source.bWeekday;
   Calendar.nZone      = Source.nZone;
   Calendar.dwFraction = Source.dwFraction;
}

static void Moment_Fill (SNEEZE_ABI_MOMENT& Moment, int64_t utFloor, uint32_t dwSub, int64_t ut, int64_t wt, int64_t tt, int64_t mt)
{
   memset (&Moment, 0, sizeof (Moment));

   Moment.ut = ut;
   Moment.wt = wt;
   Moment.tt = tt;
   Moment.mt = mt;

   uint32_t dwFraction = static_cast<uint32_t> (FloorMod (utFloor, 1000) * HNS_PER_MS) + dwSub;

   Calendar_Copy (ECLIPS3::Cvt_From_Ut (utFloor, 0),                     Moment.cvtUtc);
   Calendar_Copy (ECLIPS3::Cvt_From_Ut (utFloor, Zone_Local (utFloor)),  Moment.cvtLocal);
   Calendar_Copy (ECLIPS3::Mvt_From_Mt (mt),                             Moment.mvtMtc);

   Moment.cvtUtc.dwFraction   = dwFraction;
   Moment.cvtLocal.dwFraction = dwFraction;
}

// An instant given to the 100 ns within a millisecond: utFloor and dwSub as
// above. The scalars are its nearest ut and the tt, wt and mt of that.
static void Moment_Fill_Civil (SNEEZE_ABI_MOMENT& Moment, int64_t utFloor, uint32_t dwSub)
{
   int64_t ut = utFloor + ((dwSub >= HNS_PER_MS / 2) ? 1 : 0);
   int64_t tt = ECLIPS3::Tt_From_Ut (ut);

   Moment_Fill (Moment, utFloor, dwSub, ut, ECLIPS3::Wt_From_Ut (ut), tt, ECLIPS3::Mt_From_Tt (tt));
}

// ---------------------------------------------------------------------------
// Public clock reads.
// ---------------------------------------------------------------------------

int64_t Chrono_Ut ()
{
   return RoundDiv (Nt_Now () - EPOCH_DIFF_100NS, HNS_PER_MS);
}

int64_t Chrono_Wt ()
{
   return RoundDiv (Nt_Now (), HNS_PER_TICK);
}

int64_t Chrono_Tt ()
{
   return ECLIPS3::Tt_From_Ut (Chrono_Ut ());
}

int64_t Chrono_Mt ()
{
   return ECLIPS3::Mt_From_Tt (Chrono_Tt ());
}

// The monotonic clock, in 100 ns units off the steady clock's own epoch. The
// origin is per fabric (see below), so this is a bare counter; the caller keeps
// the origin and subtracts.
static int64_t Steady_Now ()
{
   std::chrono::steady_clock::duration d = std::chrono::steady_clock::now ().time_since_epoch ();

   return std::chrono::duration_cast<std::chrono::duration<int64_t, std::ratio<1, 10000000>>> (d).count ();
}

// The monotonic origin is per fabric (mirrors performance.timeOrigin per
// document): the FABRIC captures both scalars once, at load, and hands them back
// on each Performance call. dntxOrigin is the steady clock's reading at the
// origin; ntOrigin is the wall anchor. Read adjacently so Origin's wall time
// lines up with Now's zero point. Only the delta between two Now reads is
// meaningful.
void Performance_Origin_Capture (int64_t& dntxOrigin, int64_t& ntOrigin)
{
   dntxOrigin = Steady_Now ();
   ntOrigin   = Nt_Now ();
}

int64_t Performance_Now (int64_t dntxOrigin)
{
   return Steady_Now () - dntxOrigin;
}

void Performance_Origin (int64_t ntOrigin, SNEEZE_ABI_MOMENT& Moment)
{
   int64_t nHns = ntOrigin - EPOCH_DIFF_100NS;

   Moment_Fill_Civil (Moment, FloorDiv (nHns, HNS_PER_MS), static_cast<uint32_t> (FloorMod (nHns, HNS_PER_MS)));
}

// ---------------------------------------------------------------------------
// MOMENT fills.
// ---------------------------------------------------------------------------

void Chrono_Moment_Now (SNEEZE_ABI_MOMENT& Moment)
{
   Performance_Origin (Nt_Now (), Moment);
}

bool Chrono_Moment_Time (SNEEZE_ABI_MOMENT& Moment, int32_t eScale, int64_t nTime)
{
   bool bResult = true;

   switch (eScale)
   {
      case kSNEEZE_ABI_CHRONO_SCALE_UT:
      {
         int64_t tt = ECLIPS3::Tt_From_Ut (nTime);

         Moment_Fill (Moment, nTime, 0, nTime, ECLIPS3::Wt_From_Ut (nTime), tt, ECLIPS3::Mt_From_Tt (tt));
      } break;

      case kSNEEZE_ABI_CHRONO_SCALE_WT:
      {
         // A tick is 15.625 ms, so eight ms-eighths name it exactly.
         int64_t nEighth = nTime * 125;
         int64_t tt      = ECLIPS3::Tt_From_Wt (nTime);

         Moment_Fill (Moment, FloorDiv (nEighth, 8) + ECLIPS3::UT_WT_ORIGIN, static_cast<uint32_t> (FloorMod (nEighth, 8) * (HNS_PER_MS / 8)), ECLIPS3::Ut_From_Wt (nTime), nTime, tt, ECLIPS3::Mt_From_Tt (tt));
      } break;

      case kSNEEZE_ABI_CHRONO_SCALE_TT:
      {
         int64_t ut = ECLIPS3::Ut_From_Tt (nTime);

         Moment_Fill (Moment, ut, 0, ut, ECLIPS3::Wt_From_Tt (nTime), nTime, ECLIPS3::Mt_From_Tt (nTime));
      } break;

      case kSNEEZE_ABI_CHRONO_SCALE_MT:
      {
         int64_t tt = ECLIPS3::Tt_From_Mt (nTime);
         int64_t ut = ECLIPS3::Ut_From_Tt (tt);

         Moment_Fill (Moment, ut, 0, ut, ECLIPS3::Wt_From_Tt (tt), tt, nTime);
      } break;

      default:
      {
         memset (&Moment, 0, sizeof (Moment));
         bResult = false;
      } break;
   }

   return bResult;
}

// Adds nCount units of nScale to mt, failing rather than overflowing.
static bool Mt_Add (int64_t& mt, int64_t nCount, int64_t nScale)
{
   double dSum    = static_cast<double> (mt) + static_cast<double> (nCount) * static_cast<double> (nScale);
   bool   bResult = std::fabs (dSum) < 9.0e18;

   if (bResult)
      mt += nCount * nScale;

   return bResult;
}

bool Chrono_Moment_Set (SNEEZE_ABI_MOMENT& Moment, int32_t eZone, int32_t nYear, int32_t nMonth, int32_t nDay, int32_t nHour, int32_t nMinute, int32_t nSecond, int32_t nFraction)
{
   bool bResult = false;

   if (eZone == kSNEEZE_ABI_CHRONO_ZONE_MTC)
   {
      // An mt's digits are its fields, so the fields sum straight into one and
      // any field out of range rolls into the next as it would on paper.
      int64_t mt = 0;

      bResult = Mt_Add (mt, nYear,     10000000000LL)
            &&  Mt_Add (mt, nMonth,     1000000000LL)
            &&  Mt_Add (mt, nDay,        100000000LL)
            &&  Mt_Add (mt, nHour,         1000000LL)
            &&  Mt_Add (mt, nMinute,         10000LL)
            &&  Mt_Add (mt, nSecond,           100LL)
            &&  Mt_Add (mt, nFraction,           1LL);

      if (bResult)
         bResult = Chrono_Moment_Time (Moment, kSNEEZE_ABI_CHRONO_SCALE_MT, mt);
   }
   else if (eZone == kSNEEZE_ABI_CHRONO_ZONE_UTC  ||  eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL)
   {
      // The month rolls into the year; the first of that month, plus the rest
      // as a linear count, rolls every other field (JS Date set* semantics).
      int64_t nMonth0 = static_cast<int64_t> (nMonth) - 1;
      int64_t nYearAll = static_cast<int64_t> (nYear) + FloorDiv (nMonth0, 12);

      if (nYearAll >= INT32_MIN  &&  nYearAll <= INT32_MAX)
      {
         ECLIPS3::CIVILTIME cvtMonth {};
         int64_t            utMonth = 0;

         cvtMonth.nYear  = static_cast<int32_t> (nYearAll);
         cvtMonth.bMonth = static_cast<uint8_t> (FloorMod (nMonth0, 12) + 1);
         cvtMonth.bDay   = 1;

         bResult = ECLIPS3::Ut_From_Cvt (cvtMonth, utMonth);

         if (bResult)
         {
            int64_t nSeconds = (static_cast<int64_t> (nDay) - 1) * 86400 + static_cast<int64_t> (nHour) * 3600 + static_cast<int64_t> (nMinute) * 60 + nSecond;
            int64_t utFloor  = utMonth + nSeconds * 1000 + FloorDiv (nFraction, HNS_PER_MS);
            int64_t nSub     = FloorMod (nFraction, HNS_PER_MS);

            if (eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL)
            {
               // The fields are local, so the zone to take off is the one in
               // force at the answer; a second pass settles a DST edge.
               int64_t nZone   = Zone_Local (utFloor);
               int64_t utLocal = utFloor - nZone * 60000;
               int64_t nZoneAt = Zone_Local (utLocal);

               if (nZoneAt != nZone)
                  utLocal = utFloor - nZoneAt * 60000;

               utFloor = utLocal;
            }

            Moment_Fill_Civil (Moment, utFloor, static_cast<uint32_t> (nSub));
         }
      }
   }

   if (!bResult)
      memset (&Moment, 0, sizeof (Moment));

   return bResult;
}

// The civil text form, lenient: "YYYY-MM-DD", then optionally "THH:MM:SS" (or a
// space for the T) and a fraction of any length. A 'Z' anywhere forces UTC;
// numeric offsets are not parsed.
static bool Civil_Parse (const std::string& sText, int32_t& eZone, int32_t aField[6], int32_t& nFraction)
{
   int nYear   = 0;
   int nMonth  = 0;
   int nDay    = 0;
   int nHour   = 0;
   int nMinute = 0;
   int nSecond = 0;

   int nParsed = sscanf (sText.c_str (), "%d-%d-%dT%d:%d:%d", &nYear, &nMonth, &nDay, &nHour, &nMinute, &nSecond);

   if (nParsed < 3)
      nParsed = sscanf (sText.c_str (), "%d-%d-%d %d:%d:%d", &nYear, &nMonth, &nDay, &nHour, &nMinute, &nSecond);

   bool bResult = (nParsed >= 3);

   if (bResult)
   {
      aField[0] = nYear;
      aField[1] = nMonth;
      aField[2] = nDay;
      aField[3] = nHour;
      aField[4] = nMinute;
      aField[5] = nSecond;

      // Fractional seconds: the digits after '.' scaled to 100 ns (pad/truncate
      // to 7 digits, so ".5" -> 5,000,000 and ".123" -> 1,230,000).
      size_t nDot = sText.find ('.');

      nFraction = 0;

      if (nDot != std::string::npos)
      {
         std::string sFraction;

         for (size_t i = nDot + 1; i < sText.size ()  &&  sFraction.size () < 7  &&  sText[i] >= '0'  &&  sText[i] <= '9'; i++)
            sFraction.push_back (sText[i]);

         while (sFraction.size () < 7)
            sFraction.push_back ('0');

         nFraction = atoi (sFraction.c_str ());
      }

      if (sText.find ('Z') != std::string::npos)
         eZone = kSNEEZE_ABI_CHRONO_ZONE_UTC;
   }

   return bResult;
}

bool Chrono_Moment_Parse (SNEEZE_ABI_MOMENT& Moment, int32_t eZone, const std::string& sText)
{
   bool bResult = false;

   if (eZone == kSNEEZE_ABI_CHRONO_ZONE_MTC)
   {
      int64_t mt = 0;

      bResult = ECLIPS3::Mt_From_Text (sText, mt)  &&  Chrono_Moment_Time (Moment, kSNEEZE_ABI_CHRONO_SCALE_MT, mt);
   }
   else if (eZone == kSNEEZE_ABI_CHRONO_ZONE_UTC  ||  eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL)
   {
      int32_t aField[6] = { 0, 0, 0, 0, 0, 0, };
      int32_t nFraction = 0;
      int32_t eZoneText = eZone;

      if (Civil_Parse (sText, eZoneText, aField, nFraction))
         bResult = Chrono_Moment_Set (Moment, eZoneText, aField[0], aField[1], aField[2], aField[3], aField[4], aField[5], nFraction);
   }

   if (!bResult)
      memset (&Moment, 0, sizeof (Moment));

   return bResult;
}

// ISO-8601 from one civil breakdown: milliseconds when the fraction is not
// zero, then 'Z' or the breakdown's own +/-HH:MM.
static std::string Civil_Iso (const SNEEZE_ABI_CIVILTIME& cvt, bool bOffset)
{
   char szBuffer[64];

   snprintf (szBuffer, sizeof (szBuffer), "%04d-%02u-%02uT%02u:%02u:%02u", static_cast<int> (cvt.nYear), static_cast<unsigned> (cvt.bMonth), static_cast<unsigned> (cvt.bDay), static_cast<unsigned> (cvt.bHour), static_cast<unsigned> (cvt.bMinute), static_cast<unsigned> (cvt.bSecond));

   std::string sResult = szBuffer;

   if (cvt.dwFraction != 0)
   {
      snprintf (szBuffer, sizeof (szBuffer), ".%03u", static_cast<unsigned> (cvt.dwFraction / static_cast<uint32_t> (HNS_PER_MS)));
      sResult += szBuffer;
   }

   if (bOffset)
   {
      int32_t nZone = cvt.nZone;
      int32_t nAbs  = (nZone < 0) ? -nZone : nZone;

      snprintf (szBuffer, sizeof (szBuffer), "%c%02d:%02d", (nZone < 0) ? '-' : '+', nAbs / 60, nAbs % 60);
      sResult += szBuffer;
   }
   else
   {
      sResult += "Z";
   }

   return sResult;
}

// strftime on one civil breakdown.
static std::string Civil_Strftime (const SNEEZE_ABI_CIVILTIME& cvt, const std::string& sSpec)
{
   struct tm t;
   char      szBuffer[256];

   memset (&t, 0, sizeof (t));

   t.tm_year = cvt.nYear - 1900;
   t.tm_mon  = cvt.bMonth - 1;
   t.tm_mday = cvt.bDay;
   t.tm_wday = cvt.bWeekday;
   t.tm_hour = cvt.bHour;
   t.tm_min  = cvt.bMinute;
   t.tm_sec  = cvt.bSecond;

   size_t nWritten = strftime (szBuffer, sizeof (szBuffer), sSpec.c_str (), &t);

   return std::string (szBuffer, nWritten);
}

std::string Chrono_Format (const SNEEZE_ABI_MOMENT& Moment, int32_t eZone, const std::string& sSpec)
{
   std::string sResult;

   if (eZone == kSNEEZE_ABI_CHRONO_ZONE_MTC)
      sResult = ECLIPS3::Text_From_Mt (Moment.mt);
   else if (eZone == kSNEEZE_ABI_CHRONO_ZONE_UTC  ||  eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL)
   {
      const SNEEZE_ABI_CIVILTIME& cvt = (eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL) ? Moment.cvtLocal : Moment.cvtUtc;

      sResult = sSpec.empty () ? Civil_Iso (cvt, eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL) : Civil_Strftime (cvt, sSpec);
   }

   return sResult;
}

// ---------------------------------------------------------------------------
// The retired 44-byte MOMENT (SDK 0.2). One 100 ns instant since 1601 fills
// both scalars, both civil views and the offset, exactly as it always did.
// ---------------------------------------------------------------------------

static void Retired_Civil_Fill (const struct tm& t, uint32_t dwFraction, RETIRED_CIVIL& Civil)
{
   Civil.wYear      = static_cast<int16_t> (t.tm_year + 1900);
   Civil.bMonth     = static_cast<uint8_t> (t.tm_mon + 1);
   Civil.bDay       = static_cast<uint8_t> (t.tm_mday);
   Civil.bWeekday   = static_cast<uint8_t> (t.tm_wday);
   Civil.bHour      = static_cast<uint8_t> (t.tm_hour);
   Civil.bMinute    = static_cast<uint8_t> (t.tm_min);
   Civil.bSecond    = static_cast<uint8_t> (t.tm_sec);
   Civil.dwFraction = dwFraction;
}

static void Retired_Moment_Fill (int64_t nt, RETIRED_MOMENT& Moment)
{
   memset (&Moment, 0, sizeof (Moment));

   int64_t  unix100    = nt - EPOCH_DIFF_100NS;
   uint32_t dwFraction = static_cast<uint32_t> (((nt % HNS_PER_SECOND) + HNS_PER_SECOND) % HNS_PER_SECOND);
   time_t   t          = static_cast<time_t> (unix100 / HNS_PER_SECOND);

   struct tm gtm;
   struct tm ltm;

   memset (&gtm, 0, sizeof (gtm));
   memset (&ltm, 0, sizeof (ltm));

   GmTime    (t, gtm);
   LocalTime (t, ltm);

   Moment.wt    = nt / HNS_PER_TICK;
   Moment.ut    = unix100 / HNS_PER_MS;
   Moment.nZone = LocalOffsetMinutes (t, gtm, ltm);

   Retired_Civil_Fill (gtm, dwFraction, Moment.Utc);
   Retired_Civil_Fill (ltm, dwFraction, Moment.Local);
}

void Retired_Performance_Origin (int64_t ntOrigin, RETIRED_MOMENT& Moment)
{
   Retired_Moment_Fill (ntOrigin, Moment);
}

void Retired_Moment_Now (RETIRED_MOMENT& Moment)
{
   Retired_Moment_Fill (Nt_Now (), Moment);
}

void Retired_Moment_Time (RETIRED_MOMENT& Moment, int64_t nTime, bool bUt)
{
   int64_t nt = bUt ? (nTime * HNS_PER_MS + EPOCH_DIFF_100NS) : (nTime * HNS_PER_TICK);

   Retired_Moment_Fill (nt, Moment);
}

bool Retired_Moment_Set (RETIRED_MOMENT& Moment, int32_t eZone, int32_t nYear, int32_t nMonth, int32_t nDay, int32_t nHour, int32_t nMinute, int32_t nSecond, int32_t nFraction)
{
   struct tm t;

   memset (&t, 0, sizeof (t));

   t.tm_year  = nYear - 1900;
   t.tm_mon   = nMonth - 1;
   t.tm_mday  = nDay;
   t.tm_hour  = nHour;
   t.tm_min   = nMinute;
   t.tm_sec   = nSecond;
   t.tm_isdst = -1;

   // mktime normalizes out-of-range fields, so component setters get JS-style
   // rollover (month 15 -> next March) for free. LOCAL interprets the fields
   // in the local zone; UTC interprets them as UTC.
   time_t unixSeconds = (eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL) ? mktime (&t) : TimeGm (&t);

   bool bResult = (unixSeconds != static_cast<time_t> (-1));

   if (bResult)
   {
      int64_t frac  = static_cast<int64_t> (nFraction);
      int64_t carry = frac / HNS_PER_SECOND;

      frac -= carry * HNS_PER_SECOND;

      if (frac < 0)
      {
         frac  += HNS_PER_SECOND;
         carry -= 1;
      }

      int64_t nt = (static_cast<int64_t> (unixSeconds) + carry) * HNS_PER_SECOND + frac + EPOCH_DIFF_100NS;

      Retired_Moment_Fill (nt, Moment);
   }
   else
   {
      memset (&Moment, 0, sizeof (Moment));
   }

   return bResult;
}

bool Retired_Moment_Parse (RETIRED_MOMENT& Moment, int32_t eZone, const std::string& sText)
{
   int32_t aField[6] = { 0, 0, 0, 0, 0, 0, };
   int32_t nFraction = 0;
   int32_t eZoneText = eZone;

   bool bResult = Civil_Parse (sText, eZoneText, aField, nFraction)  &&  Retired_Moment_Set (Moment, eZoneText, aField[0], aField[1], aField[2], aField[3], aField[4], aField[5], nFraction);

   if (!bResult)
      memset (&Moment, 0, sizeof (Moment));

   return bResult;
}

std::string Retired_Format (const RETIRED_MOMENT& Moment, int32_t eZone, const std::string& sSpec)
{
   const RETIRED_CIVIL& Civil = (eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL) ? Moment.Local : Moment.Utc;

   SNEEZE_ABI_CIVILTIME cvt {};

   cvt.nYear      = Civil.wYear;
   cvt.bMonth     = Civil.bMonth;
   cvt.bDay       = Civil.bDay;
   cvt.bHour      = Civil.bHour;
   cvt.bMinute    = Civil.bMinute;
   cvt.bSecond    = Civil.bSecond;
   cvt.bWeekday   = Civil.bWeekday;
   cvt.nZone      = static_cast<int16_t> (Moment.nZone);
   cvt.dwFraction = Civil.dwFraction;

   return sSpec.empty () ? Civil_Iso (cvt, eZone == kSNEEZE_ABI_CHRONO_ZONE_LOCAL) : Civil_Strftime (cvt, sSpec);
}

} // namespace DEP
} // namespace SNEEZE
