# Writing a component library

A component library turns `lib/ui`'s elements into widgets: buttons, lists, menus, the parts of a design system. Forma
(`lib/forma`) is one, and this page uses it as the example. The rules here make a library cheap to run every frame,
easy to call, and able to build one tree with the application's own elements and other libraries' widgets. Each rule
is something that the substrate supports directly.

A library builds its widgets with the element builder (`pr/ui_builder.h`, ui.md, Elements). Its API is C, so that
every language binds the same one, and its implementation may use lib/ui's C++ layer (`pr/ui_element.h`), which wraps
the builder and adds no state. Studio Kit (`lib/components/kit`) predates elements and makes records from recipes of
its own (`pr/ui_records.h`). That approach is deprecated, and no new widget uses it.

## A widget is a function

A widget takes the round's builder, its parent, its content and its style, and returns the element that it made:

```c
PrLayoutNode prFormaButton(PrUiBuilder* builder, PrLayoutNode parent, PrFormaButton button, PrFormaButtonStyle style);
```

- The builder is the one that the round builds with, which every library in the tree shares. A widget written in C++
  wraps it (`UiBuilder ui(builder)`) and creates its elements through the wrapper.
- The content holds what the call shows and binds: the widget's key, if it needs one, then its text, its values and
  the pointers that it writes. The style holds the few choices that the design system offers for the widget's look,
  such as a variant or a size. A widget with no choices takes no style.
- Both are passed by value, and zero is the default in every field, so a C caller writes a compound literal and a C++
  caller a braced list. A style is usually a constant that an application names once and passes to many calls.
- A library is opinionated. Each widget takes the parameters that its design calls for and no more. Anything else is
  the caller's: the widget returns an element, which the caller places or restyles with the builder's ops
  (`prUiBuilderStyle`, or `ui.element(node)` in C++), or puts children under. A container's style places it, because
  laying out its children is what a container is for.

## Looks come from the tree

A widget looks as what the tree around it provides, not as a global theme. Forma's look is a forma: a theme, resolved
into tokens, the colors of its look by what each is for, its sizes at its density, and its tonal ramps. A node provides
a forma to what is created under it (`prFormaProvide`), and a widget finds the tokens from its parent
(`prFormaTokensAt`). So a region of the tree takes another look from another forma, as a denser panel or a dark
sidebar does, and the window's root is one more element that provides one (`prFormaWindow`).

A widget writes its look as ops from the tokens, and chooses them by the state that its element reports as the chain
goes:

```cpp
UiElement e = ui.div(list, tab.key).flex().itemsCenter().h(s.control).px(s.padding).borderB(2)
    .transitionColors().pressable().disabled(tab.disabled);
e.focusable().focusDefault(tab.selected);
bool hovered = !e.isDisabled() && e.hovered();
e.textColor(tab.selected || hovered ? c.text : c.textMuted);
```

- A change of state eases through the element's transitions, so the widget names the colors of each state and the
  context moves between them.
- What moves on its own, such as a spinner's turn or a popover's entrance, is an animation that the compositor plays
  (ui.md, Elements, Motion), not a style that the widget makes again in each round.
- A view beside the widgets that draws itself takes the look's palette (`prFormaPalette`), so that it matches them.

## Containers and items

A compound widget is a container and the items that the caller creates under it: a tab list and its tabs, a menu and
its items, a tree and its rows. No content carries an array of items, and no call writes an array of nodes.

- The container provides what its items share as a context on its element, under a type of the library's own
  (`ui.provide<T>`, `prUiProvide`), and each item finds it from its parent (`ui.context<T>`, `prUiContext`). A tab list
  provides that it is one and the size of its tabs. A virtualizing list provides its virtual list, from which its rows
  take their indices.
- An item is created under its container itself. An item created under anything else is a contract violation, which
  the library asserts.
- An item's content holds its identity and its state, such as whether it is selected, and what the design system
  shows of every such item: a tab's label, a menu item's icon and shortcut, a tree row's detail and badge. What varies
  is the caller's, created under the item or in the places that the item makes for it: an item's media, text and
  actions (`prFormaItemMedia`, `prFormaItemText`, `prFormaItemActions`), or an icon after a button's label.

## Events are queried on nodes

What happened to a widget in a round is asked of the element that it returned. lib/ui answers activation, and a
library marks its own events as signals on the element under its own owner (`prUiSignal`, `prUiSignaled`), as a toast
marks that it closed or that its action ran. Forma's queries read both (`prFormaActivated`). An event that carries a
value returns it, or writes it through an out parameter: the action of a tree row that ran (`prFormaTreeItemActed`),
the row dropped on another (`prFormaReorder`).

## State: bound, kept or chosen

- A value that a widget edits, such as a flag or a number, is bound: the content holds a pointer, which the widget
  reads as it creates its elements and writes in the round that edits it (`PrFormaSwitch::value`).
- A value that the caller may or may not care about is bound if the content gives a pointer, and kept by the widget
  otherwise, as a popover's open flag is (`PrFormaPopover::open`).
- A choice among items is not bound. Each item says whether it is selected, and reports its activation, so the
  caller's value keeps its own type.
- An arrangement that the user changes, such as the order of rows, is the caller's data. The widget reports the change,
  and the caller applies it: `prFormaReorder` returns the row dropped on this one, and the caller moves it.
- State that the caller does not bind is kept on the element by the library (`ui.state<T>`, `prUiState`), as plain
  data that starts zeroed and lasts while each round asks for it. A popover keeps whether it is open and when it began
  to show, and a calendar keeps the day that has focus, whose month it shows.

## Scope follows the tree

What a container sets for everything inside it is inherited from parent to child as elements are created, so it holds
whatever order the round creates them in.

- An element's style is complete before its children are created (ui.md, Elements), so its children inherit its text
  properties, as CSS's do. A widget that sets its text's size and color sets them once, for what the caller creates
  inside it.
- A disabled element disables its subtree (`disabled`, `isDisabled`), and a widget's own content can disable it alone.
- A forma, and any context, reaches everything created under the node that provides it, and what floats from a node
  sees the contexts that the node sees.

A library keeps no stack of scopes in call order.

## Keys and identity

Most widgets leave the key out. An element with no key is matched by its parent and its index among its parent's
unkeyed children of its kind, which suits content that does not move. A keyed element is matched by its key wherever a
round creates it, which is what rows that reorder and panels that come and go need.

- A key is a `PrUiKey`: an id from the caller's data, a constant for a part of a widget, or a hash of a name. It is
  local to the element's parent, with which lib/ui composes it, so the same key under two parents names two elements.
  What floats is keyed apart from everything else that floats in the context, by what it floats from and its kind, as
  Forma's portal keys are.
- A key given twice in a frame is a caller's error. Layout creates the second node without the key and reports both
  nodes after the commit (`prLayoutTreeDuplicateKeys`), and lib/ui outlines both in the next frame.
- A keyed element is where layout's matching aligns again after an element comes or goes, and where the caches that
  follow the round's place align too.

## Records

An element's style is its ops, and the builder turns them into the element's record. A library writes ops and nothing
else: it makes no groups, keeps no cache and has no call to make between rounds.

- The builder finds the record of an element's ops by its place in the round (`prUiRecordFind`, `prUiRecordStore`).
  The ops are the place's bytes, so an element unchanged since the last frame costs one comparison, and the cache is
  aligned wherever layout's matching is.
- On a miss, the builder writes layout's groups from the ops and interns them (layout.md), so two libraries' elements
  that look alike share their groups.
- The context ages what it keeps by its rounds, and every library on the context shares it.
- A value that changes in every round makes a record in each round that it changes. A value that holds still is found
  again.

What the build reads decides what a kept subtree builds again (ui.md, What libraries share, Keeping subtrees). A
widget reads its look from what its parent provides, so a forma whose theme changes provides a new generation, and
every build that read the old one builds again. A widget may memoize the part of its build that is worth it (ui.md,
Memos), and its callers still call a function.

## Semantics and focus

A widget declares what it is to assistive technology on its element: its role, its name, its states and the actions
that it takes (`PrSemanticNodeDesc`). A field provides its label, its message and whether it is invalid to the control
created in it, which declares them as its own. A widget that takes focus rings itself in the forma's focus ring while
its focus shows, and a container whose items the arrows move between is a focus group (`PrUiFlag_FocusGroup`).

## Libraries side by side

An application composes libraries in one tree: a widget under the application's own element, and an element under a
widget. So a library owns nothing that another library needs, and needs no call that only the application could make.

- A library needs no call to begin a round. What it keeps from round to round lives on elements (`prUiState`) or in
  the context's records, which the context ages.
- A library does not need to own the root. The application creates the root, as a library's window or as a plain
  element, and a node that provides the library's look anywhere in the tree is enough for its widgets under it.
- What floats is created in a portal that its owner opens (`prUiPortal`), whichever library makes it. Its content sees
  the contexts that the owner sees, so a menu opened from one library's panel floats over every library's widgets and
  looks as its owner does.
- A bound control reports its edit gestures to the context (`prUiEdit`). The application sets a sink on a node
  (`prUiSetEditSink`), and the gestures of every library's controls under that node reach it, so that one undo
  history covers them all.
