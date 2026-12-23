#include "host/overlay/quick/overlay.hpp"

#include <QQuickItem>
#include <QQuickRenderTarget>

#include <limits>

namespace lichii::host::overlay {

QuickOverlay::QuickOverlay() : window{&control} {}

QuickOverlay::~QuickOverlay() {
    control.invalidate();
}

bool QuickOverlay::Initialize(QVulkanInstance& instance, const QQuickGraphicsDevice& device,
                              const QQuickRenderTarget& target, Extent extent, QQuickItem& root) {
    constexpr auto kMax = std::numeric_limits<int>::max();
    if (extent.width == 0 || extent.height == 0 || extent.width > kMax || extent.height > kMax ||
        target.isNull()) {
        return false;
    }
    const QSize size{static_cast<int>(extent.width), static_cast<int>(extent.height)};
    window.setVulkanInstance(&instance);
    window.setGraphicsDevice(device);
    window.setRenderTarget(target);
    window.setColor(Qt::transparent);
    window.resize(size);
    root.setSize(size);
    root.setParentItem(window.contentItem());
    return control.initialize();
}

void QuickOverlay::Draw() {
    control.polishItems();
    control.beginFrame();
    control.sync();
    control.render();
    control.endFrame();
}

} // namespace lichii::host::overlay
