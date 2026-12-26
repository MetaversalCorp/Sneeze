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

// ---------------------------------------------------------------------------
// Chrono / Performance / Timer host-side suite. These exercise the engine
// logic behind the guest CHRONO / PERFORMANCE / TIMER facades directly,
// without a WASM store: the civil (calendar) fills that back a MOMENT, the
// monotonic clock, and the WASM_TIMERS scheduler (arm / claim / complete /
// clear / drain). The guest SDKs only marshal to these functions, so proving
// them here proves the substance the Rust SDK depends on.
// ---------------------------------------------------------------------------

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <sneeze_abi.h>

// Wasm.h leans on the engine's precompiled header for the standard-library
// includes above, the engine forward declaration, and the public network types
// WASM_NETWORK is built on. In a test TU there is no such PCH, so supply them
// here before including it.
namespace SNEEZE { class ENGINE; }

#include <Network.h>

#include <Eclips3/Chrono.h>

#include "wasm/Chrono.h"
#include "wasm/Wasm.h"

using namespace SNEEZE::DEP;

static int nPassed = 0;
static int nFailed = 0;

static void Check (bool bCondition, const char* szName)
{
   if (bCondition)
   {
      std::printf ("  PASS: %s\n", szName);
      nPassed++;
   }
   else
   {
      std::printf ("  FAIL: %s\n", szName);
      nFailed++;
   }
}

static void Sleep_Ms (int nMs)
{
   std::this_thread::sleep_for (std::chrono::milliseconds (nMs));
}

// ---------------------------------------------------------------------------
// Test 1: Wall clock scalars (Chrono_Ut / Wt / Tt / Mt)
// ---------------------------------------------------------------------------

static void TestChronoClocks ()
{
   std::printf ("\n[Test 1] Wall clock scalars\n");

   int64_t ut = Chrono_Ut ();
   int64_t wt = Chrono_Wt ();
   int64_t tt = Chrono_Tt ();
   int64_t mt = Chrono_Mt ();

   Check (wt > 0, "Chrono_Wt positive");
   Check (tt > 0, "Chrono_Tt positive (after J2000.0)");
   Check (mt > 0, "Chrono_Mt positive (after J2000.0)");

   // ut is Unix ms; any run of this suite is well past 2020 (1.5e12 ms) and
   // comfortably before 2100 (4.1e12 ms). A sane clock lands in that window.
   Check (ut > 1500000000000LL  &&  ut < 4100000000000LL, "Chrono_Ut in a plausible year");

   // The four agree to within a second of one another.
   Check (std::llabs (ECLIPS3::Ut_From_Wt (wt) - ut) < 1000, "Chrono_Wt agrees with Chrono_Ut");
   Check (std::llabs (ECLIPS3::Ut_From_Tt (tt) - ut) < 1000, "Chrono_Tt agrees with Chrono_Ut");

   // Reading twice never goes backward (real-time clock, second read is later).
   int64_t ut2 = Chrono_Ut ();
   Check (ut2 >= ut, "Chrono_Ut non-decreasing");
}

// ---------------------------------------------------------------------------
// Test 2: MOMENT from a scale (Chrono_Moment_Time) + the invalid sentinel
// ---------------------------------------------------------------------------

static void TestMomentTime ()
{
   std::printf ("\n[Test 2] MOMENT from a scale\n");

   // A zeroed MOMENT is the invalid sentinel (cvtUtc.bMonth == 0).
   SNEEZE_ABI_MOMENT Null;
   std::memset (&Null, 0, sizeof (Null));
   Check (Null.cvtUtc.bMonth == 0, "zeroed MOMENT is the invalid sentinel");

   // The Unix epoch: ut = 0 -> 1970-01-01T00:00:00Z, a Thursday (weekday 4).
   SNEEZE_ABI_MOMENT Epoch;
   Chrono_Moment_Time (Epoch, kSNEEZE_ABI_CHRONO_SCALE_UT, 0);
   Check (Epoch.ut == 0,               "ut round-trips (epoch)");
   Check (Epoch.cvtUtc.nYear == 1970,  "epoch year is 1970");
   Check (Epoch.cvtUtc.bMonth == 1,    "epoch month is January");
   Check (Epoch.cvtUtc.bDay == 1,      "epoch day is 1");
   Check (Epoch.cvtUtc.bHour == 0,     "epoch hour is 0");
   Check (Epoch.cvtUtc.bWeekday == 4,  "epoch weekday is Thursday");

   // J2000.0 is tt 0, mt 0, and MTC 0.0.0 00:00:00.00.
   SNEEZE_ABI_MOMENT J2000;
   Chrono_Moment_Time (J2000, kSNEEZE_ABI_CHRONO_SCALE_TT, 0);
   Check (J2000.tt == 0  &&  J2000.mt == 0,     "tt 0 is mt 0");
   Check (J2000.ut == ECLIPS3::UT_J2000,        "tt 0 is J2000.0's ut");
   Check (J2000.mvtMtc.nYear == 0  &&  J2000.mvtMtc.bMonth == 0  &&  J2000.mvtMtc.bHour == 0, "MTC of J2000.0 is 0.0.0 00:00:00");
   Check (J2000.cvtUtc.nYear == 2000  &&  J2000.cvtUtc.bHour == 11  &&  J2000.cvtUtc.bMinute == 58, "J2000.0 is 2000-01-01 11:58 UTC");

   // An mt's digits are its MTC fields.
   SNEEZE_ABI_MOMENT Mtc;
   Chrono_Moment_Time (Mtc, kSNEEZE_ABI_CHRONO_SCALE_MT, 255100788000LL);
   Check (Mtc.mt == 255100788000LL,             "mt round-trips");
   Check (Mtc.mvtMtc.nYear == 25  &&  Mtc.mvtMtc.bMonth == 5  &&  Mtc.mvtMtc.bDay == 1, "mt reads year 25, month 5, day 1");
   Check (Mtc.mvtMtc.bHour == 0  &&  Mtc.mvtMtc.bMinute == 78  &&  Mtc.mvtMtc.bSecond == 80  &&  Mtc.mvtMtc.dwFraction == 0, "mt reads 00:78:80.00");

   // A wt is exact in the civil fraction: tick 5 of a second is 781,250 x 100 ns.
   const int64_t WT_Y2K = 12591158400LL * 64;
   SNEEZE_ABI_MOMENT Tick;
   Chrono_Moment_Time (Tick, kSNEEZE_ABI_CHRONO_SCALE_WT, WT_Y2K + 5);
   Check (Tick.wt == WT_Y2K + 5,                "wt round-trips");
   Check (Tick.cvtUtc.nYear == 2000  &&  Tick.cvtUtc.bSecond == 0, "wt lands on Y2K");
   Check (Tick.cvtUtc.dwFraction == 781250,     "wt tick 5 is fraction 781250");

   // An unknown scale fails and leaves the sentinel.
   SNEEZE_ABI_MOMENT Bad;
   bool bBad = Chrono_Moment_Time (Bad, 99, 0);
   Check (!bBad  &&  Bad.cvtUtc.bMonth == 0,    "an unknown scale is rejected");
}

// ---------------------------------------------------------------------------
// Test 3: MOMENT from calendar fields (Chrono_Moment_Set)
// ---------------------------------------------------------------------------

static void TestMomentSet ()
{
   std::printf ("\n[Test 3] MOMENT from calendar fields\n");

   // A plain UTC construction round-trips its fields verbatim. 2026-07-30 is a
   // Thursday (weekday 4).
   SNEEZE_ABI_MOMENT Moment;
   bool bOk = Chrono_Moment_Set (Moment, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2026, 7, 30, 14, 52, 0, 0);
   Check (bOk,                          "Set (UTC) succeeds");
   Check (Moment.cvtUtc.nYear == 2026,  "year 2026");
   Check (Moment.cvtUtc.bMonth == 7,    "month 7 (July)");
   Check (Moment.cvtUtc.bDay == 30,     "day 30");
   Check (Moment.cvtUtc.bHour == 14,    "hour 14");
   Check (Moment.cvtUtc.bMinute == 52,  "minute 52");
   Check (Moment.cvtUtc.bSecond == 0,   "second 0");
   Check (Moment.cvtUtc.bWeekday == 4,  "weekday Thursday");

   // JS-style rollover: month 13 normalizes to January of the next year, day 0
   // to the last day of the month before, a negative hour into the day before.
   SNEEZE_ABI_MOMENT Roll;
   Chrono_Moment_Set (Roll, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2026, 13, 1, 0, 0, 0, 0);
   Check (Roll.cvtUtc.nYear == 2027  &&  Roll.cvtUtc.bMonth == 1, "month 13 rolls to January 2027");

   Chrono_Moment_Set (Roll, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2026, 3, 0, 0, 0, 0, 0);
   Check (Roll.cvtUtc.bMonth == 2  &&  Roll.cvtUtc.bDay == 28,  "day 0 rolls to the last of February");

   Chrono_Moment_Set (Roll, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2026, 1, 1, -1, 0, 0, 0);
   Check (Roll.cvtUtc.nYear == 2025  &&  Roll.cvtUtc.bHour == 23, "hour -1 rolls into 2025-12-31 23:00");

   // dwFraction is the 100 ns sub-second: 5 ms == 50000 units, and a tick
   // (1/64 s) keeps its own exact value.
   SNEEZE_ABI_MOMENT Milli;
   Chrono_Moment_Set (Milli, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2000, 1, 1, 0, 0, 0, 50000);
   Check (Milli.cvtUtc.dwFraction == 50000,     "5 ms stored as 50000 (100 ns units)");

   SNEEZE_ABI_MOMENT Tick;
   Chrono_Moment_Set (Tick, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2000, 1, 1, 0, 0, 0, 5 * 156250);
   Check (Tick.cvtUtc.dwFraction == 781250,     "tick 5 stored as 781250");

   // A fraction >= 1 s carries into seconds: 1.005 s -> +1 s, 50000 remainder.
   SNEEZE_ABI_MOMENT Carry;
   Chrono_Moment_Set (Carry, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2000, 1, 1, 0, 0, 0, 10050000);
   Check (Carry.cvtUtc.bSecond == 1,            "fraction >= 1 s carries into seconds");
   Check (Carry.cvtUtc.dwFraction == 50000,     "fraction remainder after carry");

   // MTC fields sum into an mt, and roll over the same way.
   SNEEZE_ABI_MOMENT Mtc;
   bOk = Chrono_Moment_Set (Mtc, kSNEEZE_ABI_CHRONO_ZONE_MTC, 25, 5, 1, 0, 78, 80, 0);
   Check (bOk  &&  Mtc.mt == 255100788000LL,   "MTC fields make their mt");

   Chrono_Moment_Set (Mtc, kSNEEZE_ABI_CHRONO_ZONE_MTC, 25, 10, 0, 0, 0, 0, 0);
   Check (Mtc.mvtMtc.nYear == 26  &&  Mtc.mvtMtc.bMonth == 0, "MTC month 10 rolls into the next year");

   // LOCAL reads the fields at the local offset, so they come back verbatim.
   SNEEZE_ABI_MOMENT Local;
   Chrono_Moment_Set (Local, kSNEEZE_ABI_CHRONO_ZONE_LOCAL, 2026, 7, 30, 14, 52, 0, 0);
   Check (Local.cvtLocal.bHour == 14  &&  Local.cvtLocal.bMinute == 52, "LOCAL fields round-trip");
   Check (Local.ut == Moment.ut - static_cast<int64_t> (Local.cvtLocal.nZone) * 60000, "LOCAL takes off the local offset");
}

// ---------------------------------------------------------------------------
// Test 4: Parse and Format
// ---------------------------------------------------------------------------

static void TestParseFormat ()
{
   std::printf ("\n[Test 4] Parse and Format\n");

   // A trailing 'Z' forces UTC regardless of the requested zone.
   SNEEZE_ABI_MOMENT Moment;
   bool bOk = Chrono_Moment_Parse (Moment, kSNEEZE_ABI_CHRONO_ZONE_LOCAL, "2000-01-01T00:00:00Z");
   Check (bOk,                          "Parse ISO 'Z' succeeds");
   Check (Moment.cvtUtc.nYear == 2000,  "parsed year 2000");
   Check (Moment.cvtUtc.bMonth == 1,    "parsed month 1");
   Check (Moment.cvtUtc.bDay == 1,      "parsed day 1");
   Check (Moment.cvtUtc.bHour == 0,     "parsed hour 0");

   // Fractional seconds: '.123' -> 1,230,000 units of 100 ns.
   SNEEZE_ABI_MOMENT Frac;
   Chrono_Moment_Parse (Frac, kSNEEZE_ABI_CHRONO_ZONE_UTC, "2000-01-01T00:00:00.123Z");
   Check (Frac.cvtUtc.dwFraction == 1230000, "parsed '.123' -> 1230000");

   // Garbage does not parse and leaves the invalid sentinel.
   SNEEZE_ABI_MOMENT Bad;
   bool bBad = Chrono_Moment_Parse (Bad, kSNEEZE_ABI_CHRONO_ZONE_UTC, "not a date");
   Check (!bBad,                        "Parse rejects garbage");
   Check (Bad.cvtUtc.bMonth == 0,       "rejected parse leaves invalid sentinel");

   // Default (empty spec) UTC render is ISO-8601 with a 'Z'.
   std::string sIso = Chrono_Format (Moment, kSNEEZE_ABI_CHRONO_ZONE_UTC, "");
   Check (sIso == "2000-01-01T00:00:00Z", "default UTC format is ISO-8601 Z");

   // Sub-second shows as milliseconds when non-zero.
   std::string sMilli = Chrono_Format (Frac, kSNEEZE_ABI_CHRONO_ZONE_UTC, "");
   Check (sMilli == "2000-01-01T00:00:00.123Z", "default format renders milliseconds");

   // A strftime spec passes through against the selected civil view.
   std::string sSpec = Chrono_Format (Moment, kSNEEZE_ABI_CHRONO_ZONE_UTC, "%Y-%m-%d");
   Check (sSpec == "2000-01-01", "strftime spec passthrough");

   // MTC parses and formats the mt text.
   SNEEZE_ABI_MOMENT Mtc;
   bOk = Chrono_Moment_Parse (Mtc, kSNEEZE_ABI_CHRONO_ZONE_MTC, "25.5.1 00:78:80.00");
   Check (bOk  &&  Mtc.mt == 255100788000LL, "Parse MTC text");
   Check (Chrono_Format (Mtc, kSNEEZE_ABI_CHRONO_ZONE_MTC, "") == "25.5.1 00:78:80.00", "Format MTC text");
}

// ---------------------------------------------------------------------------
// Test 5: Monotonic clock (Performance)
// ---------------------------------------------------------------------------

static void TestPerformance ()
{
   std::printf ("\n[Test 5] Monotonic clock\n");

   // The origin is per fabric: capture it once, then measure Now against it.
   int64_t dntxOrigin = 0;
   int64_t ntOrigin   = 0;
   Performance_Origin_Capture (dntxOrigin, ntOrigin);

   int64_t n1 = Performance_Now (dntxOrigin);
   Check (n1 >= 0, "Performance_Now non-negative");

   Sleep_Ms (10);

   int64_t n2 = Performance_Now (dntxOrigin);
   Check (n2 >= n1, "Performance_Now non-decreasing");
   Check (n2 > n1,  "Performance_Now advances across a sleep");

   // The origin is a real wall-clock MOMENT captured at t0.
   SNEEZE_ABI_MOMENT Origin;
   Performance_Origin (ntOrigin, Origin);
   Check (Origin.cvtUtc.bMonth != 0, "Performance_Origin fills a valid MOMENT");
}

// ---------------------------------------------------------------------------
// Test 5b: The retired 44-byte MOMENT still fills as SDK 0.2 modules expect
// ---------------------------------------------------------------------------

static void TestRetired ()
{
   std::printf ("\n[Test 5b] Retired MOMENT\n");

   const int64_t Y2K_MS = 946684800000LL;

   RETIRED_MOMENT Y2K;
   Retired_Moment_Time (Y2K, Y2K_MS, true);
   Check (Y2K.ut == Y2K_MS,                    "retired dt round-trips (Y2K)");
   Check (Y2K.Utc.wYear == 2000  &&  Y2K.Utc.bMonth == 1  &&  Y2K.Utc.bWeekday == 6, "retired Y2K breakdown");

   RETIRED_MOMENT FromTick;
   Retired_Moment_Time (FromTick, Y2K.wt, false);
   Check (FromTick.ut == Y2K_MS,               "retired tm -> dt round-trip");

   RETIRED_MOMENT Roll;
   Retired_Moment_Set (Roll, kSNEEZE_ABI_CHRONO_ZONE_UTC, 2026, 13, 1, 0, 0, 0, 0);
   Check (Roll.Utc.wYear == 2027  &&  Roll.Utc.bMonth == 1, "retired Set rolls month 13");

   RETIRED_MOMENT Parsed;
   bool bOk = Retired_Moment_Parse (Parsed, kSNEEZE_ABI_CHRONO_ZONE_UTC, "2000-01-01T00:00:00.123Z");
   Check (bOk  &&  Retired_Format (Parsed, kSNEEZE_ABI_CHRONO_ZONE_UTC, "") == "2000-01-01T00:00:00.123Z", "retired Parse and Format");
}

// ---------------------------------------------------------------------------
// Test 6: Timer service - arm / claim / complete (one-shot)
// ---------------------------------------------------------------------------

// Fake store keys: WASM_TIMERS only ever compares the pointer identity of a
// store, never dereferences it, so opaque non-null values are enough here.
static WASM_STORE* const STORE_A = reinterpret_cast<WASM_STORE*> (0x100);
static WASM_STORE* const STORE_B = reinterpret_cast<WASM_STORE*> (0x200);

static void TestTimerOneShot ()
{
   std::printf ("\n[Test 6] Timer one-shot\n");

   WASM_TIMERS timers (nullptr);

   uint64_t twId = timers.Arm (STORE_A, 7, kSNEEZE_ABI_TIMER_UNIT_MS, 40, 0xBEEFULL, false);
   Check (twId != 0, "Arm returns a nonzero timer id");

   WASM_TIMERS::FIRE fire;
   Check (!timers.Claim (fire), "not due before its period elapses");

   Sleep_Ms (70);

   Check (timers.Claim (fire), "due after the period");
   Check (fire.twTimerIx == twId,        "fire carries the timer id");
   Check (fire.pStore == STORE_A,        "fire carries the store");
   Check (fire.twFabricIx == 7,          "fire carries the fabric index");
   Check (fire.qwParam == 0xBEEFULL,     "fire carries qwParam");

   timers.Complete (fire);
   Check (!timers.Claim (fire), "one-shot is gone after Complete");
}

// ---------------------------------------------------------------------------
// Test 7: Timer service - repeat
// ---------------------------------------------------------------------------

static void TestTimerRepeat ()
{
   std::printf ("\n[Test 7] Timer repeat\n");

   WASM_TIMERS timers (nullptr);

   uint64_t twId = timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 20, 0, true);
   Check (twId != 0, "Arm (repeat) returns a nonzero id");

   WASM_TIMERS::FIRE fire;

   Sleep_Ms (35);
   Check (timers.Claim (fire)  &&  fire.twTimerIx == twId, "repeat fires first time");
   timers.Complete (fire);

   Check (!timers.Claim (fire), "repeat is not immediately due again");

   Sleep_Ms (35);
   Check (timers.Claim (fire)  &&  fire.twTimerIx == twId, "repeat fires a second time");
   timers.Complete (fire);

   Check (timers.Clear (STORE_A, twId), "repeat can be cleared");
}

// ---------------------------------------------------------------------------
// Test 8: Timer service - units, rejection, clear, distinct ids
// ---------------------------------------------------------------------------

static void TestTimerUnitsAndClear ()
{
   std::printf ("\n[Test 8] Timer units, rejection, clear\n");

   WASM_TIMERS timers (nullptr);

   Check (timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_HZ,   1000, 0, false) != 0, "HZ arms");
   Check (timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_TICK, 1,    0, false) != 0, "TICK arms");

   Check (timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 0,  0, false) == 0, "non-positive value rejected");
   Check (timers.Arm (nullptr, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 10, 0, false) == 0, "null store rejected");

   uint64_t twA = timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 500, 0, false);
   uint64_t twB = timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 500, 0, false);
   Check (twA != twB, "distinct timers get distinct ids");

   Check (timers.Clear (STORE_A, twA),      "Clear an existing timer");
   Check (!timers.Clear (STORE_A, twA),     "Clear the same timer again fails");
   Check (!timers.Clear (STORE_A, 999999),  "Clear an unknown id fails");
}

// ---------------------------------------------------------------------------
// Test 9: Timer service - Store_Close drains only the target store
// ---------------------------------------------------------------------------

static void TestTimerStoreClose ()
{
   std::printf ("\n[Test 9] Timer store teardown\n");

   WASM_TIMERS timers (nullptr);

   timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 20, 0, true);
   timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 20, 0, true);
   timers.Arm (STORE_B, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 20, 0, true);

   Sleep_Ms (35);

   timers.Store_Close (STORE_A);

   // Only STORE_B's timer survives the close; STORE_A's are gone.
   WASM_TIMERS::FIRE fire;
   bool bClaimed = timers.Claim (fire);
   Check (bClaimed  &&  fire.pStore == STORE_B, "Store_Close removed only the closed store");

   timers.Complete (fire);
}

// ---------------------------------------------------------------------------
// Test 10: Timer service - one fire in flight per store
// ---------------------------------------------------------------------------

static void TestTimerSingleFlight ()
{
   std::printf ("\n[Test 10] Timer single-flight per store\n");

   WASM_TIMERS timers (nullptr);

   uint64_t twA1 = timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 10, 0, false);
   uint64_t twA2 = timers.Arm (STORE_A, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 20, 0, false);
   uint64_t twB  = timers.Arm (STORE_B, 0, kSNEEZE_ABI_TIMER_UNIT_MS, 30, 0, false);

   Sleep_Ms (50);

   WASM_TIMERS::FIRE fireA;
   WASM_TIMERS::FIRE fireB;
   WASM_TIMERS::FIRE fire;

   Check (timers.Claim (fireA)  &&  fireA.twTimerIx == twA1, "earliest due fires first");
   Check (timers.Claim (fireB)  &&  fireB.twTimerIx == twB,  "a busy store is skipped for another store");
   Check (!timers.Claim (fire), "nothing claimable while both stores are busy");

   timers.Complete (fireA);
   Check (timers.Claim (fire)  &&  fire.twTimerIx == twA2, "the store's next fire follows its completion");

   timers.Complete (fire);
   timers.Complete (fireB);
}

// ---------------------------------------------------------------------------

int RunChronoTests (int /*nArgc*/, char** /*aArgv*/)
{
   std::printf ("=== Chrono / Performance / Timer Test Suite ===\n");

   nPassed = 0;
   nFailed = 0;

   TestChronoClocks ();
   TestMomentTime ();
   TestMomentSet ();
   TestParseFormat ();
   TestPerformance ();
   TestRetired ();
   TestTimerOneShot ();
   TestTimerRepeat ();
   TestTimerUnitsAndClear ();
   TestTimerStoreClose ();
   TestTimerSingleFlight ();

   std::printf ("\n=== Results: %d passed, %d failed ===\n", nPassed, nFailed);

   return (nFailed > 0) ? 1 : 0;
}
