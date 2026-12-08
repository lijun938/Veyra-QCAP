// SPDX-License-Identifier: GPL-3.0-only
#include "PreviewHudRenderer.h"
#include "veyra/engine/PreviewHud.h"
#include "veyra/Log.h"
#include <QImage>
#include <QMatrix4x4>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickRenderTarget>
#include <QQuickWindow>
#include <QTimer>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>
#include <algorithm>
#include <cmath>

namespace veyra::ui {
namespace {
// XeSS can keep a larger exchange buffer while the visible window changes.
// Keep layout in client coordinates and scale only at the final HUD raster.
class HudViewportScale final : public QQuickTransform {
public:
    explicit HudViewportScale(QQuickItem* owner):QQuickTransform(owner){appendToItem(owner);}
    void resize(const QSizeF& from,const QSizeF& to) {
        const QSizeF next(to.width()/from.width(),to.height()/from.height());
        if(next!=scale_){scale_=next;update();}
    }
    void applyTo(QMatrix4x4* matrix)const override {matrix->scale(float(scale_.width()),float(scale_.height()),1);}
private:
    QSizeF scale_{1,1};
};
// Only real scene items contribute to the copy/scissor region. Layout-only
// Items generally span the entire viewport; their size is not painted.
QRectF paintedBounds(const QQuickItem& node,const QRectF& clip) {
    if(!node.isVisible()||node.opacity()<=0||clip.isEmpty())return {};
    const QRectF rect=node.mapRectToScene(node.boundingRect());
    const QRectF next=node.clip()?clip.intersected(rect):clip;
    QRectF out;
    if(node.flags().testFlag(QQuickItem::ItemHasContents))
        out=rect.adjusted(-8,-8,8,8).intersected(next);
    for(const auto* child:node.childItems())out=out.united(paintedBounds(*child,next));
    return out;
}
}

struct PreviewHudRenderer::Impl {
    explicit Impl(engine::PreviewHud& data):mailbox(data){}
    engine::PreviewHud& mailbox;
    QTimer timer;
    QUrl source;
    QVariantMap state,applied;
    std::shared_ptr<const engine::PreviewHud::Surface> surface;
    std::unique_ptr<QRhi> rhi;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QQuickRenderControl> control;
    std::unique_ptr<QQuickWindow> window;
    std::unique_ptr<QQuickItem> item;
    HudViewportScale* viewScale=nullptr;
    struct Target {
        std::shared_ptr<engine::PreviewHud::Frame> frame;
        std::unique_ptr<QRhiTexture> texture;
    };
    std::array<Target,4> targets;
    QImage software;
    bool softwareScene=false,dirty=true,failed=false;
    qreal ratio=0;

    void clearTargets() {
        if(window)window->setRenderTarget(QQuickRenderTarget());
        for(auto& target:targets){target.texture.reset();target.frame.reset();}
        software={};ratio=0;
    }
    void resetScene() {
        mailbox.frame.store(nullptr);
        clearTargets();
        if(control&&window&&!softwareScene)control->invalidate();
        viewScale=nullptr;item.reset();window.reset();control.reset();engine.reset();rhi.reset();
        applied.clear();dirty=true;failed=false;
    }
    ~Impl() { timer.stop();resetScene(); }
    bool init() {
        QRhiD3D12InitParams params;
        QRhiD3D12NativeHandles native;
        native.dev=surface->device.Get();
        rhi.reset(QRhi::create(QRhi::D3D12,&params,{},&native));
        if(!rhi)return false;
        engine=std::make_unique<QQmlEngine>();
        control=std::make_unique<QQuickRenderControl>();
        window=std::make_unique<QQuickWindow>(control.get());
        window->setColor(Qt::transparent);
        softwareScene=window->rendererInterface()->graphicsApi()==QSGRendererInterface::Software;
        if(!softwareScene){
            window->setGraphicsDevice(QQuickGraphicsDevice::fromRhi(rhi.get()));
            if(!control->initialize())return false;
        }
        QQmlComponent component(engine.get(),source,QQmlComponent::PreferSynchronous);
        std::unique_ptr<QObject> root(component.create());
        auto* hud=qobject_cast<QQuickItem*>(root.get());
        if(!hud||hud->property("hudApiVersion").toInt()!=1||
           !hud->property("hasContent").isValid()||!hud->property("hudState").isValid()) {
            log::warn("preview-hud",component.errorString().toStdString());
            return false;
        }
        root.release();item.reset(hud);item->setParentItem(window->contentItem());
        viewScale=new HudViewportScale(hud);
        QObject::connect(control.get(),&QQuickRenderControl::sceneChanged,control.get(),[this]{dirty=true;});
        QObject::connect(control.get(),&QQuickRenderControl::renderRequested,control.get(),[this]{dirty=true;});
        return true;
    }
    Target* writable() {
        for(auto& target:targets)if(!target.frame||target.frame.use_count()==1)return &target;
        return nullptr; // video still uses every available texture; keep the last one
    }
    bool render(Target& target,const QSize& extent,const QRect& bounds) {
        if(!target.texture){
            // Committed video-device storage stays alive with the published
            // frame even if Qt discards its wrapper during a device/size change.
            target.frame=std::make_shared<engine::PreviewHud::Frame>();
            D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC desc{};
            desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            desc.Width=extent.width();desc.Height=extent.height();desc.DepthOrArraySize=1;desc.MipLevels=1;
            desc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;desc.SampleDesc.Count=1;
            desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            if(FAILED(surface->device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,
                D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&target.frame->texture))))return false;
            target.texture.reset(rhi->newTexture(QRhiTexture::RGBA8,extent,1,QRhiTexture::RenderTarget));
            if(!target.texture->createFrom({quint64(target.frame->texture.Get()),D3D12_RESOURCE_STATE_COMMON}))return false;
        }
        if(softwareScene){
            // The OBS-compatible UI uses Qt software painting. Only the region
            // occupied by the HUD is uploaded; video pixels never enter Qt.
            control->sync();control->render();
            QRhiCommandBuffer* cb=nullptr;
            if(rhi->beginOffscreenFrame(&cb)!=QRhi::FrameOpSuccess)return false;
            auto* update=rhi->nextResourceUpdateBatch();
            QRhiTextureSubresourceUploadDescription region(software.copy(bounds));
            region.setDestinationTopLeft(bounds.topLeft());
            update->uploadTexture(target.texture.get(),QRhiTextureUploadDescription({{0,0,region}}));
            cb->resourceUpdate(update);
            if(rhi->endOffscreenFrame()!=QRhi::FrameOpSuccess)return false;
        }else{
            // Direct3D12 offscreen rendering to a texture on the video device.
            // Qt completes the offscreen batch before publishing. Only the UI
            // thread waits here; the video thread can keep using the last HUD.
            const auto native=target.texture->nativeTexture();
            auto renderTarget=QQuickRenderTarget::fromD3D12Texture(
                reinterpret_cast<void*>(native.object),int(native.layout),DXGI_FORMAT_R8G8B8A8_UNORM,extent);
            renderTarget.setDevicePixelRatio(ratio);
            window->setRenderTarget(renderTarget);
            control->beginFrame();
            if(!rhi->isRecordingFrame()||!control->commandBuffer())return false;
            control->sync();control->render();
            // The imported texture wrapper in Qt leaves its destination in RT
            // state. Keep the owning QRhi texture's state in sync on reuse.
            control->endFrame();
            target.texture->setNativeLayout(D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
        const auto native=target.texture->nativeTexture();
        auto& out=*target.frame;
        out.state=static_cast<D3D12_RESOURCE_STATES>(native.layout);
        out.surface=surface;
        out.bounds={bounds.left(),bounds.top(),bounds.x()+bounds.width(),bounds.y()+bounds.height()};
        out.revision=++mailbox.revision;
        mailbox.frame.store(target.frame);
        dirty=false;
        return true;
    }
    void tick() {
        auto next=mailbox.surface.load();
        if(!next||!mailbox.enabled.load())return;
        if(next!=surface){
            if(!surface||next->device.Get()!=surface->device.Get())resetScene();
            else { clearTargets();dirty=true; }
            surface=std::move(next);
        }
        if(failed)return;
        const auto fail=[this]{
            failed=true;mailbox.frame.store(nullptr);
            log::warn("preview-hud","could not render GameSub on the video device");
        };
        if(!item&&!init())return fail();
        const QSize extent(int(surface->width),int(surface->height));
        const qreal newRatio=std::max(1.0,state.value("pixelRatio",1.0).toDouble());
        const QSizeF canvas(extent.width()/newRatio,extent.height()/newRatio);
        if(newRatio!=ratio){
            clearTargets();ratio=newRatio;
            window->resize(canvas.toSize());
            if(softwareScene){
                software=QImage(extent,QImage::Format_RGBA8888_Premultiplied);
                if(software.isNull())return fail();
                software.fill(Qt::transparent);software.setDevicePixelRatio(ratio);
                auto target=QQuickRenderTarget::fromPaintDevice(&software);
                target.setDevicePixelRatio(ratio);window->setRenderTarget(target);
            }
            dirty=true;
        }
        const QSizeF viewport(state.value("viewportWidth",canvas.width()).toDouble(),
                              state.value("viewportHeight",canvas.height()).toDouble());
        if(viewport.width()<=0||viewport.height()<=0)return;
        viewScale->resize(viewport,canvas);
        if(item->size()!=viewport){item->setSize(viewport);dirty=true;}
        if(applied!=state){
            auto previous=applied,visibleState=state;
            previous.remove("timeSeconds");visibleState.remove("timeSeconds");
            // The scene can use the exact clock for expiry. Its change signal
            // requests a new texture only when a displayed item changes.
            if(previous!=visibleState)dirty=true;
            item->setProperty("hudState",state);applied=state;
        }
        if(!item->property("hasContent").toBool()){
            mailbox.frame.store(nullptr);dirty=false;return;
        }
        if(!dirty)return;
        control->polishItems();
        const auto paint=paintedBounds(*item,QRectF(QPointF(),canvas));
        // Allow simple custom HUDs that render without standard QQuickItems.
        const auto physical=QRectF(paint.x()*ratio,paint.y()*ratio,paint.width()*ratio,paint.height()*ratio);
        const QRect full(QPoint(),extent);
        const QRect bounds=physical.isEmpty()?full:full.intersected(physical.toAlignedRect());
        if(bounds.isEmpty()){mailbox.frame.store(nullptr);dirty=false;return;}
        if(auto* target=writable();target&&!render(*target,extent,bounds))fail();
    }
};

PreviewHudRenderer::PreviewHudRenderer(engine::PreviewHud& mailbox,QObject* parent)
    :QObject(parent),d_(std::make_unique<Impl>(mailbox)){
    d_->timer.setTimerType(Qt::PreciseTimer);d_->timer.setInterval(16);
    connect(&d_->timer,&QTimer::timeout,this,[this]{d_->tick();});
}
PreviewHudRenderer::~PreviewHudRenderer(){d_->mailbox.enabled=false;}
void PreviewHudRenderer::setState(const QUrl& source,const QVariantMap& state) {
    auto& d=*d_;
    d.state=state;
    const bool active=state.value("active").toBool()&&source.isValid()&&!source.isEmpty();
    if(!active){
        d.mailbox.enabled=false;d.mailbox.frame.store(nullptr);d.timer.stop();
        if(d.item&&d.applied!=state){d.item->setProperty("hudState",state);d.applied=state;d.dirty=true;}
        return;
    }
    if(d.source!=source){d.resetScene();d.source=source;}
    d.mailbox.enabled=true;
    if(!d.timer.isActive())d.timer.start();
}
}
