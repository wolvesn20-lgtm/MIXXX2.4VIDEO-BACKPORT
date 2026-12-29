#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QDesktopWidget>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QProcess>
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
#include <QWindow>
#include <QtGlobal>
#include <cmath>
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
    setWindowTitle(QStringLiteral("PhoenixVJ — Master Projector Output"));
    setAttribute(Qt::WA_OpaquePaintEvent);
    resize(1280, 720);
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

void ProjectorWindow::toggleFullScreen() {
    if (!m_isCustomFullScreen) {
        m_savedGeometry = geometry();
        QScreen* scr = windowHandle() ? windowHandle()->screen() : QGuiApplication::primaryScreen();
        const QRect screenGeom = scr ? scr->geometry() : QApplication::desktop()->screenGeometry(this);
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        setGeometry(screenGeom);
        show();
        raise();
        activateWindow();
        m_isCustomFullScreen = true;
    } else {
        setWindowFlags(Qt::Window);
        if (m_savedGeometry.isValid()) {
            setGeometry(m_savedGeometry);
        } else {
            resize(1280, 720);
        }
        show();
        raise();
        activateWindow();
        m_isCustomFullScreen = false;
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
// MasterVideoWidget Constructor & Destructor
// ============================================================================

MasterVideoWidget::MasterVideoWidget(QWidget* parent)
        : QWidget(parent) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setMouseTracking(true);
    setToolTip(QStringLiteral("Double-click: Pop out Projector | Right-click: Options | Drag overlays to move"));

    m_pCrossfader = new ControlProxy(ConfigKey("[Master]", "crossfader"), this);
    m_pVol1 = new ControlProxy(ConfigKey("[Channel1]", "volume"), this);
    m_pVol2 = new ControlProxy(ConfigKey("[Channel2]", "volume"), this);
    m_pPlay1 = new ControlProxy(ConfigKey("[Channel1]", "play"), this);
    m_pPlay2 = new ControlProxy(ConfigKey("[Channel2]", "play"), this);
    m_pBeatActive1 = new ControlProxy(ConfigKey("[Channel1]", "beat_active"), this);
    m_pBeatActive2 = new ControlProxy(ConfigKey("[Channel2]", "beat_active"), this);

    m_pTransitionControl = new ControlObject(ConfigKey("[Video]", "transition_mode"));
    m_pUpfaderPreviewControl = new ControlObject(ConfigKey("[Video]", "upfader_preview"));
    m_pCueTransitionControl = new ControlObject(ConfigKey("[Video]", "cue_transition"));
    m_pAutoPlayControl = new ControlObject(ConfigKey("[Video]", "auto_play"));
    m_pRandomTransitionControl = new ControlObject(ConfigKey("[Video]", "random_transition"));
    m_pRandomSweepControl = new ControlObject(ConfigKey("[Video]", "random_sweep"));
    m_pBeatSyncControl = new ControlObject(ConfigKey("[Video]", "beat_sync"));
    m_pCameraSourceControl = new ControlObject(ConfigKey("[Video]", "camera_source"));
    m_pLowerThirdControl = new ControlObject(ConfigKey("[Video]", "lower_third"));
    m_pOverlayControl = new ControlObject(ConfigKey("[Video]", "overlay"));
    m_pRgbSplashControl = new ControlObject(ConfigKey("[Video]", "rgb_splash"));

    m_pAutoPlayControl->set(m_autoPlayEnabled ? 1.0 : 0.0);

    m_pTransitionControl->connectValueChangeRequest(this, [this](double v) {
        int idx = qBound(0, static_cast<int>(v), 7);
        m_transition = static_cast<TransitionMode>(idx);
        m_pTransitionControl->setAndConfirm(static_cast<double>(idx));
        syncToolbarStates();
        update();
    });
    m_pCueTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_cueTransition = (v > 0.5);
        m_pCueTransitionControl->setAndConfirm(m_cueTransition ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pAutoPlayControl->connectValueChangeRequest(this, [this](double v) {
        m_autoPlayEnabled = (v > 0.5);
        m_pAutoPlayControl->setAndConfirm(m_autoPlayEnabled ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pRandomTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_randomTransition = (v > 0.5);
        m_pRandomTransitionControl->setAndConfirm(m_randomTransition ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pRandomSweepControl->connectValueChangeRequest(this, [this](double v) {
        m_randomSweepTransition = (v > 0.5);
        m_pRandomSweepControl->setAndConfirm(m_randomSweepTransition ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pBeatSyncControl->connectValueChangeRequest(this, [this](double v) {
        m_beatSyncEnabled = (v > 0.5);
        m_pBeatSyncControl->setAndConfirm(m_beatSyncEnabled ? 1.0 : 0.0);
        syncToolbarStates();
    });
    m_pCameraSourceControl->connectValueChangeRequest(this, [this](double v) {
        int src = static_cast<int>(v);
        m_pCameraSourceControl->setAndConfirm(static_cast<double>(src));
        if (src == m_cameraSource) {
            return;
        }
        if (src <= 0) {
            stopCameraDevice();
        } else if (src == 1 || src == 2) {
            startUsbCamera(src - 1);
        } else if (src == 3) {
            startWifiCamera(m_wifiCamUrl);
        }
        syncToolbarStates();
    });
    m_pLowerThirdControl->connectValueChangeRequest(this, [this](double v) {
        m_lowerThirdEnabled = (v > 0.5);
        m_pLowerThirdControl->setAndConfirm(m_lowerThirdEnabled ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });
    m_pOverlayControl->connectValueChangeRequest(this, [this](double v) {
        m_overlayEnabled = (v > 0.5);
        m_pOverlayControl->setAndConfirm(m_overlayEnabled ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });
    m_pRgbSplashControl->connectValueChangeRequest(this, [this](double v) {
        m_rgbSplashEnabled = (v > 0.5);
        if (m_rgbSplashEnabled) {
            m_rgbSplashTriggerMs = QDateTime::currentMSecsSinceEpoch();
        }
        m_pRgbSplashControl->setAndConfirm(m_rgbSplashEnabled ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });

    m_pNetManager = new QNetworkAccessManager(this);

    m_pPromoLoopTimer = new QTimer(this);
    m_pPromoLoopTimer->setInterval(qMax(2, m_otaOverlay.cycleIntervalSec) * 1000);
    connect(m_pPromoLoopTimer, &QTimer::timeout, this, &MasterVideoWidget::onPromoLoopTimeout);

    loadOverlaySettings();
    m_pPromoLoopTimer->setInterval(qMax(2, m_otaOverlay.cycleIntervalSec) * 1000);
    buildQuickToolbar();
    setupUniqueButtonContextMenus();

    QTimer* renderTimer = new QTimer(this);
    connect(renderTimer, &QTimer::timeout, this, [this]() {
        if (m_autoFadeActive) {
            m_autoFadeProgress += 16.0 / qMax(100, m_fadeDurationMs);
            if (m_autoFadeProgress >= 1.0) {
                m_autoFadeProgress = 1.0;
                m_autoFadeActive = false;
            }
            double val = m_autoFadeStart + (m_autoFadeTarget - m_autoFadeStart) * m_autoFadeProgress;
            if (m_pCrossfader) {
                m_pCrossfader->set(val);
            }
        }

        if (m_pCrossfader) {
            double xfNorm = qBound(0.0, (m_pCrossfader->get() + 1.0) * 0.5, 1.0);
            bool atEdge = (xfNorm <= 0.02 || xfNorm >= 0.98);
            if (atEdge && !m_xfaderAtEdge && m_randomTransition) {
                int randMode = QRandomGenerator::global()->bounded(8);
                setTransitionMode(static_cast<TransitionMode>(randMode));
            }
            m_xfaderAtEdge = atEdge;
            m_prevXfaderNorm = xfNorm;
        }

        bool b1 = m_pBeatActive1 && m_pBeatActive1->get() > 0.5;
        bool b2 = m_pBeatActive2 && m_pBeatActive2->get() > 0.5;
        bool anyBeat = b1 || b2;
        if (anyBeat && !m_otaWasBeatActive) {
            if (m_beatSyncEnabled) {
                m_beatCounter++;
                if (m_beatCounter >= m_beatsPerTransition) {
                    m_beatCounter = 0;
                    triggerAutoTransition();
                }
            }
            if (m_otaOverlay.socialVisible &&
                (m_otaOverlay.animMode == OverlayAnim::BeatSync1 ||
                 m_otaOverlay.animMode == OverlayAnim::BeatSync4)) {
                m_otaBeatCounter++;
                int targetBeats = (m_otaOverlay.animMode == OverlayAnim::BeatSync4) ? 4 : 1;
                if (m_otaBeatCounter >= targetBeats) {
                    m_otaBeatCounter = 0;
                    if (m_otaOverlay.promoLoopActive) {
                        onPromoLoopTimeout();
                    } else {
                        triggerSocialOverlay(m_otaOverlay.activeSocialIndex);
                    }
                }
            }
        }
        m_otaWasBeatActive = anyBeat;

        if ((m_rgbSplashEnabled && m_rgbSplashAnimMode == 0) ||
            (m_overlayEnabled && m_overlayStyle == 0) ||
            (m_lowerThirdEnabled && m_lowerThirdStyle == 3) ||
            m_otaOverlay.latchedAnim == OverlayAnim::RgbPulse) {
            m_rgbPhase = (m_rgbPhase + 4) % 360;
        }

        if (m_isRecording && m_pBtnRec) {
            qint64 secs = (QDateTime::currentMSecsSinceEpoch() - m_recStartMs) / 1000;
            m_pBtnRec->setText(QStringLiteral("REC %1:%2")
                    .arg(secs / 60, 2, 10, QLatin1Char('0'))
                    .arg(secs % 60, 2, 10, QLatin1Char('0')));
        }

        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
    });
    renderTimer->start(16);
}

MasterVideoWidget::~MasterVideoWidget() {
    stopCameraDevice();
    stopNativeRecording();
    if (m_pFfmpegProcess) {
        if (m_pFfmpegProcess->state() == QProcess::Running) {
            m_pFfmpegProcess->closeWriteChannel();
            m_pFfmpegProcess->waitForFinished(1500);
            m_pFfmpegProcess->kill();
        }
        delete m_pFfmpegProcess;
        m_pFfmpegProcess = nullptr;
    }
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

bool MasterVideoWidget::startNativeRecording(const QString& outputPath, int width, int height) {
    stopNativeRecording();

    const QByteArray pathUtf8 = outputPath.toUtf8();
    if (avformat_alloc_output_context2(&m_pRecFmtCtx, nullptr, "mp4", pathUtf8.constData()) < 0 || !m_pRecFmtCtx) {
        return false;
    }

    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!codec) {
        codec = avcodec_find_encoder(AV_CODEC_ID_MPEG4);
    }
    if (!codec) {
        stopNativeRecording();
        return false;
    }

    m_pRecVideoStream = avformat_new_stream(m_pRecFmtCtx, nullptr);
    if (!m_pRecVideoStream) {
        stopNativeRecording();
        return false;
    }
    m_pRecVideoStream->id = 0;
    m_pRecVideoStream->time_base = AVRational{1, 30};

    m_pRecCodecCtx = avcodec_alloc_context3(codec);
    if (!m_pRecCodecCtx) {
        stopNativeRecording();
        return false;
    }

    m_pRecCodecCtx->codec_id = codec->id;
    m_pRecCodecCtx->bit_rate = (width >= 1920) ? 8000000 : 4500000;
    m_pRecCodecCtx->width = width;
    m_pRecCodecCtx->height = height;
    m_pRecCodecCtx->time_base = AVRational{1, 30};
    m_pRecCodecCtx->framerate = AVRational{30, 1};
    m_pRecCodecCtx->gop_size = 30;
    m_pRecCodecCtx->max_b_frames = 0;
    m_pRecCodecCtx->pix_fmt = AV_PIX_FMT_YUV420P;

    if (m_pRecFmtCtx->oformat->flags & AVFMT_GLOBALHEADER) {
        m_pRecCodecCtx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    }
    if (codec->id == AV_CODEC_ID_H264) {
        av_opt_set(m_pRecCodecCtx->priv_data, "preset", "ultrafast", 0);
        av_opt_set(m_pRecCodecCtx->priv_data, "tune", "zerolatency", 0);
    }

    if (avcodec_open2(m_pRecCodecCtx, codec, nullptr) < 0) {
        stopNativeRecording();
        return false;
    }

    if (avcodec_parameters_from_context(m_pRecVideoStream->codecpar, m_pRecCodecCtx) < 0) {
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

    m_pRecYuvFrame = av_frame_alloc();
    m_pRecYuvFrame->format = AV_PIX_FMT_YUV420P;
    m_pRecYuvFrame->width = width;
    m_pRecYuvFrame->height = height;
    if (av_frame_get_buffer(m_pRecYuvFrame, 32) < 0) {
        stopNativeRecording();
        return false;
    }

    m_pRecSwsCtx = sws_getContext(
            width, height, AV_PIX_FMT_BGRA,
            width, height, AV_PIX_FMT_YUV420P,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_pRecSwsCtx) {
        stopNativeRecording();
        return false;
    }

    m_recFramePts = 0;
    return true;
}

void MasterVideoWidget::writeNativeRecordingFrame(const QImage& rgbaImage) {
    if (!m_pRecFmtCtx || !m_pRecCodecCtx || !m_pRecYuvFrame || !m_pRecSwsCtx || rgbaImage.isNull()) {
        return;
    }

    QImage frame = rgbaImage;
    if (frame.width() != m_pRecCodecCtx->width || frame.height() != m_pRecCodecCtx->height) {
        frame = frame.scaled(m_pRecCodecCtx->width, m_pRecCodecCtx->height, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }
    if (frame.format() != QImage::Format_ARGB32 && frame.format() != QImage::Format_RGB32) {
        frame = frame.convertToFormat(QImage::Format_RGB32);
    }

    av_frame_make_writable(m_pRecYuvFrame);
    const uint8_t* srcSlice[1] = {frame.constBits()};
    int srcStride[1] = {static_cast<int>(frame.bytesPerLine())};
    sws_scale(m_pRecSwsCtx, srcSlice, srcStride, 0, m_pRecCodecCtx->height,
            m_pRecYuvFrame->data, m_pRecYuvFrame->linesize);

    m_pRecYuvFrame->pts = m_recFramePts++;

    if (avcodec_send_frame(m_pRecCodecCtx, m_pRecYuvFrame) >= 0) {
        AVPacket* pkt = av_packet_alloc();
        while (avcodec_receive_packet(m_pRecCodecCtx, pkt) == 0) {
            av_packet_rescale_ts(pkt, m_pRecCodecCtx->time_base, m_pRecVideoStream->time_base);
            pkt->stream_index = m_pRecVideoStream->index;
            av_interleaved_write_frame(m_pRecFmtCtx, pkt);
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
    }
}

void MasterVideoWidget::stopNativeRecording() {
    if (m_pRecCodecCtx && m_pRecFmtCtx) {
        avcodec_send_frame(m_pRecCodecCtx, nullptr);
        AVPacket* pkt = av_packet_alloc();
        while (avcodec_receive_packet(m_pRecCodecCtx, pkt) == 0) {
            av_packet_rescale_ts(pkt, m_pRecCodecCtx->time_base, m_pRecVideoStream->time_base);
            pkt->stream_index = m_pRecVideoStream->index;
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
        if (!candidate) {
            return false;
        }
        AVCodecContext* ctx = avcodec_alloc_context3(candidate);
        if (!ctx) {
            return false;
        }

        ctx->codec_id = candidate->id;
        ctx->bit_rate = (width >= 1920) ? 8000000 : 4500000;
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
        const QByteArray codecName(candidate->name);
        if (codecName == "h264_videotoolbox") {
            av_dict_set(&opts, "allow_sw", "1", 0);
            av_dict_set(&opts, "realtime", "1", 0);
        } else if (codecName == "libx264") {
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

    // Try VideoToolbox (with allow_sw=1), then libx264, then generic H.264/MPEG-4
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

    m_pRecYuvFrame = av_frame_alloc();
    if (!m_pRecYuvFrame) {
        stopNativeRecording();
        return false;
    }
    m_pRecYuvFrame->format = AV_PIX_FMT_YUV420P;
    m_pRecYuvFrame->width = width;
    m_pRecYuvFrame->height = height;
    if (av_frame_get_buffer(m_pRecYuvFrame, 32) < 0) {
        stopNativeRecording();
        return false;
    }

    m_pRecSwsCtx = sws_getContext(
            width, height, AV_PIX_FMT_BGRA,
            width, height, AV_PIX_FMT_YUV420P,
            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!m_pRecSwsCtx) {
        stopNativeRecording();
        return false;
    }

    m_recFramePts = 0;
    return true;
}

void MasterVideoWidget::writeNativeRecordingFrame(const QImage& rgbaImage) {
    if (!m_pRecFmtCtx || !m_pRecCodecCtx || !m_pRecVideoStream || !m_pRecYuvFrame || !m_pRecSwsCtx || rgbaImage.isNull()) {
        return;
    }

    QImage frame = rgbaImage;
    if (frame.width() != m_pRecCodecCtx->width || frame.height() != m_pRecCodecCtx->height) {
        frame = frame.scaled(m_pRecCodecCtx->width, m_pRecCodecCtx->height, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }
    if (frame.format() != QImage::Format_ARGB32 && frame.format() != QImage::Format_RGB32) {
        frame = frame.convertToFormat(QImage::Format_RGB32);
    }

    if (av_frame_make_writable(m_pRecYuvFrame) < 0) {
        return;
    }
    const uint8_t* srcSlice[1] = {frame.constBits()};
    int srcStride[1] = {static_cast<int>(frame.bytesPerLine())};
    sws_scale(m_pRecSwsCtx, srcSlice, srcStride, 0, m_pRecCodecCtx->height,
            m_pRecYuvFrame->data, m_pRecYuvFrame->linesize);

    m_pRecYuvFrame->pts = m_recFramePts++;

    if (avcodec_send_frame(m_pRecCodecCtx, m_pRecYuvFrame) >= 0) {
        AVPacket* pkt = av_packet_alloc();
        while (pkt && avcodec_receive_packet(m_pRecCodecCtx, pkt) == 0) {
            av_packet_rescale_ts(pkt, m_pRecCodecCtx->time_base, m_pRecVideoStream->time_base);
            pkt->stream_index = m_pRecVideoStream->index;
            av_interleaved_write_frame(m_pRecFmtCtx, pkt);
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
    }
}

void MasterVideoWidget::stopNativeRecording() {
    if (m_pRecCodecCtx && m_pRecFmtCtx && m_pRecVideoStream && m_pRecFmtCtx->pb) {
        if (avcodec_is_open(m_pRecCodecCtx) && avcodec_send_frame(m_pRecCodecCtx, nullptr) >= 0) {
            AVPacket* pkt = av_packet_alloc();
            while (pkt && avcodec_receive_packet(m_pRecCodecCtx, pkt) == 0) {
                av_packet_rescale_ts(pkt, m_pRecCodecCtx->time_base, m_pRecVideoStream->time_base);
                pkt->stream_index = m_pRecVideoStream->index;
                av_interleaved_write_frame(m_pRecFmtCtx, pkt);
                av_packet_unref(pkt);
            }
            av_packet_free(&pkt);
        }
        if (m_pRecSwsCtx) {
            av_write_trailer(m_pRecFmtCtx);
        }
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
        if (m_pRecFmtCtx->oformat && !(m_pRecFmtCtx->oformat->flags & AVFMT_NOFILE) && m_pRecFmtCtx->pb) {
            avio_closep(&m_pRecFmtCtx->pb);
        }
        avformat_free_context(m_pRecFmtCtx);
        m_pRecFmtCtx = nullptr;
    }
    m_pRecVideoStream = nullptr;
}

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
    m_pBtnOverlay->setToolTip(QStringLiteral("Toggle Border / Frame Overlay"));
    connect(m_pBtnOverlay, &QPushButton::clicked, this, [this](bool checked) {
        m_overlayEnabled = checked;
        if (m_pOverlayControl) m_pOverlayControl->set(checked ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });

    m_pBtnRgbSplash = new QPushButton(QStringLiteral("LED"), m_pRightToolbar);
    m_pBtnRgbSplash->setCheckable(true);
    m_pBtnRgbSplash->setToolTip(QStringLiteral("Left-click: Toggle RGB LED Splash | Right-click: Message & Animations"));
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
    m_pBtnOtaSocial->setToolTip(QStringLiteral("Left-click: Trigger Social Banner | Right-click: Profiles & Manager"));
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
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
    req.setRawHeader("User-Agent", "Mozilla/5.0");

    m_pWifiCamReply = m_pNetManager->get(req);
    m_pWifiCamReply->setReadBufferSize(512 * 1024);

    connect(m_pWifiCamReply, QOverload<QNetworkReply::NetworkError>::of(&QNetworkReply::error),
            this, [this](QNetworkReply::NetworkError) {
                if (m_pWifiCamReply) {
                    m_wifiCamError = m_pWifiCamReply->errorString();
                }
            });

    connect(m_pWifiCamReply, &QNetworkReply::readyRead, this, [this]() {
        if (!m_pWifiCamReply) {
            return;
        }
        m_mjpegBuffer.append(m_pWifiCamReply->readAll());

        static const QByteArray soi("\xFF\xD8", 2);
        static const QByteArray eoi("\xFF\xD9", 2);

        int lastEnd = m_mjpegBuffer.lastIndexOf(eoi);
        if (lastEnd >= 2) {
            int lastStart = m_mjpegBuffer.lastIndexOf(soi, lastEnd - 2);
            if (lastStart >= 0) {
                const QByteArray latestJpeg = m_mjpegBuffer.mid(lastStart, (lastEnd - lastStart) + 2);
                m_mjpegBuffer.remove(0, lastEnd + 2);

                QImage frame;
                if (frame.loadFromData(latestJpeg, "JPEG")) {
                    m_wifiCamError.clear();
                    QMutexLocker locker(&m_cameraMutex);
                    m_latestCameraFrame = frame;
                }
            }
        }

        if (m_mjpegBuffer.size() > 1024 * 1024) {
            int keepFrom = m_mjpegBuffer.lastIndexOf(soi);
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
            act->setChecked(int(m_transition) == i);
            connect(act, &QAction::triggered, this, [this, i]() {
                setTransitionMode(TransitionMode(i));
                syncToolbarStates();
            });
        }
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRec, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* res720 = menu.addAction(QStringLiteral("Resolution: 1280x720 (HD)"));
        res720->setCheckable(true);
        res720->setChecked(m_recWidth == 1280);
        connect(res720, &QAction::triggered, this, [this]() {
            m_recWidth = 1280;
            m_recHeight = 720;
        });
        QAction* res1080 = menu.addAction(QStringLiteral("Resolution: 1920x1080 (Full HD)"));
        res1080->setCheckable(true);
        res1080->setChecked(m_recWidth == 1920);
        connect(res1080, &QAction::triggered, this, [this]() {
            m_recWidth = 1920;
            m_recHeight = 1080;
        });
        menu.addSeparator();
        QAction* dirAct = menu.addAction(QStringLiteral("Choose Output Folder..."));
        connect(dirAct, &QAction::triggered, this, [this]() {
            QString dir = QFileDialog::getExistingDirectory(this, QStringLiteral("Select Recording Folder"), m_recSaveDir);
            if (!dir.isEmpty()) {
                m_recSaveDir = dir;
            }
        });
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnCamDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* offAct = menu.addAction(QStringLiteral("Camera Off"));
        connect(offAct, &QAction::triggered, this, [this]() {
            stopCameraDevice();
            syncToolbarStates();
        });
        QAction* usb1Act = menu.addAction(QStringLiteral("USB / Built-in Camera 1"));
        connect(usb1Act, &QAction::triggered, this, [this]() {
            startUsbCamera(0);
            syncToolbarStates();
        });
        QAction* wifiAct = menu.addAction(QStringLiteral("Wi-Fi IP Camera Stream..."));
        connect(wifiAct, &QAction::triggered, this, [this]() {
            bool ok = false;
            QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera URL"),
                    QStringLiteral("MJPEG Stream URL (e.g. http://192.168.1):"),
                    QLineEdit::Normal, m_wifiCamUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                startWifiCamera(url.trimmed());
                syncToolbarStates();
            }
        });
        QAction* pipAct = menu.addAction(QStringLiteral("Picture-in-Picture (PiP) Mode"));
        pipAct->setCheckable(true);
        pipAct->setChecked(m_cameraPipMode);
        connect(pipAct, &QAction::triggered, this, [this](bool checked) {
            m_cameraPipMode = checked;
            update();
        });
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnLowerThird, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit Lower-Third Text & Style..."));
        connect(editAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRgbSplash, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);

        QAction* quickMsgAct = menu.addAction(QStringLiteral("Set Full-Screen RGB LED Text..."));
        connect(quickMsgAct, &QAction::triggered, this, [this]() {
            bool ok = false;
            QString msg = QInputDialog::getText(this, QStringLiteral("RGB LED Splash"),
                    QStringLiteral("Full-Screen LED Message:"), QLineEdit::Normal, m_rgbSplashText, &ok);
            if (ok && !msg.trimmed().isEmpty()) {
                m_rgbSplashText = msg.trimmed();
                m_rgbSplashEnabled = true;
                m_rgbSplashTriggerMs = QDateTime::currentMSecsSinceEpoch();
                if (m_pRgbSplashControl) m_pRgbSplashControl->set(1.0);
                saveOverlaySettings();
                syncToolbarStates();
                update();
            }
        });

        menu.addSeparator();
        const QStringList anims = {
                QStringLiteral("Animation: Rainbow Matrix"),
                QStringLiteral("Animation: Pop-Up Bounce"),
                QStringLiteral("Animation: Beat Strobe Flash"),
                QStringLiteral("Animation: Marquee Scroll")};
        for (int i = 0; i < anims.size(); ++i) {
            QAction* act = menu.addAction(anims[i]);
            act->setCheckable(true);
            act->setChecked(m_rgbSplashAnimMode == i);
            connect(act, &QAction::triggered, this, [this, i]() {
                m_rgbSplashAnimMode = i;
                m_rgbSplashEnabled = true;
                m_rgbSplashTriggerMs = QDateTime::currentMSecsSinceEpoch();
                if (m_pRgbSplashControl) m_pRgbSplashControl->set(1.0);
                saveOverlaySettings();
                syncToolbarStates();
                update();
            });
        }

        menu.addSeparator();
        QAction* editAct = menu.addAction(QStringLiteral("Open Unified Overlay Manager..."));
        connect(editAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnOtaSocial, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
            QAction* act = menu.addAction(QStringLiteral("Trigger: ") + m_otaOverlay.profiles[i].displayName);
            connect(act, &QAction::triggered, this, [this, i]() {
                triggerSocialOverlay(i);
            });
        }
        menu.addSeparator();
        QAction* hideAct = menu.addAction(QStringLiteral("Hide Active Banner"));
        connect(hideAct, &QAction::triggered, this, [this]() {
            m_otaOverlay.socialVisible = false;
            syncToolbarStates();
            update();
        });
        QAction* mgrAct = menu.addAction(QStringLiteral("Open Unified Overlay Manager..."));
        connect(mgrAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });
}

void MasterVideoWidget::updateToolbarGeometry() {
    const QRect canvas = compute16x9Canvas(rect());
    const int margin = 4;

    const int leftSpace = canvas.left() - (margin * 2);
    const int rightSpace = (width() - canvas.right() - 1) - (margin * 2);
    const bool hasPillarBoxSpace = (leftSpace >= 52 && rightSpace >= 52);

    const int leftBarW = hasPillarBoxSpace ? qBound(52, leftSpace, 120) : 72;
    const int rightBarW = hasPillarBoxSpace ? qBound(52, rightSpace, 120) : 72;
    const int barHeight = qMax(130, height() - (margin * 2));

    const bool visible = hasPillarBoxSpace || m_toolbarPinned || underMouse();

    if (m_pLeftToolbar) {
        m_pLeftToolbar->setGeometry(margin, margin, leftBarW, barHeight);
        m_pLeftToolbar->setVisible(visible);
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->setGeometry(
                qMax(margin, width() - rightBarW - margin),
                margin,
                rightBarW,
                barHeight);
        m_pRightToolbar->setVisible(visible);
    }
}

void MasterVideoWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateToolbarGeometry();
}

void MasterVideoWidget::enterEvent(QEvent* event) {
    QWidget::enterEvent(event);
    if (m_pLeftToolbar) {
        m_pLeftToolbar->show();
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->show();
    }
}

void MasterVideoWidget::leaveEvent(QEvent* event) {
    QWidget::leaveEvent(event);
    if (!m_toolbarPinned) {
        const QRect canvas = compute16x9Canvas(rect());
        const int leftSpace = canvas.left() - 8;
        const int rightSpace = (width() - canvas.right() - 1) - 8;
        const bool hasPillarBoxSpace = (leftSpace >= 52 && rightSpace >= 52);
        if (!hasPillarBoxSpace) {
            if (m_pLeftToolbar) m_pLeftToolbar->hide();
            if (m_pRightToolbar) m_pRightToolbar->hide();
        }
    }
}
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
            m_otaOverlay.profiles[trackedIdx].handle = handleEdit->text().trimmed();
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
            l3ColorBtn->setStyleSheet(QStringLiteral("background-color: %1; color: #ffffff; font-weight: bold;").arg(l3Color.name()));
        }
    });
    l3Form->addRow(tr("Accent Color:"), l3ColorBtn);
    tabs->addTab(l3Tab, tr("Lower-Third (L3RD)"));

    // ========================================================================
    // TAB 3: Frame Overlay (OVL) & RGB Splash
    // ========================================================================
    auto* ovlTab = new QWidget(tabs);
    auto* ovlForm = new QFormLayout(ovlTab);

    auto* ovlEnableCheck = new QCheckBox(tr("Enable Overlay Layer (OVL)"), ovlTab);
    ovlEnableCheck->setChecked(m_overlayEnabled);
    ovlForm->addRow(ovlEnableCheck);

    auto* ovlStyleCombo = new QComboBox(ovlTab);
    ovlStyleCombo->addItems({tr("Pulsing RGB Border"), tr("CRT Scanlines"), tr("Floating Custom Text")});
    ovlStyleCombo->setCurrentIndex(qBound(0, m_overlayStyle, 2));
    ovlForm->addRow(tr("Overlay Mode:"), ovlStyleCombo);

    auto* ovlTextEdit = new QLineEdit(m_overlayText, ovlTab);
    ovlForm->addRow(tr("Overlay Text:"), ovlTextEdit);

    auto* ovlFontCombo = new QFontComboBox(ovlTab);
    ovlFontCombo->setCurrentFont(QFont(m_overlayFontFamily));
    ovlForm->addRow(tr("Overlay Font:"), ovlFontCombo);

    auto* ovlScaleSpin = new QDoubleSpinBox(ovlTab);
    ovlScaleSpin->setRange(0.4, 3.0);
    ovlScaleSpin->setSingleStep(0.1);
    ovlScaleSpin->setValue(m_overlayScale);
    ovlForm->addRow(tr("Overlay Scale:"), ovlScaleSpin);

    auto* splashEnableCheck = new QCheckBox(tr("Enable Full-Screen RGB LED Splash"), ovlTab);
    splashEnableCheck->setChecked(m_rgbSplashEnabled);
    ovlForm->addRow(splashEnableCheck);

    auto* splashTextEdit = new QLineEdit(m_rgbSplashText, ovlTab);
    ovlForm->addRow(tr("Splash Message:"), splashTextEdit);

    auto* splashFontCombo = new QFontComboBox(ovlTab);
    splashFontCombo->setCurrentFont(QFont(m_rgbSplashFontFamily));
    ovlForm->addRow(tr("Splash Font:"), splashFontCombo);

    auto* splashAnimCombo = new QComboBox(ovlTab);
    splashAnimCombo->addItems({
            tr("Rainbow Matrix (Cached)"),
            tr("Pop-Up Elastic Bounce"),
            tr("Beat Strobe Flash"),
            tr("Marquee Ticker Scroll")});
    splashAnimCombo->setCurrentIndex(qBound(0, m_rgbSplashAnimMode, 3));
    ovlForm->addRow(tr("Splash Animation:"), splashAnimCombo);

    tabs->addTab(ovlTab, tr("Border & Text Overlays"));
    mainLayout->addWidget(tabs);

    auto applySettings = [&](bool forceTrigger) {
        saveCurrentProfileFields();

        m_otaOverlay.activeSocialIndex = profileCombo->currentIndex();
        m_otaOverlay.socialVisible = visibleCheck->isChecked();
        m_otaOverlay.promoLoopActive = promoLoopCheck->isChecked();
        m_otaOverlay.animMode = static_cast<OverlayAnim>(animCombo->currentData().toInt());
        m_otaOverlay.cycleIntervalSec = speedSpin->value();
        m_otaOverlay.randomColorMode = randomColorCheck->isChecked();
        m_otaOverlay.fontFamily = fontCombo->currentFont().family();
        m_otaOverlay.fontSize = fontSizeSpin->value();
        m_otaOverlay.socialScale = static_cast<float>(socialScaleSpin->value());

        m_otaOverlay.logoVisible = logoVisibleCheck->isChecked() && !m_otaOverlay.logoImage.isNull();
        m_otaOverlay.logoScale = static_cast<float>(logoScaleSpin->value());

        m_lowerThirdEnabled = l3EnableCheck->isChecked();
        m_lowerThirdTitle = l3TitleEdit->text().trimmed();
        m_lowerThirdSubtitle = l3SubEdit->text().trimmed();
        m_lowerThirdStyle = l3StyleCombo->currentIndex();
        m_lowerThirdFontFamily = l3FontCombo->currentFont().family();
        m_lowerThirdScale = l3ScaleSpin->value();
        m_lowerThirdAccentColor = l3Color;
        if (m_pLowerThirdControl) m_pLowerThirdControl->set(m_lowerThirdEnabled ? 1.0 : 0.0);

        m_overlayEnabled = ovlEnableCheck->isChecked();
        m_overlayStyle = ovlStyleCombo->currentIndex();
        m_overlayText = ovlTextEdit->text().trimmed();
        m_overlayFontFamily = ovlFontCombo->currentFont().family();
        m_overlayScale = ovlScaleSpin->value();
        if (m_pOverlayControl) m_pOverlayControl->set(m_overlayEnabled ? 1.0 : 0.0);

        m_rgbSplashEnabled = splashEnableCheck->isChecked();
        m_rgbSplashText = splashTextEdit->text().trimmed();
        m_rgbSplashFontFamily = splashFontCombo->currentFont().family();
        m_rgbSplashAnimMode = splashAnimCombo->currentIndex();
        if (m_rgbSplashEnabled) {
            m_rgbSplashTriggerMs = QDateTime::currentMSecsSinceEpoch();
        }
        if (m_pRgbSplashControl) m_pRgbSplashControl->set(m_rgbSplashEnabled ? 1.0 : 0.0);

        if (m_pPromoLoopTimer) {
            m_pPromoLoopTimer->setInterval(qMax(2, m_otaOverlay.cycleIntervalSec) * 1000);
            if (m_otaOverlay.promoLoopActive) {
                if (!m_pPromoLoopTimer->isActive()) {
                    m_pPromoLoopTimer->start();
                }
            } else {
                m_pPromoLoopTimer->stop();
            }
        }

        if (forceTrigger || m_otaOverlay.socialVisible) {
            triggerSocialOverlay(m_otaOverlay.activeSocialIndex);
        }

        saveOverlaySettings();
        syncToolbarStates();
        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
    };

    connect(triggerNowBtn, &QPushButton::clicked, &dlg, [&]() {
        visibleCheck->setChecked(true);
        applySettings(true);
    });

    auto* buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttonBox, &QDialogButtonBox::accepted, &dlg, [&]() {
        applySettings(false);
        dlg.accept();
    });
    connect(buttonBox, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    mainLayout->addWidget(buttonBox);

    dlg.exec();
}
void MasterVideoWidget::editLowerThirdText() {
    openOverlayManagerDialog();
}

void MasterVideoWidget::editSplashText() {
    openOverlayManagerDialog();
}

void MasterVideoWidget::triggerAutoTransition() {
    if (!m_pCrossfader) {
        return;
    }
    if (m_randomTransition) {
        int randMode = QRandomGenerator::global()->bounded(8);
        setTransitionMode(static_cast<TransitionMode>(randMode));
    }
    double current = m_pCrossfader->get();
    m_autoFadeStart = current;
    m_autoFadeTarget = (current <= 0.0) ? 1.0 : -1.0;
    m_autoFadeProgress = 0.0;
    m_autoFadeActive = true;

    if (m_autoPlayEnabled) {
        if (m_autoFadeTarget > 0.0 && m_pPlay2 && m_pPlay2->get() < 0.5) {
            m_pPlay2->set(1.0);
        } else if (m_autoFadeTarget < 0.0 && m_pPlay1 && m_pPlay1->get() < 0.5) {
            m_pPlay1->set(1.0);
        }
    }
}

void MasterVideoWidget::setTransitionMode(TransitionMode mode) {
    m_transition = mode;
    if (m_pTransitionControl) {
        m_pTransitionControl->setAndConfirm(static_cast<double>(mode));
    }
    syncToolbarStates();
    update();
}

void MasterVideoWidget::toggleProjectorWindow() {
    if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
        m_pProjectorWindow->close();
        syncToolbarStates();
        return;
    }

    if (!m_pProjectorWindow) {
        m_pProjectorWindow = new ProjectorWindow(this);
        connect(m_pProjectorWindow, &ProjectorWindow::windowClosed, this, [this]() {
            m_pProjectorWindow->deleteLater();
            m_pProjectorWindow = nullptr;
            syncToolbarStates();
        });
    }

    m_pProjectorWindow->show();
    m_pProjectorWindow->raise();
    m_pProjectorWindow->activateWindow();
    syncToolbarStates();
}

void MasterVideoWidget::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    toggleProjectorWindow();
}

void MasterVideoWidget::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);

    QAction* editSocialAct = menu.addAction(QStringLiteral("Unified Overlay, Text & Watermark Manager..."));
    connect(editSocialAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);

    QAction* cycleOverlayAct = menu.addAction(QStringLiteral("Cycle Overlay Style (Neon / Scanlines / Text)"));
    connect(cycleOverlayAct, &QAction::triggered, this, [this]() {
        m_overlayStyle = (m_overlayStyle + 1) % 3;
        m_overlayEnabled = true;
        if (m_pOverlayControl) m_pOverlayControl->set(1.0);
        update();
    });

    menu.addSeparator();

    QAction* popOutAct = menu.addAction(
            (m_pProjectorWindow && m_pProjectorWindow->isVisible())
                    ? QStringLiteral("Close Phoenix Projector Window")
                    : QStringLiteral("Pop Out Phoenix Projector Window"));
    connect(popOutAct, &QAction::triggered, this, &MasterVideoWidget::toggleProjectorWindow);

    QAction* pinToolbarAct = menu.addAction(QStringLiteral("Pin Quick Access Bar"));
    pinToolbarAct->setCheckable(true);
    pinToolbarAct->setChecked(m_toolbarPinned);
    connect(pinToolbarAct, &QAction::triggered, this, [this](bool checked) {
        m_toolbarPinned = checked;
        updateToolbarGeometry();
    });

    menu.exec(event->globalPos());
}

// ============================================================================
// Master Composite Renderer
// ============================================================================

void MasterVideoWidget::renderComposite(QPainter& painter, const QRect& bounds, bool isProjectorOutput) {
    painter.fillRect(bounds, Qt::black);
    const QRect targetRect = compute16x9Canvas(bounds);

    double xfader = m_pCrossfader ? qBound(0.0, (m_pCrossfader->get() + 1.0) * 0.5, 1.0) : 0.5;
    double upfader1 = m_pVol1 ? qBound(0.0, m_pVol1->get(), 1.0) : 1.0;
    double upfader2 = m_pVol2 ? qBound(0.0, m_pVol2->get(), 1.0) : 1.0;

    if (!VideoWidget::isUpfaderPreviewEnabled()) {
        upfader1 = 1.0;
        upfader2 = 1.0;
    }

    if (!isProjectorOutput && m_cueTransition) {
        xfader = (xfader < 0.5) ? 1.0 : 0.0;
    }

    QImage frame1 = VideoWidget::getLatestFrame(0);
    QImage frame2 = VideoWidget::getLatestFrame(1);

    if (m_cameraSource > 0 && !m_cameraPipMode) {
        renderCameraLayer(painter, targetRect);
    }

    int mode = static_cast<int>(m_transition);
    if (mode == 0) {
        drawCentered(painter, targetRect, frame1, (1.0 - xfader) * upfader1);
        drawCentered(painter, targetRect, frame2, xfader * upfader2);
    } else if (mode == 1) {
        drawCentered(painter, targetRect, frame1, upfader1);
        int splitX = qRound(targetRect.width() * xfader);
        if (splitX > 0 && !frame2.isNull()) {
            painter.save();
            painter.setClipRect(QRect(targetRect.x(), targetRect.y(), splitX, targetRect.height()));
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 2) {
        drawCentered(painter, targetRect, frame1, upfader1);
        int splitY = qRound(targetRect.height() * xfader);
        if (splitY > 0 && !frame2.isNull()) {
            painter.save();
            painter.setClipRect(QRect(targetRect.x(), targetRect.y(), targetRect.width(), splitY));
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 3) {
        if (xfader < 0.5) {
            drawCentered(painter, targetRect, frame1, upfader1);
        } else {
            drawCentered(painter, targetRect, frame2, upfader2);
        }
    } else if (mode == 4) {
        drawCentered(painter, targetRect, frame1, upfader1);
        if (xfader > 0.01 && !frame2.isNull()) {
            int w = qRound(targetRect.width() * xfader);
            int h = qRound(targetRect.height() * xfader);
            QRect zoomRect(targetRect.center().x() - w / 2, targetRect.center().y() - h / 2, w, h);
            painter.save();
            painter.setClipRect(zoomRect);
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 5) {
        if (xfader < 0.5) {
            drawCentered(painter, targetRect, frame1, (1.0 - xfader * 2.0) * upfader1);
        } else {
            drawCentered(painter, targetRect, frame2, ((xfader - 0.5) * 2.0) * upfader2);
        }
    } else if (mode == 6) {
        int offset = qRound(targetRect.width() * xfader);
        drawCentered(painter, targetRect.translated(-offset, 0), frame1, upfader1);
        drawCentered(painter, targetRect.translated(targetRect.width() - offset, 0), frame2, upfader2);
    } else {
        drawCentered(painter, targetRect, frame1, upfader1);
        int halfW = qRound((targetRect.width() * 0.5) * xfader);
        if (halfW > 0 && !frame2.isNull()) {
            painter.save();
            QRegion doors(QRect(targetRect.x(), targetRect.y(), halfW, targetRect.height()));
            doors += QRect(targetRect.right() - halfW + 1, targetRect.y(), halfW, targetRect.height());
            painter.setClipRegion(doors);
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    }

    if (m_cameraSource > 0 && m_cameraPipMode) {
        renderCameraLayer(painter, targetRect);
    }

    renderOverlayLayer(painter, targetRect);
    renderLowerThirdLayer(painter, targetRect);
    drawOtaSocialOverlays(painter, targetRect);
    renderRgbSplashLayer(painter, targetRect);

    if (!isProjectorOutput) {
        renderRecBadge(painter, targetRect);
    }

    if (!isProjectorOutput && m_cueTransition) {
        painter.save();
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(217, 83, 79, 220));
        painter.drawRoundedRect(QRect(targetRect.x() + 6, targetRect.y() + 6, 74, 16), 3, 3);
        painter.setPen(Qt::white);
        QFont f = painter.font();
        f.setPointSize(8);
        f.setBold(true);
        painter.setFont(f);
        painter.drawText(QRect(targetRect.x() + 6, targetRect.y() + 6, 74, 16),
                Qt::AlignCenter, QStringLiteral("CUE PREVIEW"));
        painter.restore();
    }
}
void MasterVideoWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (m_isRecording) {
        static qint64 lastRecFrameMs = 0;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - lastRecFrameMs >= 33) {
            lastRecFrameMs = now;
            QImage recImg(m_recWidth, m_recHeight, QImage::Format_RGB32);
            QPainter recPainter(&recImg);
            renderComposite(recPainter, recImg.rect(), true);
            recPainter.end();
            writeNativeRecordingFrame(recImg);
        }
    }
    QPainter painter(this);
    renderComposite(painter, rect(), false);
}

void MasterVideoWidget::drawCentered(
        QPainter& painter,
        const QRect& targetRect,
        const QImage& img,
        double opacity) {
    if (img.isNull() || opacity <= 0.001) {
        return;
    }

    QSize scaledSize = img.size().scaled(targetRect.size(), Qt::KeepAspectRatioByExpanding);
    int x = targetRect.x() + (targetRect.width() - scaledSize.width()) / 2;
    int y = targetRect.y() + (targetRect.height() - scaledSize.height()) / 2;

    painter.save();
    painter.setOpacity(qBound(0.0, opacity, 1.0));
    painter.drawImage(QRect(x, y, scaledSize.width(), scaledSize.height()), img);
    painter.restore();
}

void MasterVideoWidget::renderCameraLayer(QPainter& painter, const QRect& targetRect) {
    if (m_cameraSource <= 0) {
        m_lastCameraPipRect = QRect();
        return;
    }

    QRect drawRect = targetRect;
    if (m_cameraPipMode) {
        int pipW = qRound(targetRect.width() * m_cameraPipSize.width());
        int pipH = qRound(targetRect.height() * m_cameraPipSize.height());
        int pipX = targetRect.left() + qRound(m_cameraPipPos.x() * targetRect.width());
        int pipY = targetRect.top() + qRound(m_cameraPipPos.y() * targetRect.height());
        drawRect = QRect(pipX, pipY, pipW, pipH);
        m_lastCameraPipRect = drawRect;
    } else {
        m_lastCameraPipRect = QRect();
    }

    QImage camFrame;
    {
        QMutexLocker locker(&m_cameraMutex);
        camFrame = m_latestCameraFrame;
    }

    painter.save();
    if (!camFrame.isNull()) {
        drawCentered(painter, drawRect, camFrame, 1.0);
    } else {
        painter.fillRect(drawRect, QColor(14, 18, 28));
        painter.setPen(Qt::white);
        const QString statusMsg = m_wifiCamError.isEmpty()
                ? QStringLiteral("CONNECTING CAMERA...")
                : QStringLiteral("CAMERA ERROR: %1").arg(m_wifiCamError);
        painter.drawText(drawRect.adjusted(8, 8, -8, -8), Qt::AlignCenter | Qt::TextWordWrap, statusMsg);
    }

    if (m_cameraPipMode) {
        painter.setPen(QPen(m_lowerThirdAccentColor, qMax(2, targetRect.width() / 320)));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(drawRect);
    }
    painter.restore();
}

void MasterVideoWidget::renderOverlayLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_overlayEnabled) {
        m_lastOverlayTextRect = QRect();
        return;
    }
    painter.save();
    double scale = qMax(0.25, static_cast<double>(targetRect.height()) / 720.0) * m_overlayScale;

    if (m_overlayStyle == 0) {
        m_lastOverlayTextRect = QRect();
        QColor neon = QColor::fromHsv(m_rgbPhase, 255, 255);
        QPen pen(neon, qMax(3, qRound(6.0 * scale)));
        painter.setPen(pen);
        painter.drawRect(targetRect.adjusted(6, 6, -6, -6));
    } else if (m_overlayStyle == 1) {
        m_lastOverlayTextRect = QRect();
        painter.setPen(QColor(0, 0, 0, 75));
        for (int y = targetRect.top(); y < targetRect.bottom(); y += 4) {
            painter.drawLine(targetRect.left(), y, targetRect.right(), y);
        }
    } else {
        QFont f(m_overlayFontFamily);
        f.setPixelSize(qMax(10, qRound(28.0 * scale)));
        f.setBold(true);
        painter.setFont(f);

        QFontMetrics fm(f);
        int textW = fm.horizontalAdvance(m_overlayText) + qRound(16.0 * scale);
        int textH = fm.height() + qRound(8.0 * scale);
        int x = targetRect.left() + qRound(m_overlayTextPos.x() * targetRect.width());
        int y = targetRect.top() + qRound(m_overlayTextPos.y() * targetRect.height());

        m_lastOverlayTextRect = QRect(x, y, textW, textH);
        painter.setPen(m_overlayColor);
        painter.drawText(m_lastOverlayTextRect, Qt::AlignCenter, m_overlayText);
    }
    painter.restore();
}

void MasterVideoWidget::renderLowerThirdLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_lowerThirdEnabled) {
        m_lastLowerThirdRect = QRect();
        return;
    }
    painter.save();
    double scale = qMax(0.25, static_cast<double>(targetRect.height()) / 720.0) * m_lowerThirdScale;

    int barH = qMax(32, qRound(92.0 * scale));
    int barW = qBound(140, qRound(targetRect.width() * 0.60 * m_lowerThirdScale), qRound(targetRect.width() * 0.92));
    int x = targetRect.left() + qRound(m_lowerThirdPos.x() * targetRect.width());
    int y = targetRect.top() + qRound(m_lowerThirdPos.y() * targetRect.height());

    QRect bannerRect(x, y, barW, barH);
    m_lastLowerThirdRect = bannerRect;

    if (m_lowerThirdStyle == 1) {
        painter.setPen(QPen(m_lowerThirdAccentColor, qMax(2, qRound(3.0 * scale))));
        painter.setBrush(QColor(15, 15, 22, 225));
        painter.drawRoundedRect(bannerRect, barH / 2.0, barH / 2.0);
    } else if (m_lowerThirdStyle == 2) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(m_lowerThirdAccentColor);
        painter.drawRect(QRect(x, y, qMax(4, qRound(6.0 * scale)), barH));
    } else if (m_lowerThirdStyle == 3) {
        QColor neon = QColor::fromHsv(m_rgbPhase, 255, 255);
        painter.setPen(QPen(neon, qMax(2, qRound(3.0 * scale))));
        painter.setBrush(QColor(10, 10, 16, 215));
        painter.drawRect(bannerRect);
    } else {
        QLinearGradient grad(bannerRect.topLeft(), bannerRect.topRight());
        grad.setColorAt(0.0, QColor(m_lowerThirdAccentColor.red(), m_lowerThirdAccentColor.green(), m_lowerThirdAccentColor.blue(), 230));
        grad.setColorAt(0.7, QColor(20, 20, 28, 225));
        grad.setColorAt(1.0, QColor(20, 20, 28, 0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(grad);
        painter.drawRoundedRect(bannerRect, 4, 4);

        painter.setBrush(QColor::fromHsv(m_rgbPhase, 240, 255));
        painter.drawRect(QRect(x, y, qMax(3, qRound(5.0 * scale)), barH));
    }

    int padLeft = qRound(16.0 * scale);
    int maxTextW = barW - padLeft - qRound(12.0 * scale);

    QFont titleFont(m_lowerThirdFontFamily);
    titleFont.setPixelSize(qMax(10, qRound(32.0 * scale)));
    titleFont.setBold(true);
    QFontMetrics fmTitle(titleFont);
    if (fmTitle.horizontalAdvance(m_lowerThirdTitle) > maxTextW && maxTextW > 20) {
        double ratio = static_cast<double>(maxTextW) / fmTitle.horizontalAdvance(m_lowerThirdTitle);
        titleFont.setPixelSize(qMax(9, qRound(titleFont.pixelSize() * ratio)));
    }
    painter.setPen(Qt::white);
    painter.setFont(titleFont);
    painter.drawText(QRect(x + padLeft, y + 2, maxTextW, barH / 2), Qt::AlignLeft | Qt::AlignVCenter, m_lowerThirdTitle);

    QFont subFont(m_lowerThirdFontFamily);
    subFont.setPixelSize(qMax(8, qRound(20.0 * scale)));
    QFontMetrics fmSub(subFont);
    if (fmSub.horizontalAdvance(m_lowerThirdSubtitle) > maxTextW && maxTextW > 20) {
        double ratio = static_cast<double>(maxTextW) / fmSub.horizontalAdvance(m_lowerThirdSubtitle);
        subFont.setPixelSize(qMax(8, qRound(subFont.pixelSize() * ratio)));
    }
    painter.setPen(QColor(255, 220, 160));
    painter.setFont(subFont);
    painter.drawText(QRect(x + padLeft, y + (barH / 2), maxTextW, barH / 2 - 2), Qt::AlignLeft | Qt::AlignVCenter, m_lowerThirdSubtitle);
    painter.restore();
}

void MasterVideoWidget::renderRecBadge(QPainter& painter, const QRect& targetRect) {
    if (!m_isRecording) return;
    painter.save();
    double scale = qMax(0.3, static_cast<double>(targetRect.height()) / 720.0);
    int badgeW = qRound(125.0 * scale);
    int badgeH = qRound(30.0 * scale);
    QRect badgeRect(targetRect.left() + qRound(16.0 * scale), targetRect.top() + qRound(16.0 * scale), badgeW, badgeH);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(15, 15, 20, 215));
    painter.drawRoundedRect(badgeRect, 6, 6);

    int alpha = ((QDateTime::currentMSecsSinceEpoch() / 400) % 2 == 0) ? 255 : 70;
    painter.setBrush(QColor(230, 20, 20, alpha));
    int dotSize = qRound(12.0 * scale);
    painter.drawEllipse(badgeRect.left() + qRound(10.0 * scale), badgeRect.center().y() - dotSize / 2, dotSize, dotSize);

    qint64 secs = (QDateTime::currentMSecsSinceEpoch() - m_recStartMs) / 1000;
    QString recText = QStringLiteral("REC %1:%2")
            .arg(secs / 60, 2, 10, QLatin1Char('0'))
            .arg(secs % 60, 2, 10, QLatin1Char('0'));

    painter.setPen(Qt::white);
    QFont f(QStringLiteral("Arial"), qMax(8, qRound(13.0 * scale)), QFont::Bold);
    painter.setFont(f);
    painter.drawText(badgeRect.adjusted(dotSize + qRound(14.0 * scale), 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, recText);
    painter.restore();
}
void MasterVideoWidget::renderRgbSplashLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_rgbSplashEnabled || m_rgbSplashText.isEmpty() || targetRect.isEmpty()) {
        return;
    }

    const int cols = qBound(48, targetRect.width() / 9, 110);
    const int rows = qBound(24, targetRect.height() / 9, 62);

    if (m_cachedLedPixmap.isNull() ||
        m_cachedLedText != m_rgbSplashText ||
        m_cachedLedSize != targetRect.size() ||
        m_cachedLedAnimMode != m_rgbSplashAnimMode) {

        m_cachedLedText = m_rgbSplashText;
        m_cachedLedSize = targetRect.size();
        m_cachedLedAnimMode = m_rgbSplashAnimMode;

        const bool isMarquee = (m_rgbSplashAnimMode == 3);
        int fontSize = qMax(8, rows / 3);
        QFont ledFont(m_rgbSplashFontFamily, fontSize, QFont::Bold);
        ledFont.setStyleStrategy(QFont::NoAntialias);

        QFontMetrics fm(ledFont);
        int maskCols = isMarquee ? qMax(cols, fm.horizontalAdvance(m_rgbSplashText) + 16) : cols;

        QImage textMask(maskCols, rows, QImage::Format_ARGB32_Premultiplied);
        textMask.fill(Qt::transparent);

        {
            QPainter maskPainter(&textMask);
            maskPainter.setPen(Qt::white);
            maskPainter.setFont(ledFont);
            QRect maskRect(2, 2, maskCols - 4, rows - 4);
            if (!isMarquee) {
                QRect bounds = maskPainter.boundingRect(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
                while ((bounds.width() > cols - 4 || bounds.height() > rows - 4) && fontSize > 6) {
                    fontSize--;
                    ledFont.setPointSize(fontSize);
                    maskPainter.setFont(ledFont);
                    bounds = maskPainter.boundingRect(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
                }
                maskPainter.drawText(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
            } else {
                maskPainter.drawText(maskRect, Qt::AlignVCenter | Qt::AlignLeft, m_rgbSplashText);
            }
        }

        const double cellW = static_cast<double>(targetRect.width()) / cols;
        const double cellH = static_cast<double>(targetRect.height()) / rows;
        const double dotRadius = qMin(cellW, cellH) * 0.36;

        QImage ledImg(qRound(maskCols * cellW), targetRect.height(), QImage::Format_ARGB32_Premultiplied);
        ledImg.fill(Qt::transparent);
        QPainter p(&ledImg);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(Qt::NoPen);

        for (int r = 0; r < rows; ++r) {
            const QRgb* scanLine = reinterpret_cast<const QRgb*>(textMask.constScanLine(r));
            for (int c = 0; c < maskCols; ++c) {
                const double cx = (c + 0.5) * cellW;
                const double cy = (r + 0.5) * cellH;
                if (qAlpha(scanLine[c]) > 100) {
                    int hue = ((c * 5) + (r * 7)) % 360;
                    p.setBrush(QColor::fromHsv(hue, 255, 255));
                    p.drawEllipse(QPointF(cx, cy), dotRadius, dotRadius);
                } else {
                    p.setBrush(QColor(28, 28, 36, 110));
                    p.drawEllipse(QPointF(cx, cy), dotRadius * 0.6, dotRadius * 0.6);
                }
            }
        }
        m_cachedLedPixmap = QPixmap::fromImage(ledImg);
    }

    painter.save();
    painter.fillRect(targetRect, QColor(5, 5, 10, 195));

    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_rgbSplashTriggerMs;

    if (m_rgbSplashAnimMode == 1) {
        double t = qBound(0.0, elapsed / 450.0, 1.0);
        double scale = (t < 1.0)
                ? (1.0 + std::sin(t * M_PI * 2.5) * (1.0 - t) * 0.35) * (0.3 + 0.7 * t)
                : 1.0;
        painter.translate(targetRect.center());
        painter.scale(scale, scale);
        painter.translate(-targetRect.center());
        painter.drawPixmap(targetRect.topLeft(), m_cachedLedPixmap);
    } else if (m_rgbSplashAnimMode == 2) {
        bool onBeat = (m_pBeatActive1 && m_pBeatActive1->get() > 0.5) ||
                      (m_pBeatActive2 && m_pBeatActive2->get() > 0.5);
        double pulse = onBeat ? 1.06 : 0.96;
        painter.setOpacity(onBeat ? 1.0 : 0.72);
        painter.translate(targetRect.center());
        painter.scale(pulse, pulse);
        painter.translate(-targetRect.center());
        painter.drawPixmap(targetRect.topLeft(), m_cachedLedPixmap);
    } else if (m_rgbSplashAnimMode == 3) {
        int totalW = m_cachedLedPixmap.width() + targetRect.width();
        int scrollX = static_cast<int>((elapsed / 6) % qMax(1, totalW));
        int drawX = targetRect.right() - scrollX;
        painter.setClipRect(targetRect);
        painter.drawPixmap(drawX, targetRect.top(), m_cachedLedPixmap);
    } else {
        painter.drawPixmap(targetRect.topLeft(), m_cachedLedPixmap);
        QColor tint = QColor::fromHsv(m_rgbPhase, 255, 255, 45);
        painter.fillRect(targetRect, tint);
    }

    painter.restore();
}

// ============================================================================
// Direct Canvas Mouse Dragging
// ============================================================================

void MasterVideoWidget::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        if (m_otaOverlay.socialVisible && m_lastOtaSocialRect.contains(event->pos())) {
            m_dragTarget = DragTarget::OtaSocial;
            m_dragOffset = QPointF(event->pos() - m_lastOtaSocialRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_otaOverlay.logoVisible && m_lastOtaLogoRect.contains(event->pos())) {
            m_dragTarget = DragTarget::OtaLogo;
            m_dragOffset = QPointF(event->pos() - m_lastOtaLogoRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_lowerThirdEnabled && m_lastLowerThirdRect.contains(event->pos())) {
            m_dragTarget = DragTarget::LowerThird;
            m_dragOffset = QPointF(event->pos() - m_lastLowerThirdRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_overlayEnabled && m_overlayStyle == 2 && m_lastOverlayTextRect.contains(event->pos())) {
            m_dragTarget = DragTarget::OverlayText;
            m_dragOffset = QPointF(event->pos() - m_lastOverlayTextRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
        if (m_cameraSource > 0 && m_cameraPipMode && m_lastCameraPipRect.contains(event->pos())) {
            m_dragTarget = DragTarget::CameraPip;
            m_dragOffset = QPointF(event->pos() - m_lastCameraPipRect.topLeft());
            setCursor(Qt::ClosedHandCursor);
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void MasterVideoWidget::mouseMoveEvent(QMouseEvent* event) {
    const QRect targetRect = compute16x9Canvas(rect());
    if (m_dragTarget != DragTarget::None && targetRect.width() > 0 && targetRect.height() > 0) {
        QPointF topLeft = QPointF(event->pos()) - m_dragOffset;
        double normX = qBound(0.0, (topLeft.x() - targetRect.left()) / targetRect.width(), 0.95);
        double normY = qBound(0.0, (topLeft.y() - targetRect.top()) / targetRect.height(), 0.95);

        switch (m_dragTarget) {
            case DragTarget::OtaSocial:
                m_otaOverlay.socialPos = QPointF(normX, normY);
                break;
            case DragTarget::OtaLogo:
                m_otaOverlay.logoPos = QPointF(normX, normY);
                break;
            case DragTarget::LowerThird:
                m_lowerThirdPos = QPointF(normX, normY);
                break;
            case DragTarget::OverlayText:
                m_overlayTextPos = QPointF(normX, normY);
                break;
            case DragTarget::CameraPip:
                m_cameraPipPos = QPointF(normX, normY);
                break;
            case DragTarget::None:
                break;
        }
        update();
        if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
            m_pProjectorWindow->update();
        }
        return;
    }

    bool hovering = (m_otaOverlay.socialVisible && m_lastOtaSocialRect.contains(event->pos())) ||
                    (m_otaOverlay.logoVisible && m_lastOtaLogoRect.contains(event->pos())) ||
                    (m_lowerThirdEnabled && m_lastLowerThirdRect.contains(event->pos())) ||
                    (m_overlayEnabled && m_overlayStyle == 2 && m_lastOverlayTextRect.contains(event->pos())) ||
                    (m_cameraSource > 0 && m_cameraPipMode && m_lastCameraPipRect.contains(event->pos()));
    setCursor(hovering ? Qt::OpenHandCursor : Qt::ArrowCursor);
    QWidget::mouseMoveEvent(event);
}

void MasterVideoWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton && m_dragTarget != DragTarget::None) {
        m_dragTarget = DragTarget::None;
        setCursor(Qt::OpenHandCursor);
        saveOverlaySettings();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}
// ============================================================================
// OTA Social Lower-Third, Watermark & Persistence
// ============================================================================

void MasterVideoWidget::drawOtaSocialOverlays(QPainter& painter, const QRect& targetRect) {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }

    if (m_otaOverlay.logoVisible && !m_otaOverlay.logoImage.isNull()) {
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const int baseLogoW = qMax(36, qRound(targetRect.width() * 0.12));
        const int scaledW = qRound(baseLogoW * m_otaOverlay.logoScale);
        QSize logoSize = m_otaOverlay.logoImage.size();
        logoSize.scale(scaledW, scaledW, Qt::KeepAspectRatio);

        const int logoX = targetRect.left() + qRound(m_otaOverlay.logoPos.x() * targetRect.width());
        const int logoY = targetRect.top() + qRound(m_otaOverlay.logoPos.y() * targetRect.height());

        m_lastOtaLogoRect = QRect(logoX, logoY, logoSize.width(), logoSize.height());
        painter.drawImage(m_lastOtaLogoRect, m_otaOverlay.logoImage);
        painter.restore();
    } else {
        m_lastOtaLogoRect = QRect();
    }

    if (!m_otaOverlay.socialVisible) {
        m_lastOtaSocialRect = QRect();
        return;
    }

    const int idx = qBound(0, m_otaOverlay.activeSocialIndex, m_otaOverlay.profiles.size() - 1);
    const SocialProfile& profile = m_otaOverlay.profiles[idx];

    const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_otaOverlay.animStartMs;
    const float animDurationMs = 550.0f;
    const float rawT = qBound(0.0f, static_cast<float>(elapsed) / animDurationMs, 1.0f);
    const float easeT = 1.0f - std::pow(1.0f - rawT, 3.0f);

    QColor activeColor = m_otaOverlay.randomColorMode ? m_otaOverlay.currentDynamicColor : profile.brandColor;
    if (m_otaOverlay.latchedAnim == OverlayAnim::RgbPulse) {
        activeColor = QColor::fromHsv(m_rgbPhase, 235, 255);
    }

    const float viewScale = qMax(0.25f, static_cast<float>(targetRect.height()) / 720.0f) * m_otaOverlay.socialScale;
    const int pixelFontSize = qMax(10, qRound(m_otaOverlay.fontSize * viewScale));

    QFont handleFont(m_otaOverlay.fontFamily);
    handleFont.setPixelSize(pixelFontSize);
    handleFont.setBold(true);

    QFont subFont(m_otaOverlay.fontFamily);
    subFont.setPixelSize(qMax(8, qRound(pixelFontSize * 0.62f)));
    subFont.setBold(false);

    QFontMetrics fmHandle(handleFont);
    QFontMetrics fmSub(subFont);

    const int padX = qRound(18.0f * viewScale);
    const int padY = qRound(10.0f * viewScale);
    const int badgeW = qRound(44.0f * viewScale);
    const int gap = qRound(14.0f * viewScale);

    const int textW = qMax(fmHandle.horizontalAdvance(profile.handle), fmSub.horizontalAdvance(profile.subtitle));
    const int boxW = qMin(qRound(targetRect.width() * 0.92f), padX + badgeW + gap + textW + padX);
    const int boxH = padY + fmHandle.height() + (profile.subtitle.isEmpty() ? 0 : (qRound(4.0f * viewScale) + fmSub.height())) + padY;

    int baseX = targetRect.left() + qRound(m_otaOverlay.socialPos.x() * targetRect.width());
    int baseY = targetRect.top() + qRound(m_otaOverlay.socialPos.y() * targetRect.height());

    float opacity = 1.0f;
    int offsetX = 0;
    int offsetY = 0;

    switch (m_otaOverlay.latchedAnim) {
        case OverlayAnim::SlideLeft:
            offsetX = -qRound((boxW + 60) * (1.0f - easeT));
            opacity = easeT;
            break;
        case OverlayAnim::SlideUp:
            offsetY = qRound((boxH + 40) * (1.0f - easeT));
            opacity = easeT;
            break;
        case OverlayAnim::Fade:
            opacity = easeT;
            break;
        case OverlayAnim::RgbPulse:
        default:
            opacity = qMin(1.0f, easeT * 1.4f);
            break;
    }

    const QRect cardRect(baseX + offsetX, baseY + offsetY, boxW, boxH);
    m_lastOtaSocialRect = QRect(baseX, baseY, boxW, boxH);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setOpacity(opacity);

    QPainterPath bgPath;
    bgPath.addRoundedRect(cardRect, 10.0, 10.0);
    painter.fillPath(bgPath, QColor(14, 14, 18, 225));

    QPen borderPen(activeColor, qMax(2, qRound(2.5f * viewScale)));
    painter.setPen(borderPen);
    painter.drawPath(bgPath);

    const QRect pillRect(cardRect.left() + padX, cardRect.top() + padY, badgeW, boxH - (padY * 2));
    QPainterPath pillPath;
    pillPath.addRoundedRect(pillRect, 7.0, 7.0);
    painter.fillPath(pillPath, activeColor);

    QFont badgeFont(m_otaOverlay.fontFamily);
    badgeFont.setPixelSize(qMax(10, qRound(pixelFontSize * 0.72f)));
    badgeFont.setBold(true);
    painter.setFont(badgeFont);
    painter.setPen(activeColor.lightness() > 140 ? Qt::black : Qt::white);
    painter.drawText(pillRect, Qt::AlignCenter, profile.badgeCode);

    const int textStartX = pillRect.right() + gap;
    const int availTextW = qMax(20, cardRect.right() - padX - textStartX);

    painter.setFont(handleFont);
    painter.setPen(Qt::white);
    const QString elidedHandle = fmHandle.elidedText(profile.handle, Qt::ElideRight, availTextW);
    painter.drawText(
            QRect(textStartX, cardRect.top() + padY, availTextW, fmHandle.height()),
            Qt::AlignLeft | Qt::AlignVCenter,
            elidedHandle);

    if (!profile.subtitle.isEmpty()) {
        painter.setFont(subFont);
        painter.setPen(QColor(210, 210, 220));
        const QString elidedSub = fmSub.elidedText(profile.subtitle, Qt::ElideRight, availTextW);
        painter.drawText(
                QRect(textStartX, cardRect.top() + padY + fmHandle.height() + qRound(4.0f * viewScale), availTextW, fmSub.height()),
                Qt::AlignLeft | Qt::AlignVCenter,
                elidedSub);
    }

    painter.restore();
}

void MasterVideoWidget::triggerSocialOverlay(int profileIndex) {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }

    m_otaOverlay.activeSocialIndex = qBound(0, profileIndex, m_otaOverlay.profiles.size() - 1);
    m_otaOverlay.socialVisible = true;
    m_otaOverlay.animStartMs = QDateTime::currentMSecsSinceEpoch();

    if (m_otaOverlay.animMode == OverlayAnim::RandomEachTrigger ||
        m_otaOverlay.animMode == OverlayAnim::BeatSync1 ||
        m_otaOverlay.animMode == OverlayAnim::BeatSync4) {
        const int pick = QRandomGenerator::global()->bounded(4);
        m_otaOverlay.latchedAnim = static_cast<OverlayAnim>(pick);
    } else {
        m_otaOverlay.latchedAnim = m_otaOverlay.animMode;
    }

    if (m_otaOverlay.randomColorMode) {
        const int randHue = QRandomGenerator::global()->bounded(360);
        m_otaOverlay.currentDynamicColor = QColor::fromHsv(randHue, 225, 250);
    } else {
        m_otaOverlay.currentDynamicColor = m_otaOverlay.profiles[m_otaOverlay.activeSocialIndex].brandColor;
    }

    syncToolbarStates();
    update();
    if (m_pProjectorWindow && m_pProjectorWindow->isVisible()) {
        m_pProjectorWindow->update();
    }
}

void MasterVideoWidget::onPromoLoopTimeout() {
    if (!m_otaOverlay.promoLoopActive) {
        if (m_pPromoLoopTimer && m_pPromoLoopTimer->isActive()) {
            m_pPromoLoopTimer->stop();
        }
        return;
    }
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }
    const int nextIdx = (m_otaOverlay.activeSocialIndex + 1) % m_otaOverlay.profiles.size();
    triggerSocialOverlay(nextIdx);
}

void MasterVideoWidget::initDefaultSocialProfiles() {
    m_otaOverlay.profiles = {
            {QStringLiteral("youtube"), QStringLiteral("YouTube"), QStringLiteral("YT"),
                    QStringLiteral("@YourChannel"), QStringLiteral("Subscribe on YouTube"), QColor(255, 0, 51)},
            {QStringLiteral("instagram"), QStringLiteral("Instagram"), QStringLiteral("IG"),
                    QStringLiteral("@YourHandle"), QStringLiteral("Follow on Instagram"), QColor(225, 48, 108)},
            {QStringLiteral("tiktok"), QStringLiteral("TikTok"), QStringLiteral("TT"),
                    QStringLiteral("@YourTikTok"), QStringLiteral("Follow for Live Sets"), QColor(0, 242, 234)},
            {QStringLiteral("facebook"), QStringLiteral("Facebook"), QStringLiteral("FB"),
                    QStringLiteral("https://fb.com"), QStringLiteral("Like & Share Live"), QColor(24, 119, 242)},
            {QStringLiteral("x"), QStringLiteral("X (Twitter)"), QStringLiteral("X"),
                    QStringLiteral("@YourHandle"), QStringLiteral("Follow Live Updates"), QColor(29, 161, 242)},
            {QStringLiteral("website"), QStringLiteral("Website / Booking"), QStringLiteral("WEB"),
                    QStringLiteral("https://yourdjwebsite.com"), QStringLiteral("Bookings & Mixes"), QColor(232, 93, 4)},
    };
}

void MasterVideoWidget::loadOverlaySettings() {
    QSettings settings(QStringLiteral("PhoenixVJ"), QStringLiteral("MasterVideoOverlays"));
    initDefaultSocialProfiles();

    for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
        const QString prefix = QStringLiteral("social/%1/").arg(m_otaOverlay.profiles[i].id);
        m_otaOverlay.profiles[i].handle = settings.value(prefix + QStringLiteral("handle"), m_otaOverlay.profiles[i].handle).toString();
        m_otaOverlay.profiles[i].subtitle = settings.value(prefix + QStringLiteral("subtitle"), m_otaOverlay.profiles[i].subtitle).toString();
        const QString colorHex = settings.value(prefix + QStringLiteral("color")).toString();
        if (!colorHex.isEmpty() && QColor::isValidColor(colorHex)) {
            m_otaOverlay.profiles[i].brandColor = QColor(colorHex);
        }
    }

    m_otaOverlay.activeSocialIndex = settings.value(QStringLiteral("ota/activeIndex"), 0).toInt();
    m_otaOverlay.animMode = static_cast<OverlayAnim>(settings.value(QStringLiteral("ota/animMode"), 0).toInt());
    m_otaOverlay.cycleIntervalSec = settings.value(QStringLiteral("ota/cycleIntervalSec"), 12).toInt();
    m_otaOverlay.promoLoopActive = settings.value(QStringLiteral("ota/promoLoopActive"), false).toBool();
    m_otaOverlay.randomColorMode = settings.value(QStringLiteral("ota/randomColorMode"), false).toBool();
    m_otaOverlay.fontFamily = settings.value(QStringLiteral("ota/fontFamily"), QStringLiteral("Arial")).toString();
    m_otaOverlay.fontSize = settings.value(QStringLiteral("ota/fontSize"), 24).toInt();
    m_otaOverlay.socialScale = settings.value(QStringLiteral("ota/socialScale"), 1.0).toFloat();
    m_otaOverlay.socialPos = settings.value(QStringLiteral("ota/socialPos"), QPointF(0.05, 0.78)).toPointF();

    m_otaOverlay.logoPath = settings.value(QStringLiteral("logo/path")).toString();
    m_otaOverlay.logoVisible = settings.value(QStringLiteral("logo/visible"), false).toBool();
    m_otaOverlay.logoScale = settings.value(QStringLiteral("logo/scale"), 1.0).toFloat();
    m_otaOverlay.logoPos = settings.value(QStringLiteral("logo/pos"), QPointF(0.84, 0.05)).toPointF();
    if (!m_otaOverlay.logoPath.isEmpty() && QFileInfo::exists(m_otaOverlay.logoPath)) {
        m_otaOverlay.logoImage = QImage(m_otaOverlay.logoPath);
    }

    m_lowerThirdTitle = settings.value(QStringLiteral("l3/title"), m_lowerThirdTitle).toString();
    m_lowerThirdSubtitle = settings.value(QStringLiteral("l3/subtitle"), m_lowerThirdSubtitle).toString();
    m_lowerThirdStyle = settings.value(QStringLiteral("l3/style"), m_lowerThirdStyle).toInt();
    m_lowerThirdFontFamily = settings.value(QStringLiteral("l3/fontFamily"), m_lowerThirdFontFamily).toString();
    m_lowerThirdScale = settings.value(QStringLiteral("l3/scale"), m_lowerThirdScale).toDouble();
    m_lowerThirdPos = settings.value(QStringLiteral("l3/pos"), m_lowerThirdPos).toPointF();
    const QString l3Col = settings.value(QStringLiteral("l3/color")).toString();
    if (!l3Col.isEmpty() && QColor::isValidColor(l3Col)) {
        m_lowerThirdAccentColor = QColor(l3Col);
    }

    m_overlayStyle = settings.value(QStringLiteral("ovl/style"), m_overlayStyle).toInt();
    m_overlayText = settings.value(QStringLiteral("ovl/text"), m_overlayText).toString();
    m_overlayFontFamily = settings.value(QStringLiteral("ovl/fontFamily"), m_overlayFontFamily).toString();
    m_overlayScale = settings.value(QStringLiteral("ovl/scale"), m_overlayScale).toDouble();
    m_overlayTextPos = settings.value(QStringLiteral("ovl/textPos"), m_overlayTextPos).toPointF();

    m_rgbSplashText = settings.value(QStringLiteral("splash/text"), m_rgbSplashText).toString();
    m_rgbSplashFontFamily = settings.value(QStringLiteral("splash/fontFamily"), m_rgbSplashFontFamily).toString();
    m_rgbSplashAnimMode = settings.value(QStringLiteral("splash/animMode"), m_rgbSplashAnimMode).toInt();

    if (m_otaOverlay.promoLoopActive && m_pPromoLoopTimer) {
        m_pPromoLoopTimer->setInterval(qMax(2, m_otaOverlay.cycleIntervalSec) * 1000);
        m_pPromoLoopTimer->start();
    }
}

void MasterVideoWidget::saveOverlaySettings() {
    QSettings settings(QStringLiteral("PhoenixVJ"), QStringLiteral("MasterVideoOverlays"));

    for (const auto& prof : m_otaOverlay.profiles) {
        const QString prefix = QStringLiteral("social/%1/").arg(prof.id);
        settings.setValue(prefix + QStringLiteral("handle"), prof.handle);
        settings.setValue(prefix + QStringLiteral("subtitle"), prof.subtitle);
        settings.setValue(prefix + QStringLiteral("color"), prof.brandColor.name());
    }

    settings.setValue(QStringLiteral("ota/activeIndex"), m_otaOverlay.activeSocialIndex);
    settings.setValue(QStringLiteral("ota/animMode"), static_cast<int>(m_otaOverlay.animMode));
    settings.setValue(QStringLiteral("ota/cycleIntervalSec"), m_otaOverlay.cycleIntervalSec);
    settings.setValue(QStringLiteral("ota/promoLoopActive"), m_otaOverlay.promoLoopActive);
    settings.setValue(QStringLiteral("ota/randomColorMode"), m_otaOverlay.randomColorMode);
    settings.setValue(QStringLiteral("ota/fontFamily"), m_otaOverlay.fontFamily);
    settings.setValue(QStringLiteral("ota/fontSize"), m_otaOverlay.fontSize);
    settings.setValue(QStringLiteral("ota/socialScale"), m_otaOverlay.socialScale);
    settings.setValue(QStringLiteral("ota/socialPos"), m_otaOverlay.socialPos);

    settings.setValue(QStringLiteral("logo/path"), m_otaOverlay.logoPath);
    settings.setValue(QStringLiteral("logo/visible"), m_otaOverlay.logoVisible);
    settings.setValue(QStringLiteral("logo/scale"), m_otaOverlay.logoScale);
    settings.setValue(QStringLiteral("logo/pos"), m_otaOverlay.logoPos);

    settings.setValue(QStringLiteral("l3/title"), m_lowerThirdTitle);
    settings.setValue(QStringLiteral("l3/subtitle"), m_lowerThirdSubtitle);
    settings.setValue(QStringLiteral("l3/style"), m_lowerThirdStyle);
    settings.setValue(QStringLiteral("l3/fontFamily"), m_lowerThirdFontFamily);
    settings.setValue(QStringLiteral("l3/scale"), m_lowerThirdScale);
    settings.setValue(QStringLiteral("l3/pos"), m_lowerThirdPos);
    settings.setValue(QStringLiteral("l3/color"), m_lowerThirdAccentColor.name());

    settings.setValue(QStringLiteral("ovl/style"), m_overlayStyle);
    settings.setValue(QStringLiteral("ovl/text"), m_overlayText);
    settings.setValue(QStringLiteral("ovl/fontFamily"), m_overlayFontFamily);
    settings.setValue(QStringLiteral("ovl/scale"), m_overlayScale);
    settings.setValue(QStringLiteral("ovl/textPos"), m_overlayTextPos);

    settings.setValue(QStringLiteral("splash/text"), m_rgbSplashText);
    settings.setValue(QStringLiteral("splash/fontFamily"), m_rgbSplashFontFamily);
    settings.setValue(QStringLiteral("splash/animMode"), m_rgbSplashAnimMode);
}


