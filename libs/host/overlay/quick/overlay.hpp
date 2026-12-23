#pragma once

#include "host/overlay/image.hpp"

#include <QQuickRenderControl>
#include <QQuickWindow>

namespace lichii::host::overlay {

class QuickOverlay {
public:
    QuickOverlay();
    ~QuickOverlay();

    [[nodiscard]] bool Initialize(QVulkanInstance& instance, const QQuickGraphicsDevice& device,
                                  const QQuickRenderTarget& target, Extent extent, QQuickItem& root);
    void Draw();

private:
    QQuickRenderControl control;
    QQuickWindow window;
};

} // namespace lichii::host::overlay
