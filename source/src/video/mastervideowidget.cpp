#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtGlobal>
#include <cmath>
#include <cstring>
#include <functional>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QtMultimedia/QAbstractVideoSurface>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QCameraImageCapture>
#include <QtMultimedia/QCameraInfo>
#include <QtMultimedia/QCameraViewfinderSettings>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSurfaceFormat>
#endif

#include "video/videodecoder.h"
#include "video/videowidget.h"

namespace {

QRect compute16x9Canvas(const QRect& bounds) {
    if (bounds.width() <= 0 || bounds.height() <= 0) {
        return bounds;
    }
    const double targetAspect = 16.0 / 9.0;
    const double currentAspect = static_cast<double>(bounds.width()) / bounds.height();
    int w = bounds.width();
    int h = bounds.height();
    if (currentAspect > targetAspect) {
        w = static_cast<int>(h * targetAspect);
    } else {
        h = static_cast<int>(w / targetAspect);
    }
    int x = bounds.x() + (bounds.width() - w) / 2;
    int y = bounds.y() + (bounds.height() - h) / 2;
    return QRect(x, y, w, h);
}

QColor lerpColor(const QColor& a, const QColor& b, double t) {
    t = qBound(0.0, t, 1.0);
    return QColor(
            qRound(a.red() + (b.red() - a.red()) * t),
            qRound(a.green() + (b.green() - a.green()) * t),
            qRound(a.blue() + (b.blue() - a.blue()) * t),
            qRound(a.alpha() + (b.alpha() - a.alpha()) * t));
}

QString transitionModeLabel(MasterVideoWidget::TransitionMode mode) {
    switch (static_cast<int>(mode)) {
        case 0: return QStringLiteral("Mix");
        case 1: return QStringLiteral("Wipe H");
        case 2: return QStringLiteral("Wipe V");
        case 3: return QStringLiteral("Cut");
        case 4: return QStringLiteral("Zoom");
        case 5: return QStringLiteral("Luma");
        case 6: return QStringLiteral("Slide");
        case 7: return QStringLiteral("Glitch");
        default: return QStringLiteral("Mix");
    }
}

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
class CameraFrameSurface : public QAbstractVideoSurface {
  public:
    explicit CameraFrameSurface(std::function<void(const QImage&)> onFrame, QObject* parent = nullptr)
            : QAbstractVideoSurface(parent),
              m_onFrame(std::move(onFrame)) {
    }

    QList<QVideoFrame::PixelFormat> supportedPixelFormats(
            QAbstractVideoBuffer::HandleType type = QAbstractVideoBuffer::NoHandle) const override {
        if (type == QAbstractVideoBuffer::NoHandle) {
            return {
                    QVideoFrame::Format_ARGB32,
                    QVideoFrame::Format_RGB32,
                    QVideoFrame::Format_BGRA32,
                    QVideoFrame::Format_BGR32,
                    QVideoFrame::Format_ARGB32_Premultiplied,
                    QVideoFrame::Format_RGB24,
                    QVideoFrame::Format_NV12,
                    QVideoFrame::Format_YUV420P};
        }
        return {};
    }

    bool present(const QVideoFrame& frame) override {
        if (!frame.isValid() || !m_onFrame) {
            return false;
        }
        QVideoFrame copy(frame);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        QImage img = copy.image();
        if (!img.isNull()) {
            m_onFrame(img);
            return true;
        }
#endif
        if (!copy.map(QAbstractVideoBuffer::ReadOnly)) {
            return false;
        }
        QImage::Format imgFmt = QVideoFrame::imageFormatFromPixelFormat(copy.pixelFormat());
        QImage mappedImg;
        if (imgFmt != QImage::Format_Invalid) {
            mappedImg = QImage(copy.bits(), copy.width(), copy.height(), copy.bytesPerLine(), imgFmt).copy();
        }
        copy.unmap();
        if (!mappedImg.isNull()) {
            m_onFrame(mappedImg);
        }
        return true;
    }

  private:
    std::function<void(const QImage&)> m_onFrame;
};
#endif

} // namespace

// ============================================================================
// ProjectorWindow Implementation
// ============================================================================

ProjectorWindow::ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent)
        : QWidget(parent, Qt::Window),
          m_pMaster(pMaster) {
    setWindowTitle(QStringLiteral("PhoenixVJ — Projector Output"));
    setAttribute(Qt::WA_OpaquePaintEvent);
    resize(1280, 720);
}

void ProjectorWindow::toggleFullScreen() {
    if (isFullScreen() || m_isCustomFullScreen) {
        m_isCustomFullScreen = false;
        showNormal();
        if (!m_savedGeometry.isEmpty()) {
            setGeometry(m_savedGeometry);
        }
    } else {
        m_savedGeometry = geometry();
        m_isCustomFullScreen = true;
        showFullScreen();
    }
}

void ProjectorWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    if (m_pMaster) {
        m_pMaster->renderComposite(painter, rect(), true);
    } else {
        painter.fillRect(rect(), Qt::black);
    }
}

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    toggleFullScreen();
}

void ProjectorWindow::closeEvent(QCloseEvent* event) {
    emit windowClosed();
    QWidget::closeEvent(event);
}

// ============================================================================
// MasterVideoWidget Lifecycle & Controls
// ============================================================================

MasterVideoWidget::MasterVideoWidget(QWidget* parent)
        : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(true);
    setMinimumSize(320, 180);

    m_pCrossfader = new ControlProxy(ConfigKey(QStringLiteral("[Master]"), QStringLiteral("crossfader")), this);
    m_pVol1 = new ControlProxy(ConfigKey(QStringLiteral("[Channel1]"), QStringLiteral("volume")), this);
    m_pVol2 = new ControlProxy(ConfigKey(QStringLiteral("[Channel2]"), QStringLiteral("volume")), this);
    m_pPlay1 = new ControlProxy(ConfigKey(QStringLiteral("[Channel1]"), QStringLiteral("play")), this);
    m_pPlay2 = new ControlProxy(ConfigKey(QStringLiteral("[Channel2]"), QStringLiteral("play")), this);
    m_pBeatActive1 = new ControlProxy(ConfigKey(QStringLiteral("[Channel1]"), QStringLiteral("beat_active")), this);
    m_pBeatActive2 = new ControlProxy(ConfigKey(QStringLiteral("[Channel2]"), QStringLiteral("beat_active")), this);

    m_pTransitionControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("transition_mode")));
    m_pUpfaderPreviewControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("upfader_preview")));
    m_pCueTransitionControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("cue_transition")));
    m_pAutoPlayControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("auto_play")));
    m_pRandomTransitionControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("random_transition")));
    m_pRandomSweepControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("random_sweep")));
    m_pBeatSyncControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("beat_sync")));
    m_pCameraSourceControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("camera_source")));
    m_pLowerThirdControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("lower_third")));
    m_pOverlayControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("overlay")));
    m_pRgbSplashControl = new ControlObject(ConfigKey(QStringLiteral("[Video]"), QStringLiteral("rgb_splash")));

    m_pAutoPlayControl->set(1.0);
    m_pUpfaderPreviewControl->set(1.0);

    loadOverlaySettings();

    m_pPromoLoopTimer = new QTimer(this);
    m_pPromoLoopTimer->setInterval(qMax(2, m_otaOverlay.cycleIntervalSec) * 1000);
    connect(m_pPromoLoopTimer, &QTimer::timeout, this, &MasterVideoWidget::onPromoLoopTimeout);
    if (m_otaOverlay.promoLoopActive) {
        m_pPromoLoopTimer->start();
    }

    buildQuickToolbar();
    setupUniqueButtonContextMenus();

    auto* renderTimer = new QTimer(this);
    renderTimer->setInterval(33); // ~30 FPS master composite clock
    connect(renderTimer, &QTimer::timeout, this, [this]() {
        m_rgbPhase = (m_rgbPhase + 4) % 360;

        if (m_pTransitionControl) {
            const int ctrlMode = qBound(0, static_cast<int>(m_pTransitionControl->get()), 7);
            if (static_cast<int>(m_transition) != ctrlMode) {
                m_transition = static_cast<TransitionMode>(ctrlMode);
                syncToolbarStates();
            }
        }
        if (m_pCueTransitionControl) {
            m_cueTransition = (m_pCueTransitionControl->get() > 0.5);
        }
        if (m_pAutoPlayControl) {
        if (m_pAutoPlayControl) {
            m_autoPlayEnabled = (m_pAutoPlayControl->get() > 0.5);
        }
        if (m_pRandomTransitionControl) {
            const bool rnd = (m_pRandomTransitionControl->get() > 0.5);
            if (m_randomTransition != rnd) {
                m_randomTransition = rnd;
                syncToolbarStates();
            }
        }
        if (m_pLowerThirdControl) {
            const bool l3 = (m_pLowerThirdControl->get() > 0.5);
            if (m_lowerThirdEnabled != l3) {
                m_lowerThirdEnabled = l3;
                syncToolbarStates();
            }
        }
        if (m_pOverlayControl) {
            const bool ovl = (m_pOverlayControl->get() > 0.5);
            if (m_overlayEnabled != ovl) {
                m_overlayEnabled = ovl;
                syncToolbarStates();
            }
        }
        if (m_pRgbSplashControl) {
            const bool spl = (m_pRgbSplashControl->get() > 0.5);
            if (m_rgbSplashEnabled != spl) {
                m_rgbSplashEnabled = spl;
                if (spl) {
                    m_rgbSplashTriggerMs = QDateTime::currentMSecsSinceEpoch();
                }
                syncToolbarStates();
            }
        }

        // Auto-transition crossfader animation
        if (m_autoFadeActive && m_pCrossfader) {
            m_autoFadeProgress += 33.0 / qMax(100, m_fadeDurationMs);
            if (m_autoFadeProgress >= 1.0) {
                m_autoFadeProgress = 1.0;
                m_autoFadeActive = false;
            }
            const double val = m_autoFadeStart + (m_autoFadeTarget - m_autoFadeStart) * m_autoFadeProgress;
            m_pCrossfader->set(val);
        }

        // Randomize transition when crossfader reaches either end
        if (m_randomTransition && m_pCrossfader) {
            const double xf = m_pCrossfader->get();
            const bool atEdge = (xf <= -0.98 || xf >= 0.98);
            if (atEdge && !m_xfaderAtEdge) {
                const int randMode = QRandomGenerator::global()->bounded(8);
                setTransitionMode(static_cast<TransitionMode>(randMode));
            }
            m_xfaderAtEdge = atEdge;
        }

        // Beat-sync OTA social banner auto-hide
        const bool beatNow = (m_pBeatActive1 && m_pBeatActive1->get() > 0.5) ||
                             (m_pBeatActive2 && m_pBeatActive2->get() > 0.5);
        if (beatNow && !m_otaWasBeatActive) {
            ++m_otaBeatCounter;
            if (m_otaOverlay.socialVisible) {
                if (m_otaOverlay.latchedAnim == OverlayAnim::BeatSync1 && m_otaBeatCounter >= 1) {
                    m_otaOverlay.socialVisible = false;
                    syncToolbarStates();
                } else if (m_otaOverlay.latchedAnim == OverlayAnim::BeatSync4 && m_otaBeatCounter >= 4) {
                    m_otaOverlay.socialVisible = false;
                    syncToolbarStates();
                }
            }
        }
        m_otaWasBeatActive = beatNow;

        if (m_isRecording && m_pBtnRec) {
            const qint64 secs = (QDateTime::currentMSecsSinceEpoch() - m_recStartMs) / 1000;
            m_pBtnRec->setText(QStringLiteral("%1:%2")
                    .arg(secs / 60, 2, 10, QLatin1Char('0'))
                    .arg(secs % 60, 2, 10, QLatin1Char('0')));
        }

        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
    });
    renderTimer->start();
}

MasterVideoWidget::~MasterVideoWidget() {
    stopNativeRecording();
    stopCameraDevice();
    if (m_pProjectorWindow) {
        m_pProjectorWindow->close();
        delete m_pProjectorWindow;
        m_pProjectorWindow = nullptr;
    }
    delete m_pTransitionControl;
    delete m_pUpfaderPreviewControl;
    delete m_pCueTransitionControl;
    delete m_pAutoPlayControl;
    delete m_pRandomTransitionControl;
    delete m_pRandomSweepControl;
    delete m_pBeatSyncControl;
    delete m_pCameraSourceControl;
    delete m_pLowerThirdControl;
    delete m_pOverlayControl;
    delete m_pRgbSplashControl;
}
// ============================================================================
// Built-in Libav MP4 Recorder (FFmpeg 7/8 Compatible)
// ============================================================================

bool MasterVideoWidget::startNativeRecording(const QString& outputPath, int width, int height) {
    stopNativeRecording();

    const QByteArray pathUtf8 = outputPath.toUtf8();
    if (avformat_alloc_output_context2(&m_pRecFmtCtx, nullptr, "mp4", pathUtf8.constData()) < 0 || !m_pRecFmtCtx) {
        return false;
    }

    m_pRecVideoStream = avformat_new_stream(m_pRecFmtCtx, nullptr);
    if (!m_pRecVideoStream) {
        stopNativeRecording();
        return false;
    }
    m_pRecVideoStream->id = 0;
    m_pRecVideoStream->time_base = AVRational{1, 30};

    auto tryOpenEncoder = [&](const AVCodec* candidate) -> bool {
        if (!candidate) return false;
        AVCodecContext* ctx = avcodec_alloc_context3(candidate);
        if (!ctx) return false;

        ctx->codec_id = candidate->id;
        ctx->bit_rate = (width >= 1920) ? 7500000 : 4200000;
        ctx->width = width;
        ctx->height = height;
        ctx->time_base = AVRational{1, 30};
        ctx->framerate = AVRational{30, 1};
        ctx->gop_size = 30;
        ctx->max_b_frames = 0;
        ctx->pix_fmt = AV_PIX_FMT_YUV420P;

        if (m_pRecFmtCtx->oformat->flags & AVFMT_GLOBALHEADER) {
            ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }

        AVDictionary* opts = nullptr;
        const QByteArray name(candidate->name);
        if (name == "h264_videotoolbox") {
            av_dict_set(&opts, "allow_sw", "1", 0);
            av_dict_set(&opts, "realtime", "1", 0);
        } else if (name == "libx264") {
            av_dict_set(&opts, "preset", "ultrafast", 0);
            av_dict_set(&opts, "tune", "zerolatency", 0);
        }

        const int ret = avcodec_open2(ctx, candidate, &opts);
        av_dict_free(&opts);
        if (ret < 0) {
            avcodec_free_context(&ctx);
            return false;
        }
        m_pRecCodecCtx = ctx;
        return true;
    };

    if (!tryOpenEncoder(avcodec_find_encoder_by_name("h264_videotoolbox")) &&
        !tryOpenEncoder(avcodec_find_encoder_by_name("libx264")) &&
        !tryOpenEncoder(avcodec_find_encoder(AV_CODEC_ID_H264)) &&
        !tryOpenEncoder(avcodec_find_encoder(AV_CODEC_ID_MPEG4))) {
        stopNativeRecording();
        return false;
    }

    if (avcodec_parameters_from_context(m_pRecVideoStream->codecpar, m_pRecCodecCtx) < 0) {
        stopNativeRecording();
        return false;
    }

    m_pRecYuvFrame = av_frame_alloc();
    if (!m_pRecYuvFrame) {
        stopNativeRecording();
        return false;
    }
    m_pRecYuvFrame->format = m_pRecCodecCtx->pix_fmt;
    m_pRecYuvFrame->width = width;
    m_pRecYuvFrame->height = height;
    if (av_frame_get_buffer(m_pRecYuvFrame, 32) < 0) {
        stopNativeRecording();
        return false;
    }

    m_pRecSwsCtx = sws_getContext(
            width, height, AV_PIX_FMT_BGRA,
            width, height, AV_PIX_FMT_YUV420P,
            SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_pRecSwsCtx) {
        stopNativeRecording();
        return false;
    }

    if (!(m_pRecFmtCtx->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&m_pRecFmtCtx->pb, pathUtf8.constData(), AVIO_FLAG_WRITE) < 0) {
            stopNativeRecording();
            return false;
        }
    }

    if (avformat_write_header(m_pRecFmtCtx, nullptr) < 0) {
        stopNativeRecording();
        return false;
    }

    m_recFramePts = 0;
    return true;
}

void MasterVideoWidget::writeNativeRecordingFrame(const QImage& rgbaImage) {
    if (!m_pRecFmtCtx || !m_pRecCodecCtx || !m_pRecVideoStream || !m_pRecYuvFrame || !m_pRecSwsCtx) {
        return;
    }

    QImage img = rgbaImage;
    if (img.size() != QSize(m_pRecCodecCtx->width, m_pRecCodecCtx->height)) {
        img = img.scaled(m_pRecCodecCtx->width, m_pRecCodecCtx->height, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    if (img.format() != QImage::Format_RGB32 && img.format() != QImage::Format_ARGB32) {
        img = img.convertToFormat(QImage::Format_RGB32);
    }

    if (av_frame_make_writable(m_pRecYuvFrame) < 0) {
        return;
    }

    const uint8_t* srcSlice[1] = {img.constBits()};
    const int srcStride[1] = {static_cast<int>(img.bytesPerLine())};
    sws_scale(m_pRecSwsCtx, srcSlice, srcStride, 0, m_pRecCodecCtx->height,
            m_pRecYuvFrame->data, m_pRecYuvFrame->linesize);

    m_pRecYuvFrame->pts = m_recFramePts++;

    if (avcodec_send_frame(m_pRecCodecCtx, m_pRecYuvFrame) >= 0) {
        AVPacket* pkt = av_packet_alloc();
        if (pkt) {
            while (avcodec_receive_packet(m_pRecCodecCtx, pkt) == 0) {
                av_packet_rescale_ts(pkt, m_pRecCodecCtx->time_base, m_pRecVideoStream->time_base);
                pkt->stream_index = m_pRecVideoStream->index;
                av_interleaved_write_frame(m_pRecFmtCtx, pkt);
                av_packet_unref(pkt);
            }
            av_packet_free(&pkt);
        }
    }
}

void MasterVideoWidget::stopNativeRecording() {
    if (m_pRecFmtCtx && m_pRecCodecCtx && m_pRecVideoStream) {
        avcodec_send_frame(m_pRecCodecCtx, nullptr);
        AVPacket* pkt = av_packet_alloc();
        if (pkt) {
            while (avcodec_receive_packet(m_pRecCodecCtx, pkt) == 0) {
                av_packet_rescale_ts(pkt, m_pRecCodecCtx->time_base, m_pRecVideoStream->time_base);
                pkt->stream_index = m_pRecVideoStream->index;
                av_interleaved_write_frame(m_pRecFmtCtx, pkt);
                av_packet_unref(pkt);
            }
            av_packet_free(&pkt);
        }
        av_write_trailer(m_pRecFmtCtx);
    }

    if (m_pRecSwsCtx) {
        sws_freeContext(m_pRecSwsCtx);
        m_pRecSwsCtx = nullptr;
    }
    if (m_pRecYuvFrame) {
        av_frame_free(&m_pRecYuvFrame);
    }
    if (m_pRecCodecCtx) {
        avcodec_free_context(&m_pRecCodecCtx);
    }
    if (m_pRecFmtCtx) {
        if (!(m_pRecFmtCtx->oformat->flags & AVFMT_NOFILE) && m_pRecFmtCtx->pb) {
            avio_closep(&m_pRecFmtCtx->pb);
        }
        avformat_free_context(m_pRecFmtCtx);
        m_pRecFmtCtx = nullptr;
    }
    m_pRecVideoStream = nullptr;
}
// ============================================================================
// Quick Toolbars, Geometry, Pre-Rec Dialog & Camera Sources
// ============================================================================

void MasterVideoWidget::buildQuickToolbar() {
    const QString barStyle = QStringLiteral(
            "QWidget { background-color: rgba(16, 16, 22, 215); border: 1px solid #2D2D38; border-radius: 5px; }"
            "QPushButton { background-color: #23232E; color: #EAEAEF; border: 1px solid #383846; "
            "border-radius: 3px; font-size: 10px; font-weight: bold; padding: 3px 4px; }"
            "QPushButton:hover { background-color: #323242; border-color: #E85D04; }"
            "QPushButton:checked { background-color: #E85D04; color: #FFFFFF; border-color: #FF7B29; }");

    m_pLeftToolbar = new QWidget(this);
    m_pLeftToolbar->setStyleSheet(barStyle);
    auto* leftLayout = new QVBoxLayout(m_pLeftToolbar);
    leftLayout->setContentsMargins(4, 6, 4, 6);
    leftLayout->setSpacing(4);

    m_pBtnTransitionDropdown = new QPushButton(transitionModeLabel(m_transition), m_pLeftToolbar);
    m_pBtnTransitionDropdown->setToolTip(QStringLiteral("Left-click: Next Transition | Right-click: Select Mode"));
    connect(m_pBtnTransitionDropdown, &QPushButton::clicked, this, [this]() {
        int next = (static_cast<int>(m_transition) + 1) % 8;
        setTransitionMode(static_cast<TransitionMode>(next));
    });

    m_pBtnFadeNow = new QPushButton(QStringLiteral("FADE"), m_pLeftToolbar);
    m_pBtnFadeNow->setToolTip(QStringLiteral("Auto-Transition Crossfader"));
    connect(m_pBtnFadeNow, &QPushButton::clicked, this, &MasterVideoWidget::triggerAutoTransition);

    m_pBtnRandomTrans = new QPushButton(QStringLiteral("RND"), m_pLeftToolbar);
    m_pBtnRandomTrans->setCheckable(true);
    m_pBtnRandomTrans->setToolTip(QStringLiteral("Randomize Transition on Crossfader Edge / Auto-Fade"));
    connect(m_pBtnRandomTrans, &QPushButton::clicked, this, [this](bool checked) {
        m_randomTransition = checked;
        if (m_pRandomTransitionControl) {
            m_pRandomTransitionControl->setAndConfirm(checked ? 1.0 : 0.0);
        }
        syncToolbarStates();
    });

    m_pBtnProjector = new QPushButton(QStringLiteral("PROJ"), m_pLeftToolbar);
    m_pBtnProjector->setCheckable(true);
    m_pBtnProjector->setToolTip(QStringLiteral("Left-click: Toggle Projector | Right-click: Full-Screen Options"));
    connect(m_pBtnProjector, &QPushButton::clicked, this, &MasterVideoWidget::toggleProjectorWindow);

    m_pBtnRec = new QPushButton(QStringLiteral("REC"), m_pLeftToolbar);
    m_pBtnRec->setCheckable(true);
    m_pBtnRec->setToolTip(QStringLiteral("Left-click: Start/Stop Built-In MP4 Recording | Right-click: Quality & Folder"));
    connect(m_pBtnRec, &QPushButton::clicked, this, [this]() {
        if (!m_isRecording) {
            if (!showPreRecSetupDialog()) {
                syncToolbarStates();
                return;
            }
            QDir().mkpath(m_recSaveDir);
            const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"));
            const QString base = m_recFileName.isEmpty() ? QStringLiteral("PhoenixVJ_%1").arg(stamp) : m_recFileName;
            m_recordingOutputPath = QDir(m_recSaveDir).filePath(base + QStringLiteral(".mp4"));

            if (startNativeRecording(m_recordingOutputPath, m_recWidth, m_recHeight)) {
                m_isRecording = true;
                m_recStartMs = QDateTime::currentMSecsSinceEpoch();
            } else {
                QMessageBox::warning(this, tr("Recording Error"),
                        tr("Could not initialize built-in MP4 encoder for:\n%1").arg(m_recordingOutputPath));
            }
        } else {
            m_isRecording = false;
            stopNativeRecording();
            QMessageBox::information(this, tr("Recording Saved"),
                    tr("Saved recording to:\n%1").arg(m_recordingOutputPath));
        }
        syncToolbarStates();
        update();
    });

    leftLayout->addWidget(m_pBtnTransitionDropdown);
    leftLayout->addWidget(m_pBtnFadeNow);
    leftLayout->addWidget(m_pBtnRandomTrans);
    leftLayout->addStretch();
    leftLayout->addWidget(m_pBtnProjector);
    leftLayout->addWidget(m_pBtnRec);

    m_pRightToolbar = new QWidget(this);
    m_pRightToolbar->setStyleSheet(barStyle);
    auto* rightLayout = new QVBoxLayout(m_pRightToolbar);
    rightLayout->setContentsMargins(4, 6, 4, 6);
    rightLayout->setSpacing(4);

    m_pBtnCamDropdown = new QPushButton(QStringLiteral("CAM"), m_pRightToolbar);
    m_pBtnCamDropdown->setCheckable(true);
    m_pBtnCamDropdown->setToolTip(QStringLiteral("Left-click: Toggle USB Cam | Right-click: Camera Sources & PiP"));
    connect(m_pBtnCamDropdown, &QPushButton::clicked, this, [this]() {
        if (m_cameraSource > 0) {
            stopCameraDevice();
        } else {
            startUsbCamera(0);
        }
        syncToolbarStates();
    });

    m_pBtnLowerThird = new QPushButton(QStringLiteral("L3RD"), m_pRightToolbar);
    m_pBtnLowerThird->setCheckable(true);
    m_pBtnLowerThird->setToolTip(QStringLiteral("Left-click: Toggle Lower-Third | Right-click: Edit Text"));
    connect(m_pBtnLowerThird, &QPushButton::clicked, this, [this](bool checked) {
        m_lowerThirdEnabled = checked;
        if (m_pLowerThirdControl) m_pLowerThirdControl->set(checked ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });

    m_pBtnOverlay = new QPushButton(QStringLiteral("OVL"), m_pRightToolbar);
    m_pBtnOverlay->setCheckable(true);
    m_pBtnOverlay->setToolTip(QStringLiteral("Left-click: Toggle Border/Overlay | Right-click: Border Styles"));
    connect(m_pBtnOverlay, &QPushButton::clicked, this, [this](bool checked) {
        m_overlayEnabled = checked;
        if (m_pOverlayControl) m_pOverlayControl->set(checked ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });

    m_pBtnRgbSplash = new QPushButton(QStringLiteral("LED"), m_pRightToolbar);
    m_pBtnRgbSplash->setCheckable(true);
    m_pBtnRgbSplash->setToolTip(QStringLiteral("Left-click: Toggle LED Splash | Right-click: Edit Splash"));
    connect(m_pBtnRgbSplash, &QPushButton::clicked, this, [this](bool checked) {
        m_rgbSplashEnabled = checked;
        if (checked) {
            m_rgbSplashTriggerMs = QDateTime::currentMSecsSinceEpoch();
        }
        if (m_pRgbSplashControl) m_pRgbSplashControl->set(checked ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });

    m_pBtnOtaSocial = new QPushButton(QStringLiteral("OTA"), m_pRightToolbar);
    m_pBtnOtaSocial->setCheckable(true);
    m_pBtnOtaSocial->setToolTip(QStringLiteral("Left-click: Trigger Social Banner | Right-click: Profiles & Setup"));
    connect(m_pBtnOtaSocial, &QPushButton::clicked, this, [this]() {
        if (m_otaOverlay.socialVisible) {
            m_otaOverlay.socialVisible = false;
            syncToolbarStates();
            update();
        } else {
            triggerSocialOverlay(m_otaOverlay.activeSocialIndex);
        }
    });

    rightLayout->addWidget(m_pBtnCamDropdown);
    rightLayout->addWidget(m_pBtnLowerThird);
    rightLayout->addWidget(m_pBtnOverlay);
    rightLayout->addWidget(m_pBtnRgbSplash);
    rightLayout->addWidget(m_pBtnOtaSocial);
    rightLayout->addStretch();

    syncToolbarStates();
    updateToolbarGeometry();
}

void MasterVideoWidget::syncToolbarStates() {
    if (m_pBtnTransitionDropdown) {
        m_pBtnTransitionDropdown->setText(transitionModeLabel(m_transition));
    }
    if (m_pBtnRandomTrans) {
        QSignalBlocker b(m_pBtnRandomTrans);
        m_pBtnRandomTrans->setChecked(m_randomTransition);
    }
    if (m_pBtnProjector) {
        QSignalBlocker b(m_pBtnProjector);
        m_pBtnProjector->setChecked(m_pProjectorWindow && m_pProjectorWindow->isVisible());
    }
    if (m_pBtnRec) {
        QSignalBlocker b(m_pBtnRec);
        m_pBtnRec->setChecked(m_isRecording);
        if (!m_isRecording) {
            m_pBtnRec->setText(QStringLiteral("REC"));
        }
    }
    if (m_pBtnCamDropdown) {
        QSignalBlocker b(m_pBtnCamDropdown);
        m_pBtnCamDropdown->setChecked(m_cameraSource > 0);
        m_pBtnCamDropdown->setText(m_cameraSource == 3 ? QStringLiteral("WI-FI") : QStringLiteral("CAM"));
    }
    if (m_pBtnLowerThird) {
        QSignalBlocker b(m_pBtnLowerThird);
        m_pBtnLowerThird->setChecked(m_lowerThirdEnabled);
    }
    if (m_pBtnOverlay) {
        QSignalBlocker b(m_pBtnOverlay);
        m_pBtnOverlay->setChecked(m_overlayEnabled);
    }
    if (m_pBtnRgbSplash) {
        QSignalBlocker b(m_pBtnRgbSplash);
        m_pBtnRgbSplash->setChecked(m_rgbSplashEnabled);
    }
    if (m_pBtnOtaSocial) {
        QSignalBlocker b(m_pBtnOtaSocial);
        m_pBtnOtaSocial->setChecked(m_otaOverlay.socialVisible);
    }
}

void MasterVideoWidget::updateToolbarGeometry() {
    const int barW = 54;
    const int pad = 6;
    const int h = qMax(140, height() - pad * 2);
    if (m_pLeftToolbar) {
        m_pLeftToolbar->setGeometry(pad, pad, barW, h);
        m_pLeftToolbar->setVisible(m_toolbarPinned || underMouse());
        m_pLeftToolbar->raise();
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->setGeometry(width() - barW - pad, pad, barW, h);
        m_pRightToolbar->setVisible(m_toolbarPinned || underMouse());
        m_pRightToolbar->raise();
    }
}

void MasterVideoWidget::enterEvent(QEvent* event) {
    updateToolbarGeometry();
    QWidget::enterEvent(event);
}

void MasterVideoWidget::leaveEvent(QEvent* event) {
    updateToolbarGeometry();
    QWidget::leaveEvent(event);
}

void MasterVideoWidget::resizeEvent(QResizeEvent* event) {
    updateToolbarGeometry();
    QWidget::resizeEvent(event);
}

bool MasterVideoWidget::showPreRecSetupDialog() {
    if (m_recSaveDir.isEmpty()) {
        m_recSaveDir = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("PhoenixVJ — Recording Setup"));
    auto* form = new QFormLayout(&dlg);

    auto* nameEdit = new QLineEdit(
            QStringLiteral("PhoenixVJ_%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss"))),
            &dlg);
    form->addRow(tr("File Name:"), nameEdit);

    auto* resCombo = new QComboBox(&dlg);
    resCombo->addItem(QStringLiteral("1280x720 (HD)"), 720);
    resCombo->addItem(QStringLiteral("1920x1080 (Full HD)"), 1080);
    resCombo->setCurrentIndex(m_recWidth == 1920 ? 1 : 0);
    form->addRow(tr("Resolution:"), resCombo);

    auto* dirRow = new QHBoxLayout();
    auto* dirEdit = new QLineEdit(m_recSaveDir, &dlg);
    auto* browseBtn = new QPushButton(tr("Browse..."), &dlg);
    connect(browseBtn, &QPushButton::clicked, &dlg, [&]() {
        QString d = QFileDialog::getExistingDirectory(&dlg, tr("Select Output Folder"), dirEdit->text());
        if (!d.isEmpty()) dirEdit->setText(d);
    });
    dirRow->addWidget(dirEdit);
    dirRow->addWidget(browseBtn);
    form->addRow(tr("Save Folder:"), dirRow);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }

    m_recFileName = nameEdit->text().trimmed();
    m_recSaveDir = dirEdit->text().trimmed();
    if (resCombo->currentData().toInt() == 1080) {
        m_recWidth = 1920;
        m_recHeight = 1080;
    } else {
        m_recWidth = 1280;
        m_recHeight = 720;
    }
    return true;
}

void MasterVideoWidget::startUsbCamera(int deviceIndex) {
    stopCameraDevice();
    m_cameraSource = deviceIndex + 1;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->setAndConfirm(static_cast<double>(m_cameraSource));
    }

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
    if (cameras.isEmpty()) {
        m_cameraSource = 0;
        return;
    }
    const int idx = qBound(0, deviceIndex, cameras.size() - 1);
    m_pUsbCamera = new QCamera(cameras[idx], this);

    auto* surface = new CameraFrameSurface([this](const QImage& frame) {
        QMutexLocker locker(&m_cameraMutex);
        m_latestCameraFrame = frame;
    }, m_pUsbCamera);
    m_pUsbCamera->setViewfinder(surface);

    QCameraViewfinderSettings bestSettings;
    int bestDiff = 999999;
    bool bestIsRgb = false;
    const QList<QCameraViewfinderSettings> supported = m_pUsbCamera->supportedViewfinderSettings();
    for (const auto& s : supported) {
        const QSize res = s.resolution();
        if (res.isEmpty()) {
            continue;
        }
        const int diff = std::abs(res.width() - 640);
        const bool isRgb = (s.pixelFormat() == QVideoFrame::Format_ARGB32 ||
                s.pixelFormat() == QVideoFrame::Format_RGB32 ||
                s.pixelFormat() == QVideoFrame::Format_BGRA32);
        if (diff < bestDiff || (diff == bestDiff && isRgb && !bestIsRgb)) {
            bestDiff = diff;
            bestIsRgb = isRgb;
            bestSettings = s;
        }
    }
    if (!bestSettings.resolution().isEmpty()) {
        m_pUsbCamera->setViewfinderSettings(bestSettings);
    }

    m_pUsbCamera->start();
#endif
}

void MasterVideoWidget::startWifiCamera(const QString& streamUrl) {
    stopCameraDevice();
    m_wifiCamUrl = streamUrl;
    m_wifiCamError.clear();
    m_cameraSource = 3;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->setAndConfirm(3.0);
    }

    if (!m_pNetManager) {
        m_pNetManager = new QNetworkAccessManager(this);
    }
    m_mjpegBuffer.clear();

    QUrl url = QUrl::fromUserInput(streamUrl);
    if (url.path().isEmpty() || url.path() == QStringLiteral("/")) {
        url.setPath(QStringLiteral("/video"));
    }

    QNetworkRequest req{url};
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_13_6)");
    req.setRawHeader("Accept", "multipart/x-mixed-replace, image/jpeg, */*");
    req.setRawHeader("Connection", "keep-alive");

    m_pWifiCamReply = m_pNetManager->get(req);
    m_pWifiCamReply->setReadBufferSize(512 * 1024);

    connect(m_pWifiCamReply, QOverload<QNetworkReply::NetworkError>::of(&QNetworkReply::error),
            this, [this](QNetworkReply::NetworkError) {
                if (!m_pWifiCamReply) return;
                const int status = m_pWifiCamReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const QString errStr = m_pWifiCamReply->errorString();
                if (status == 403) {
                    m_wifiCamError = QStringLiteral("%1 (Check app Password/Auth or try :8080/video)").arg(errStr);
                } else {
                    m_wifiCamError = errStr;
                }
            });

    connect(m_pWifiCamReply, &QNetworkReply::readyRead, this, [this]() {
        if (!m_pWifiCamReply) {
            return;
        }
        m_mjpegBuffer.append(m_pWifiCamReply->readAll());

        const QByteArray soiMarker("\xFF\xD8", 2);
        const QByteArray eoiMarker("\xFF\xD9", 2);

        QByteArray latestJpeg;
        while (true) {
            int soi = m_mjpegBuffer.indexOf(soiMarker);
            if (soi < 0) {
                m_mjpegBuffer.clear();
                break;
            }
            int eoi = m_mjpegBuffer.indexOf(eoiMarker, soi + 2);
            if (eoi < 0) {
                if (soi > 0) {
                    m_mjpegBuffer.remove(0, soi);
                }
                break;
            }
            latestJpeg = m_mjpegBuffer.mid(soi, (eoi + 2) - soi);
            m_mjpegBuffer.remove(0, eoi + 2);
        }

        if (!latestJpeg.isEmpty()) {
            QImage frame;
            if (frame.loadFromData(latestJpeg, "JPEG")) {
                QMutexLocker locker(&m_cameraMutex);
                m_latestCameraFrame = frame;
                m_wifiCamError.clear();
            }
        }

        if (m_mjpegBuffer.size() > 1024 * 1024) {
            int keepFrom = m_mjpegBuffer.lastIndexOf(soiMarker);
            if (keepFrom > 0) {
                m_mjpegBuffer.remove(0, keepFrom);
            } else {
                m_mjpegBuffer.clear();
            }
        }
    });
}

void MasterVideoWidget::stopCameraDevice() {
    m_cameraSource = 0;
    m_wifiCamError.clear();
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->setAndConfirm(0.0);
    }
    if (m_pUsbCaptureTimer) {
        m_pUsbCaptureTimer->stop();
        delete m_pUsbCaptureTimer;
        m_pUsbCaptureTimer = nullptr;
    }
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    if (m_pUsbImageCapture) {
        delete m_pUsbImageCapture;
        m_pUsbImageCapture = nullptr;
    }
#endif
    if (m_pUsbCamera) {
        m_pUsbCamera->stop();
        delete m_pUsbCamera;
        m_pUsbCamera = nullptr;
    }
    if (m_pWifiCamReply) {
        m_pWifiCamReply->abort();
        m_pWifiCamReply->deleteLater();
        m_pWifiCamReply = nullptr;
    }
    m_mjpegBuffer.clear();
    {
        QMutexLocker locker(&m_cameraMutex);
        m_latestCameraFrame = QImage();
    }
}

void MasterVideoWidget::setupUniqueButtonContextMenus() {
    auto bindRightClick = [](QWidget* btn, std::function<void(const QPoint&)> handler) {
        if (!btn) {
            return;
        }
        btn->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::disconnect(btn, &QWidget::customContextMenuRequested, nullptr, nullptr);
        QObject::connect(btn, &QWidget::customContextMenuRequested, btn, [btn, handler](const QPoint& pos) {
            handler(btn->mapToGlobal(pos));
        });
    };

    const QString menuStyle = QStringLiteral(
            "QMenu { background-color: #16161D; color: #EAEAEF; border: 1px solid #3C3C48; font-size: 11px; }"
            "QMenu::item { padding: 5px 14px; }"
            "QMenu::item:selected { background-color: #E85D04; color: #FFFFFF; }");

    bindRightClick(m_pBtnTransitionDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        const QStringList modes = {
                QStringLiteral("Mix"), QStringLiteral("Wipe Horizontal"), QStringLiteral("Wipe Vertical"),
                QStringLiteral("Cut"), QStringLiteral("Zoom"), QStringLiteral("Luma Fade"),
                QStringLiteral("Slide Push"), QStringLiteral("RGB Glitch")};
        for (int i = 0; i < modes.size(); ++i) {
            QAction* act = menu.addAction(modes[i]);
            act->setCheckable(true);
            act->setChecked(static_cast<int>(m_transition) == i);
            connect(act, &QAction::triggered, this, [this, i]() {
                setTransitionMode(static_cast<TransitionMode>(i));
                syncToolbarStates();
            });
        }
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnProjector, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* toggleAct = menu.addAction(
                (m_pProjectorWindow && m_pProjectorWindow->isVisible())
                        ? QStringLiteral("Close Projector Window")
                        : QStringLiteral("Open Projector Window"));
        connect(toggleAct, &QAction::triggered, this, &MasterVideoWidget::toggleProjectorWindow);

        const QList<QScreen*> screens = QGuiApplication::screens();
        if (screens.size() > 1) {
            menu.addSeparator();
            for (int i = 0; i < screens.size(); ++i) {
                QAction* scrAct = menu.addAction(
                        QStringLiteral("Full Screen on Display %1 (%2x%3)")
                                .arg(i + 1)
                                .arg(screens[i]->size().width())
                                .arg(screens[i]->size().height()));
                connect(scrAct, &QAction::triggered, this, [this, screens, i]() {
                    if (!m_pProjectorWindow || !m_pProjectorWindow->isVisible()) {
                        toggleProjectorWindow();
                    }
                    if (m_pProjectorWindow) {
                        m_pProjectorWindow->setGeometry(screens[i]->geometry());
                        m_pProjectorWindow->showFullScreen();
                    }
                });
            }
        }
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRec, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);

        QAction* setupAct = menu.addAction(QStringLiteral("Recording Setup (Resolution & Folder)..."));
        connect(setupAct, &QAction::triggered, this, [this]() {
            showPreRecSetupDialog();
        });

        menu.addSeparator();
        QAction* hdAct = menu.addAction(QStringLiteral("720p HD (1280x720)"));
        hdAct->setCheckable(true);
        hdAct->setChecked(m_recWidth == 1280);
        connect(hdAct, &QAction::triggered, this, [this]() {
            m_recWidth = 1280;
            m_recHeight = 720;
        });

        QAction* fhdAct = menu.addAction(QStringLiteral("1080p Full HD (1920x1080)"));
        fhdAct->setCheckable(true);
        fhdAct->setChecked(m_recWidth == 1920);
        connect(fhdAct, &QAction::triggered, this, [this]() {
            m_recWidth = 1920;
            m_recHeight = 1080;
        });

        if (!m_recSaveDir.isEmpty()) {
            menu.addSeparator();
            QAction* openDirAct = menu.addAction(QStringLiteral("Open Recordings Folder"));
            connect(openDirAct, &QAction::triggered, this, [this]() {
                QDesktopServices::openUrl(QUrl::fromLocalFile(m_recSaveDir));
            });
        }
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnCamDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
        for (int i = 0; i < cameras.size(); ++i) {
            QAction* camAct = menu.addAction(QStringLiteral("USB Cam %1: %2").arg(i + 1).arg(cameras[i].description()));
            camAct->setCheckable(true);
            camAct->setChecked(m_cameraSource == i + 1);
            connect(camAct, &QAction::triggered, this, [this, i]() {
                startUsbCamera(i);
                syncToolbarStates();
            });
        }
#endif
        QAction* wifiAct = menu.addAction(QStringLiteral("Wi-Fi / IP Camera (MJPEG URL)..."));
        wifiAct->setCheckable(true);
        wifiAct->setChecked(m_cameraSource == 3);
        connect(wifiAct, &QAction::triggered, this, [this]() {
            bool ok = false;
            const QString defaultUrl = m_wifiCamUrl.isEmpty() ? QStringLiteral("http://192.168.1") : m_wifiCamUrl;
            const QString url = QInputDialog::getText(
                    this, tr("Wi-Fi / IP Camera"), tr("Enter MJPEG Stream URL:"), QLineEdit::Normal, defaultUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                startWifiCamera(url.trimmed());
                syncToolbarStates();
            }
        });

        menu.addSeparator();
        QAction* pipAct = menu.addAction(QStringLiteral("Picture-in-Picture (PiP) Mode"));
        pipAct->setCheckable(true);
        pipAct->setChecked(m_cameraPipMode);
        connect(pipAct, &QAction::triggered, this, [this](bool checked) {
            m_cameraPipMode = checked;
            update();
        });

        if (m_cameraSource > 0) {
            menu.addSeparator();
            QAction* stopAct = menu.addAction(QStringLiteral("Turn Off Camera"));
            connect(stopAct, &QAction::triggered, this, [this]() {
                stopCameraDevice();
                syncToolbarStates();
                update();
            });
        }
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnLowerThird, [this](const QPoint&) {
        openOverlayManagerDialog();
    });

    bindRightClick(m_pBtnOverlay, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        const QStringList styles = {
                QStringLiteral("Pulsing RGB Border"),
                QStringLiteral("CRT Scanlines"),
                QStringLiteral("Floating Custom Text"),
                QStringLiteral("Flaming Fire Border"),
                QStringLiteral("High-Contrast Glow Border")};
        for (int i = 0; i < styles.size(); ++i) {
            QAction* act = menu.addAction(styles[i]);
            act->setCheckable(true);
            act->setChecked(m_overlayEnabled && m_overlayStyle == i);
            connect(act, &QAction::triggered, this, [this, i]() {
                m_overlayStyle = i;
                m_overlayEnabled = true;
                if (m_pOverlayControl) m_pOverlayControl->set(1.0);
                syncToolbarStates();
                update();
            });
        }
        menu.addSeparator();
        QAction* mgrAct = menu.addAction(QStringLiteral("Overlay & Text Manager..."));
        connect(mgrAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRgbSplash, [this](const QPoint&) {
        openOverlayManagerDialog();
    });

    bindRightClick(m_pBtnOtaSocial, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        if (m_otaOverlay.profiles.isEmpty()) {
            initDefaultSocialProfiles();
        }
        for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
            QAction* act = menu.addAction(
                    QStringLiteral("Trigger: %1 (%2)")
                            .arg(m_otaOverlay.profiles[i].displayName, m_otaOverlay.profiles[i].handle));
            connect(act, &QAction::triggered, this, [this, i]() {
                triggerSocialOverlay(i);
            });
        }
        menu.addSeparator();
        QAction* mgrAct = menu.addAction(QStringLiteral("OTA Social & Watermark Setup..."));
        connect(mgrAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });
}
// ============================================================================
// Unified Overlay, Text & Watermark Manager Dialog
// ============================================================================

void MasterVideoWidget::openOverlayManagerDialog() {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("PhoenixVJ — Unified Overlay, Text & Watermark Manager"));
    dlg.setMinimumWidth(490);

    auto* mainLayout = new QVBoxLayout(&dlg);
    auto* tabs = new QTabWidget(&dlg);

    // ========================================================================
    // TAB 1: OTA Social & Watermark
    // ========================================================================
    auto* otaTab = new QWidget(tabs);
    auto* otaLayout = new QVBoxLayout(otaTab);

    auto* socialGroup = new QGroupBox(tr("Social Lower-Third"), otaTab);
    auto* socialForm = new QFormLayout(socialGroup);

    auto* visibleCheck = new QCheckBox(tr("Show Social Lower-Third"), socialGroup);
    visibleCheck->setChecked(m_otaOverlay.socialVisible);
    socialForm->addRow(visibleCheck);

    auto* promoLoopCheck = new QCheckBox(tr("Auto-Cycle All Profiles (Promo Loop)"), socialGroup);
    promoLoopCheck->setChecked(m_otaOverlay.promoLoopActive);
    socialForm->addRow(promoLoopCheck);

    auto* profileCombo = new QComboBox(socialGroup);
    for (const auto& prof : m_otaOverlay.profiles) {
        profileCombo->addItem(prof.displayName);
    }
    const int initialIdx = qBound(0, m_otaOverlay.activeSocialIndex, m_otaOverlay.profiles.size() - 1);
    profileCombo->setCurrentIndex(initialIdx);
    socialForm->addRow(tr("Platform:"), profileCombo);

    auto* handleEdit = new QLineEdit(socialGroup);
    auto* subtitleEdit = new QLineEdit(socialGroup);
    auto* colorBtn = new QPushButton(tr("Pick Brand Color"), socialGroup);
    QColor currentBrandColor = m_otaOverlay.profiles[initialIdx].brandColor;

    auto updateColorButtonStyle = [&](const QColor& c) {
        colorBtn->setStyleSheet(
                QStringLiteral("background-color: %1; color: %2; font-weight: bold; padding: 4px 8px;")
                        .arg(c.name(), c.lightness() > 128 ? QStringLiteral("#000000") : QStringLiteral("#ffffff")));
    };

    auto loadProfileFields = [&](int idx) {
        if (idx < 0 || idx >= m_otaOverlay.profiles.size()) return;
        handleEdit->setText(m_otaOverlay.profiles[idx].handle);
        subtitleEdit->setText(m_otaOverlay.profiles[idx].subtitle);
        currentBrandColor = m_otaOverlay.profiles[idx].brandColor;
        updateColorButtonStyle(currentBrandColor);
    };

    int trackedIdx = initialIdx;
    auto saveCurrentProfileFields = [&]() {
        if (trackedIdx >= 0 && trackedIdx < m_otaOverlay.profiles.size()) {
            m_otaOverlay.profiles[trackedIdx].handle = formatSocialHandle(
                    m_otaOverlay.profiles[trackedIdx].id, handleEdit->text().trimmed());
            m_otaOverlay.profiles[trackedIdx].subtitle = subtitleEdit->text().trimmed();
            m_otaOverlay.profiles[trackedIdx].brandColor = currentBrandColor;
        }
    };

    loadProfileFields(initialIdx);

    connect(profileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), &dlg, [&](int newIdx) {
        saveCurrentProfileFields();
        trackedIdx = newIdx;
        loadProfileFields(newIdx);
    });

    connect(colorBtn, &QPushButton::clicked, &dlg, [&]() {
        const QColor chosen = QColorDialog::getColor(currentBrandColor, &dlg, tr("Select Platform Color"));
        if (chosen.isValid()) {
            currentBrandColor = chosen;
            updateColorButtonStyle(currentBrandColor);
        }
    });

    socialForm->addRow(tr("Handle / URL:"), handleEdit);
    socialForm->addRow(tr("Subtitle:"), subtitleEdit);
    socialForm->addRow(tr("Accent Color:"), colorBtn);

    auto* animRow = new QHBoxLayout();
    auto* animCombo = new QComboBox(socialGroup);
    animCombo->addItem(tr("Slide Left"), static_cast<int>(OverlayAnim::SlideLeft));
    animCombo->addItem(tr("Slide Up"), static_cast<int>(OverlayAnim::SlideUp));
    animCombo->addItem(tr("Fade"), static_cast<int>(OverlayAnim::Fade));
    animCombo->addItem(tr("RGB Pulse"), static_cast<int>(OverlayAnim::RgbPulse));
    animCombo->addItem(tr("Random Each Trigger"), static_cast<int>(OverlayAnim::RandomEachTrigger));
    animCombo->addItem(tr("Beat Sync (1 Beat)"), static_cast<int>(OverlayAnim::BeatSync1));
    animCombo->addItem(tr("Beat Sync (4 Beats)"), static_cast<int>(OverlayAnim::BeatSync4));
    const int animIdx = animCombo->findData(static_cast<int>(m_otaOverlay.animMode));
    if (animIdx >= 0) animCombo->setCurrentIndex(animIdx);

    auto* speedSpin = new QSpinBox(socialGroup);
    speedSpin->setRange(2, 120);
    speedSpin->setSuffix(tr(" sec"));
    speedSpin->setToolTip(tr("Promo Loop Cycle Interval (seconds)"));
    speedSpin->setValue(qBound(2, m_otaOverlay.cycleIntervalSec, 120));

    animRow->addWidget(animCombo, 2);
    animRow->addWidget(speedSpin, 1);
    socialForm->addRow(tr("Behavior & Timer:"), animRow);

    auto* randomColorCheck = new QCheckBox(tr("Randomize Vibrant Color on Trigger"), socialGroup);
    randomColorCheck->setChecked(m_otaOverlay.randomColorMode);
    socialForm->addRow(randomColorCheck);

    auto* fontCombo = new QFontComboBox(socialGroup);
    fontCombo->setCurrentFont(QFont(m_otaOverlay.fontFamily));
    socialForm->addRow(tr("Font Family:"), fontCombo);

    auto* fontSizeSpin = new QSpinBox(socialGroup);
    fontSizeSpin->setRange(12, 96);
    fontSizeSpin->setValue(m_otaOverlay.fontSize);
    socialForm->addRow(tr("Font Size:"), fontSizeSpin);

    auto* socialScaleSpin = new QDoubleSpinBox(socialGroup);
    socialScaleSpin->setRange(0.4, 3.0);
    socialScaleSpin->setSingleStep(0.1);
    socialScaleSpin->setValue(static_cast<double>(m_otaOverlay.socialScale));
    socialForm->addRow(tr("Social Scale:"), socialScaleSpin);

    auto* triggerNowBtn = new QPushButton(tr("Trigger Animation Now"), socialGroup);
    socialForm->addRow(triggerNowBtn);
    otaLayout->addWidget(socialGroup);

    auto* logoGroup = new QGroupBox(tr("Corner Logo / Watermark"), otaTab);
    auto* logoForm = new QFormLayout(logoGroup);

    auto* logoVisibleCheck = new QCheckBox(tr("Show Watermark Logo"), logoGroup);
    logoVisibleCheck->setChecked(m_otaOverlay.logoVisible);
    logoForm->addRow(logoVisibleCheck);

    auto* logoPathLayout = new QHBoxLayout();
    auto* logoPathEdit = new QLineEdit(m_otaOverlay.logoPath, logoGroup);
    logoPathEdit->setReadOnly(true);
    auto* browseLogoBtn = new QPushButton(tr("Browse..."), logoGroup);
    auto* clearLogoBtn = new QPushButton(tr("Clear"), logoGroup);
    logoPathLayout->addWidget(logoPathEdit);
    logoPathLayout->addWidget(browseLogoBtn);
    logoPathLayout->addWidget(clearLogoBtn);
    logoForm->addRow(tr("Image File:"), logoPathLayout);

    auto* logoScaleSpin = new QDoubleSpinBox(logoGroup);
    logoScaleSpin->setRange(0.2, 4.0);
    logoScaleSpin->setSingleStep(0.1);
    logoScaleSpin->setValue(static_cast<double>(m_otaOverlay.logoScale));
    logoForm->addRow(tr("Logo Scale:"), logoScaleSpin);

    connect(browseLogoBtn, &QPushButton::clicked, &dlg, [&]() {
        const QString file = QFileDialog::getOpenFileName(
                &dlg, tr("Select Watermark Image"), m_otaOverlay.logoPath,
                tr("Images (*.png *.jpg *.jpeg *.webp *.svg)"));
        if (!file.isEmpty()) {
            QImage loaded(file);
            if (!loaded.isNull()) {
                logoPathEdit->setText(file);
                m_otaOverlay.logoPath = file;
                m_otaOverlay.logoImage = loaded;
                logoVisibleCheck->setChecked(true);
            }
        }
    });

    connect(clearLogoBtn, &QPushButton::clicked, &dlg, [&]() {
        logoPathEdit->clear();
        m_otaOverlay.logoPath.clear();
        m_otaOverlay.logoImage = QImage();
        logoVisibleCheck->setChecked(false);
    });

    otaLayout->addWidget(logoGroup);
    tabs->addTab(otaTab, tr("OTA Social & Logo"));

    // ========================================================================
    // TAB 2: Main Lower-Third (L3RD)
    // ========================================================================
    auto* l3Tab = new QWidget(tabs);
    auto* l3Form = new QFormLayout(l3Tab);

    auto* l3EnableCheck = new QCheckBox(tr("Enable Lower-Third Banner"), l3Tab);
    l3EnableCheck->setChecked(m_lowerThirdEnabled);
    l3Form->addRow(l3EnableCheck);

    auto* l3TitleEdit = new QLineEdit(m_lowerThirdTitle, l3Tab);
    l3Form->addRow(tr("Headline:"), l3TitleEdit);

    auto* l3SubEdit = new QLineEdit(m_lowerThirdSubtitle, l3Tab);
    l3Form->addRow(tr("Subtitle:"), l3SubEdit);

    auto* l3StyleCombo = new QComboBox(l3Tab);
    l3StyleCombo->addItems({tr("Gradient Bar"), tr("Rounded Pill"), tr("Minimal Accent"), tr("Neon RGB Frame")});
    l3StyleCombo->setCurrentIndex(qBound(0, m_lowerThirdStyle, 3));
    l3Form->addRow(tr("Banner Style:"), l3StyleCombo);

    auto* l3FontCombo = new QFontComboBox(l3Tab);
    l3FontCombo->setCurrentFont(QFont(m_lowerThirdFontFamily));
    l3Form->addRow(tr("Font Family:"), l3FontCombo);

    auto* l3ScaleSpin = new QDoubleSpinBox(l3Tab);
    l3ScaleSpin->setRange(0.4, 2.5);
    l3ScaleSpin->setSingleStep(0.1);
    l3ScaleSpin->setValue(m_lowerThirdScale);
    l3Form->addRow(tr("Scale:"), l3ScaleSpin);

    QColor l3Color = m_lowerThirdAccentColor;
    auto* l3ColorBtn = new QPushButton(tr("Pick Accent Color"), l3Tab);
    l3ColorBtn->setStyleSheet(QStringLiteral("background-color: %1; color: #ffffff; font-weight: bold;").arg(l3Color.name()));
    connect(l3ColorBtn, &QPushButton::clicked, &dlg, [&]() {
        QColor c = QColorDialog::getColor(l3Color, &dlg, tr("Lower-Third Accent Color"));
        if (c.isValid()) {
            l3Color = c;
