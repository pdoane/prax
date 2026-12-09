# Automation

An agent, a script or a test drives an application through the same commands that its menus and keys run. There are
two ways in. A program that composes an application host (`pr/app_host.h`) serves its commands as the tools of an MCP
endpoint, which an agent reaches from another process (`prax run`, `prax call`, `prax mcp`). A test of what a person
does in a window runs the window in its own process, and drives its frames itself.

## Commands, not pixels

A command is the unit of automation. An application's own commands change its state, as `page.insert` does. The host
adds its own in the `app.` namespace: input (`app.input.key`, `app.input.click`), the clock (`app.clock.pause`,
`app.clock.step`), pictures (`app.screenshot`) and what a window shows (`app.inspect`, `app.act`). Every command has a
way in for a person ([conventions.md](conventions.md)), so automation reaches nothing that a user cannot.

## What a window shows

A window describes what it shows as a semantic tree (`pr/semantic.h`): nodes with a role, a name, a value, states,
actions and bounds. A library declares what its widgets mean, as Kit does, and a document producer derives its tree
from the document, as lib/html does from HTML-AAM and accname. `app.inspect` writes the tree as an outline, one line a
node:

```
button "Undo" {focusable} [press] @11 10,37 73x26
```

A node is named two ways. Its address, after the `@`, holds while the application runs, and is the cheapest name for a
call that follows an inspection. Its role and name hold from one run to the next, as a person finds a node by what it
says, and are the names for a script or a test. A role and a name must match one node. If they match several, the
window lacks structure that a screen reader would need too, such as a group that names its fields. `app.act` has a node
do one of its actions, as the user's input would: a press presses at its middle, and a new value types over its text.

## When a command answers

A command that changes the application answers once its window has received what it did. The host runs the window's
next frame, and that frame drains (`PrAppFrame::drain`): each library that spreads input over frames, to stay
responsive under a burst of it, resolves all of it in the frame. lib/ui runs rounds until no input is queued and no
round is asked for (`prUiRequestRound`). So a query that follows a command, such as `app.inspect`, reads the command's
result. A query answers at once.

What a window draws may lag what it received. A document's layout runs on its agent's thread, and its scene reaches the
window in a later frame. A frame that does not yet show everything that came before it says so
(`PrAppOutput::settling`). `app.screenshot` waits for a frame that is ready to draw: the first frame that is not
settling. Nothing else waits for drawing, since a query reads the application's state, not its pixels.

An application decides what finishing means for work that runs past its frames, such as a load. The host has no
general notion of it.

## Time

The frames' clock runs with the system's until `app.clock.pause` stops it. A paused clock runs no frame for time: an
animation stands still, and a caret stops blinking. A window's frames then run only for input, for steps of the clock,
and to finish what a frame left settling. `app.clock.step` moves the clock by whole frames of 1/60 s, and answers once
the window has shown the last of them. A driver that pauses the clock and steps it sees the same frames on every run.

## Testing what a person does

A test of a window runs the window in its own process, as lib/ui's and Kit's tests do (`lib/ui/tests/ui_fixture.h`,
`tools/harness/kit_fixture.h`). The test queues the input that a person gives, runs a frame that drains, and checks the
application's state and what the window declares. It runs the frames itself, so it needs no clock and no waiting.

The page editor's tests show the form (`examples/page_editor/tests/test_page_editor_view.cpp`). They build the editor's
real window, find each control by its role and name in the window's semantic tree, and click its middle, so that hit
testing runs as it does for a person. A burst of input queued at once, as a person's hands give it, resolves in the
frame after it. Draining is what makes that hold whatever the window's round limit.

## What an application and a library report

- A library that handles input over several frames honors `PrAppFrame::drain`, and resolves all of it in a frame that
  asks.
- A view whose content is not yet in the frame sets `PrAppOutput::settling`, as `prHtmlViewOutput` does while a change
  waits for its layout. Content that changes with time, as an animation does, is not settling.
- A build that needs another round asks for it with its timing (`prUiRequestRound`). A round that the frame's result
  depends on runs in the frame, within the round limit. A round that can lag, as a menu that takes focus once it is
  laid out, runs in the next frame, unless the frame drains.
- A program that composes several views merges their outputs (`prAppOutputMerge`), so that each one's settling
  reaches the host.
