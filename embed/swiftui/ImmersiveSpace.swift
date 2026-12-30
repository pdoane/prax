// The immersive space of the application, on visionOS. SwiftUI opens and closes it, and its layer goes to lib/surface,
// whose session draws it with lib/gpu.

#if os(visionOS)
import CompositorServices
import SwiftUI

// The layer as a session of lib/surface draws it (pr/surface_compositor_services.h).
struct PraxLayerConfiguration: CompositorLayerConfiguration {
    func makeConfiguration(capabilities: LayerRenderer.Capabilities, configuration: inout LayerRenderer.Configuration) {
        configuration.isFoveationEnabled = false
        configuration.layout = capabilities.supportedLayouts(options: []).contains(.layered) ? .layered : .shared
        configuration.colorFormat = .bgra8Unorm_srgb
        configuration.depthFormat = .depth32Float
    }
}

struct PraxSpace: Scene {
    static let id = "prax"

    var body: some Scene {
        ImmersiveSpace(id: Self.id) {
            CompositorLayer(configuration: PraxLayerConfiguration()) { renderer in
                // A thread of the space's own, which holds the renderer until the space closes.
                let thread = Thread {
                    withExtendedLifetime(renderer) {
                        embedImmersiveRun(Unmanaged.passUnretained(renderer).toOpaque())
                    }
                }
                thread.name = "Prax immersive space"
                thread.start()
            }
        }
        .immersionStyle(selection: .constant(.full), in: .full)
    }
}

// Opens the space, and closes it again.
struct PraxSpaceToggle: View {
    @Environment(\.openImmersiveSpace) private var open
    @Environment(\.dismissImmersiveSpace) private var dismiss
    @State private var isOpen = false

    var body: some View {
        Toggle("Immersive space", isOn: $isOpen)
            .toggleStyle(.button)
            .onChange(of: isOpen) { _, wanted in
                Task {
                    if !wanted {
                        await dismiss()
                    } else if case .opened = await open(id: PraxSpace.id) {
                        return
                    } else {
                        isOpen = false
                    }
                }
            }
    }
}
#endif
