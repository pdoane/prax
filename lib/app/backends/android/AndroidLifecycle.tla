--------------------------- MODULE AndroidLifecycle ---------------------------
(***************************************************************************)
(* The lifecycle of lib/app's Android backend: the machine of              *)
(* backends/android/src/android_lifecycle.cpp, whose fields are the        *)
(* variables below and whose commands are the actions.                     *)
(*                                                                         *)
(* native_app_glue reports the activity's state, its native window and     *)
(* its focus. The platform moves them in the orders that Android does:     *)
(* the activity starts, resumes, pauses, stops and is destroyed, while the *)
(* window may come and go at any time before the end, also while the       *)
(* activity is resumed, and the focus may go without a pause, as when the  *)
(* notification shade opens. The backend reports a lifecycle, hands out    *)
(* the window's surface, and schedules and runs frames.                    *)
(*                                                                         *)
(* Bug plants one bug of the backend, for the reversed witnesses: each     *)
(* witness's configuration (AndroidLifecycle_*.cfg) must fail its          *)
(* invariant. AndroidLifecycle.cfg checks the backend without a bug.       *)
(*   "keepScheduled"  the window's loss leaves a scheduled frame, which    *)
(*                    then runs without a window;                          *)
(*   "ignoreFocus"    the backend reports Active for a resumed activity    *)
(*                    that lost its focus;                                 *)
(*   "keepSurface"    the window's loss leaves its surface handed out.     *)
(***************************************************************************)
EXTENDS Naturals

CONSTANT Bug

VARIABLES
    activity,               \* the activity's state, as the glue reports it
    window,                 \* the activity has a native window
    focus,                  \* the activity's window has the input focus
    running,                \* the run lasts
    surface,                \* the backend hands out the window's surface
    wanted,                 \* a frame was requested, and has not run
    scheduled,              \* a frame waits for the display's next refresh
    reported,               \* the lifecycle that the backend reports
    framedWithoutWindow     \* history: a frame ran while there was no window

vars == <<activity, window, focus, running, surface, wanted, scheduled, reported, framedWithoutWindow>>

Activities == {"created", "started", "resumed", "destroyed"}
Lifecycles == {"active", "inactive", "background"}

\* The lifecycle that the platform's state makes (androidLifecycleOf).
Platform(a, f) ==
    IF a = "resumed" /\ f THEN "active"
    ELSE IF a \in {"started", "resumed"} THEN "inactive"
    ELSE "background"

\* The lifecycle that the backend computes, which a planted bug may get wrong.
Computed(a, f) == IF Bug = "ignoreFocus" THEN Platform(a, TRUE) ELSE Platform(a, f)

Init ==
    /\ activity = "created"
    /\ window = FALSE
    /\ focus = FALSE
    /\ running = TRUE
    /\ surface = FALSE
    /\ wanted = FALSE
    /\ scheduled = FALSE
    /\ reported = "background"
    /\ framedWithoutWindow = FALSE

(***************************************************************************)
(* A command of the glue moves the platform to <<a, w, f>>, and the        *)
(* backend settles what it makes of that (settle in the code). The run     *)
(* ends with the activity. A lifecycle that changes asks for a frame, and  *)
(* so does a new window, whose surface has never been drawn.               *)
(***************************************************************************)
Settle(a, w, f, isInit, isDestroy) ==
    LET run == running /\ ~isDestroy
        rep == IF run THEN Computed(a, f) ELSE "background"
        changed == run /\ rep /= reported
        want == run /\ (wanted \/ changed \/ isInit)
    IN  /\ activity' = a
        /\ window' = w
        /\ focus' = f
        /\ running' = run
        /\ surface' = IF Bug = "keepSurface" THEN surface \/ (run /\ w) ELSE run /\ w
        /\ reported' = rep
        /\ wanted' = want
        /\ scheduled' = IF Bug = "keepScheduled" THEN scheduled \/ (run /\ w /\ want) ELSE run /\ w /\ want
        /\ UNCHANGED framedWithoutWindow

Start == activity = "created" /\ Settle("started", window, focus, FALSE, FALSE)
Resume == activity = "started" /\ Settle("resumed", window, focus, FALSE, FALSE)
Pause == activity = "resumed" /\ Settle("started", window, focus, FALSE, FALSE)
Stop == activity = "started" /\ Settle("created", window, focus, FALSE, FALSE)
Destroy == activity = "created" /\ Settle("destroyed", window, focus, FALSE, TRUE)
InitWindow == ~window /\ activity /= "destroyed" /\ Settle(activity, TRUE, focus, TRUE, FALSE)
TermWindow == window /\ Settle(activity, FALSE, focus, FALSE, FALSE)
GainedFocus == ~focus /\ activity /= "destroyed" /\ Settle(activity, window, TRUE, FALSE, FALSE)
LostFocus == focus /\ Settle(activity, window, FALSE, FALSE, FALSE)

\* The program asks for a frame. It waits for a window, and is scheduled once one comes.
RequestFrame ==
    /\ running /\ ~wanted
    /\ wanted' = TRUE
    /\ scheduled' = (scheduled \/ window)
    /\ UNCHANGED <<activity, window, focus, running, surface, reported, framedWithoutWindow>>

\* The display refreshes, and the scheduled frame runs.
Vsync ==
    /\ running /\ scheduled
    /\ scheduled' = FALSE
    /\ wanted' = FALSE
    /\ framedWithoutWindow' = (framedWithoutWindow \/ ~window)
    /\ UNCHANGED <<activity, window, focus, running, surface, reported>>

\* The program stops the run (prAppStop), and the backend then finishes the activity.
RunStop ==
    /\ running
    /\ running' = FALSE
    /\ surface' = FALSE
    /\ wanted' = FALSE
    /\ scheduled' = FALSE
    /\ reported' = "background"
    /\ UNCHANGED <<activity, window, focus, framedWithoutWindow>>

Next ==
    \/ Start \/ Resume \/ Pause \/ Stop \/ Destroy
    \/ InitWindow \/ TermWindow \/ GainedFocus \/ LostFocus
    \/ RequestFrame \/ Vsync \/ RunStop

Spec == Init /\ [][Next]_vars /\ WF_vars(Vsync)

TypeOK ==
    /\ activity \in Activities
    /\ window \in BOOLEAN
    /\ focus \in BOOLEAN
    /\ running \in BOOLEAN
    /\ surface \in BOOLEAN
    /\ wanted \in BOOLEAN
    /\ scheduled \in BOOLEAN
    /\ reported \in Lifecycles
    /\ framedWithoutWindow \in BOOLEAN

\* A surface is handed out only while a window exists.
SurfaceOnlyWithWindow == surface => window

\* No frame is scheduled, or runs, without a window.
NoFrameWithoutWindow == ~framedWithoutWindow /\ (scheduled => window)

\* While the run lasts, the lifecycle reported matches the platform's state.
ReportedMatchesPlatform == running => reported = Platform(activity, focus)

\* A frame that is wanted while a window exists is scheduled, so that it comes.
WantedIsScheduled == (running /\ wanted /\ window) => scheduled

\* A frame that is wanted while a window exists runs, unless the window or the run goes first.
FrameRuns == (running /\ wanted /\ window) ~> (~wanted \/ ~window \/ ~running)

=============================================================================
