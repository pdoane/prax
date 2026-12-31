// A SwiftUI application that embeds a view of Prax's among its own controls. SwiftUI starts the application and owns
// its windows, its run loop and its input. The view's count is SwiftUI's state too: either side may change it.

import SwiftUI

@main
struct EmbedApp: App {
    var body: some Scene {
        WindowGroup {
            ContentView()
        }
#if os(visionOS)
        PraxSpace()
#endif
    }
}

struct ContentView: View {
    @State private var count: UInt32 = 0

    var body: some View {
        VStack(spacing: 20) {
            Text("SwiftUI").font(.title)
            PraxView(count: $count)
                .frame(maxWidth: 480, maxHeight: 320)
                .clipShape(RoundedRectangle(cornerRadius: 16))
            Text("SwiftUI reads \(count)").monospacedDigit()
            Button("Reset from SwiftUI") { count = 0 }
#if os(visionOS)
            PraxSpaceToggle()
#endif
        }
        .padding()
    }
}
