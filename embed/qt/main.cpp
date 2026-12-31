// A Qt application that embeds a view of Prax's among its own widgets. Qt starts the application and owns its windows,
// its event loop and its input. Prax presents to a window of Qt's, which a container widget places in the layout.

#include "embed/embed_view.h"

#include <QApplication>
#include <QExposeEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPlatformSurfaceEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWidget>
#include <QWindow>
#include <functional>

class PraxWindow : public QWindow {
public:
    // Hears the count that the view's button raised.
    std::function<void(uint32_t)> counted;

    PraxWindow() {
#if defined(Q_OS_MACOS)
        setSurfaceType(QSurface::MetalSurface);
#endif
        // The device is made on another thread, which wakes the window once it is ready.
        view_ = embedViewCreate([](void* context) {
            PraxWindow* window = static_cast<PraxWindow*>(context);
            QMetaObject::invokeMethod(window, [window] { window->requestUpdate(); }, Qt::QueuedConnection);
        }, this);
    }
    ~PraxWindow() override { embedViewDestroy(view_); }

    void setCount(uint32_t count) {
        embedViewSetCount(view_, count);
        requestUpdate();
    }

protected:
    bool event(QEvent* event) override {
        if (event->type() == QEvent::UpdateRequest) {
            draw();
            return true;
        }
        // Qt destroys the native window before the QWindow, and may make another.
        if (event->type() == QEvent::PlatformSurface && static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() ==
                QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
            embedViewReleaseSurface(view_);
        if (event->type() == QEvent::Leave)
            send(PrAppEventKind_PointerLeave, QPointF());
        return QWindow::event(event);
    }
    void exposeEvent(QExposeEvent*) override {
        if (isExposed())
            requestUpdate();
    }
    void resizeEvent(QResizeEvent*) override { requestUpdate(); }
    void mousePressEvent(QMouseEvent* event) override { sendButton(PrAppEventKind_PointerDown, event); }
    void mouseReleaseEvent(QMouseEvent* event) override { sendButton(PrAppEventKind_PointerUp, event); }
    void mouseMoveEvent(QMouseEvent* event) override { send(PrAppEventKind_PointerMove, event->position()); }

private:
    void sendButton(PrAppEventKind kind, QMouseEvent* event) {
        if (event->button() == Qt::LeftButton)
            send(kind, event->position());
    }
    void send(PrAppEventKind kind, QPointF at) {
        embedViewPointer(view_, kind, PrAppPointerType_Mouse, 0, PrVec2{float(at.x()), float(at.y())});
        requestUpdate();
    }

    // The native window of Qt's, as a surface.
    PrSurface surface() {
        PrSurface surface{};
#if defined(Q_OS_MACOS)
        surface.kind = PrSurfaceKind_NsView;
        surface.handle = reinterpret_cast<void*>(winId());
#elif defined(Q_OS_WIN)
        surface.kind = PrSurfaceKind_Hwnd;
        surface.handle = reinterpret_cast<void*>(winId());
#else
        if (auto* x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>()) {
            xcb_ = PrSurfaceXcb{x11->connection(), uint32_t(winId())};
            surface.kind = PrSurfaceKind_Xcb;
            surface.handle = &xcb_;
        }
#endif
        return surface;
    }

    void draw() {
        if (!isExposed())
            return;
        uint32_t before = embedViewCount(view_);
        PrVec2 extent{float(width()), float(height())};
        if (embedViewFrame(view_, surface(), extent, float(devicePixelRatio())))
            requestUpdate();
        if (embedViewCount(view_) != before && counted)
            counted(embedViewCount(view_));
    }

    EmbedView* view_ = nullptr;
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    PrSurfaceXcb xcb_{};
#endif
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QWidget window;
    window.setWindowTitle("Prax in Qt");
    QVBoxLayout* layout = new QVBoxLayout(&window);
    PraxWindow* prax = new PraxWindow;
    QWidget* container = QWidget::createWindowContainer(prax, &window);
    container->setMinimumSize(420, 280);
    QLabel* label = new QLabel("Qt reads 0");
    QPushButton* reset = new QPushButton("Reset from Qt");
    layout->addWidget(new QLabel("Qt"));
    layout->addWidget(container, 1);
    layout->addWidget(label);
    layout->addWidget(reset);
    auto show = [label](uint32_t count) { label->setText(QString("Qt reads %1").arg(count)); };
    prax->counted = show;
    QObject::connect(reset, &QPushButton::clicked, prax, [prax, show] {
        prax->setCount(0);
        show(0);
    });
    window.show();
    return app.exec();
}
