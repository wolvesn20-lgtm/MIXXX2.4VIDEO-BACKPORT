#include "video/mastervideowidget.h"
#include "video/videowidget.h"

#include <QAction>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFontDialog>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMenu>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainterPath>
#include <QPointer>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <QtDebug>
#include <QtGlobal>
#include <QtMath>
#include <cmath>
#include <functional>

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QtMultimedia/QAbstractVideoSurface>
#include <QtMultimedia/QCameraInfo>
#include <QtMultimedia/QVideoFrame>
#include <QtMultimedia/QVideoSurfaceFormat>
#else
#include <QtMultimedia/QCameraDevice>
#include <QtMultimedia/QMediaDevices>
#endif

namespace {

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
class CameraFrameSurface : public QAbstractVideoSurface {
  public:
    explicit CameraFrameSurface(std::function<void(const QImage&)> onFrame, QObject* parent = nullptr)
            : QAbstractVideoSurface(parent), m_onFrame(std::move(onFrame)) {}

    QList<QVideoFrame::PixelFormat> supportedPixelFormats(
            QAbstractVideoBuffer::HandleType handleType = QAbstractVideoBuffer::NoHandle) const override {
        if (handleType != QAbstractVideoBuffer::NoHandle) {
            return {};
        }
        return {
            QVideoFrame::Format_ARGB32,
            QVideoFrame::Format_ARGB32_Premultiplied,
            QVideoFrame::Format_RGB32,
            QVideoFrame::Format_RGB24,
            QVideoFrame::Format_BGR32,
            QVideoFrame::Format_BGRA32
        };
    }

    bool present(const QVideoFrame& frame) override {
        if (!frame.isValid()) {
            return false;
        }
        QVideoFrame copy(frame);
        if (!copy.map(QAbstractVideoBuffer::ReadOnly)) {
            return false;
        }
        QImage::Format imgFormat = QVideoFrame::imageFormatFromPixelFormat(copy.pixelFormat());
        QImage img;
        if (imgFormat != QImage::Format_Invalid) {
            img = QImage(copy.bits(), copy.width(), copy.height(), copy.bytesPerLine(), imgFormat).copy();
        }
        copy.unmap();

        if (!img.isNull() && m_onFrame) {
            m_onFrame(img);
        }
        return true;
    }

  private:
    std::function<void(const QImage&)> m_onFrame;
};
#endif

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
    switch (mode) {
        case MasterVideoWidget::TransitionMode::Mix:            return QStringLiteral("Mix");
        case MasterVideoWidget::TransitionMode::WipeHorizontal: return QStringLiteral("Wipe H");
        case MasterVideoWidget::TransitionMode::WipeVertical:   return QStringLiteral("Wipe V");
        case MasterVideoWidget::TransitionMode::Cut:            return QStringLiteral("Cut");
        case MasterVideoWidget::TransitionMode::Zoom:           return QStringLiteral("Zoom");
        case MasterVideoWidget::TransitionMode::LumaFade:       return QStringLiteral("Luma");
        case MasterVideoWidget::TransitionMode::SlidePush:      return QStringLiteral("Slide");
        case MasterVideoWidget::TransitionMode::RgbGlitch:      return QStringLiteral("Glitch");
    }
    return QStringLiteral("Mix");
}

} // namespace

// ============================================================================
// ProjectorWindow Implementation
// ============================================================================

ProjectorWindow::ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent)
        : QWidget(parent, Qt::Window),
          m_pMaster(pMaster) {
    setWindowTitle(QStringLiteral("Phoenix Master Video Output"));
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

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    if (!m_isCustomFullScreen) {
        m_savedGeometry = geometry();
        m_isCustomFullScreen = true;

        QScreen* pScreen = windowHandle() ? windowHandle()->screen() : QGuiApplication::primaryScreen();
        QRect screenGeom = pScreen ? pScreen->geometry() : QRect(0, 0, 1280, 720);

        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        setGeometry(screenGeom);
        show();
        raise();
        activateWindow();
    } else {
        m_isCustomFullScreen = false;

        setWindowFlags(Qt::Window);
        if (m_savedGeometry.isValid()) {
            setGeometry(m_savedGeometry);
        } else {
            resize(1280, 720);
        }
        show();
        raise();
        activateWindow();
    }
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
    setToolTip(QStringLiteral("Double-click: Pop out Phoenix Projector | Drag Overlays to Reposition"));

    m_pCrossfader = new ControlProxy(ConfigKey("[Master]", "crossfader"), this);
    m_pVol1 = new ControlProxy(ConfigKey("[Channel1]", "volume"), this);
    m_pVol2 = new ControlProxy(ConfigKey("[Channel2]", "volume"), this);
    m_pPlay1 = new ControlProxy(ConfigKey("[Channel1]", "play"), this);
    m_pPlay2 = new ControlProxy(ConfigKey("[Channel2]", "play"), this);
    m_pBeatActive1 = new ControlProxy(ConfigKey("[Channel1]", "beat_active"), this);
    m_pBeatActive2 = new ControlProxy(ConfigKey("[Channel2]", "beat_active"), this);

    m_pTransitionControl = new ControlObject(ConfigKey("[Master]", "video_transition"));
    m_pTransitionControl->set(0.0);

    m_pUpfaderPreviewControl = new ControlObject(ConfigKey("[Master]", "video_upfader_preview"));
    m_pUpfaderPreviewControl->set(1.0);

    m_pCueTransitionControl = new ControlObject(ConfigKey("[Master]", "video_transition_cue"));
    m_pCueTransitionControl->set(0.0);

    m_pAutoPlayControl = new ControlObject(ConfigKey("[Master]", "video_auto_play"));
    m_pAutoPlayControl->set(1.0);

    m_pRandomTransitionControl = new ControlObject(ConfigKey("[Master]", "video_random_transition"));
    m_pRandomTransitionControl->set(0.0);

    m_pRandomSweepControl = new ControlObject(ConfigKey("[Master]", "video_random_sweep"));
    m_pRandomSweepControl->set(0.0);

    m_pBeatSyncControl = new ControlObject(ConfigKey("[Master]", "video_beat_sync"));
    m_pBeatSyncControl->set(0.0);

    m_pCameraSourceControl = new ControlObject(ConfigKey("[Master]", "video_camera_source"));
    m_pCameraSourceControl->set(0.0);

    m_pLowerThirdControl = new ControlObject(ConfigKey("[Master]", "video_lower_third"));
    m_pLowerThirdControl->set(0.0);

    m_pOverlayControl = new ControlObject(ConfigKey("[Master]", "video_overlay"));
    m_pOverlayControl->set(0.0);

    m_pRgbSplashControl = new ControlObject(ConfigKey("[Master]", "video_rgb_splash"));
    m_pRgbSplashControl->set(0.0);

    initDefaultSocialProfiles();
    loadOverlaySettings();

    m_pPromoLoopTimer = new QTimer(this);
    m_pPromoLoopTimer->setInterval(8000);
    connect(m_pPromoLoopTimer, &QTimer::timeout, this, &MasterVideoWidget::onPromoLoopTimeout);
    if (m_otaPromoLoopEnabled) {
        m_pPromoLoopTimer->start();
    }

    buildQuickToolbar();

    QTimer* pRefreshTimer = new QTimer(this);
    connect(pRefreshTimer, &QTimer::timeout, this, [this]() {
        m_rgbPhase = (m_rgbPhase + 6) % 360;

        if (m_pTransitionControl) {
            int modeVal = qBound(0, static_cast<int>(m_pTransitionControl->get()), 7);
            m_transition = static_cast<TransitionMode>(modeVal);
        }
        if (m_pUpfaderPreviewControl) {
            bool wantPreview = m_pUpfaderPreviewControl->get() > 0.5;
            if (wantPreview != VideoWidget::isUpfaderPreviewEnabled()) {
                VideoWidget::setUpfaderPreviewEnabled(wantPreview);
            }
        }
        if (m_pCueTransitionControl) {
            m_cueTransition = m_pCueTransitionControl->get() > 0.5;
        }
        if (m_pAutoPlayControl) {
            m_autoPlayEnabled = m_pAutoPlayControl->get() > 0.5;
        }
        if (m_pRandomTransitionControl) {
            m_randomTransition = m_pRandomTransitionControl->get() > 0.5;
        }
        if (m_pRandomSweepControl) {
            m_randomSweepTransition = m_pRandomSweepControl->get() > 0.5;
        }
        if (m_pBeatSyncControl) {
void MasterVideoWidget::setupUniqueButtonContextMenus() {
    auto bindRightClick = [](QWidget* btn, std::function<void(const QPoint&)> handler) {
        if (!btn) return;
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

    // 1. ● REC: Choose Output Folder / Resolution
    bindRightClick(m_pBtnRec, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* openFolderAct = menu.addAction(QStringLiteral("Open Recordings Folder"));
        QAction* res720Act = menu.addAction(QStringLiteral("Resolution: 1280x720 (HD)"));
        QAction* res1080Act = menu.addAction(QStringLiteral("Resolution: 1920x1080 (Full HD)"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == openFolderAct) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(
                    QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)));
        } else if (chosen == res720Act) {
            m_recWidth = 1280;
            m_recHeight = 720;
        } else if (chosen == res1080Act) {
            m_recWidth = 1920;
            m_recHeight = 1080;
        }
    });

    // 2. TRANSITION: Quick Reset to Mix
    bindRightClick(m_pBtnTransitionDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* resetAct = menu.addAction(QStringLiteral("Reset Transition to Mix"));
        if (menu.exec(globalPos) == resetAct) {
            setTransitionMode(TransitionMode::Mix);
        }
    });

    // 3. FADE: Toggle Auto-Fade Duration (1s / 2s / 4s)
    bindRightClick(m_pBtnFadeNow, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* f1 = menu.addAction(QStringLiteral("Auto-Fade Speed: 1.0s"));
        QAction* f2 = menu.addAction(QStringLiteral("Auto-Fade Speed: 2.0s"));
        QAction* f4 = menu.addAction(QStringLiteral("Auto-Fade Speed: 4.0s"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == f1) m_fadeDurationMs = 1000;
        else if (chosen == f2) m_fadeDurationMs = 2000;
        else if (chosen == f4) m_fadeDurationMs = 4000;
    });

    // 4. PHOENIX OUT: Pin Toolbar
    bindRightClick(m_pBtnProjector, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* pinAct = menu.addAction(QStringLiteral("Pin Quick Toolbar"));
        pinAct->setCheckable(true);
        pinAct->setChecked(m_toolbarPinned);
        if (menu.exec(globalPos) == pinAct) {
            m_toolbarPinned = pinAct->isChecked();
            updateToolbarGeometry();
        }
    });

    // 5. CAM: Set Wi-Fi URL & Toggle PiP
    bindRightClick(m_pBtnCamDropdown, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* urlAct = menu.addAction(QStringLiteral("Set Wi-Fi Stream URL..."));
        QAction* pipAct = menu.addAction(QStringLiteral("Picture-in-Picture (PiP) Mode"));
        pipAct->setCheckable(true);
        pipAct->setChecked(m_cameraPipMode);
        QAction* chosen = menu.exec(globalPos);
        if (chosen == urlAct) {
            bool ok = false;
            QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera Stream"),
                    QStringLiteral("MJPEG URL (e.g. http://192.168.0.43:8080):"),
                    QLineEdit::Normal, m_wifiCamUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                startWifiCamera(url.trimmed());
            }
        } else if (chosen == pipAct) {
            m_cameraPipMode = pipAct->isChecked();
            update();
        }
    });

    // 6. LOWER 3RD: Edit Lower Third Text
    bindRightClick(m_pBtnLowerThird, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit Lower Third Text..."));
        if (menu.exec(globalPos) == editAct) {
            editLowerThirdText();
        }
    });

    // 7. OTA SOCIAL: Configure Social Profiles, Logo & Cycle Handle
    bindRightClick(m_pBtnOtaSocial, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* cfgAct = menu.addAction(QStringLiteral("Configure Social Handles & Logo..."));
        QAction* nextAct = menu.addAction(QStringLiteral("Cycle to Next Handle Now"));
        QAction* resetAct = menu.addAction(QStringLiteral("Reset Badge & Logo Positions"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == cfgAct) {
            openSocialManagerDialog();
        } else if (chosen == nextAct) {
            m_otaSocialEnabled = true;
            onPromoLoopTimeout();
            syncToolbarStates();
            update();
        } else if (chosen == resetAct) {
            m_otaSocialPos = QPointF(0.04, 0.86);
            m_otaLogoPos = QPointF(0.82, 0.05);
            saveOverlaySettings();
            update();
        }
    });

    // 8. OVERLAY: Cycle Style / Reset Position
    bindRightClick(m_pBtnOverlay, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* cycleAct = menu.addAction(QStringLiteral("Cycle Overlay Style (Neon / Scanlines / Text)"));
        QAction* textAct = menu.addAction(QStringLiteral("Edit Custom Overlay Text..."));
        QAction* resetPosAct = menu.addAction(QStringLiteral("Reset Overlay Position"));
        QAction* chosen = menu.exec(globalPos);
        if (chosen == cycleAct) {
            m_overlayStyle = (m_overlayStyle + 1) % 3;
            m_overlayEnabled = true;
            if (m_pOverlayControl) m_pOverlayControl->set(1.0);
            syncToolbarStates();
            update();
        } else if (chosen == textAct) {
            bool ok = false;
            QString txt = QInputDialog::getText(this, QStringLiteral("Custom Overlay Text"),
                    QStringLiteral("Overlay Label:"), QLineEdit::Normal, m_overlayText, &ok);
            if (ok && !txt.trimmed().isEmpty()) {
                m_overlayText = txt.trimmed();
                m_overlayStyle = 2;
                m_overlayEnabled = true;
                if (m_pOverlayControl) m_pOverlayControl->set(1.0);
                syncToolbarStates();
                update();
            }
        } else if (chosen == resetPosAct) {
            m_overlayTextPos = QPointF(0.05, 0.05);
            update();
        }
    });

    // 9. RGB SPLASH: Edit RGB Billboard Text
    bindRightClick(m_pBtnRgbSplash, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu;
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit RGB Splash Text..."));
        if (menu.exec(globalPos) == editAct) {
            editSplashText();
        }
    });

    // Left-click: Camera Source Switcher
    connect(m_pBtnCamDropdown, &QPushButton::clicked, this, [this, menuStyle]() {
        QMenu camMenu(this);
        camMenu.setStyleSheet(menuStyle);

        QAction* offAct = camMenu.addAction(QStringLiteral("Camera Off (Decks Only)"));
        QAction* cam1Act = camMenu.addAction(QStringLiteral("Camera 1 (Built-in / USB)"));
        QAction* cam2Act = camMenu.addAction(QStringLiteral("Camera 2 (External USB)"));
        QAction* wifiAct = camMenu.addAction(QStringLiteral("Camera 3 (Wi-Fi MJPEG Stream)"));
        camMenu.addSeparator();
        QAction* setUrlAct = camMenu.addAction(QStringLiteral("Set Wi-Fi Stream URL..."));

        offAct->setCheckable(true);  offAct->setChecked(m_cameraSource == 0);
        cam1Act->setCheckable(true); cam1Act->setChecked(m_cameraSource == 1);
        cam2Act->setCheckable(true); cam2Act->setChecked(m_cameraSource == 2);
        wifiAct->setCheckable(true); wifiAct->setChecked(m_cameraSource == 3);

        QAction* chosen = camMenu.exec(m_pBtnCamDropdown->mapToGlobal(
                QPoint(0, m_pBtnCamDropdown->height())));
        if (!chosen) {
            syncToolbarStates();
            return;
        }

        if (chosen == setUrlAct) {
            bool ok = false;
            QString url = QInputDialog::getText(this, QStringLiteral("Wi-Fi Camera Stream"),
                    QStringLiteral("Enter MJPEG Stream URL (e.g., http://192.168.0.43:8080):"),
                    QLineEdit::Normal, m_wifiCamUrl, &ok);
            if (ok && !url.trimmed().isEmpty()) {
                startWifiCamera(url);
            }
        } else if (chosen == offAct) {
            stopCameraDevice();
        } else if (chosen == cam1Act) {
            startUsbCamera(0);
        } else if (chosen == cam2Act) {
            startUsbCamera(1);
        } else if (chosen == wifiAct) {
            startWifiCamera(m_wifiCamUrl);
        }
        syncToolbarStates();
    });
}

// ============================================================================
// Camera Capture (USB QAbstractVideoSurface & Wi-Fi MJPEG)
// ============================================================================

void MasterVideoWidget::startUsbCamera(int deviceIndex) {
    stopCameraDevice();

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
    if (deviceIndex < 0 || deviceIndex >= cameras.size()) {
