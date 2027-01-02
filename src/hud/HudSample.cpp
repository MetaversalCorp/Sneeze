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
#include "HudContent.h"

// Made-up content, standing in for what fabrics will supply, and shown only when
// the user asks for it. Each piece goes when the real thing behind it is built.

const char* const SNEEZE::HUD_SAMPLE = R"json(
{
   "Notice":
   [
      { "sSender": "Messages", "sIcon": "chat",    "sTitle": "Yinch",               "sText": "The new avatars are up. Have a look when you get a minute.", "sTime": "2m",  "Button": [ "Reply", "Mark as read" ] },
      { "sSender": "Messages", "sIcon": "chat",    "sTitle": "Dave",                "sText": "Voice works on the headset now.",                            "sTime": "14m", "Button": [ "Reply" ] },
      { "sSender": "Calendar", "sIcon": "meeting", "sTitle": "Team meeting",        "sText": "Monday at 10:00 AM",                                         "sTime": "1h",  "Button": [ "Join", "Snooze" ] },
      { "sSender": "Friends",  "sIcon": "friends", "sTitle": "Sean wants to be friends", "sText": "You have 4 friends in common.",                         "sTime": "3h",  "Button": [ "Accept", "Ignore" ] },
      { "sSender": "Events",   "sIcon": "star",    "sTitle": "Fireworks over the harbor", "sText": "Starts at midnight. 1,204 people are going.",          "sTime": "5h",  "Button": [] }
   ],

   "Banner": { "sSender": "Calls", "sIcon": "call", "sTitle": "Paul Lee is calling", "sText": "Griffith Observatory", "sTime": "now", "Button": [ "Answer", "Decline" ] },

   "//Taskbar": "One for each service that is running.",
   "Taskbar":
   [
      { "sName": "Friends and chat", "sIcon": "chat", "rgbColor": "3C6FE0", "bAttention": true, "Control":
         [
            { "sKind": "button", "sLabel": "Open friends", "sIcon": "friends", "sAct": "open:friends" },
            { "sKind": "button", "sLabel": "New message", "sIcon": "edit" },
            { "sKind": "line" },
            { "sKind": "choice", "sLabel": "Show me as", "sId": "chat.status", "Value": "online", "Option": [ { "sId": "online", "sLabel": "Online" }, { "sId": "busy", "sLabel": "Busy" }, { "sId": "hidden", "sLabel": "Invisible" } ] },
            { "sKind": "switch", "sLabel": "Names over heads", "sId": "chat.names", "Value": true }
         ]
      },
      { "sName": "Poker", "sIcon": "dice", "rgbColor": "B3363F", "Control":
         [
            { "sKind": "button", "sLabel": "Go to my table", "sIcon": "route" },
            { "sKind": "switch", "sLabel": "Four-color deck", "sId": "poker.deck" },
            { "sKind": "switch", "sLabel": "Show my win rate", "sId": "poker.rate" },
            { "sKind": "button", "sLabel": "Cash out", "sIcon": "bank", "bDisabled": true },
            { "sKind": "line" },
            { "sKind": "button", "sLabel": "Table settings...", "sIcon": "settings", "sAct": "open:poker" }
         ]
      },
      { "sName": "Waze", "sIcon": "traffic", "rgbColor": "2AA6C9", "Control":
         [
            { "sKind": "switch", "sLabel": "Traffic", "sId": "waze.traffic", "Value": true },
            { "sKind": "switch", "sLabel": "Hazards", "sId": "waze.hazards" },
            { "sKind": "button", "sLabel": "Report something", "sIcon": "flag" }
         ]
      },
      { "sName": "Flights overhead", "sIcon": "plane", "rgbColor": "6B57C8", "Control":
         [
            { "sKind": "switch", "sLabel": "Airliners", "sId": "plane.airliner", "Value": true },
            { "sKind": "menu", "sLabel": "More", "sId": "plane.more", "Control":
               [
                  { "sKind": "switch", "sLabel": "Private planes", "sId": "plane.private" },
                  { "sKind": "switch", "sLabel": "Flight paths", "sId": "plane.path" }
               ]
            }
         ]
      },
      { "sName": "Music", "sIcon": "sound", "rgbColor": "2F9E62", "Control":
         [
            { "sKind": "button", "sLabel": "Pause" },
            { "sKind": "button", "sLabel": "Next song" }
         ]
      }
   ]
}
)json";

// A window is a set of pages, and a page declares what every layout needs: an
// icon, a title, a line that says what is inside, a group, and its controls. A
// window with an owner belongs to that fabric.
const char* const SNEEZE::HUD_SAMPLE_WINDOW = R"json(
{
   "friends":
   {
      "sTitle": "Friends", "sOwner": "RP1",
      "Page":
      [
         { "sIcon": "friends", "sTitle": "Friends", "sNote": "3 online", "Control":
            [
               { "sKind": "person", "sLabel": "Paul Lee", "sNote": "Griffith Observatory", "rgbColor": "6B57C8", "Button": [ { "sIcon": "route" }, { "sIcon": "chat" }, { "sIcon": "call" } ] },
               { "sKind": "person", "sLabel": "Yinch",    "sNote": "In a meeting",         "rgbColor": "2F9E62", "Button": [ { "sIcon": "chat" } ] },
               { "sKind": "person", "sLabel": "Sean",     "sNote": "Boelter Hall",         "rgbColor": "C98A3A", "Button": [ { "sIcon": "route" }, { "sIcon": "chat" }, { "sIcon": "call" } ] },
               { "sKind": "person", "sLabel": "Dave",     "sNote": "Last seen yesterday",  "rgbColor": "5A6472", "Button": [ { "sIcon": "chat" } ] }
            ]
         },
         { "sIcon": "chat", "sTitle": "Chat", "sNote": "2 unread", "Control":
            [
               { "sKind": "person", "sLabel": "Yinch", "sNote": "The new avatars are up.",         "rgbColor": "2F9E62", "Button": [ { "sIcon": "next" } ] },
               { "sKind": "person", "sLabel": "Dave",  "sNote": "Voice works on the headset now.", "rgbColor": "5A6472", "Button": [ { "sIcon": "next" } ] }
            ]
         },
         { "sIcon": "group", "sTitle": "Groups", "sNote": "1 group", "Control":
            [
               { "sKind": "person", "sLabel": "Metaversal", "sNote": "12 people", "rgbColor": "3C6FE0", "Button": [ { "sIcon": "next" } ] },
               { "sKind": "button", "sLabel": "New group", "sIcon": "add" }
            ]
         },
         { "sIcon": "meeting", "sTitle": "Meetings", "sNote": "Next one Monday", "Control":
            [
               { "sKind": "person", "sLabel": "Team meeting", "sNote": "Monday at 10:00 AM", "rgbColor": "B3363F", "Button": [ { "sIcon": "route" } ] },
               { "sKind": "button", "sLabel": "New meeting", "sIcon": "add" }
            ]
         }
      ]
   },

   "poker":
   {
      "sTitle": "Table settings", "sOwner": "Poker",
      "Page":
      [
         { "sIcon": "dice", "sTitle": "Table", "Control":
            [
               { "sKind": "slider", "sId": "poker.blind", "sLabel": "Big blind", "fMin": 2, "fMax": 100, "fStep": 2, "Value": 10 },
               { "sKind": "switch", "sId": "poker.straddle", "sLabel": "Allow a straddle", "Value": false },
               { "sKind": "note", "sLabel": "A fabric gives the text and the values. The browser draws them, so they follow the skin." }
            ]
         }
      ]
   }
}
)json";
