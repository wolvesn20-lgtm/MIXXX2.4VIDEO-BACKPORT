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
#include <QDialogButtonBox>
#include <QGroupBox>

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
    const QRect canvas = compute16x9Canvas(rect());
    const int margin = 4;

    // Exact width of the blank black pillar-box regions on the left and right of the 16:9 video
    const int leftSpace = canvas.left() - (margin * 2);
    const int rightSpace = (width() - canvas.right() - 1) - (margin * 2);
    const bool hasPillarBoxSpace = (leftSpace >= 52 && rightSpace >= 52);

    // Fit cleanly inside the blank pillar-box panels (or fall back to 72px hover overlay if 16:9 fills widget)
    const int leftBarW = hasPillarBoxSpace ? qBound(52, leftSpace, 120) : 72;
    const int rightBarW = hasPillarBoxSpace ? qBound(52, rightSpace, 120) : 72;
    const int barHeight = qMax(130, height() - (margin * 2));

    // Always visible when sitting inside the blank pillar-box margins; hover/pinned otherwise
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
        if (m_pLeftToolbar) {
            m_pLeftToolbar->hide();
        }
        if (m_pRightToolbar) {
            m_pRightToolbar->hide();
        }
    }
}
void MasterVideoWidget::openOverlayManagerDialog() {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("OTA Social & Watermark Manager"));
    dlg.setMinimumWidth(460);

    auto* mainLayout = new QVBoxLayout(&dlg);

    // --- 1. Social Lower-Third Controls ---
    auto* socialGroup = new QGroupBox(tr("Social Lower-Third"), &dlg);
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
        if (idx < 0 || idx >= m_otaOverlay.profiles.size()) {
            return;
        }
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

    // --- 2. Animation & Typography ---
    auto* animCombo = new QComboBox(socialGroup);
    animCombo->addItem(tr("Slide Left"), static_cast<int>(OverlayAnim::SlideLeft));
    animCombo->addItem(tr("Slide Up"), static_cast<int>(OverlayAnim::SlideUp));
    animCombo->addItem(tr("Fade"), static_cast<int>(OverlayAnim::Fade));
    animCombo->addItem(tr("RGB Pulse"), static_cast<int>(OverlayAnim::RgbPulse));
    animCombo->addItem(tr("Random Each Trigger"), static_cast<int>(OverlayAnim::RandomEachTrigger));
    const int animIdx = animCombo->findData(static_cast<int>(m_otaOverlay.animMode));
    if (animIdx >= 0) {
        animCombo->setCurrentIndex(animIdx);
    }
    socialForm->addRow(tr("Animation:"), animCombo);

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

    mainLayout->addWidget(socialGroup);

    // --- 3. Corner Logo / Watermark Controls ---
    auto* logoGroup = new QGroupBox(tr("Corner Logo / Watermark"), &dlg);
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
                &dlg,
                tr("Select Watermark Image"),
                m_otaOverlay.logoPath,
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

    mainLayout->addWidget(logoGroup);

    // --- Helper to Apply UI State to m_otaOverlay ---
    auto applySettings = [&](bool forceTrigger) {
        saveCurrentProfileFields();

        m_otaOverlay.activeSocialIndex = profileCombo->currentIndex();
        m_otaOverlay.socialVisible = visibleCheck->isChecked();
        m_otaOverlay.promoLoopActive = promoLoopCheck->isChecked();
        m_otaOverlay.animMode = static_cast<OverlayAnim>(animCombo->currentData().toInt());
        m_otaOverlay.randomColorMode = randomColorCheck->isChecked();
        m_otaOverlay.fontFamily = fontCombo->currentFont().family();
        m_otaOverlay.fontSize = fontSizeSpin->value();
        m_otaOverlay.socialScale = static_cast<float>(socialScaleSpin->value());

        m_otaOverlay.logoVisible = logoVisibleCheck->isChecked() && !m_otaOverlay.logoImage.isNull();
        m_otaOverlay.logoScale = static_cast<float>(logoScaleSpin->value());

        if (m_pPromoLoopTimer) {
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

    // --- Dialog Buttons ---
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

    // Full-screen camera background when not in PiP mode
    if (m_cameraSource > 0 && !m_cameraPipMode) {
        renderCameraLayer(painter, targetRect);
    }

    int mode = static_cast<int>(m_transition);
    if (mode == 0) {
        // 0: Mix
        drawCentered(painter, targetRect, frame1, (1.0 - xfader) * upfader1);
        drawCentered(painter, targetRect, frame2, xfader * upfader2);
    } else if (mode == 1) {
        // 1: Horizontal Wipe
        drawCentered(painter, targetRect, frame1, upfader1);
        int splitX = qRound(targetRect.width() * xfader);
        if (splitX > 0 && !frame2.isNull()) {
            painter.save();
            painter.setClipRect(QRect(targetRect.x(), targetRect.y(), splitX, targetRect.height()));
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 2) {
        // 2: Vertical Wipe
        drawCentered(painter, targetRect, frame1, upfader1);
        int splitY = qRound(targetRect.height() * xfader);
        if (splitY > 0 && !frame2.isNull()) {
            painter.save();
            painter.setClipRect(QRect(targetRect.x(), targetRect.y(), targetRect.width(), splitY));
            drawCentered(painter, targetRect, frame2, upfader2);
            painter.restore();
        }
    } else if (mode == 3) {
        // 3: Hard Cut
        if (xfader < 0.5) {
            drawCentered(painter, targetRect, frame1, upfader1);
        } else {
            drawCentered(painter, targetRect, frame2, upfader2);
        }
    } else if (mode == 4) {
        // 4: Zoom / Iris Expand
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
        // 5: Luma / Dip to Black
        if (xfader < 0.5) {
            drawCentered(painter, targetRect, frame1, (1.0 - xfader * 2.0) * upfader1);
        } else {
            drawCentered(painter, targetRect, frame2, ((xfader - 0.5) * 2.0) * upfader2);
        }
    } else if (mode == 6) {
        // 6: Slide Push
        int offset = qRound(targetRect.width() * xfader);
        drawCentered(painter, targetRect.translated(-offset, 0), frame1, upfader1);
        drawCentered(painter, targetRect.translated(targetRect.width() - offset, 0), frame2, upfader2);
    } else {
        // 7: RGB Glitch / Split Doors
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

    // Picture-in-Picture camera layer on top of decks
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
        painter.drawText(drawRect, Qt::AlignCenter, QStringLiteral("CONNECTING CAMERA..."));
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
    int badgeW = qRound(95.0 * scale);
    int badgeH = qRound(30.0 * scale);
    QRect badgeRect(targetRect.left() + qRound(16.0 * scale), targetRect.top() + qRound(16.0 * scale), badgeW, badgeH);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(15, 15, 20, 200));
    painter.drawRoundedRect(badgeRect, 6, 6);

    int alpha = (m_rgbPhase % 180 < 90) ? 255 : 90;
    painter.setBrush(QColor(230, 20, 20, alpha));
    int dotSize = qRound(12.0 * scale);
    painter.drawEllipse(badgeRect.left() + qRound(10.0 * scale), badgeRect.center().y() - dotSize / 2, dotSize, dotSize);

    painter.setPen(Qt::white);
    QFont f(QStringLiteral("Arial"), qMax(8, qRound(14.0 * scale)), QFont::Bold);
    painter.setFont(f);
    painter.drawText(badgeRect.adjusted(dotSize + qRound(14.0 * scale), 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("REC"));
    painter.restore();
}

void MasterVideoWidget::renderRgbSplashLayer(QPainter& painter, const QRect& targetRect) {
    if (!m_rgbSplashEnabled || m_rgbSplashText.isEmpty()) {
        return;
    }
    painter.save();

    painter.fillRect(targetRect, QColor(5, 5, 10, 195));

    const int cols = qBound(48, targetRect.width() / 7, 140);
    const int rows = qBound(24, targetRect.height() / 7, 80);

    QImage textMask(cols, rows, QImage::Format_ARGB32_Premultiplied);
    textMask.fill(Qt::transparent);

    {
        QPainter maskPainter(&textMask);
        maskPainter.setPen(Qt::white);

        int fontSize = qMax(8, rows / 3);
        QFont ledFont(m_rgbSplashFontFamily, fontSize, QFont::Bold);
        ledFont.setStyleStrategy(QFont::NoAntialias);
        maskPainter.setFont(ledFont);

        QRect maskRect(2, 2, cols - 4, rows - 4);
        QRect bounds = maskPainter.boundingRect(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
        while ((bounds.width() > cols - 4 || bounds.height() > rows - 4) && fontSize > 6) {
            fontSize--;
            ledFont.setPointSize(fontSize);
            maskPainter.setFont(ledFont);
            bounds = maskPainter.boundingRect(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
        }

        maskPainter.drawText(maskRect, Qt::AlignCenter | Qt::TextWordWrap, m_rgbSplashText);
    }

    const double cellW = static_cast<double>(targetRect.width()) / cols;
    const double cellH = static_cast<double>(targetRect.height()) / rows;
    const double dotRadius = qMin(cellW, cellH) * 0.38;

    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);

    for (int r = 0; r < rows; ++r) {
        const QRgb* scanLine = reinterpret_cast<const QRgb*>(textMask.constScanLine(r));
        for (int c = 0; c < cols; ++c) {
            double cx = targetRect.left() + (c + 0.5) * cellW;
            double cy = targetRect.top() + (r + 0.5) * cellH;
            bool isLit = qAlpha(scanLine[c]) > 100;

            if (isLit) {
                int hue = (m_rgbPhase + (c * 5) + (r * 7)) % 360;
                QColor bulbColor = QColor::fromHsv(hue, 255, 255);
                QColor glowColor = QColor::fromHsv(hue, 220, 255, 95);

                painter.setBrush(glowColor);
                painter.drawEllipse(QPointF(cx, cy), dotRadius * 1.55, dotRadius * 1.55);

                painter.setBrush(bulbColor);
                painter.drawEllipse(QPointF(cx, cy), dotRadius, dotRadius);
            } else {
                painter.setBrush(QColor(28, 28, 36, 120));
                painter.drawEllipse(QPointF(cx, cy), dotRadius * 0.65, dotRadius * 0.65);
            }
        }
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
    if (m_dragTarget != DragTarget::None) {
        const QRect canvas = compute16x9Canvas(rect());
        if (canvas.width() > 0 && canvas.height() > 0) {
            QPointF newTopLeft = QPointF(event->pos()) - m_dragOffset;
            double normX = qBound(0.0, (newTopLeft.x() - canvas.left()) / canvas.width(), 0.92);
            double normY = qBound(0.0, (newTopLeft.y() - canvas.top()) / canvas.height(), 0.92);

            if (m_dragTarget == DragTarget::OtaSocial)        m_otaOverlay.socialNormPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::OtaLogo)     m_otaOverlay.logoNormPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::LowerThird)  m_lowerThirdPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::OverlayText) m_overlayTextPos = QPointF(normX, normY);
            else if (m_dragTarget == DragTarget::CameraPip)   m_cameraPipPos = QPointF(normX, normY);

            update();
            return;
        }
    }
    QWidget::mouseMoveEvent(event);
}

void MasterVideoWidget::mouseReleaseEvent(QMouseEvent* event) {
    if (m_dragTarget != DragTarget::None) {
        if (m_dragTarget == DragTarget::OtaSocial ||
            m_dragTarget == DragTarget::OtaLogo ||
            m_dragTarget == DragTarget::LowerThird) {
            saveOverlaySettings();
        }
        m_dragTarget = DragTarget::None;
        setCursor(Qt::ArrowCursor);
    }
    QWidget::mouseReleaseEvent(event);
}

// ============================================================================
// OTA Social, Watermark & Overlay Manager Implementation
// ============================================================================

QColor MasterVideoWidget::generateRandomVibrantColor() const {
    int hue = QRandomGenerator::global()->bounded(360);
    return QColor::fromHsv(hue, 235, 255);
}

QString MasterVideoWidget::formatSocialHandle(const QString& platformId, const QString& raw) const {
    QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return trimmed;
    }
    if (platformId == QStringLiteral("youtube") ||
        platformId == QStringLiteral("instagram") ||
        platformId == QStringLiteral("tiktok") ||
        platformId == QStringLiteral("x")) {
        if (!trimmed.startsWith(QLatin1Char('@')) && !trimmed.startsWith(QStringLiteral("http"))) {
            return QLatin1Char('@') + trimmed;
        }
    }
    return trimmed;
}

void MasterVideoWidget::initDefaultSocialProfiles() {
    m_otaOverlay.profiles = {
            {QStringLiteral("instagram"), QStringLiteral("Instagram"),
             QStringLiteral("@djphoenix"), QStringLiteral("FOLLOW FOR LIVE SETS"),
             QColor(225, 48, 108)},
            {QStringLiteral("tiktok"), QStringLiteral("TikTok"),
             QStringLiteral("@djphoenix"), QStringLiteral("CLIPS & BEHIND THE DECKS"),
             QColor(0, 242, 234)},
            {QStringLiteral("youtube"), QStringLiteral("YouTube"),
             QStringLiteral("@PhoenixVJ"), QStringLiteral("SUBSCRIBE FOR FULL MIXES"),
             QColor(255, 0, 0)},
            {QStringLiteral("soundcloud"), QStringLiteral("SoundCloud"),
             QStringLiteral("https://soundcloud.com"), QStringLiteral("STREAM AUDIO RELEASES"),
             QColor(255, 85, 0)},
            {QStringLiteral("twitch"), QStringLiteral("Twitch"),
             QStringLiteral("twitch.tv/djphoenix"), QStringLiteral("LIVE STREAMING NOW"),
             QColor(145, 70, 255)},
            {QStringLiteral("x"), QStringLiteral("X / Twitter"),
             QStringLiteral("@djphoenix"), QStringLiteral("TOUR DATES & UPDATES"),
             QColor(29, 155, 240)}};
}

void MasterVideoWidget::loadOverlaySettings() {
    initDefaultSocialProfiles();
    QSettings settings(QStringLiteral("PhoenixVJ"), QStringLiteral("MasterVideoWidget"));

    m_otaOverlay.fontFamily = settings.value(QStringLiteral("ota/fontFamily"), m_otaOverlay.fontFamily).toString();
    m_otaOverlay.fontSize = settings.value(QStringLiteral("ota/fontSize"), m_otaOverlay.fontSize).toInt();
    m_otaOverlay.socialNormPos = settings.value(QStringLiteral("ota/socialPos"), m_otaOverlay.socialNormPos).toPointF();
    m_otaOverlay.socialScale = settings.value(QStringLiteral("ota/socialScale"), m_otaOverlay.socialScale).toFloat();
    m_otaOverlay.animMode = static_cast<OverlayAnim>(
            settings.value(QStringLiteral("ota/animMode"), static_cast<int>(m_otaOverlay.animMode)).toInt());
    m_otaOverlay.randomColorMode = settings.value(QStringLiteral("ota/randomColor"), false).toBool();

    m_otaOverlay.logoVisible = settings.value(QStringLiteral("ota/logoVisible"), false).toBool();
    m_otaOverlay.logoPath = settings.value(QStringLiteral("ota/logoPath")).toString();
    m_otaOverlay.logoNormPos = settings.value(QStringLiteral("ota/logoPos"), m_otaOverlay.logoNormPos).toPointF();
    m_otaOverlay.logoScale = settings.value(QStringLiteral("ota/logoScale"), m_otaOverlay.logoScale).toFloat();
    if (!m_otaOverlay.logoPath.isEmpty()) {
        m_otaOverlay.logoImage.load(m_otaOverlay.logoPath);
    }

    for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
        const QString prefix = QStringLiteral("ota/profile_%1/").arg(i);
        m_otaOverlay.profiles[i].handle = settings.value(prefix + QStringLiteral("handle"),
                m_otaOverlay.profiles[i].handle).toString();
        m_otaOverlay.profiles[i].subtitle = settings.value(prefix + QStringLiteral("subtitle"),
                m_otaOverlay.profiles[i].subtitle).toString();
        QVariant colVar = settings.value(prefix + QStringLiteral("color"));
        if (colVar.isValid()) {
            m_otaOverlay.profiles[i].brandColor = colVar.value<QColor>();
        }
    }

    m_lowerThirdPos = settings.value(QStringLiteral("l3/pos"), m_lowerThirdPos).toPointF();
    m_lowerThirdTitle = settings.value(QStringLiteral("l3/title"), m_lowerThirdTitle).toString();
    m_lowerThirdSubtitle = settings.value(QStringLiteral("l3/subtitle"), m_lowerThirdSubtitle).toString();
}

void MasterVideoWidget::saveOverlaySettings() {
    QSettings settings(QStringLiteral("PhoenixVJ"), QStringLiteral("MasterVideoWidget"));

    settings.setValue(QStringLiteral("ota/fontFamily"), m_otaOverlay.fontFamily);
    settings.setValue(QStringLiteral("ota/fontSize"), m_otaOverlay.fontSize);
    settings.setValue(QStringLiteral("ota/socialPos"), m_otaOverlay.socialNormPos);
    settings.setValue(QStringLiteral("ota/socialScale"), m_otaOverlay.socialScale);
    settings.setValue(QStringLiteral("ota/animMode"), static_cast<int>(m_otaOverlay.animMode));
    settings.setValue(QStringLiteral("ota/randomColor"), m_otaOverlay.randomColorMode);

    settings.setValue(QStringLiteral("ota/logoVisible"), m_otaOverlay.logoVisible);
    settings.setValue(QStringLiteral("ota/logoPath"), m_otaOverlay.logoPath);
    settings.setValue(QStringLiteral("ota/logoPos"), m_otaOverlay.logoNormPos);
    settings.setValue(QStringLiteral("ota/logoScale"), m_otaOverlay.logoScale);

    for (int i = 0; i < m_otaOverlay.profiles.size(); ++i) {
        const QString prefix = QStringLiteral("ota/profile_%1/").arg(i);
        settings.setValue(prefix + QStringLiteral("handle"), m_otaOverlay.profiles[i].handle);
        settings.setValue(prefix + QStringLiteral("subtitle"), m_otaOverlay.profiles[i].subtitle);
        settings.setValue(prefix + QStringLiteral("color"), m_otaOverlay.profiles[i].brandColor);
    }

    settings.setValue(QStringLiteral("l3/pos"), m_lowerThirdPos);
    settings.setValue(QStringLiteral("l3/title"), m_lowerThirdTitle);
    settings.setValue(QStringLiteral("l3/subtitle"), m_lowerThirdSubtitle);
}

void MasterVideoWidget::triggerSocialOverlay(int profileIndex) {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }
    if (profileIndex < 0 || profileIndex >= m_otaOverlay.profiles.size()) {
        profileIndex = 0;
    }

    m_otaOverlay.activeSocialIndex = profileIndex;
    m_otaOverlay.socialVisible = true;
    m_otaOverlay.triggerMs = QDateTime::currentMSecsSinceEpoch();

    if (m_otaOverlay.animMode == OverlayAnim::RandomEachTrigger) {
        int pick = QRandomGenerator::global()->bounded(4);
        m_otaOverlay.latchedAnim = static_cast<OverlayAnim>(pick);
    } else {
        m_otaOverlay.latchedAnim = m_otaOverlay.animMode;
    }

    if (m_otaOverlay.randomColorMode) {
        m_otaOverlay.latchedColor = generateRandomVibrantColor();
    } else {
        m_otaOverlay.latchedColor = m_otaOverlay.profiles[profileIndex].brandColor;
    }

    syncToolbarStates();
    update();
}

void MasterVideoWidget::onPromoLoopTimeout() {
    if (m_otaOverlay.profiles.isEmpty()) {
        initDefaultSocialProfiles();
    }
    int nextIndex = (m_otaOverlay.activeSocialIndex + 1) % m_otaOverlay.profiles.size();
    triggerSocialOverlay(nextIndex);
}

void MasterVideoWidget::drawOtaSocialOverlays(QPainter& painter, const QRect& targetRect) {
    if (targetRect.width() <= 0 || targetRect.height() <= 0) {
        return;
    }

    // 1. Corner Logo / Watermark
        if (m_otaOverlay.logoVisible && !m_otaOverlay.logoImage.isNull()) {
        int baseW = qRound(targetRect.width() * 0.14 * m_otaOverlay.logoScale);
        QSize scaledSize = m_otaOverlay.logoImage.size().scaled(
                qMax(24, baseW), qMax(24, baseW), Qt::KeepAspectRatio);
        int lx = targetRect.left() + qRound(targetRect.width() * m_otaOverlay.logoNormPos.x());
        int ly = targetRect.top() + qRound(targetRect.height() * m_otaOverlay.logoNormPos.y());
        QRect logoRect(lx, ly, scaledSize.width(), scaledSize.height());
        m_lastOtaLogoRect = logoRect;

        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
        painter.drawImage(logoRect, m_otaOverlay.logoImage);
        painter.restore();
    } else {
        m_lastOtaLogoRect = QRect();
    }

    // 2. OTA Social Lower-Third Badge
    if (!m_otaOverlay.socialVisible || m_otaOverlay.profiles.isEmpty()) {
        m_lastOtaSocialRect = QRect();
        return;
    }

    int idx = qBound(0, m_otaOverlay.activeSocialIndex, m_otaOverlay.profiles.size() - 1);
    const SocialProfile& prof = m_otaOverlay.profiles[idx];

    qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - m_otaOverlay.triggerMs;
    double animT = qBound(0.0, elapsed / 450.0, 1.0);
    double ease = 1.0 - std::pow(1.0 - animT, 3.0);

    double scaleRatio = (targetRect.height() / 720.0) * m_otaOverlay.socialScale;
    int titlePx = qMax(12, qRound(m_otaOverlay.fontSize * scaleRatio));
    int subPx = qMax(9, qRound((m_otaOverlay.fontSize * 0.52) * scaleRatio));

    QFont titleFont(m_otaOverlay.fontFamily);
    titleFont.setPixelSize(titlePx);
    titleFont.setBold(true);

    QFont subFont(QStringLiteral("Arial"));
    subFont.setPixelSize(subPx);
    subFont.setBold(true);

    QString handleText = formatSocialHandle(prof.platformId, prof.handle);
    QFontMetrics fmTitle(titleFont);
    QFontMetrics fmSub(subFont);

    int padX = qMax(12, qRound(18 * scaleRatio));
    int padY = qMax(8, qRound(10 * scaleRatio));
    int accentW = qMax(6, qRound(8 * scaleRatio));
    int textW = qMax(fmTitle.horizontalAdvance(handleText),
            fmSub.horizontalAdvance(prof.subtitle.toUpper()));
    int boxW = accentW + padX * 2 + textW;
    int boxH = padY * 2 + fmTitle.height() + fmSub.height() + qRound(2 * scaleRatio);

    int bx = targetRect.left() + qRound(targetRect.width() * m_otaOverlay.socialNormPos.x());
    int by = targetRect.top() + qRound(targetRect.height() * m_otaOverlay.socialNormPos.y());

    double opacity = 1.0;
    QColor accentColor = m_otaOverlay.latchedColor.isValid() ? m_otaOverlay.latchedColor : prof.brandColor;

    if (m_otaOverlay.latchedAnim == OverlayAnim::SlideLeft) {
        bx -= qRound((1.0 - ease) * (boxW + 40));
    } else if (m_otaOverlay.latchedAnim == OverlayAnim::SlideUp) {
        by += qRound((1.0 - ease) * 45);
        opacity = ease;
    } else if (m_otaOverlay.latchedAnim == OverlayAnim::Fade) {
        opacity = ease;
    } else if (m_otaOverlay.latchedAnim == OverlayAnim::RgbPulse) {
        int hue = static_cast<int>((QDateTime::currentMSecsSinceEpoch() / 8) % 360);
        accentColor = QColor::fromHsv(hue, 240, 255);
    }

    QRect badgeRect(bx, by, boxW, boxH);
    m_lastOtaSocialRect = badgeRect;

    painter.save();
    painter.setOpacity(opacity);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QPainterPath bgPath;
    bgPath.addRoundedRect(badgeRect, 8 * scaleRatio, 8 * scaleRatio);
    painter.fillPath(bgPath, QColor(14, 14, 20, 225));
    painter.setPen(QPen(accentColor, qMax(1.5, 2.0 * scaleRatio)));
    painter.drawPath(bgPath);

    QRect stripeRect(badgeRect.left(), badgeRect.top(), accentW, badgeRect.height());
    painter.fillRect(stripeRect, accentColor);

    int textX = badgeRect.left() + accentW + padX;
    int titleY = badgeRect.top() + padY + fmTitle.ascent();
    painter.setFont(titleFont);
    painter.setPen(Qt::white);
    painter.drawText(textX, titleY, handleText);

    int subY = titleY + fmTitle.descent() + qRound(2 * scaleRatio) + fmSub.ascent();
    painter.setFont(subFont);
    painter.setPen(accentColor);
    painter.drawText(textX, subY, prof.subtitle.toUpper());

    painter.restore();
}

