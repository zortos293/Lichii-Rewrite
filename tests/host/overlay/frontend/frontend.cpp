#include "overlay_fixture.hpp"

#include "host/overlay/quick/overlay.hpp"

#include <QGuiApplication>
#include <QProcess>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickRenderTarget>
#include <QVulkanInstance>

#include <memory>
#include <unistd.h>

namespace lichii::overlay_test {

int Render(QVulkanInstance& instance, const QString& renderer) {
    Fixture gpu{instance.vkInstance()};
    gpu.CreateImage(gpu.overlay, kUsage, true);

    QQmlEngine engine;
    QQmlComponent scene{&engine};
    scene.setData(R"(
        import QtQuick
        Item {
            Rectangle { x: 2; y: 3; width: 11; height: 5; color: "#80ff0000" }
            Rectangle { x: 21; y: 14; width: 16; height: 9; color: "#1256ef" }
        }
    )",
                  QUrl{});
    std::unique_ptr<QObject> object{scene.create()};
    auto* root = qobject_cast<QQuickItem*>(object.get());
    if (!root) {
        std::fprintf(stderr, "%s\n", qPrintable(scene.errorString()));
        return 1;
    }
    host::overlay::QuickOverlay overlay;
    const auto device =
        QQuickGraphicsDevice::fromDeviceObjects(gpu.physical, gpu.device, static_cast<int>(gpu.family));
    const auto target = QQuickRenderTarget::fromVulkanImage(gpu.overlay.image, VK_IMAGE_LAYOUT_UNDEFINED,
                                                            kFormat, QSize{kExtent.width, kExtent.height});
    if (!overlay.Initialize(instance, device, target, kExtent, *root)) {
        std::fputs("Failed to initialize Qt Quick\n", stderr);
        return 1;
    }
    overlay.Draw();
    gpu.Begin();
    gpu.Barrier(gpu.overlay.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, gpu.family, VK_QUEUE_FAMILY_EXTERNAL);
    gpu.Submit();
    VkMemoryGetFdInfoKHR memory{};
    memory.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
    memory.memory = gpu.overlay.memory;
    memory.handleType = kHandle;
    int fd = -1;
    Check(vkGetMemoryFdKHR(gpu.device, &memory, &fd), "export QML image");

    QProcess child;
    child.setProcessChannelMode(QProcess::ForwardedChannels);
    child.setChildProcessModifier([fd] {
        if (dup2(fd, STDIN_FILENO) < 0) {
            _exit(1);
        }
    });
    child.start(renderer, {QString::fromStdString(gpu.identity)});
    const bool started = child.waitForStarted();
    close(fd);
    if (!started || !child.waitForFinished() || child.exitStatus() != QProcess::NormalExit) {
        std::fprintf(stderr, "Renderer: %s\n", qPrintable(child.errorString()));
        return 1;
    }
    return child.exitCode();
}

} // namespace lichii::overlay_test

int main(int argc, char** argv) {
    QGuiApplication app{argc, argv};
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    QVulkanInstance instance;
    instance.setApiVersion({1, 3});
    if (argc != 2 || !instance.create()) {
        return 1;
    }
    lichii::overlay_test::Check(volkInitialize(), "initialize loader");
    const int result = lichii::overlay_test::Render(instance, QString::fromLocal8Bit(argv[1]));
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    return result;
}
