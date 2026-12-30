// Forms: form controls, forms, and their entry lists
//
// html - https://html.spec.whatwg.org/multipage/forms.html

#pragma once

#include "pr/charset.h"
#include "pr/dom.h"
#include "pr/html_forms.h"
#include "pr/string_view.h"
#include "pr/text_buffer.h"
#include "pr/text_edit.h"

#include "dom/src/dom_control.h"
#include "dom/src/dom_node_interfaces.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Appends a color input's value after the steps of html/#update-a-color-well-control-color, given `text`, the value or
// value attribute that the steps start from.
void htmlColorWellValue(const PrDomElement* input, PrStringView text, PrTextBuffer* out);

// Returns true if the user can edit the text of `element`: a textarea or a text-like input that is neither disabled nor
// read-only.
bool htmlTextControlIsEditable(const PrDomElement* element);

// Replaces the selection, or marks the composition, of an editable text control as the user does, with the events of an
// edit (input-events-2). Each returns true if the text changed. A listener of beforeinput can cancel an edit that is
// not part of a composition. `inputType` names the edit (input-events-2/#interface-InputEvent-Attributes).
bool htmlTextControlInsert(PrDomElement* element, PrStringView text, PrStringView inputType);

// Removes the selection, or the bytes from the caret to `at` if nothing is selected.
bool htmlTextControlDelete(PrDomElement* element, uint32_t at, PrStringView inputType);

// Replaces the composition with `text` as marked text, or with nothing to end it.
void htmlTextControlCompose(PrDomElement* element, PrStringView text);

// Reverts or repeats the user's last edit.
bool htmlTextControlUndo(PrDomElement* element, bool redo);

// Commits the text that the user edited since the last commit, which fires change (html/#event-input-change), as focus
// leaves the control or Enter is pressed in it. Does nothing for a control with no such edit.
void htmlTextControlCommit(PrDomElement* element);

// Sets the selection as the user's motion does, with its caret's affinity and the position that a vertical motion
// keeps. A selection that the motion changed fires select.
void htmlTextControlSetSelection(PrDomElement* element, const PrTextEditSelection& selection);

// Runs the attribute change steps of a details element (html/#the-details-element) for its attribute `name`, given
// whether the element had the attribute before and has it now. A change of open queues the element's toggle event,
// which coalesces with one that is queued already (html/#queue-a-details-toggle-event-task). Opening closes the other
// details elements of its name group, and a change of name closes the element if another of its new group is open.
void htmlDetailsAttributeChanged(PrDomElement* details, PrStringView name, bool had, bool has);

// Runs the insertion steps of each details element at or under `node` (html/#the-details-element): one that is open
// closes if another of its name group is.
void htmlDetailsInserted(PrDomNode* node);

// Returns true if the element is the summary for its parent details (html/#summary-for-its-parent-details), whose
// activation opens or closes the details.
bool htmlSummaryActivates(const PrDomElement* element);

// Runs the activation behavior of a summary that activates for `click` (html/#the-summary-element): its details opens
// if it is closed, and closes if it is open. A click on interactive content inside the summary
// (html/#interactive-content), such as a link or a form control, leaves the details as it is.
void htmlSummaryActivate(PrDomElement* summary, PrDomEvent* click);

// Return true if the element is an input, which has activation behavior (html/#the-input-element), and run its
// behaviors around a click. Before the click's listeners, a checkbox toggles its checkedness and a radio becomes
// checked, and `saved` records what changed. If a listener cancels the click, the cancel restores it. Otherwise the
// activation of a checkbox or a radio fires input and then change at a connected element, mutable or not
// (html/#input-activation-behavior). The other types' input activation behaviors are not run.
bool htmlInputActivates(const PrDomElement* element);
void htmlInputPreActivate(PrDomElement* input, DomActivationSaved* saved);
void htmlInputCancelActivation(PrDomElement* input, const DomActivationSaved* saved);
void htmlInputActivate(PrDomElement* input);

// Returns the entry list of the form with `submitter` (html/#constructing-the-form-data-set), whose _charset_ fields
// submit the name of `charset`, after firing formdata at the form, whose listeners may change it. Returns null while
// the form is already constructing its entry list. The caller releases the list.
DomEntryList* PR_NULLABLE htmlFormEntryList(PrHtmlFormElement* form, PrHtmlElement* PR_NULLABLE submitter, PrCharset charset);

// Encodes the entries as multipart/form-data in `charset` (html/#multipart/form-data-encoding-algorithm), with a
// boundary that this chooses at random, and writes the type that names the boundary to `type`. The caller resets both.
PrRawString htmlFormEncodeMultipart(const DomEntryList* list, PrCharset charset, PrRawString* type);

// Appends `text` encoded in `charset` (encoding/#encode), writing each code point that the charset has no bytes for as
// a decimal numeric character reference, as the encoder's html error mode does. `charset` is its own output charset.
void htmlAppendEncoded(PrTextBuffer* out, PrStringView text, PrCharset charset);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
