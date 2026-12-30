// The view of Prax's, for SwiftUI: a view of AppKit's or UIKit's that Prax presents to, which gives it frames and
// input.

import SwiftUI

#if os(macOS)
typealias PlatformView = NSView
#else
typealias PlatformView = UIView
#endif

struct PraxView {
    @Binding var count: UInt32

    @MainActor func make() -> PraxHostView {
        let view = PraxHostView(frame: .zero)
        update(view)
        return view
    }

    @MainActor func update(_ view: PraxHostView) {
        view.counted = { count = $0 }
        view.setCount(count)
    }
}

#if os(macOS)
extension PraxView: NSViewRepresentable {
    func makeNSView(context: Context) -> PraxHostView { make() }
    func updateNSView(_ view: PraxHostView, context: Context) { update(view) }
}
#else
extension PraxView: UIViewRepresentable {
    func makeUIView(context: Context) -> PraxHostView { make() }
    func updateUIView(_ view: PraxHostView, context: Context) { update(view) }
}
#endif

final class PraxHostView: PlatformView {
    // Hears the count that the view's button raised.
    var counted: (UInt32) -> Void = { _ in }

    private var view: OpaquePointer!
    private var link: CADisplayLink?

    override init(frame: CGRect) {
        super.init(frame: frame)
        // The device is made on another thread, which wakes the view once it is ready.
        view = embedViewCreate({ context in
            let view = Unmanaged<PraxHostView>.fromOpaque(context!).takeUnretainedValue()
            DispatchQueue.main.async { [weak view] in view?.requestFrame() }
        }, Unmanaged.passUnretained(self).toOpaque())
    }

    required init?(coder: NSCoder) { fatalError("the view is made in code") }

    isolated deinit {
        embedViewDestroy(view)
    }

    func setCount(_ count: UInt32) {
        guard count != embedViewCount(view) else { return }
        embedViewSetCount(view, count)
        requestFrame()
    }

    private func requestFrame() {
        link?.isPaused = false
    }

    // The display's refreshes drive the view while it is in a window. The link holds the view, so it ends there.
    private func windowChanged() {
        link?.invalidate()
        link = nil
        guard window != nil else { return }
        #if os(macOS)
        link = displayLink(target: self, selector: #selector(refresh))
        #else
        link = CADisplayLink(target: self, selector: #selector(refresh))
        #endif
        link?.add(to: .main, forMode: .common)
    }

    @objc private func refresh() {
        #if os(macOS)
        let kind = PrSurfaceKind_NsView
        let pixelRatio = window?.backingScaleFactor ?? 1
        #else
        let kind = PrSurfaceKind_UiView
        let pixelRatio = traitCollection.displayScale
        #endif
        let surface = PrSurface(kind: PrSurfaceKind(kind), handle: Unmanaged.passUnretained(self).toOpaque(),
                                extendedRange: false)
        let extent = PrVec2(x: Float(bounds.width), y: Float(bounds.height))
        let before = embedViewCount(view)
        let again = embedViewFrame(view, surface, extent, Float(pixelRatio))
        link?.isPaused = !again
        if embedViewCount(view) != before { counted(embedViewCount(view)) }
    }

    private func send(_ kind: Int, _ type: Int, _ id: UInt32, _ at: CGPoint) {
        embedViewPointer(view, PrAppEventKind(kind), PrAppPointerType(type), id, PrVec2(x: Float(at.x), y: Float(at.y)))
        requestFrame()
    }

    #if os(macOS)

    // Prax's positions are from the top left.
    override var isFlipped: Bool { true }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        windowChanged()
    }

    override func setFrameSize(_ size: NSSize) {
        super.setFrameSize(size)
        requestFrame()
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach(removeTrackingArea)
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow,
                                                              .inVisibleRect], owner: self))
    }

    override func mouseDown(with event: NSEvent) { send(PrAppEventKind_PointerDown, event) }
    override func mouseUp(with event: NSEvent) { send(PrAppEventKind_PointerUp, event) }
    override func mouseMoved(with event: NSEvent) { send(PrAppEventKind_PointerMove, event) }
    override func mouseDragged(with event: NSEvent) { send(PrAppEventKind_PointerMove, event) }
    override func mouseExited(with event: NSEvent) { send(PrAppEventKind_PointerLeave, event) }

    private func send(_ kind: Int, _ event: NSEvent) {
        send(kind, PrAppPointerType_Mouse, 0, convert(event.locationInWindow, from: nil))
    }

    #else

    // Prax presents to the view's own layer (PrSurfaceKind_UiView).
    override class var layerClass: AnyClass { CAMetalLayer.self }

    // The touch that presses the view, which takes one finger at a time.
    private var pressing: UITouch?

    override func didMoveToWindow() {
        super.didMoveToWindow()
        windowChanged()
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        requestFrame()
    }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        guard pressing == nil, let touch = touches.first else { return }
        pressing = touch
        send(PrAppEventKind_PointerDown, touches)
    }

    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) {
        send(PrAppEventKind_PointerMove, touches)
    }

    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) {
        send(PrAppEventKind_PointerUp, touches)
        if let touch = pressing, touches.contains(touch) { pressing = nil }
    }

    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) {
        send(PrAppEventKind_PointerCancel, touches)
        if let touch = pressing, touches.contains(touch) { pressing = nil }
    }

    private func send(_ kind: Int, _ touches: Set<UITouch>) {
        guard let touch = pressing, touches.contains(touch) else { return }
        send(kind, PrAppPointerType_Touch, 1, touch.location(in: self))
    }

    #endif
}
