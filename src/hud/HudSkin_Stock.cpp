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

#include "Hud.h"
#include "HudSkin.h"

// The default skin gives everything: it is what every other skin falls back on.
const char* const SNEEZE::HUD_SKIN_DEFAULT = R"json(
{
   "sKind":    "hud-skin",
   "nVersion": 1,
   "sName":    "Midnight",

   "//Value": "Named values. Anything below can use one as $name.",
   "Value":
   {
      "font":     "Inter",
      "ink":      "E9EEF6",
      "dim":      "9FB0C8",
      "accent":   "78BEFF",
      "onAccent": "101722",
      "panel":    "121822D8",
      "window":   "141B27F0",
      "raised":   "FFFFFF12",
      "hover":    "78BEFF30",
      "press":    "78BEFF60",
      "wait":     "78BEFFA0",
      "line":     "78BEFF48",
      "faint":    "FFFFFF1C",
      "warn":     "FFAA3C",
      "good":     "1F9D63",
      "goodHover": "00C853",
      "bad":      "D9434E",
      "badHover": "FF1726",
      "idle":     "6B7480",
      "round":    12,
      "soft":     8
   },

   "Element":
   {
      "Hud":         { "sFont": "$font", "nText": 14, "rgbText": "$ink" },
      "Glyph":       { "nText": 22 },
      "Panel":       { "rgbBack": "$window", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "nPadding": 12 },
      "Window":      { "rgbBack": "$window", "rgbBorder": "$line", "nBorder": 1, "nRadius": 16 },
      "Banner":      { "rgbBack": "$window", "rgbBorder": "$warn", "nBorder": 1, "nRadius": "$round", "nPadding": 12 },
      "Taskbar":     { "rgbBack": "$panel", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "nPadding": 6 },
      "Nub":         { "rgbBack": "$panel", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "Hover": { "rgbBack": "$press" } },
      "Knob":        { "rgbBack": "$panel", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "nPadding": [ 0, 12 ], "nHeight": 32, "Hover": { "rgbBack": "$press" }, "On": { "rgbBack": "$press" } },
      "Chain":       { "rgbBack": "$panel", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "nPadding": [ 0, 6 ], "nHeight": 44 },
      "Crumb":       { "nRadius": "$soft", "nPadding": [ 0, 8 ], "nHeight": 32, "nWeight": 500, "Hover": { "rgbBack": "$hover" }, "On": { "rgbBack": "$press" } },
      "Button":      { "rgbBack": "$panel", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "nWidth": 44, "nHeight": 44, "Hover": { "rgbBack": "$press" }, "Press": { "rgbBack": "$accent", "rgbText": "$onAccent" }, "On": { "rgbBack": "$accent", "rgbText": "$onAccent" } },
      "Pill":        { "rgbBack": "$panel", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$round", "Hover": { "rgbBack": "$press" }, "Press": { "rgbBack": "$accent", "rgbText": "$onAccent" } },
      "Live":        { "rgbBack": "$good", "rgbText": "FFFFFF", "rgbBorder": "$good", "Hover": { "rgbBack": "$goodHover", "rgbBorder": "$goodHover" } },
      "Alert":       { "rgbBack": "$bad", "rgbText": "FFFFFF", "rgbBorder": "$bad", "Hover": { "rgbBack": "$badHover", "rgbBorder": "$badHover" } },
      "Idle":        { "rgbBack": "$idle", "rgbText": "FFFFFFB0", "rgbBorder": "$idle", "Hover": { "rgbBack": "$idle" } },
      "Help":        { "rgbBack": "$warn", "rgbText": "$onAccent", "rgbBorder": "$warn" },
      "Title":       { "nText": 18, "nWeight": 600 },
      "Owner":       { "nText": 12, "rgbText": "$dim" },
      "Heading":     { "nText": 12, "nWeight": 600, "rgbText": "$dim" },
      "Note":        { "nText": 12, "rgbText": "$dim" },
      "Tab":         { "nRadius": "$soft", "nPadding": [ 0, 12 ], "nHeight": 40, "Hover": { "rgbBack": "$hover" }, "On": { "rgbBack": "$press" } },
      "Tile":        { "rgbBack": "$raised", "nRadius": "$round", "nPadding": 14, "Hover": { "rgbBack": "$hover" } },
      "Entry":       { "nRadius": "$soft", "nPadding": [ 8, 12 ], "Hover": { "rgbBack": "$hover" } },
      "Card":        { "rgbBack": "$raised", "nRadius": "$round", "nPadding": [ 10, 14 ], "Disabled": { "fOpacity": 0.4 } },
      "Row":         { "nRadius": "$soft", "nPadding": [ 7, 10 ], "Hover": { "rgbBack": "$hover" }, "On": { "rgbBack": "$raised" }, "Disabled": { "fOpacity": 0.4 } },
      "Action":      { "rgbBack": "$faint", "nRadius": 16, "nPadding": [ 0, 14 ], "nHeight": 32, "nWeight": 500, "Hover": { "rgbBack": "$press" }, "On": { "rgbBack": "$accent", "rgbText": "$onAccent" }, "Disabled": { "fOpacity": 0.4 } },
      "Option":      { "nRadius": "$soft", "nPadding": [ 0, 12 ], "nHeight": 30, "rgbBack": "$faint", "Hover": { "rgbBack": "$press" }, "On": { "rgbBack": "$accent", "rgbText": "$onAccent" }, "Pending": { "rgbBack": "$wait" } },
      "Switch":      { "rgbBack": "FFFFFF38", "nRadius": 11, "nWidth": 40, "nHeight": 22, "On": { "rgbBack": "$accent" } },
      "SwitchPip":   { "rgbBack": "FFFFFF", "nRadius": 8, "nWidth": 16, "nHeight": 16 },
      "SliderTrack": { "rgbBack": "FFFFFF38", "nRadius": 2 },
      "SliderFill":  { "rgbBack": "$accent", "nRadius": 2 },
      "SliderThumb": { "rgbBack": "FFFFFF", "nRadius": 8, "Hover": { "rgbBack": "$accent" } },
      "Field":       { "rgbBack": "00000070", "rgbBorder": "$line", "nBorder": 1, "nRadius": "$soft", "nPadding": [ 8, 10 ], "Focus": { "rgbBorder": "$accent" } },
      "Selection":   { "rgbBack": "$accent", "rgbText": "$onAccent" },
      "App":         { "rgbText": "FFFFFF", "nRadius": 10, "nWidth": 40, "nHeight": 40, "Hover": { "fOpacity": 0.8 } },
      "Overlay":     { "rgbBack": "$faint", "rgbText": "FFFFFF70", "rgbBorder": "00000000", "nBorder": 2, "nRadius": 14, "nWidth": 56, "nHeight": 56, "Hover": { "rgbBorder": "$line" }, "On": { "rgbText": "FFFFFF", "rgbBorder": "$accent" } },
      "Swatch":      { "rgbBorder": "00000000", "nBorder": 3, "nRadius": 16, "nWidth": 26, "nHeight": 26, "Hover": { "rgbBorder": "$line" }, "On": { "rgbBorder": "$accent" } },
      "Key":         { "rgbBack": "$faint", "rgbBorder": "$line", "nBorder": 1, "nRadius": 6, "nPadding": [ 3, 9 ], "nWeight": 600 },
      "Badge":       { "rgbBack": "$bad", "rgbText": "FFFFFF", "nRadius": 8 },
      "Dot":         { "rgbBack": "$badHover", "nRadius": 5, "nWidth": 10, "nHeight": 10, "On": { "rgbBack": "$goodHover" }, "Pending": { "rgbBack": "FFD21F" } },
      "Line":        { "rgbBack": "$faint" },
      "Scroll":      { "rgbBack": "FFFFFF38", "nRadius": 3, "Hover": { "rgbBack": "$accent" } },
      "Outline":     { "rgbBorder": "$warn" }
   },

   "//Layout": "An edge, and a percentage along it. Items at one place line up by nOrder.",
   "Layout":
   {
      "nMargin": 16,
      "nGap":    8,
      "Wide":
      {
         "search":   { "sEdge": "top",    "fAlong": 0,   "nOrder": 1 },
         "quick":    { "sEdge": "top",    "fAlong": 0,   "nOrder": 2 },
         "knob":     { "sEdge": "top",    "fAlong": 50,  "nOrder": 1 },
         "notices":  { "sEdge": "top",    "fAlong": 100, "nOrder": 1 },
         "profile":  { "sEdge": "top",    "fAlong": 100, "nOrder": 2 },
         "menu":     { "sEdge": "top",    "fAlong": 100, "nOrder": 3 },
         "main":     { "sEdge": "right",  "fAlong": 0,   "nOrder": 1 },
         "taskbar":  { "sEdge": "right",  "fAlong": 50,  "nOrder": 1 },
         "full":     { "sEdge": "bottom", "fAlong": 50,  "nOrder": 1 }
      },
      "Narrow":
      {
         "taskbar":  { "sEdge": "right",  "fAlong": 100 }
      }
   },

   "//Icon": "Characters of the icon font.",
   "Icon":
   {
      "search": "E8B6", "mic": "E029", "mic-off": "E02B", "speaker": "E050", "speaker-off": "E04F",
      "menu": "E5D2", "close": "E14C", "back": "E5C4", "more": "E5D3", "down": "E5CF", "up": "E5CE", "next": "E409", "previous": "E408",
      "add": "E145", "edit": "E150", "delete": "E872", "check": "E5CA", "reload": "E5D5", "open": "E89E",
      "help": "E887", "settings": "E8B8", "browser": "E429", "friends": "E7EF", "person": "E7FD", "badge": "EA67", "avatar": "E92C", "logout": "E9BA",
      "chat": "E0B7", "group": "E0BF", "meeting": "E24F", "call": "E0B0", "mail": "E0BE", "bell": "E7F4", "feedback": "E0C9",
      "compass": "E87A", "clock": "E192", "sound": "E1B8", "preset": "E01D", "full": "E5D0", "full-exit": "E5D1",
      "lock": "E88D", "warning": "E002", "verified": "E8E8", "info": "E88E", "flag": "E153", "star": "E838", "history": "E28E",
      "globe": "E80B", "planet": "F387", "school": "E80C", "building": "EA40", "map": "E55B", "route": "E55D", "walk": "E536",
      "traffic": "E565", "plane": "E539", "satellite": "EB3A", "dice": "EB40", "bank": "E84F", "food": "E56C", "pet": "E91D", "chess": "F5E7", "robot": "F06C", "game": "E6EC",
      "view": "E417", "ambient": "E518", "palette": "E3B7", "storage": "E1DB", "keyboard": "E312", "apps": "E5C3", "layers": "E53B", "tiles": "E9B0", "speed": "E9E4", "height": "EA16"
   }
}
)json";

// A light one, to show how little a skin has to say.
const char* const SNEEZE::HUD_SKIN_DAYLIGHT = R"json(
{
   "sKind":    "hud-skin",
   "nVersion": 1,
   "sName":    "Daylight",

   "Value":
   {
      "ink":      "15191F",
      "dim":      "5A6472",
      "accent":   "0B6BFF",
      "onAccent": "FFFFFF",
      "panel":    "F2F4F6D8",
      "window":   "E9ECEFF2",
      "raised":   "FFFFFFC0",
      "hover":    "0B6BFF20",
      "press":    "0B6BFF38",
      "wait":     "0B6BFF70",
      "line":     "FFFFFFA0",
      "faint":    "15191F18",
      "round":    8,
      "soft":     6
   },

   "Element":
   {
      "Overlay":     { "rgbText": "15191F70" },
      "Switch":      { "rgbBack": "15191F50" },
      "SliderTrack": { "rgbBack": "15191F50" },
      "SliderThumb": { "rgbBack": "$accent" },
      "Field":       { "rgbBack": "FFFFFF", "rgbBorder": "15191F30" },
      "Key":         { "rgbBorder": "15191F30" },
      "Scroll":      { "rgbBack": "15191F40" }
   },

   "//Layout": "The taskbar along the bottom, and full screen out of its way.",
   "Layout":
   {
      "Wide":
      {
         "taskbar":  { "sEdge": "bottom", "fAlong": 50 },
         "full":     { "sEdge": "bottom", "fAlong": 0 }
      },
      "Narrow":
      {
         "taskbar":  { "sEdge": "bottom", "fAlong": 50 }
      }
   }
}
)json";
