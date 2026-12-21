#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTime>
#include <QDesktopServices>
#include <QDesktopWidget>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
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
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtGlobal>
#include <cmath>

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QtMultimedia/QAbstractVideoSurface>
#include <QtMultimedia/QCamera>
#include <QtMultimedia/QCameraImageCapture>
#include <QtMultimedia/QCameraInfo>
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
                    QVideoFrame::Format_RGB32,
                    QVideoFrame::Format_ARGB32,
                    QVideoFrame::Format_ARGB32_Premultiplied,
                    QVideoFrame::Format_RGB24,
                    QVideoFrame::Format_BGRA32,
                    QVideoFrame::Format_BGR32,
                    QVideoFrame::Format_YUV420P,
                    QVideoFrame::Format_NV12};
        }
        return {};
    }

    bool present(const QVideoFrame& frame) override {
        if (!frame.isValid()) {
            return false;
        }
        QVideoFrame copy(frame);
        if (!copy.map(QAbstractVideoBuffer::ReadOnly)) {
            return false;
        }
        QImage::Format imgFmt = QVideoFrame::imageFormatFromPixelFormat(copy.pixelFormat());
        QImage img;
        if (imgFmt != QImage::Format_Invalid) {
            img = QImage(copy.bits(), copy.width(), copy.height(), copy.bytesPerLine(), imgFmt).copy();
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

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    if (!m_isCustomFullScreen) {
        m_savedGeometry = geometry();
        showFullScreen();
        m_isCustomFullScreen = true;
    } else {
        showNormal();
        if (m_savedGeometry.isValid()) {
            setGeometry(m_savedGeometry);
        }
        m_isCustomFullScreen = false;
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
                m_pRgbSplashControl->setAndConfirm(m_rgbSplashEnabled ? 1.0 : 0.0);
        syncToolbarStates();
        update();
    });

    m_pNetManager = new QNetworkAccessManager(this);

    m_pPromoLoopTimer = new QTimer(this);
    connect(m_pPromoLoopTimer, &QTimer::timeout, this, &MasterVideoWidget::onPromoLoopTimeout);

    loadOverlaySettings();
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

        if (m_beatSyncEnabled) {
            bool b1 = m_pBeatActive1 && m_pBeatActive1->get() > 0.5;
            bool b2 = m_pBeatActive2 && m_pBeatActive2->get() > 0.5;
            bool anyBeat = b1 || b2;
            if (anyBeat && !m_wasBeatActive) {
                m_beatCounter++;
                if (m_beatCounter >= m_beatsPerTransition) {
                    m_beatCounter = 0;
                    triggerAutoTransition();
                }
            }
            m_wasBeatActive = anyBeat;
        }

        if (m_rgbSplashEnabled) {
            m_rgbPhase = (m_rgbPhase + 4) % 360;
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
// Context Menus & Quick Toolbars
// ============================================================================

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

    bindRightClick(m_pBtnFadeNow, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* randAct = menu.addAction(QStringLiteral("Random Transition Each Fade"));
        randAct->setCheckable(true);
        randAct->setChecked(m_randomTransition);
        connect(randAct, &QAction::triggered, this, [this](bool checked) {
            m_randomTransition = checked;
            if (m_pRandomTransitionControl) {
                m_pRandomTransitionControl->set(checked ? 1.0 : 0.0);
            }
        });

        QAction* beatAct = menu.addAction(QStringLiteral("Beat-Sync Auto Transition"));
        beatAct->setCheckable(true);
        beatAct->setChecked(m_beatSyncEnabled);
        connect(beatAct, &QAction::triggered, this, [this](bool checked) {
            m_beatSyncEnabled = checked;
            if (m_pBeatSyncControl) {
                m_pBeatSyncControl->set(checked ? 1.0 : 0.0);
            }
        });
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRec, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* toggleRec = menu.addAction(m_isRecording
                        ? QStringLiteral("Stop Video Recording")
                        : QStringLiteral("Start Video Recording"));
        connect(toggleRec, &QAction::triggered, this, [this]() {
            m_isRecording = !m_isRecording;
            syncToolbarStates();
            update();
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
                    QStringLiteral("MJPEG Stream URL:"), QLineEdit::Normal, m_wifiCamUrl, &ok);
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
        QAction* editAct = menu.addAction(QStringLiteral("Edit Lower-Third Text..."));
        connect(editAct, &QAction::triggered, this, &MasterVideoWidget::editLowerThirdText);
        menu.exec(globalPos);
    });

    bindRightClick(m_pBtnRgbSplash, [this, menuStyle](const QPoint& globalPos) {
        QMenu menu(this);
        menu.setStyleSheet(menuStyle);
        QAction* editAct = menu.addAction(QStringLiteral("Edit RGB Splash Text..."));
        connect(editAct, &QAction::triggered, this, &MasterVideoWidget::editSplashText);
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
        QAction* mgrAct = menu.addAction(QStringLiteral("Open OTA & Watermark Manager..."));
        connect(mgrAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);
        menu.exec(globalPos);
    });
}
// ============================================================================
// Split Pillar-Box Toolbars (Build, Geometry & State Sync)
// ============================================================================

void MasterVideoWidget::buildQuickToolbar() {
    auto createBar = [this](const QString& objName) {
        QWidget* bar = new QWidget(this);
        bar->setObjectName(objName);
        bar->setAttribute(Qt::WA_StyledBackground, true);
        bar->setStyleSheet(QStringLiteral(
                "QWidget { background-color: rgba(16, 16, 22, 200); border: 1px solid #32323E; border-radius: 6px; }"
                "QPushButton { background-color: #22222C; color: #EAEAEF; border: 1px solid #3C3C4A; border-radius: 4px; "
                "padding: 4px 6px; font-size: 10px; font-weight: bold; }"
                "QPushButton:hover { background-color: #2E2E3B; border-color: #E85D04; }"
                "QPushButton:checked { background-color: #E85D04; color: #FFFFFF; border-color: #FF7B29; }"));
        QVBoxLayout* layout = new QVBoxLayout(bar);
        layout->setContentsMargins(4, 4, 4, 4);
        layout->setSpacing(4);
        return bar;
    };

    if (!m_pLeftToolbar) {
        m_pLeftToolbar = createBar(QStringLiteral("LeftQuickToolbar"));
        QVBoxLayout* lLayout = qobject_cast<QVBoxLayout*>(m_pLeftToolbar->layout());

        m_pBtnTransitionDropdown = new QPushButton(QStringLiteral("MIX v"), m_pLeftToolbar);
        connect(m_pBtnTransitionDropdown, &QPushButton::clicked, this, [this]() {
            int nextMode = (static_cast<int>(m_transition) + 1) % 8;
            setTransitionMode(static_cast<TransitionMode>(nextMode));
            syncToolbarStates();
        });

        m_pBtnFadeNow = new QPushButton(QStringLiteral("FADE"), m_pLeftToolbar);
        connect(m_pBtnFadeNow, &QPushButton::clicked, this, &MasterVideoWidget::triggerAutoTransition);

        m_pBtnProjector = new QPushButton(QStringLiteral("OUT"), m_pLeftToolbar);
        m_pBtnProjector->setCheckable(true);
        connect(m_pBtnProjector, &QPushButton::clicked, this, &MasterVideoWidget::toggleProjectorWindow);

        m_pBtnRec = new QPushButton(QStringLiteral("REC"), m_pLeftToolbar);
        m_pBtnRec->setCheckable(true);
        connect(m_pBtnRec, &QPushButton::toggled, this, [this](bool on) {
            m_isRecording = on;
            syncToolbarStates();
            update();
        });

        lLayout->addWidget(m_pBtnTransitionDropdown);
        lLayout->addWidget(m_pBtnFadeNow);
        lLayout->addWidget(m_pBtnProjector);
        lLayout->addWidget(m_pBtnRec);
        lLayout->addStretch(1);
    }

    if (!m_pRightToolbar) {
        m_pRightToolbar = createBar(QStringLiteral("RightQuickToolbar"));
        QVBoxLayout* rLayout = qobject_cast<QVBoxLayout*>(m_pRightToolbar->layout());

        m_pBtnCamDropdown = new QPushButton(QStringLiteral("CAM v"), m_pRightToolbar);
        m_pBtnCamDropdown->setCheckable(true);
        connect(m_pBtnCamDropdown, &QPushButton::clicked, this, [this]() {
            if (m_cameraSource == 0) {
                startUsbCamera(0);
            } else {
                stopCameraDevice();
            }
            syncToolbarStates();
        });

        m_pBtnLowerThird = new QPushButton(QStringLiteral("L3RD"), m_pRightToolbar);
        m_pBtnLowerThird->setCheckable(true);
        connect(m_pBtnLowerThird, &QPushButton::toggled, this, [this](bool on) {
            m_lowerThirdEnabled = on;
            if (m_pLowerThirdControl) {
                m_pLowerThirdControl->set(on ? 1.0 : 0.0);
            }
            update();
        });

        m_pBtnOverlay = new QPushButton(QStringLiteral("OVL"), m_pRightToolbar);
        m_pBtnOverlay->setCheckable(true);
        connect(m_pBtnOverlay, &QPushButton::toggled, this, [this](bool on) {
            m_overlayEnabled = on;
            if (m_pOverlayControl) {
                m_pOverlayControl->set(on ? 1.0 : 0.0);
            }
            update();
        });

        m_pBtnRgbSplash = new QPushButton(QStringLiteral("RGB"), m_pRightToolbar);
        m_pBtnRgbSplash->setCheckable(true);
        connect(m_pBtnRgbSplash, &QPushButton::toggled, this, [this](bool on) {
            m_rgbSplashEnabled = on;
            if (m_pRgbSplashControl) {
                m_pRgbSplashControl->set(on ? 1.0 : 0.0);
            }
            update();
        });

        m_pBtnOtaSocial = new QPushButton(QStringLiteral("OTA"), m_pRightToolbar);
        m_pBtnOtaSocial->setCheckable(true);
        connect(m_pBtnOtaSocial, &QPushButton::clicked, this, &MasterVideoWidget::openOverlayManagerDialog);

        rLayout->addWidget(m_pBtnCamDropdown);
        rLayout->addWidget(m_pBtnLowerThird);
        rLayout->addWidget(m_pBtnOverlay);
        rLayout->addWidget(m_pBtnRgbSplash);
        rLayout->addWidget(m_pBtnOtaSocial);
        rLayout->addStretch(1);
    }

    updateToolbarGeometry();
    syncToolbarStates();
}

// ============================================================================
// USB & Wi-Fi Camera Capture
// ============================================================================

void MasterVideoWidget::startUsbCamera(int deviceIndex) {
    stopCameraDevice();

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
    if (deviceIndex < 0 || deviceIndex >= cameras.size()) {
        qWarning() << "[PhoenixVJ] Invalid USB camera index:" << deviceIndex
                   << "Available cameras:" << cameras.size();
        syncToolbarStates();
        return;
    }

    m_pUsbCamera = new QCamera(cameras.at(deviceIndex), this);
    auto* surface = new CameraFrameSurface([this](const QImage& frame) {
        if (!frame.isNull()) {
            {
                QMutexLocker locker(&m_cameraMutex);
                m_latestCameraFrame = frame;
            }
            QMetaObject::invokeMethod(this, "update", Qt::QueuedConnection);
        }
    }, m_pUsbCamera);

    m_pUsbCamera->setViewfinder(surface);
    m_pUsbCamera->start();

    {
        QMutexLocker locker(&m_cameraMutex);
        m_latestCameraFrame = QImage();
    }
    m_cameraSource = (deviceIndex == 0) ? 1 : 2;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(static_cast<double>(m_cameraSource));
    }
    syncToolbarStates();
    update();
#else
    Q_UNUSED(deviceIndex);
    qWarning() << "[PhoenixVJ] USB camera capture requires Qt6 QMediaCaptureSession/QVideoSink";
#endif
}

void MasterVideoWidget::stopCameraDevice() {
    if (m_pUsbCaptureTimer) {
        m_pUsbCaptureTimer->stop();
    }
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    if (m_pUsbImageCapture) {
        delete m_pUsbImageCapture;
        m_pUsbImageCapture = nullptr;
    }
    if (m_pUsbCamera) {
        m_pUsbCamera->stop();
        delete m_pUsbCamera;
        m_pUsbCamera = nullptr;
    }
#endif
    if (m_pWifiCamReply) {
        QNetworkReply* reply = m_pWifiCamReply;
        m_pWifiCamReply = nullptr;
        reply->abort();
        reply->deleteLater();
    }
    m_mjpegBuffer.clear();
    {
        QMutexLocker locker(&m_cameraMutex);
        m_latestCameraFrame = QImage();
    }
    m_cameraSource = 0;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(0.0);
    }
    syncToolbarStates();
    update();
}

void MasterVideoWidget::startWifiCamera(const QString& streamUrl) {
    stopCameraDevice();
    if (!m_pNetManager) {
        m_pNetManager = new QNetworkAccessManager(this);
    }

    QUrl parsedUrl = QUrl::fromUserInput(streamUrl.trimmed());
    if (!parsedUrl.isValid() || parsedUrl.host().isEmpty()) {
        qWarning() << "[PhoenixVJ] Invalid Wi-Fi Camera URL:" << streamUrl;
        syncToolbarStates();
        return;
    }

    if (parsedUrl.path().isEmpty() || parsedUrl.path() == QStringLiteral("/")) {
        if (parsedUrl.port() == 4747) {
            parsedUrl.setPath(QStringLiteral("/mjpegfeed"));
        } else {
            if (parsedUrl.port() == -1) {
                parsedUrl.setPort(8080);
            }
            parsedUrl.setPath(QStringLiteral("/video"));
        }
    }

    m_wifiCamUrl = parsedUrl.toString();
    m_mjpegBuffer.clear();
    {
        QMutexLocker locker(&m_cameraMutex);
        m_latestCameraFrame = QImage();
    }
    m_cameraSource = 3;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(3.0);
    }
    syncToolbarStates();
    update();

    QNetworkRequest request(parsedUrl);
    request.setRawHeader("User-Agent", "PhoenixVJ-Mixxx/2.4");
    request.setRawHeader("Connection", "keep-alive");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
            QNetworkRequest::NoLessSafeRedirectPolicy);

    QPointer<QNetworkReply> reply = m_pNetManager->get(request);
    m_pWifiCamReply = reply;

    connect(reply, &QNetworkReply::readyRead, this, [this, reply]() {
        if (!reply || reply != m_pWifiCamReply) {
            return;
        }
        m_mjpegBuffer.append(reply->readAll());

        if (m_mjpegBuffer.size() > 2 * 1024 * 1024) {
            m_mjpegBuffer.clear();
            return;
        }

        const QByteArray soi = QByteArray::fromHex("ffd8");
        const QByteArray eoi = QByteArray::fromHex("ffd9");

        bool gotFrame = false;
        while (true) {
            int start = m_mjpegBuffer.indexOf(soi);
            if (start < 0) {
                m_mjpegBuffer.clear();
                break;
            }
            int end = m_mjpegBuffer.indexOf(eoi, start + 2);
            if (end < 0) {
                if (start > 0) {
                    m_mjpegBuffer.remove(0, start);
                }
                break;
            }

            QByteArray jpegData = m_mjpegBuffer.mid(start, (end + 2) - start);
            m_mjpegBuffer.remove(0, end + 2);

            QImage frame;
            if (frame.loadFromData(jpegData, "JPEG")) {
                QMutexLocker locker(&m_cameraMutex);
                
                m_latestCameraFrame = frame;
                gotFrame = true;
            }
        }
        if (gotFrame) {
            update();
        }
    });

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (reply && reply->error() != QNetworkReply::NoError &&
                reply->error() != QNetworkReply::OperationCanceledError) {
            qWarning() << "[PhoenixVJ] Wi-Fi Camera stream error:" << reply->errorString();
        }
        if (reply == m_pWifiCamReply) {
            m_pWifiCamReply = nullptr;
        }
        if (reply) {
            reply->deleteLater();
        }
    });
}

// ============================================================================
// Toolbar Sync, Layout & Window Events
// ============================================================================

void MasterVideoWidget::syncToolbarStates() {
    if (!m_pLeftToolbar && !m_pRightToolbar) {
        return;
    }

    if (m_pBtnTransitionDropdown) {
        m_pBtnTransitionDropdown->setText(
                QStringLiteral("Trans: %1 ▾").arg(transitionModeLabel(m_transition)));
    }

    if (m_pBtnCamDropdown) {
        QSignalBlocker blocker(m_pBtnCamDropdown);
        m_pBtnCamDropdown->setChecked(m_cameraSource > 0);
        if (m_cameraSource == 0) m_pBtnCamDropdown->setText(QStringLiteral("CAM: OFF ▾"));
        else if (m_cameraSource == 1) m_pBtnCamDropdown->setText(QStringLiteral("CAM 1 ▾"));
        else if (m_cameraSource == 2) m_pBtnCamDropdown->setText(QStringLiteral("CAM 2 ▾"));
        else m_pBtnCamDropdown->setText(QStringLiteral("WIFI CAM ▾"));
    }

    if (m_pBtnLowerThird) {
        QSignalBlocker blocker(m_pBtnLowerThird);
        m_pBtnLowerThird->setChecked(m_lowerThirdEnabled);
    }
    if (m_pBtnOtaSocial) {
        QSignalBlocker blocker(m_pBtnOtaSocial);
        m_pBtnOtaSocial->setChecked(m_otaOverlay.socialVisible);
    }
    if (m_pBtnOverlay) {
        QSignalBlocker blocker(m_pBtnOverlay);
        m_pBtnOverlay->setChecked(m_overlayEnabled);
    }
    if (m_pBtnRgbSplash) {
        QSignalBlocker blocker(m_pBtnRgbSplash);
        m_pBtnRgbSplash->setChecked(m_rgbSplashEnabled);
    }
    if (m_pBtnProjector) {
        QSignalBlocker blocker(m_pBtnProjector);
        m_pBtnProjector->setChecked(m_pProjectorWindow && m_pProjectorWindow->isVisible());
    }
    if (m_pBtnRec) {
        QSignalBlocker blocker(m_pBtnRec);
        m_pBtnRec->setChecked(m_isRecording);
        m_pBtnRec->setText(m_isRecording ? QStringLiteral("STOP") : QStringLiteral("REC"));
    }
}

void MasterVideoWidget::updateToolbarGeometry() {
    const int barWidth = 96;
    const int margin = 4;
    const int barHeight = qMax(130, height() - (margin * 2));
    const bool visible = m_toolbarPinned || underMouse();

    if (m_pLeftToolbar) {
        m_pLeftToolbar->setGeometry(margin, margin, barWidth, barHeight);
        m_pLeftToolbar->setVisible(visible);
    }
    if (m_pRightToolbar) {
        m_pRightToolbar->setGeometry(
                qMax(margin, width() - barWidth - margin),
                margin,
                barWidth,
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
        if (m_pLeftToolbar) {
            m_pLeftToolbar->hide();
        }
        if (m_pRightToolbar) {
            m_pRightToolbar->hide();
        }
    }
}

void MasterVideoWidget::editLowerThirdText() {
    bool ok1 = false;
    QString title = QInputDialog::getText(
            this,
            QStringLiteral("Lower Third Headline"),
            QStringLiteral("Headline text:"),
            QLineEdit::Normal,
            m_lowerThirdTitle,
            &ok1);
    if (ok1 && !title.trimmed().isEmpty()) {
        m_lowerThirdTitle = title.trimmed();
    }

    bool ok2 = false;
    QString sub = QInputDialog::getText(
            this,
            QStringLiteral("Lower Third Subtitle"),
            QStringLiteral("Subtitle / DJ Handle:"),
            QLineEdit::Normal,
            m_lowerThirdSubtitle,
            &ok2);
    if (ok2) {
        m_lowerThirdSubtitle = sub.trimmed();
    }
    m_lowerThirdEnabled = true;
    if (m_pLowerThirdControl) m_pLowerThirdControl->set(1.0);
    saveOverlaySettings();
    update();
}

void MasterVideoWidget::editSplashText() {
    bool ok = false;
    QString txt = QInputDialog::getMultiLineText(
            this,
            QStringLiteral("RGB Billboard Splash Text"),
            QStringLiteral("Enter full-screen billboard message:"),
            m_rgbSplashText,
            &ok);
    if (ok && !txt.trimmed().isEmpty()) {
        m_rgbSplashText = txt.trimmed();
        m_rgbSplashEnabled = true;
        if (m_pRgbSplashControl) m_pRgbSplashControl->set(1.0);
        update();
    }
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

    QAction* editSocialAct = menu.addAction(QStringLiteral("OTA Social & Watermark Manager..."));
    connect(editSocialAct, &QAction::triggered, this, &MasterVideoWidget::openOverlayManagerDialog);

    QAction* editSplashAct = menu.addAction(QStringLiteral("Edit RGB Billboard Splash Text..."));
    connect(editSplashAct, &QAction::triggered, this, &MasterVideoWidget::editSplashText);

    QAction* editL3Act = menu.addAction(QStringLiteral("Edit Lower Third Text..."));
    connect(editL3Act, &QAction::triggered, this, &MasterVideoWidget::editLowerThirdText);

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
