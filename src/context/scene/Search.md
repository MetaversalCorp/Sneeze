# Search

How a user searches from inside the metaverse, why it works the way it does, what
is built, and what is still open.

The design is meant to become a standard that any browser, fabric, or service can
adopt, and it is expected to change as others contribute to it. This document
therefore gives the reasons as well as the rules, so that a later change can be
weighed against what the rule was for.

Each part is marked with where it stands:

| Mark | Meaning |
|------|---------|
| **Built** | The engine does this now |
| **Agreed** | Part of the design, and not built yet |
| **Proposed** | A suggestion that nobody has settled |
| **Open** | A question without an answer |

## The idea in brief

- The browser answers nothing itself. It carries the question to the fabrics the user
  is inside, and shows what they answer.
- Every fabric can take part, on the same terms, by registering. None has to.
- The user sees who can be asked, and decides who is.
- Answers come back in a form the browser understands, so that it can show results
  from fabrics it has never seen before, side by side, and in one style.
- A fabric can say in its MSF which services it has and what they are good for. A
  crawler can index those, so that a question can find its way to a live service
  anywhere, and not only where the user is standing.

## Why not search the way the web does

Search on the web grew in stages. First came directories kept by hand, then searches
of those directories, and then crawlers that read the pages themselves and ranked
them, largely by how they linked to one another. The question moved as well, from a
page that the user visited to the browser's own address bar. What came back went from
a list of pages to an answer.

Three things about the metaverse call for a different design.

**The user is always somewhere.** A web page has no position, and its reader has none
either. In the metaverse, fabrics contain one another, and the user is inside some of
them. "Restroom" typed in a lecture hall has a good answer, and only the building
knows it. Browsing the metaverse is based on proximity first of all, so search is
highly contextual to where the user is. That does not limit what can be asked: the
distance from the Earth to the Sun is a fair question anywhere.

**Much of what people will ask about is live.** A home, a shop, or an airport can run
services that know what is true at this moment: what is in stock, which gate, or who
is here. A copy of that in an index is out of date almost as soon as it is made.
Search becomes less a matter of looking things up, and more one of asking whoever
knows.

**Nesting gives each question the right experts.** The outer fabrics know general
things, and the inner ones know particular things. At an airport, "What is the
capital of Peru?" and "Where is my luggage?" belong to different fabrics, and the user
is inside both. No single provider could answer both well.

So instead of one search provider for everything, the fabrics around the user take
part together, each for what it knows.

## Principles

These are what the rest of the design follows from.

1. **The browser does not answer, and does not take searches for itself.** It sends
   a query only to fabrics that the user is inside, or has added. Even arithmetic goes
   to a fabric. The user chose those fabrics, and a browser has no business
   passing a question to someone the user did not choose.
2. **Nothing sits above the primary fabric.** No provider stands between the user and
   the fabrics, sees every query, or is asked before they are.
3. **The same rules hold for everyone.** The search code names no fabric, service, or
   company, and treats none differently, whoever wrote the browser.
4. **Taking part is a fabric's choice.** A fabric that does not register is not
   listed and is never asked.
5. **Who is asked is the user's choice.** The search box always shows the list, and the
   browser starts by asking only one.
6. **A fabric answers for itself.** The browser shows whose results they are, and does
   not merge them into one ranking. It orders groups of results, and leaves the order
   within a group to whoever gave it.
7. **Nothing happens in the scene because of a search.** Several fabrics may answer
   the same query, so each waits for the user to pick something.
8. **An API does not say where its data comes from.** A module passes in what the
   browser needs. Whether that came from the MSF, from the module's own code, or over
   the network is up to the module.

**General questions.** The primary fabric may answer them, or not. A user who wants
someone else to can add an unanchored overlay from any search provider. It is listed
beside the primary, and not above it (**Agreed**; overlays do not load yet).

**The home page.** A browser has to open somewhere, and the primary fabric there is
the one asked. Being the page a browser ships with is therefore an advantage, as it is
on the web. The safeguards are that the home page is a setting the user can change, and
that a search goes to the primary the user is in now, wherever they started.

## Who is asked

**Built:**

- A fabric is listed when it has registered and the user is inside its bound, not
  merely near it. Once the user is inside, the bound counts as 5% larger, so that
  standing in a doorway does not keep adding and removing it.
- The primary is listed wherever the user is, if it has registered.
- The list runs from the outermost fabric inward. The user can be inside two siblings
  at once, so it is really a tree: in `World > University > Science Hall`, a robotics
  fair in the same hall is a second branch, and not a further step.
- The primary is always picked. Every other fabric starts unpicked, and the user picks
  it with a click.
- At least one is always picked. When the primary has not registered, and the user has
  picked nobody, the outermost fabric that has is picked.
- A pick lasts from one search to the next, until the user removes it or leaves the
  fabric. Coming back does not pick it again, so nothing is remembered about a fabric
  the user is not in.
- Every picked fabric gets what is typed and what is entered.
- When nobody is registered, there is no search box.
- A fabric has one registration at most.

**Agreed:**

- Picking a fabric also asks the ones that contain it, so that the user chooses how far
  in a search goes. Today each fabric is picked on its own.
- Overlays register like any other fabric. They are siblings of the primary, each
  picked on its own.
- The primary can be off, but only while an overlay is picked and nothing under the
  primary is.

**Proposed:** an overlay starts picked, since the user turned it on. A long list folds
in the middle: `World > ... > Science Hall`.

## Privacy and identity

On the web, one provider that the user chose sees a query. Here, a stranger's coffee
shop could. Someone waiting there for a drink may well wonder about a medical matter,
and the shop should not hear of it. That is why inner fabrics start unpicked, why the
search box shows who is asked, and why a pick ends when the user leaves.

A query carries its text, and whether it is being typed or was entered (**Built**). It
does not say who is asking or where they are.

Some answers need to know who is asking. "Where is my luggage?" cannot be answered
without it, and "Did I leave the garage open?" should be answered for the owner and
refused to anyone else. Queries will identify the user's persona in time (**Agreed**).

**Open:**

- What a fabric learns about the user from a persona, and how the user limits it.
- How a query says where the user is. It is probably relative to the fabric, but a
  position in a very large fabric's own coordinates is too coarse to be of use. The
  nearest enclosing object and an offset from it would be exact.

## How a fabric answers

```
user -> browser -> the fabric's module -> its search service -> other services
                                       <-                    <-
     <-         <-
```

1. The fabric's module registers (`Register`), giving the placeholder for the empty
   search box. The name shown is the one in the MSF's `Application` block (or the
   container's, when there is none), so that a fabric never appears under two names.
2. The user types. The browser sends each picked fabric a query, with a number, the
   text, and its stage: typing or Enter.
3. The module finds the answer however it likes. Most will pass the query to a search
   service, whose address they read from the MSF when they started. That service can
   ask any others it chooses.
4. The module gives its results to the browser in groups, as they are ready
   (`Result`), and then says that it has finished (`Done`).
5. The user picks a result or one of its actions. An action goes back to the module
   (`ACTION`), with any data of its own that the module put in the result.

**Why a module, and not a service the browser calls.** The module can hold the
fabric's own logic, add what it knows, and speak whatever protocol its service uses.
The browser needs to know nothing about the service.

**Why the service's address belongs in the MSF.** The module is the program, and the
MSF is its configuration. Moving from a test server to a production one means signing
a small file again, not building the module again and changing its hash. It also lets
many fabrics share one module. An author who uses a common one writes no code at all.

**Recusing.** A module that has nothing useful to say calls `Done` with no results. This
is what makes it reasonable to ask several fabrics at once. "California" is not a
question for an AI or a live service, and "When is the next concert?" has no good match
among places. Each one staying quiet when it should does more for the order of results
than any scoring could.

## The API

SEARCH is subsystem 13 of the WASM ABI. The exact payloads are in `sneeze_abi.h`.
**Built**, in the engine and the C SDK.

| # | Name | Direction | Carries |
|---|------|-----------|---------|
| 1 | `REGISTER` | module to browser | The placeholder for the empty box. Registering again replaces it |
| 2 | `UNREGISTER` | module to browser | |
| 3 | `RESULT` | module to browser | The query's number, and one group of results as JSON. Any number of times |
| 4 | `DONE` | module to browser | The query's number |
| 5 | `QUERY` | browser to module | The query's number, its stage (0 typing, 1 Enter), and its text |
| 6 | `CANCEL` | browser to module | The number of a query that no longer matters |
| 7 | `ACTION` | browser to module | The action's `sId`, and the result's `sData` |

Each also carries the fabric's index, since one module can serve several fabrics.
The last three arrive through `Notify`, like every other event.

**Timing and limits:**

| | |
|---|---|
| Typing is sent | After a pause of 150 ms. Enter is sent at once |
| A new query | Gets a new number, and cancels the one before it for any fabric still working on it |
| Results of an old query | Refused, quietly |
| The last query's results | Stay in view for up to 1 s, until the first new ones arrive, or after Enter until something is said to be on its way |
| A fabric that never says it is done | Is not waited for after 15 s, and its later results are refused |
| Query text | At most 1,024 bytes |
| One group | At most 50 items and 256 KB |
| Groups from one fabric for one query | At most 16 |

A malformed group is refused whole, with a warning in the console that says what is
wrong with it.

**What is on its way** (**Built**). Some answers take many seconds, and only the module
knows which it is waiting for. It says so with a group of that type that has
`"bPending": true`, and the browser shows the type's heading, where the results will go,
with a note that they have been asked for:

```json
{ "sType": "answer", "bPending": true, "Item": [] }
```

- The next group of that type without `bPending` ends it. An empty one means that
  nothing was found, and the heading goes.
- A group can have results and `bPending` together: these so far, and more to come.
- `Done`, or the 15 s limit, ends whatever is left.
- It shows only after Enter. While the user types, it would come and go with each pause.

## The form of a result

A module sends groups. Each is of one type, and the type tells the browser how to show
it:

```json
{
   "sType": "place",
   "Item":
   [
      {
         "sTitle": "Science Hall",
         "sNote":  "Building, North Campus",
         "sText":  "Lecture halls, laboratories, and the observatory.",
         "sIcon":  "map",
         "sData":  "bldg-114",
         "Action": [ { "sId": "remind", "sLabel": "Remind me", "sIcon": "bell" } ]
      }
   ]
}
```

| `sType` | What it is | Shown as |
|---------|------------|----------|
| `place` | Somewhere to go | A row |
| `suggestion` | A question to ask instead. Clicking it asks it | A row |
| `answer` | The answer itself, such as one from an AI | A card |
| `live` | What is true at this moment, from whoever knows | A card |
| `people` | Someone, such as a friend | A row |
| `general` | Anything else worth reading or doing | A row |

| Key | |
|-----|---|
| `sTitle` | Required |
| `sNote` | One short line under the title |
| `sText` | More about it, for its card or side menu |
| `sIcon` | The name of one of the HUD's icons. The type's own is used when there is none |
| `sData` | The module's own. The browser does not read it, and returns it with an action |
| `Action` | What else can be done, each with an `sId` and an `sLabel`, and an `sIcon` if it likes |
| `Location` | Where a place is. The browser accepts it and does nothing with it yet |

Results are data, and not a page, for two reasons. Results from different fabrics have to
sit together in one list. And the skin decides how the HUD looks, in two dimensions or
three, so a result has to suit skins that its author has never seen.

A key that the browser does not know is dropped, so a newer module still works in an
older browser. A group whose type it does not know is refused, which will need a better
rule before types can be added.

**Open:**

- What `Location` holds. It has to lead the browser to something that is probably not
  loaded yet, and that may be moving.
- Whether `answer` needs sources, and text that fills in as it arrives; whether `live`
  needs a time, and a value that updates in place; and whether `place` needs a distance.
- How results are divided further, such as pictures, video, or news within `general`.
- Pictures and 3D models in a result.

## The order of results

There is no score that can compare a street, a paragraph, and a stock count. So the
order is decided in three separate steps, and by someone different in each.

**Between types, the browser decides.** What the user wants depends on the stage.
Someone still typing "Calif" is probably looking for a name to choose. Someone who has
typed a whole question and pressed Enter wants it answered.

| | First to last (**Built**) |
|---|---|
| While typing | place, people, suggestion, live, answer, general |
| After Enter | live, answer, people, place, general, suggestion |

`live` comes before `answer` because it is the source speaking for itself: "11 left" is
worth more than a paragraph about the product.

**Between fabrics, the innermost comes first** (**Built**). The user picked it, and it
knows the most about where the user is.

**Within a group, whoever gave it decides.**

Providers label their own paid results. The browser does not police that, and the
remedy for a provider that misleads is that the user stops asking it.

**Proposed:**

- After Enter, places come before general results when the query is exactly the name of a
  place, and after them when it is not.
- A module can ask for a different order for its own groups.
- An answer that arrives late does not push the list down while the user is about to
  click something on it. Saying that it is on its way holds its place, but not yet room
  for all of it.

## Picking a result

An action goes to the module that gave the result (**Built**).

Picking a place takes the user there (**Agreed**). The browser does this itself,
whichever fabric the result came from, because the user's click is the permission. The
module is not asked, and cannot move the user in any other way through search.

**Agreed:** a user can pin a place, and pins belong in the search box. There is no
"back", which is an idea that belongs to pages.

**Proposed:**

- On a flat screen, the user is flown there in a few seconds, and can skip the flight.
  In a headset, where being flown about makes people ill, the view fades and they are
  there.
- The user arrives at the position and facing that the result gives, or else far enough
  back to see the whole place.
- Pins are kept for each primary, and show while the box is open and empty.

**Open:** who else may move the user, and when.

## Finding a service anywhere

Everything above asks the fabrics around the user. This part is about the rest of the
metaverse, and is where the design has the most room to grow. None of it is built,
apart from the `Services` block itself.

Take the question "Do any grocery stores near me still have the holiday chocolate?" No
fabric that the user is inside knows, and no index could hold the answer, because it
changes by the hour. But the stores know, if anyone asks them.

Nobody can ask a hundred million services. What can be known in advance is **which
services exist, and what each is good for**, and that changes slowly enough for an index
to stay right. So the work is divided (**Agreed**):

1. **An author declares a service** in the `Services` block of the fabric's MSF, with a
   description of what it can answer.
2. **A crawler reads MSFs** and indexes the services. It does not copy what they know.
   It can do this without running any code.
3. **A search service uses the index** to work out who can answer a question, asks those
   services directly, and returns what they say.
4. **A fabric's module sends the question** to the search service of its choice, and
   gives the results to the browser as it would any others.

The browser has no part in it, beyond the search box it already has. Anyone can run a
crawler, build an index, or offer a search service, because what they work from is
public.

**Declaring a service is how an author chooses to have it found.** A service whose
address is written into the module works just as well for the fabric's own users, but a
crawler has little chance of finding it. The same is true of a web page that loads its
content by script. A service with no description is left out of the index, and some
should be: a login service, or the one that opens a garage door.

An MSF is signed, so a crawler can tell who stands behind a service. The signature does
not say that the service is good, or that its description is true.

### Describing a service

`Services` is keyed by name, and an entry can hold any fields its author likes, so a
description can be added without a change to the engine. What one needs to say:

- what it can answer, in words that a person or an AI can match to a question;
- which place or area it covers;
- who may ask;
- how to ask it.

This sketch is only for discussion. Its names are not settled, and nothing reads them:

```json
"Services":
{
   "Inventory":
   {
      "sConnect": "https://...",
      "About":
      {
         "sText": "What is in stock at this store, and the price",
         "asAsk": [ "Is there any holiday chocolate left?" ],
         "sWho":  "anyone"
      }
   }
}
```

**Open:**

- **One common way to ask.** To ask a service it has never seen before, a search service
  needs a protocol that they both know, with a form for the question and the answer.
  RMAP, which the engine uses for map services, was designed for services in general, and is
  one candidate. Modules cannot use it yet. Whether the answer should have the same form as
  a result in the search box is worth considering.
- **Trust.** Keywords on web pages were stuffed until search engines stopped believing
  them, and descriptions could go the same way. One idea (**Proposed**) is to rank a
  service by its record. Unlike a page, it can be asked a question, and judged on whether
  it replies, how fast, and whether the answer held up.
- **Fabrics that nothing leads to.** A crawler can follow attachments from one fabric to
  the next. One that is attached to nothing has to be submitted, or listed somewhere.
- **Load, and manners.** How a service says how often it may be asked, and by whom, and
  how a crawler is told to stay away.

## What a standard would have to settle

Two browsers should be able to differ in how search looks and feels, and still work with
the same fabrics. That suggests where the line falls:

| To be agreed by everyone | Left to each browser, skin, or provider |
|---|---|
| The calls between a module and a browser | How the search box looks, and where it is |
| The types of result, their keys, and how new ones are added | How each type is drawn |
| What `Location` means | How the user travels |
| What a query may say about the user, and with what consent | How a module finds its answers |
| How a service describes itself in an MSF | How a crawler indexes and ranks services |
| How to ask a service that one has never seen before | Which services a search service asks |
| That the user can see and choose who is asked | The order between types |

The last line on the left is a matter of conduct and not of format. It is the one that
keeps the rest fair.

## Where things stand

| | |
|---|---|
| Registering, the list of who is asked, queries, results, and actions | **Built** |
| The C SDK | **Built** |
| The Rust, C++, AssemblyScript, and C# SDKs | Waiting for the API to settle |
| Picking a fabric also asks those that contain it | **Agreed** |
| Going to a place, and pinned places | **Agreed**, waiting on `Location` |
| Overlays as providers | **Agreed**, waiting on overlays |
| Where the user is, and who is asking | **Open** |
| Modules using RMAP | Planned |
| Descriptions of services, crawlers, and search services | **Open** |

## In the code

| | |
|---|---|
| `Search.h`, `Search.cpp` | `SEARCH`: the query in hand, who was sent it, and what they answered. One for each `SCENE` |
| `include/Scene.h` | `FABRIC::SEARCH_STATE`: whether a fabric is registered, whether the user is inside it, and whether it is picked |
| `Scene.cpp` | Who can be asked, and what the HUD's search box sends. See "Search" in `Scene.md` |
| `src/sneeze/control/Compositor.cpp` | Which fabrics the user is inside |
| `src/deps/wasm/` | The module's side. See SEARCH in `Wasm.md` |
| `src/hud/` | The search box. See `Hud.md` |
| `tests/SearchTest.cpp` | `SneezeTest --search` |
