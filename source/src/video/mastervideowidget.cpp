#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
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
        QImage img;
        if (imgFmt != QImage::Format_Invalid) {
            img = QImage(copy.bits(), copy.width(), copy.height(), copy.bytesPerLine(), imgFmt).copy();
        }
        copy.unmap();
        if (!img.isNull()) {
            m_onFrame(img);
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

// ============================================================================
// Built-In Libavformat / Libavcodec MP4 Recorder
// ============================================================================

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
