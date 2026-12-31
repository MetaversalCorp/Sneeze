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

// Made-up content, standing in for what the browser and the fabrics will supply.
// Each piece goes when the real thing behind it is built.

const char* const SNEEZE::HUD_SAMPLE = R"json(
{
   "//Fabric": "Those the user is within that answer searches, outermost first.",
   "Fabric":
   [
      { "sName": "RP1",          "sIcon": "planet",   "rgbColor": "3C6FE0", "sCompany": "Metaversal Corporation" },
      { "sName": "UCLA",         "sIcon": "school",   "rgbColor": "2774AE", "sCompany": "University of California" },
      { "sName": "Boelter Hall", "sIcon": "building", "rgbColor": "8A6A3C", "sCompany": "UCLA Engineering" }
   ],

   "//Result": "nFabric is the one that gave it.",
   "Result":
   [
      { "nFabric": 0, "sIcon": "map",    "sTitle": "Pauley Pavilion",         "sNote": "Arena, Los Angeles",          "sText": "Home of UCLA basketball and volleyball. Opened in 1965.",     "Action": [ { "sLabel": "Go", "sIcon": "route" }, { "sLabel": "Save", "sIcon": "star" } ] },
      { "nFabric": 0, "sIcon": "person", "sTitle": "Paul Lee",                "sNote": "Friend, online now",          "sText": "At the Griffith Observatory with two others.",                 "Action": [ { "sLabel": "Join", "sIcon": "route" }, { "sLabel": "Chat", "sIcon": "chat" } ] },
      { "nFabric": 0, "sIcon": "robot",  "sTitle": "When is the next game?",  "sNote": "Answer",                      "sText": "UCLA hosts Oregon on Saturday at 7:30 PM. Doors open at 6.",   "Action": [ { "sLabel": "Remind me", "sIcon": "bell" } ] },
      { "nFabric": 1, "sIcon": "walk",   "sTitle": "Walk to Pauley Pavilion", "sNote": "Wayfinder, 9 minutes",        "sText": "Out the north door, down Bruin Walk, and right at the bear.",  "Action": [ { "sLabel": "Show the way", "sIcon": "walk" } ] },
      { "nFabric": 1, "sIcon": "clock",  "sTitle": "Pauley ticket office",    "sNote": "Open until 5:00 PM",          "sText": "Student tickets need a BruinCard.",                            "Action": [ { "sLabel": "Show the way", "sIcon": "walk" }, { "sLabel": "Call", "sIcon": "call" } ] }
   ],

   "Preset":
   [
      { "sId": "normal",  "sLabel": "Normal"  },
      { "sId": "meeting", "sLabel": "Meeting" },
      { "sId": "crowds",  "sLabel": "Crowds"  }
   ],

   "Time":
   [
      { "sLabel": "UTC",   "sText": "22:32:07" },
      { "sLabel": "Local", "sText": "2:32:07 PM" },
      { "sLabel": "MTC",   "sText": "25.5.1 00:78:80" }
   ],

   "//Main": "The buttons under the close button. A primary could add to them, as with the last one.",
   "Main":
   [
      { "sIcon": "help",     "sLabel": "Help",             "sAct": "open:help",    "sClass": "help" },
      { "sIcon": "settings", "sLabel": "Settings",         "sAct": "open:settings" },
      { "sIcon": "friends",  "sLabel": "Friends",          "sAct": "open:friends"  },
      { "sIcon": "browser",  "sLabel": "Browser settings", "sAct": "open:browser"  },
      { "sIcon": "feedback", "sLabel": "Feedback",         "sAct": "none"          }
   ],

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
      { "sName": "Friends and chat", "sIcon": "chat", "rgbColor": "3C6FE0", "bAttention": true, "Menu":
         [
            { "sKind": "action", "sLabel": "Open friends", "sIcon": "friends", "sAct": "open:friends" },
            { "sKind": "action", "sLabel": "New message", "sIcon": "edit" },
            { "sKind": "line" },
            { "sKind": "menu", "sLabel": "Show me as", "sId": "status", "sIcon": "person", "Item":
               [
                  { "sKind": "one", "sSet": "chat.status", "sId": "online", "sLabel": "Online" },
                  { "sKind": "one", "sSet": "chat.status", "sId": "busy",   "sLabel": "Busy" },
                  { "sKind": "one", "sSet": "chat.status", "sId": "hidden", "sLabel": "Invisible" }
               ]
            },
            { "sKind": "toggle", "sLabel": "Names over heads", "sId": "chat.names" }
         ]
      },
      { "sName": "Poker", "sIcon": "dice", "rgbColor": "B3363F", "Menu":
         [
            { "sKind": "action", "sLabel": "Go to my table", "sIcon": "route" },
            { "sKind": "toggle", "sLabel": "Four-color deck", "sId": "poker.deck" },
            { "sKind": "toggle", "sLabel": "Show my win rate", "sId": "poker.rate" },
            { "sKind": "action", "sLabel": "Cash out", "sIcon": "bank", "bDisabled": true },
            { "sKind": "line" },
            { "sKind": "action", "sLabel": "Table settings...", "sIcon": "settings", "sAct": "open:poker" }
         ]
      },
      { "sName": "Waze", "sIcon": "traffic", "rgbColor": "2AA6C9", "Menu":
         [
            { "sKind": "toggle", "sLabel": "Traffic", "sId": "waze.traffic" },
            { "sKind": "toggle", "sLabel": "Hazards", "sId": "waze.hazards" },
            { "sKind": "action", "sLabel": "Report something", "sIcon": "flag" }
         ]
      },
      { "sName": "Flights overhead", "sIcon": "plane", "rgbColor": "6B57C8", "Menu":
         [
            { "sKind": "toggle", "sLabel": "Airliners", "sId": "plane.airliner" },
            { "sKind": "toggle", "sLabel": "Private planes", "sId": "plane.private" },
            { "sKind": "toggle", "sLabel": "Flight paths", "sId": "plane.path" }
         ]
      },
      { "sName": "Music", "sIcon": "sound", "rgbColor": "2F9E62", "Menu":
         [
            { "sKind": "action", "sLabel": "Pause" },
            { "sKind": "action", "sLabel": "Next song" }
         ]
      }
   ],

   "Primary": { "sName": "RP1", "sIcon": "planet", "rgbColor": "3C6FE0", "sCompany": "Metaversal Corporation", "sUrl": "https://rp1.com/universe.msf" },

   "History":
   [
      { "sName": "RP1",              "sIcon": "planet", "rgbColor": "3C6FE0", "sUrl": "https://rp1.com/universe.msf" },
      { "sName": "RP1",              "sIcon": "planet", "rgbColor": "3C6FE0", "sUrl": "https://rp1.com/solarsystem.msf" },
      { "sName": "Stool and Bucket", "sIcon": "layers", "rgbColor": "8A6A3C", "sUrl": "https://cdn.rp1.com/sneeze/examples/02-stool-and-bucket.msf" },
      { "sName": "Tatooine",         "sIcon": "globe",  "rgbColor": "C98A3A", "sUrl": "https://example.com/tatooine.msf" }
   ],

   "//Overlay": "The first ones are in the drawer. The rest are in the directory behind [+].",
   "Overlay":
   [
      { "sName": "Waze",      "sIcon": "traffic",   "rgbColor": "2AA6C9", "sCompany": "Google LLC",            "bAdded": true,  "bOn": true },
      { "sName": "Yelp",      "sIcon": "food",      "rgbColor": "D4383A", "sCompany": "Yelp Inc.",             "bAdded": true  },
      { "sName": "Flights",   "sIcon": "plane",     "rgbColor": "6B57C8", "sCompany": "Skywatch Labs",         "bAdded": true,  "bOn": true },
      { "sName": "Satellites", "sIcon": "satellite", "rgbColor": "4A6A8C", "sCompany": "Skywatch Labs",        "bAdded": true  },
      { "sName": "Dinosaurs", "sIcon": "pet",       "rgbColor": "5C8A3A", "sCompany": "Big Lizard Games",      "bAdded": true  },
      { "sName": "Bank",      "sIcon": "bank",      "rgbColor": "1F5FA8", "sCompany": "First Example Bank",    "bAdded": true,  "bGlobal": true },
      { "sName": "Chess",     "sIcon": "chess",     "rgbColor": "7A5A48", "sCompany": "Rook and Pawn",         "bAdded": true,  "bGlobal": true, "bChanged": true },
      { "sName": "Arcade",    "sIcon": "game",      "rgbColor": "B3363F", "sCompany": "Big Lizard Games",      "bGlobal": true },
      { "sName": "Star map",  "sIcon": "star",      "rgbColor": "3A3F8C", "sCompany": "Skywatch Labs" },
      { "sName": "Music",     "sIcon": "sound",     "rgbColor": "2F9E62", "sCompany": "First Example Records", "bGlobal": true }
   ]
}
)json";

// A window is a set of pages, and a page declares what every layout needs: an
// icon, a title, a line that says what is inside, a group, and its controls. A
// window with an owner belongs to that fabric.
const char* const SNEEZE::HUD_SAMPLE_WINDOW = R"json(
{
   "settings":
   {
      "sTitle": "Settings", "sOwner": "RP1",
      "Page":
      [
         { "sIcon": "view", "sTitle": "View", "sNote": "Distance, crowds, and avatars", "Control":
            [
               { "sKind": "slider", "sId": "view.distance", "sLabel": "Render distance",      "fMin": 0,  "fMax": 100, "fStep": 1, "sUnit": "%", "sLess": "Low", "sMore": "High", "Value": 60 },
               { "sKind": "slider", "sId": "view.crowd",    "sLabel": "Crowd level",          "fMin": 16, "fMax": 512, "fStep": 16,              "sLess": "Low", "sMore": "High", "Value": 256 },
               { "sKind": "slider", "sId": "view.avatars",  "sLabel": "High quality avatars", "fMin": 0,  "fMax": 200, "fStep": 5,               "sLess": "Low", "sMore": "High", "Value": 50 },
               { "sKind": "slider", "sId": "view.zoom",     "sLabel": "Zoom",                 "fMin": 10, "fMax": 1000, "fStep": 5, "sUnit": "%", "Value": 35 },
               { "sKind": "slider", "sId": "view.ambient",  "sLabel": "Ambient light",        "fMin": 0,  "fMax": 100, "fStep": 1, "sUnit": "%", "Value": 1 }
            ]
         },
         { "sIcon": "planet", "sTitle": "Space", "sNote": "Orbits, spread, and time", "Control":
            [
               { "sKind": "switch", "sId": "space.orbits", "sLabel": "Show orbits", "Value": true },
               { "sKind": "slider", "sId": "space.trail",  "sLabel": "Trail length", "fMin": 0,  "fMax": 100, "fStep": 1, "sUnit": "%", "sLess": "Short", "sMore": "Full", "Value": 33 },
               { "sKind": "slider", "sId": "space.spread", "sLabel": "Spread",       "fMin": 10, "fMax": 100, "fStep": 5, "sUnit": "%", "Value": 100 },
               { "sKind": "choice", "sId": "space.time",   "sLabel": "Time runs at", "Value": "second", "Option": [ { "sId": "frozen", "sLabel": "Frozen" }, { "sId": "second", "sLabel": "1 second" }, { "sId": "hour", "sLabel": "1 hour" }, { "sId": "day", "sLabel": "1 day" } ] }
            ]
         },
         { "sIcon": "mic", "sTitle": "Audio", "sNote": "How you start out", "Control":
            [
               { "sKind": "switch", "sId": "audio.muted", "sLabel": "Start muted", "Value": true }
            ]
         }
      ]
   },

   "browser":
   {
      "sTitle": "Browser settings",
      "Page":
      [
         { "sId": "hud", "sIcon": "layers", "sTitle": "HUD", "sNote": "Size, zoom, and layout", "sGroup": "Display", "Control":
            [
               { "sKind": "step",   "sId": "hud.zoom",    "sLabel": "Zoom"   },
               { "sKind": "step",   "sId": "hud.width",   "sLabel": "Width"  },
               { "sKind": "step",   "sId": "hud.height",  "sLabel": "Height" },
               { "sKind": "choice", "sId": "hud.taskbar", "sLabel": "Taskbar", "Value": "nub", "Option": [ { "sId": "nub", "sLabel": "Nub" }, { "sId": "column", "sLabel": "Column" } ] },
               { "sKind": "choice", "sId": "hud.dialog",  "sLabel": "Windows", "Value": "auto", "Option": [ { "sId": "auto", "sLabel": "Automatic" }, { "sId": "tabs", "sLabel": "Tabs" }, { "sId": "tiles", "sLabel": "Tiles" }, { "sId": "list", "sLabel": "List" } ] },
               { "sKind": "button", "sLabel": "Send a sample notification", "sIcon": "bell", "sAct": "banner" },
               { "sKind": "button", "sLabel": "Reset the HUD", "sIcon": "reload", "sAct": "reset" }
            ]
         },
         { "sIcon": "view", "sTitle": "What shows", "sNote": "Always, or with the main menu", "sGroup": "Display", "Control":
            [
               { "sKind": "note", "sLabel": "What shows all the time, and what waits for the main menu." },
               { "sKind": "choice", "sId": "hud.show.search",  "sLabel": "Search",        "Value": "always", "Option": [ { "sId": "always", "sLabel": "Always" }, { "sId": "menu", "sLabel": "With the menu" } ] },
               { "sKind": "choice", "sId": "hud.show.quick",   "sLabel": "Mute",          "Value": "always", "Option": [ { "sId": "always", "sLabel": "Always" }, { "sId": "menu", "sLabel": "With the menu" } ] },
               { "sKind": "choice", "sId": "hud.show.knob",    "sLabel": "Drawer",        "Value": "always", "Option": [ { "sId": "always", "sLabel": "Always" }, { "sId": "menu", "sLabel": "With the menu" } ] },
               { "sKind": "choice", "sId": "hud.show.taskbar", "sLabel": "Taskbar",       "Value": "always", "Option": [ { "sId": "always", "sLabel": "Always" }, { "sId": "menu", "sLabel": "With the menu" } ] },
               { "sKind": "switch", "sId": "hud.show.notices", "sLabel": "Notifications", "Value": true }
            ]
         },
         { "sIcon": "palette", "sTitle": "Skins", "sNote": "How the HUD looks", "sGroup": "Display", "Control":
            [
               { "sKind": "skins" },
               { "sKind": "button", "sLabel": "Add from a URL", "sIcon": "add" }
            ]
         },
         { "sIcon": "keyboard", "sTitle": "Movement", "sNote": "Buttons and speed", "sGroup": "Controls", "Control":
            [
               { "sKind": "slider", "sId": "move.speed", "sLabel": "Speed", "fMin": 10, "fMax": 1000, "fStep": 10, "sUnit": "%", "Value": 100 },
               { "sKind": "switch", "sId": "move.invert", "sLabel": "Invert up and down", "Value": false },
               { "sKind": "button", "sLabel": "Show the controls", "sIcon": "help", "sAct": "open:help" }
            ]
         },
         { "sIcon": "storage", "sTitle": "Storage", "sNote": "1.2 GB used", "sGroup": "Data", "Control":
            [
               { "sKind": "usage", "sLabel": "RP1",              "sNote": "840 MB", "fShare": 70 },
               { "sKind": "usage", "sLabel": "Waze",             "sNote": "310 MB", "fShare": 26 },
               { "sKind": "usage", "sLabel": "Stool and Bucket", "sNote": "50 MB",  "fShare": 4  },
               { "sKind": "button", "sLabel": "Clear everything", "sIcon": "delete" }
            ]
         },
         { "sIcon": "lock", "sTitle": "Privacy", "sNote": "What fabrics may use", "sGroup": "Data", "Control":
            [
               { "sKind": "switch", "sId": "allow.mic",      "sLabel": "Microphone", "Value": true },
               { "sKind": "switch", "sId": "allow.camera",   "sLabel": "Camera",     "Value": false },
               { "sKind": "switch", "sId": "allow.location", "sLabel": "Location",   "Value": false }
            ]
         },
         { "sIcon": "history", "sTitle": "History", "sNote": "4 places", "sGroup": "Data", "Control":
            [
               { "sKind": "switch", "sId": "history.keep", "sLabel": "Remember where I go", "Value": true },
               { "sKind": "button", "sLabel": "Clear the history", "sIcon": "delete" }
            ]
         },
         { "sIcon": "info", "sTitle": "About", "sNote": "Version and licenses", "sGroup": "Browser", "Control":
            [
               { "sKind": "field", "sLabel": "Version", "sText": "Made up" },
               { "sKind": "field", "sLabel": "Updates", "sText": "Up to date" }
            ]
         }
      ]
   },

   "profile":
   {
      "sTitle": "Profile",
      "Foot": { "sLabel": "Log out", "sIcon": "logout" },
      "Page":
      [
         { "sIcon": "badge", "sTitle": "Persona", "sNote": "Your name and what you share", "Control":
            [
               { "sKind": "field", "sLabel": "Name",         "sText": "Dean",       "bEdit": true },
               { "sKind": "field", "sLabel": "Organization", "sText": "Metaversal", "bEdit": true },
               { "sKind": "field", "sLabel": "Role",         "sText": "Architect",  "bEdit": true },
               { "sKind": "field", "sLabel": "Social",       "sText": "",           "bEdit": true }
            ]
         },
         { "sIcon": "avatar", "sTitle": "Avatar", "sNote": "How others see you", "Control":
            [
               { "sKind": "slider", "sId": "avatar.height", "sLabel": "Height", "fMin": 120, "fMax": 210, "fStep": 1, "sUnit": " cm", "Value": 165 },
               { "sKind": "choice", "sId": "avatar.body", "sLabel": "Body", "Value": "b", "Option": [ { "sId": "a", "sLabel": "Male" }, { "sId": "b", "sLabel": "Female" } ] },
               { "sKind": "swatch", "sId": "avatar.skin", "sLabel": "Skin", "Value": "E3B98F", "Color": [ "F3DCC8", "E3B98F", "8D5A34", "4A2412" ] },
               { "sKind": "swatch", "sId": "avatar.outfit", "sLabel": "Outfit", "Value": "F0A820", "Color": [ "16181C", "7C828A", "F2F2F2", "8A4A20", "E03434", "2A8CF0", "6AC820", "F0A820", "B040E0" ] }
            ]
         }
      ]
   },

   "friends":
   {
      "sTitle": "Friends", "sOwner": "RP1",
      "Page":
      [
         { "sIcon": "friends", "sTitle": "Friends", "sNote": "3 online", "Control":
            [
               { "sKind": "person", "sLabel": "Paul Lee", "sNote": "Griffith Observatory", "rgbColor": "6B57C8", "Button": [ "route", "chat", "call" ] },
               { "sKind": "person", "sLabel": "Yinch",    "sNote": "In a meeting",         "rgbColor": "2F9E62", "Button": [ "chat" ] },
               { "sKind": "person", "sLabel": "Sean",     "sNote": "Boelter Hall",         "rgbColor": "C98A3A", "Button": [ "route", "chat", "call" ] },
               { "sKind": "person", "sLabel": "Dave",     "sNote": "Last seen yesterday",  "rgbColor": "5A6472", "Button": [ "chat" ] }
            ]
         },
         { "sIcon": "chat", "sTitle": "Chat", "sNote": "2 unread", "Control":
            [
               { "sKind": "person", "sLabel": "Yinch", "sNote": "The new avatars are up.",         "rgbColor": "2F9E62", "Button": [ "next" ] },
               { "sKind": "person", "sLabel": "Dave",  "sNote": "Voice works on the headset now.", "rgbColor": "5A6472", "Button": [ "next" ] }
            ]
         },
         { "sIcon": "group", "sTitle": "Groups", "sNote": "1 group", "Control":
            [
               { "sKind": "person", "sLabel": "Metaversal", "sNote": "12 people", "rgbColor": "3C6FE0", "Button": [ "next" ] },
               { "sKind": "button", "sLabel": "New group", "sIcon": "add" }
            ]
         },
         { "sIcon": "meeting", "sTitle": "Meetings", "sNote": "Next one Monday", "Control":
            [
               { "sKind": "person", "sLabel": "Team meeting", "sNote": "Monday at 10:00 AM", "rgbColor": "B3363F", "Button": [ "route" ] },
               { "sKind": "button", "sLabel": "New meeting", "sIcon": "add" }
            ]
         }
      ]
   },

   "help":
   {
      "sTitle": "Moving around",
      "Page":
      [
         { "sIcon": "keyboard", "sTitle": "Controls", "Control":
            [
               { "sKind": "keys", "sLabel": "Move",                  "Key": [ "W", "A", "S", "D" ] },
               { "sKind": "keys", "sLabel": "Down and up",           "Key": [ "Q", "E" ] },
               { "sKind": "keys", "sLabel": "Look around",           "Key": [ "Drag", "Arrows" ] },
               { "sKind": "keys", "sLabel": "Toward the pointer",    "Key": [ "Wheel" ] },
               { "sKind": "keys", "sLabel": "Go faster",             "Key": [ "Shift" ] },
               { "sKind": "keys", "sLabel": "Speed down and up",     "Key": [ "-", "+" ] },
               { "sKind": "keys", "sLabel": "Zoom",                  "Key": [ "Ctrl", "Wheel" ] },
               { "sKind": "button", "sLabel": "Movement settings", "sIcon": "settings", "sAct": "open:browser/3" }
            ]
         }
      ]
   },

   "sound":
   {
      "sTitle": "Sound presets", "sOwner": "RP1",
      "Foot": { "sLabel": "Add preset", "sIcon": "add" },
      "Page":
      [
         { "sIcon": "preset", "sTitle": "Normal", "sNote": "Everyday listening", "Control":
            [
               { "sKind": "sound",  "fShare": 40 },
               { "sKind": "slider", "sId": "sound.normal.pivot", "sLabel": "Pivot distance", "fMin": 1, "fMax": 50, "fStep": 1, "sUnit": " m", "Value": 5 },
               { "sKind": "slider", "sId": "sound.normal.focus", "sLabel": "Focus angle", "fMin": 0, "fMax": 180, "fStep": 5, "sUnit": " deg", "Value": 90 },
               { "sKind": "switch", "sId": "sound.normal.clarity", "sLabel": "Clarity", "Value": false }
            ]
         },
         { "sIcon": "preset", "sTitle": "Meeting", "sNote": "Clear from far away", "Control":
            [
               { "sKind": "sound",  "fShare": 85 },
               { "sKind": "slider", "sId": "sound.meeting.pivot", "sLabel": "Pivot distance", "fMin": 1, "fMax": 50, "fStep": 1, "sUnit": " m", "Value": 30 },
               { "sKind": "switch", "sId": "sound.meeting.clarity", "sLabel": "Clarity", "Value": true }
            ]
         },
         { "sIcon": "preset", "sTitle": "Crowds", "sNote": "The people in front of you", "Control":
            [
               { "sKind": "sound",  "fShare": 20 },
               { "sKind": "slider", "sId": "sound.crowds.pivot", "sLabel": "Pivot distance", "fMin": 1, "fMax": 50, "fStep": 1, "sUnit": " m", "Value": 2 },
               { "sKind": "switch", "sId": "sound.crowds.clarity", "sLabel": "Clarity", "Value": true }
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
   },

   "details":
   {
      "sTitle": "About this fabric",
      "Page":
      [
         { "sIcon": "info", "sTitle": "Details", "Control":
            [
               { "sKind": "person", "sLabel": "RP1", "sNote": "https://rp1.com/universe.msf", "rgbColor": "3C6FE0", "sIcon": "planet", "Button": [] },
               { "sKind": "field", "sLabel": "Company",    "sText": "Metaversal Corporation" },
               { "sKind": "field", "sLabel": "Signature",  "sText": "Checks out" },
               { "sKind": "field", "sLabel": "Connection", "sText": "Secure" },
               { "sKind": "field", "sLabel": "Stored here", "sText": "840 MB" },
               { "sKind": "field", "sLabel": "Allowed",    "sText": "Microphone" },
               { "sKind": "button", "sLabel": "Clear what it stored", "sIcon": "delete" },
               { "sKind": "button", "sLabel": "Report", "sIcon": "flag" }
            ]
         }
      ]
   }
}
)json";
