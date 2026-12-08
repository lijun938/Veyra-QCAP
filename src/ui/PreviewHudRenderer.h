// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QObject>
#include <QUrl>
#include <QVariantMap>
#include <memory>

namespace veyra::engine { struct PreviewHud; }
namespace veyra::ui {

class PreviewHudRenderer final : public QObject {
public:
    explicit PreviewHudRenderer(engine::PreviewHud&,QObject* parent=nullptr);
    ~PreviewHudRenderer() override;
    void setState(const QUrl&,const QVariantMap&);
private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};
}
