#pragma once
#include "jxrc/converter.hpp"
#include <QColorSpace>
#include <QDialog>
#include <QFileInfo>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QSlider>
#include <QShortcut>
#include <QToolButton>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <atomic>
#include <algorithm>
#include <stdexcept>
#include <optional>

namespace jxrc::gui {

class ToneComparison final : public QWidget {
public:
    explicit ToneComparison(QSlider* slider):divider(slider) {
        setObjectName("toneComparison");
        setCursor(Qt::SplitHCursor);
        setMinimumSize(320,180);
        connect(divider,&QSlider::valueChanged,this,[this]{update();});
    }
    void display(QImage fixed,QImage live) {
        reference=std::move(fixed);
        current=std::move(live);
        update();
    }
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(),Qt::black);
        if(current.isNull())return;
        QRect target(QPoint(),current.size().scaled(size(),Qt::KeepAspectRatio));
        target.moveCenter(rect().center());
        const int x=target.left()+qRound(target.width()*divider->value()/1000.);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        // Clip both draws independently so transparent pixels never reveal the other render.
        painter.setClipRect(0,0,x,height());
        painter.drawImage(target,reference);
        painter.setClipRect(x,0,width()-x,height());
        painter.drawImage(target,current);
        painter.setClipping(false);
        if(divider->value()>0&&divider->value()<1000) {
            painter.setPen(QPen(Qt::black,3));
            painter.drawLine(x,target.top(),x,target.bottom());
            painter.setPen(Qt::white);
            painter.drawLine(x,target.top(),x,target.bottom());
        }
    }
    void mousePressEvent(QMouseEvent* e) override { mouseMoveEvent(e); }
    void mouseMoveEvent(QMouseEvent* e) override {
        if(current.isNull()||!(e->buttons()&Qt::LeftButton))return;
        const int w=current.size().scaled(size(),Qt::KeepAspectRatio).width();
        divider->setValue(qRound(1000.*(e->position().x()-(width()-w)/2)/std::max(1,w)));
    }
private:
    QSlider* divider;
    QImage reference,current;
};

class TonePreview final : public QDialog {
public:
    TonePreview(QWidget* parent,QString source,std::function<Options()> settings)
        : QDialog(parent),path(std::move(source)),readOptions(std::move(settings)) {
#ifdef Q_OS_MACOS
        setWindowFlags((windowFlags() & ~Qt::WindowType_Mask) | Qt::Tool);
#endif
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("tonePreview");
        setWindowTitle("Tone mapping preview — "+QFileInfo(path).fileName());
        resize(840,570);
        auto* layout=new QVBoxLayout(this);
        auto* titles=new QHBoxLayout;
        freeze=new QToolButton;
        freeze->setObjectName("freezeTonePreview");
        freeze->setCheckable(true);
        freeze->setEnabled(false);
        freeze->setAutoRaise(true);
        freeze->setFocusPolicy(Qt::NoFocus);
        freeze->setToolTip("Freeze current settings on the left");
        freeze->setAccessibleName("Freeze current settings");
        QPixmap snowflake(40,40);
        snowflake.fill(Qt::transparent);
        QPainter brush(&snowflake);
        brush.setRenderHint(QPainter::Antialiasing);
        brush.setPen(QPen(palette().buttonText(),3,Qt::SolidLine,Qt::RoundCap));
        brush.translate(20,20);
        for(int arm=0;arm<6;++arm) {
            brush.drawLine(0,0,0,17);
            brush.drawLine(-5,14,0,9);
            brush.drawLine(5,14,0,9);
            brush.rotate(60);
        }
        brush.end();
        freeze->setIcon(snowflake);
        freeze->setIconSize(QSize(20,20));
        titles->addWidget(freeze);
        auto* leftTitle=new QLabel("SKIV (piecewise) · 50% (101.5 nits)");
        titles->addWidget(leftTitle);
        connect(freeze,&QToolButton::toggled,this,[this,leftTitle,title=leftTitle->text()](bool frozen){
            if(frozen)frozenOptions=renderedOptions;
            else frozenOptions.reset();
            leftTitle->setText(frozen?QString("Frozen snapshot (%1)").arg(mapperName(*frozenOptions)):title);
            freeze->setToolTip(frozen?"Restore SKIV (piecewise)":"Freeze current settings on the left");
            ++referenceVersion;
            refresh();
        });
        titles->addStretch();
        titles->addWidget(new QLabel("Current settings"));
        layout->addLayout(titles);
        auto* slider=new QSlider(Qt::Horizontal);
        slider->setRange(0,1000);
        slider->setValue(500);
        slider->setAccessibleName("Comparison divider");
        viewport=new ToneComparison(slider);
        layout->addWidget(viewport,1);
        layout->addWidget(slider);
        auto* footer=new QHBoxLayout;
        auto* toggle=new QToolButton;
        toggle->setObjectName("togglePreviewImage");
        toggle->setAutoRaise(true);
        toggle->setToolTip("Toggle images (Space)");
        toggle->setAccessibleName("Toggle images");
        QPixmap icon(40,40);
        icon.fill(Qt::transparent);
        QPainter pen(&icon);
        pen.setRenderHint(QPainter::Antialiasing);
        pen.setPen(QPen(palette().buttonText(),3));
        pen.drawRoundedRect(3,6,34,28,4,4);
        pen.drawEllipse(QPoint(13,15),3,3);
        pen.drawPolyline(QPolygon({{4,30},{15,21},{20,25},{27,17},{36,27}}));
        pen.end();
        toggle->setIcon(icon);
        toggle->setIconSize(QSize(20,20));
        auto* space=new QShortcut(QKeySequence(Qt::Key_Space),this);
        space->setAutoRepeat(false);
        connect(space,&QShortcut::activated,toggle,&QToolButton::click);
        connect(toggle,&QToolButton::clicked,this,[slider]{
            slider->setValue(slider->value()==0?slider->maximum():0);
        });
        footer->addWidget(toggle);
        status=new QLabel;
        status->setObjectName("tonePreviewStatus");
        status->setWordWrap(true);
        footer->addWidget(status,1);
        layout->addLayout(footer);
        debounce.setSingleShot(true);
        connect(&debounce,&QTimer::timeout,this,[this]{render();});
        worker->moveToThread(&thread);
        connect(&thread,&QThread::finished,worker,&QObject::deleteLater);
        thread.start();
        refresh(true);
    }
    ~TonePreview() override {
        stopping=true;
        thread.quit();
        thread.wait();
    }
    void selectImage(const QString& selected) {
        if(selected.isEmpty()||selected==path)return;
        path=selected;
        setWindowTitle("Tone mapping preview — "+QFileInfo(path).fileName());
        viewport->display({},{});
        refresh(true);
    }
    void refresh(bool resetReference=false) {
        if(resetReference&&!frozenOptions)++referenceVersion;
        ++version;
        ready=false;
        freeze->setEnabled(freeze->isChecked());
        status->setText("Rendering…");
        debounce.start(100);
    }
private:
    static QString mapperName(const Options& options) {
        if(!options.sdr_tone_map)return "Off";
        switch(options.sdr_tone_mapper) {
        case SdrToneMapper::skiv:return "SKIV";
        case SdrToneMapper::skiv_custom:return "SKIV (piecewise)";
        case SdrToneMapper::skiv_manual:return "SKIV (manual)";
        case SdrToneMapper::mpcvr:return "MPCVR";
        case SdrToneMapper::logarithmic:return "Logarithmic";
        case SdrToneMapper::extended_reinhard:return "Extended Reinhard";
        case SdrToneMapper::reinhard:return "Reinhard";
        }
        return {};
    }
    void render() {
        Options options;
        try { options=readOptions(); }
        catch(const std::exception& e) {status->setText(QString::fromUtf8(e.what()));return;}
        if(options.mode!=Mode::process) {
            status->setText("Choose Process pixels to resume the tone mapping preview.");
            return;
        }
        options.max_edge=options.max_edge?std::min(options.max_edge,1600u):1600u;
        options.quality.auto_bit_depth=false;
        options.quality.png_depth=16;
        options.keep_exif=false;
        const auto request=version.load();
        QMetaObject::invokeMethod(worker,[this,options,request,source=path,ref=referenceVersion,frozen=frozenOptions] {
            if(stopping||request!=version)return;
            QString error;
            QImage live;
            try {
                if(source!=cachedSource) {
                    session=std::make_unique<ConversionSession>(std::filesystem::u8path(source.toUtf8().constData()));
                    cachedSource=source;
                    reference={};
                }
                if(reference.isNull()||cachedVersion!=ref) {
                    auto fixed=frozen.value_or(options);
                    if(!frozen) {
                        fixed.sdr_tone_map=true;
                        fixed.sdr_tone_mapper=SdrToneMapper::skiv_custom;
                        fixed.sdr_auto_hdr_range=true;
                        fixed.sdr_shoulder=.5f;
                        fixed.sdr_shoulder_gamma.reset();
                        fixed.sdr_auto_shoulder=fixed.sdr_auto_hdr_threshold=fixed.sdr_auto_tone_curve=false;
                        fixed.sdr_threshold_abl_stops=0;
                        fixed.sdr_shadows=fixed.sdr_midtones=fixed.sdr_highlights=0;
                    }
                    reference=image(fixed);
                    cachedVersion=ref;
                }
                if(stopping||request!=version)return;
                live=image(options);
            } catch(const std::exception& e) {error=QString::fromUtf8(e.what());}
            QMetaObject::invokeMethod(this,[this,request,fixed=reference,live,error,options] {
                if(request!=version)return;
                ready=!live.isNull();
                freeze->setEnabled(ready||freeze->isChecked());
                if(ready) {
                    renderedOptions=options;
                    viewport->display(fixed,live);
                }
                status->setText(error.isEmpty()?"Press Space to toggle images":error);
            },Qt::QueuedConnection);
        },Qt::QueuedConnection);
    }
    QImage image(const Options& options) {
        const auto result=session->convert_bytes(options,[this]{return stopping.load();});
        auto decoded=QImage::fromData(result.data.data(),int(result.data.size()),"PNG");
        if(decoded.isNull())throw std::runtime_error("Cannot read preview");
        if(decoded.colorSpace().isValid())decoded.convertToColorSpace(QColorSpace::SRgb);
        return decoded;
    }
    QString path;
    std::function<Options()> readOptions;
    ToneComparison* viewport;
    QToolButton* freeze;
    Options renderedOptions;
    std::optional<Options> frozenOptions;
    bool ready=false;
    QLabel* status;
    QTimer debounce;
    unsigned referenceVersion=0;
    std::atomic<unsigned> version{0};
    std::atomic<bool> stopping{false};
    QThread thread;
    QObject* worker=new QObject;
    // Only the worker accesses the source session and reference cache.
    std::unique_ptr<ConversionSession> session;
    QString cachedSource;
    QImage reference;
    unsigned cachedVersion=0;
};
}
