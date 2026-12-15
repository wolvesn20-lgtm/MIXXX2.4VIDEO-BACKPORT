#include "video/mastervideowidget.h"

#include <QApplication>
#include <QCameraInfo>
#include <QCheckBox>
#include <QColorDialog>
#include <QDateTime>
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
#include <QPainterPath>
#include <QRandomGenerator>
#include <QScreen>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>
#include <cmath>

#include "video/videodecoder.h"

// ============================================================================
// ProjectorWindow Implementation
// ============================================================================
ProjectorWindow::ProjectorWindow(MasterVideoWidget* pMaster, QWidget* parent)
        : QWidget(parent),
          m_pMaster(pMaster) {
    setWindowTitle(QStringLiteral("PhoenixVJ — Master Projector Output"));
    setAttribute(Qt::WA_OpaquePaintEvent);
    setStyleSheet(QStringLiteral("background-color: black;"));
    resize(1280, 720);
}

void ProjectorWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (m_pMaster) {
        m_pMaster->renderComposite(painter, rect(), true);
    }
}

void ProjectorWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    Q_UNUSED(event);
    if (!m_isCustomFullScreen) {
        m_savedGeometry = geometry();
        m_isCustomFullScreen = true;
        setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        QScreen* scr = QApplication::screenAt(mapToGlobal(rect().center()));
        if (!scr) {
            scr = QApplication::primaryScreen();
        }
        if (scr) {
            setGeometry(scr->geometry());
        }
        showFullScreen();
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
        setTransitionMode(static_cast<TransitionMode>(idx));
    });
    m_pCueTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_cueTransition = (v > 0.5);
        syncToolbarStates();
    });
    m_pAutoPlayControl->connectValueChangeRequest(this, [this](double v) {
        m_autoPlayEnabled = (v > 0.5);
        syncToolbarStates();
    });
    m_pRandomTransitionControl->connectValueChangeRequest(this, [this](double v) {
        m_randomTransition = (v > 0.5);
        syncToolbarStates();
    });
    m_pRandomSweepControl->connectValueChangeRequest(this, [this](double v) {
        m_randomSweepTransition = (v > 0.5);
        syncToolbarStates();
    });
    m_pBeatSyncControl->connectValueChangeRequest(this, [this](double v) {
        m_beatSyncEnabled = (v > 0.5);
        syncToolbarStates();
    });
    m_pCameraSourceControl->connectValueChangeRequest(this, [this](double v) {
        int src = static_cast<int>(v);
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
        syncToolbarStates();
        update();
    });
    m_pOverlayControl->connectValueChangeRequest(this, [this](double v) {
        m_overlayEnabled = (v > 0.5);
        syncToolbarStates();
        update();
    });
    m_pRgbSplashControl->connectValueChangeRequest(this, [this](double v) {
        m_rgbSplashEnabled = (v > 0.5);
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

void MasterVideoWidget::syncToolbarStates() {
    if (m_pBtnTransitionDropdown) {
        const QStringList labels = {
                QStringLiteral("MIX v"), QStringLiteral("WIPE H"), QStringLiteral("WIPE V"),
                QStringLiteral("CUT v"), QStringLiteral("ZOOM v"), QStringLiteral("LUMA v"),
                QStringLiteral("SLIDE v"), QStringLiteral("GLITCH")};
        int idx = qBound(0, static_cast<int>(m_transition), labels.size() - 1);
        m_pBtnTransitionDropdown->setText(labels[idx]);
    }
    if (m_pBtnProjector) {
        m_pBtnProjector->setChecked(m_pProjectorWindow && m_pProjectorWindow->isVisible());
    }
    if (m_pBtnRec) {
        m_pBtnRec->setChecked(m_isRecording);
    }
    if (m_pBtnCamDropdown) {
        m_pBtnCamDropdown->setChecked(m_cameraSource > 0);
        m_pBtnCamDropdown->setText(m_cameraSource == 3 ? QStringLiteral("WIFI v")
                : (m_cameraSource > 0 ? QStringLiteral("USB v") : QStringLiteral("CAM v")));
    }
    if (m_pBtnLowerThird) {
        m_pBtnLowerThird->setChecked(m_lowerThirdEnabled);
    }
    if (m_pBtnOverlay) {
        m_pBtnOverlay->setChecked(m_overlayEnabled);
    }
    if (m_pBtnRgbSplash) {
        m_pBtnRgbSplash->setChecked(m_rgbSplashEnabled);
    }
    if (m_pBtnOtaSocial) {
        m_pBtnOtaSocial->setChecked(m_otaOverlay.socialVisible || m_otaOverlay.logoVisible);
    }
}

// ============================================================================
// Projector Window & Transitions
// ============================================================================
void MasterVideoWidget::toggleProjectorWindow() {
    if (!m_pProjectorWindow) {
        m_pProjectorWindow = new ProjectorWindow(this);
        connect(m_pProjectorWindow, &ProjectorWindow::windowClosed, this, [this]() {
            syncToolbarStates();
        });
    }
    if (m_pProjectorWindow->isVisible()) {
        m_pProjectorWindow->hide();
    } else {
        m_pProjectorWindow->show();
        m_pProjectorWindow->raise();
        m_pProjectorWindow->activateWindow();
    }
    syncToolbarStates();
}

void MasterVideoWidget::setTransitionMode(TransitionMode mode) {
    m_transition = mode;
    if (m_pTransitionControl) {
        m_pTransitionControl->set(static_cast<double>(static_cast<int>(mode)));
    }
    syncToolbarStates();
    update();
}

void MasterVideoWidget::triggerAutoTransition() {
    if (m_randomTransition) {
        int nextMode = QRandomGenerator::global()->bounded(8);
        setTransitionMode(static_cast<TransitionMode>(nextMode));
    }
    double current = m_pCrossfader ? m_pCrossfader->get() : 0.0;
    m_autoFadeStart = current;
    m_autoFadeTarget = (current < 0.0) ? 1.0 : -1.0;
    m_autoFadeProgress = 0.0;
    m_autoFadeActive = true;
}

// ============================================================================
// USB & Wi-Fi Camera Capture
// ============================================================================
void MasterVideoWidget::startUsbCamera(int deviceIndex) {
    stopCameraDevice();
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    const QList<QCameraInfo> cameras = QCameraInfo::availableCameras();
    if (deviceIndex < 0 || deviceIndex >= cameras.size()) {
        qWarning() << "[PhoenixVJ] Invalid USB camera index:" << deviceIndex << "Available:" << cameras.size();
        return;
    }
    m_pUsbCamera = new QCamera(cameras.at(deviceIndex), this);
    m_pUsbImageCapture = new QCameraImageCapture(m_pUsbCamera, this);
    m_pUsbImageCapture->setCaptureDestination(QCameraImageCapture::CaptureToBuffer);
    connect(m_pUsbImageCapture, &QCameraImageCapture::imageCaptured, this, [this](int, const QImage& preview) {
        if (!preview.isNull()) {
            m_latestCameraFrame = preview;
            update();
        }
    });
    m_pUsbCamera->setCaptureMode(QCamera::CaptureStillImage);
    m_pUsbCamera->start();

    if (!m_pUsbCaptureTimer) {
        m_pUsbCaptureTimer = new QTimer(this);
        connect(m_pUsbCaptureTimer, &QTimer::timeout, this, [this]() {
            if (m_pUsbCamera && m_pUsbImageCapture &&
                    m_pUsbCamera->status() == QCamera::ActiveStatus &&
                    m_pUsbImageCapture->isReadyForCapture()) {
                m_pUsbImageCapture->capture();
            }
        });
    }
    m_pUsbCaptureTimer->start(33);
    m_latestCameraFrame = QImage();
    m_cameraSource = (deviceIndex == 0) ? 1 : 2;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(static_cast<double>(m_cameraSource));
    }
    syncToolbarStates();
    update();
#else
    Q_UNUSED(deviceIndex);
#endif
}

void MasterVideoWidget::startWifiCamera(const QString& streamUrl) {
    stopCameraDevice();
    m_wifiCamUrl = streamUrl;
    m_mjpegBuffer.clear();

    QNetworkRequest request{QUrl(streamUrl)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    m_pWifiCamReply = m_pNetManager->get(request);

    connect(m_pWifiCamReply, &QNetworkReply::readyRead, this, [this]() {
        if (!m_pWifiCamReply) {
            return;
        }
        m_mjpegBuffer.append(m_pWifiCamReply->readAll());
        while (true) {
            int start = m_mjpegBuffer.indexOf("\xFF\xD8");
            if (start < 0) {
                m_mjpegBuffer.clear();
                break;
            }
            int end = m_mjpegBuffer.indexOf("\xFF\xD9", start + 2);
            if (end < 0) {
                if (start > 0) {
                    m_mjpegBuffer.remove(0, start);
                }
                break;
            }
            QByteArray jpegData = m_mjpegBuffer.mid(start, end - start + 2);
            m_mjpegBuffer.remove(0, end + 2);
            QImage frame;
            if (frame.loadFromData(jpegData, "JPEG")) {
                m_latestCameraFrame = frame;
                update();
            }
        }
    });

    m_cameraSource = 3;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(3.0);
    }
    syncToolbarStates();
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
    m_latestCameraFrame = QImage();
    m_cameraSource = 0;
    if (m_pCameraSourceControl) {
        m_pCameraSourceControl->set(0.0);
    }
}
// ============================================================================
// Canvas Helper & Composite Video Renderer
// ============================================================================
namespace {
QRect compute16x9Canvas(const QRect& bounds) {
    if (!bounds.isValid() || bounds.width() <= 0 || bounds.height() <= 0) {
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
    const int x = bounds.left() + (bounds.width() - w) / 2;
    const int y = bounds.top() + (bounds.height() - h) / 2;
    return QRect(x, y, w, h);
}
} // namespace

void MasterVideoWidget::drawCentered(QPainter& painter, const QRect& targetRect, const QImage& img, double opacity) {
    if (img.isNull() || opacity <= 0.001 || !targetRect.isValid()) {
        return;
    }
    painter.save();
    painter.setOpacity(qBound(0.0, opacity, 1.0));
    QImage scaled = img.scaled(targetRect.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    const int x = targetRect.left() + (targetRect.width() - scaled.width()) / 2;
    const int y = targetRect.top() + (targetRect.height() - scaled.height()) / 2;
    painter.drawImage(x, y, scaled);
    painter.restore();
}

void MasterVideoWidget::renderComposite(QPainter& painter, const QRect& targetRect, bool isProjectorOutput) {
    painter.fillRect(targetRect, Qt::black);
    const QRect canvas = compute16x9Canvas(targetRect);
    if (!canvas.isValid()) {
        return;
    }

    const QImage frame1 = VideoDecoder::getCurrentFrame(0);
    const QImage frame2 = VideoDecoder::getCurrentFrame(1);

    const double xf = m_pCrossfader ? qBound(-1.0, m_pCrossfader->get(), 1.0) : 0.0;
    const double mix = (xf + 1.0) * 0.5; // 0.0 = Deck 1, 1.0 = Deck 2

    if (!frame1.isNull() || !frame2.isNull()) {
        switch (m_transition) {
            case TransitionMode::Mix:
                drawCentered(painter, canvas, frame1, 1.0 - mix);
                drawCentered(painter, canvas, frame2, mix);
                break;

            case TransitionMode::Cut:
                drawCentered(painter, canvas, (mix < 0.5) ? frame1 : frame2, 1.0);
                break;

            case TransitionMode::WipeHorizontal: {
                drawCentered(painter, canvas, frame1, 1.0);
                if (!frame2.isNull() && mix > 0.0) {
                    int wipeW = static_cast<int>(canvas.width() * mix);
                    painter.save();
                    painter.setClipRect(canvas.left(), canvas.top(), wipeW, canvas.height());
                    drawCentered(painter, canvas, frame2, 1.0);
                    painter.restore();
                }
                break;
            }

            case TransitionMode::WipeVertical: {
                drawCentered(painter, canvas, frame1, 1.0);
                if (!frame2.isNull() && mix > 0.0) {
                    int wipeH = static_cast<int>(canvas.height() * mix);
                    painter.save();
                    painter.setClipRect(canvas.left(), canvas.top(), canvas.width(), wipeH);
                    drawCentered(painter, canvas, frame2, 1.0);
                    painter.restore();
                }
                break;
            }

            case TransitionMode::Zoom: {
                drawCentered(painter, canvas, frame1, 1.0 - mix);
                if (!frame2.isNull() && mix > 0.01) {
                    double scale = 0.5 + (0.5 * mix);
                    int zw = static_cast<int>(canvas.width() * scale);
                    int zh = static_cast<int>(canvas.height() * scale);
                    QRect zRect(canvas.center().x() - zw / 2, canvas.center().y() - zh / 2, zw, zh);
                    drawCentered(painter, zRect, frame2, mix);
                }
                break;
            }

            case TransitionMode::LumaFade: {
                if (mix < 0.5) {
                    drawCentered(painter, canvas, frame1, 1.0 - (mix * 2.0));
                } else {
                    drawCentered(painter, canvas, frame2, (mix - 0.5) * 2.0);
                }
                break;
            }

            case TransitionMode::SlidePush: {
                int offset = static_cast<int>(canvas.width() * mix);
                drawCentered(painter, canvas.translated(-offset, 0), frame1, 1.0);
                drawCentered(painter, canvas.translated(canvas.width() - offset, 0), frame2, 1.0);
                break;
            }

            case TransitionMode::RgbGlitch: {
                drawCentered(painter, canvas, frame1, 1.0 - mix);
                int jitter = static_cast<int>(std::sin(mix * 31.4159) * 18.0 * (1.0 - std::abs(xf)));
                drawCentered(painter, canvas.translated(jitter, 0), frame2, mix);
                break;
            }
        }
    }

    if (m_cameraSource > 0) {
        renderCameraLayer(painter, canvas);
    }
    if (m_overlayEnabled) {
        renderOverlayLayer(painter, canvas);
    }
    if (m_lowerThirdEnabled) {
        renderLowerThirdLayer(painter, canvas);
    }
    if (m_rgbSplashEnabled) {
        renderRgbSplashLayer(painter, canvas);
    }

    drawOtaSocialOverlays(painter, canvas);

    if (m_isRecording && !isProjectorOutput) {
        renderRecBadge(painter, canvas);
    }
}

// ============================================================================
// Visual Overlay & Camera Layer Painters
// ============================================================================
void MasterVideoWidget::renderCameraLayer(QPainter& painter, const QRect& targetRect) {
    if (m_latestCameraFrame.isNull()) {
        return;
    }
    if (!m_cameraPipMode) {
        m_lastCameraPipRect = QRect();
        drawCentered(painter, targetRect, m_latestCameraFrame, 1.0);
        return;
    }

    const int pipW = qMax(120, static_cast<int>(targetRect.width() * 0.28));
    const int pipH = static_cast<int>(pipW * 9.0 / 16.0);
    const int px = targetRect.left() + static_cast<int>(m_cameraPipPos.x() * targetRect.width());
    const int py = targetRect.top() + static_cast<int>(m_cameraPipPos.y() * targetRect.height());
    m_lastCameraPipRect = QRect(px, py, pipW, pipH);

    painter.save();
    painter.setPen(QPen(QColor(232, 93, 4), 2));
    painter.drawRect(m_lastCameraPipRect);
    drawCentered(painter, m_lastCameraPipRect, m_latestCameraFrame, 1.0);
    painter.restore();
}

void MasterVideoWidget::renderOverlayLayer(QPainter& painter, const QRect& targetRect) {
    if (m_overlayStyle == 1 && !m_overlayPixmap.isNull()) {
        drawCentered(painter, targetRect, m_overlayPixmap.toImage(), 0.9);
        return;
    }

    const double scaleFactor = (targetRect.height() / 720.0) * m_overlayScale;
    QFont font(m_overlayFontFamily, qMax(12, static_cast<int>(28 * scaleFactor)), QFont::Bold);
    QFontMetrics fm(font);
    const int textW = fm.horizontalAdvance(m_overlayText) + 24;
    const int textH = fm.height() + 12;
    const int ox = targetRect.left() + static_cast<int>(m_overlayTextPos.x() * targetRect.width());
    const int oy = targetRect.top() + static_cast<int>(m_overlayTextPos.y() * targetRect.height());
    m_lastOverlayTextRect = QRect(ox, oy, textW, textH);

    painter.save();
    painter.setFont(font);
    painter.setPen(Qt::black);
    painter.drawText(m_lastOverlayTextRect.adjusted(2, 2, 2, 2), Qt::AlignCenter, m_overlayText);
    painter.setPen(m_overlayColor);
    painter.drawText(m_lastOverlayTextRect, Qt::AlignCenter, m_overlayText);
    painter.restore();
}

void MasterVideoWidget::renderLowerThirdLayer(QPainter& painter, const QRect& targetRect) {
    const double scaleFactor = (targetRect.height() / 720.0) * m_lowerThirdScale;
    QFont titleFont(m_lowerThirdFontFamily, qMax(11, static_cast<int>(22 * scaleFactor)), QFont::Bold);
    QFont subFont(m_lowerThirdFontFamily, qMax(9, static_cast<int>(13 * scaleFactor)), QFont::Normal);

    QFontMetrics fmT(titleFont);
    QFontMetrics fmS(subFont);
    const int boxW = qMax(fmT.horizontalAdvance(m_lowerThirdTitle), fmS.horizontalAdvance(m_lowerThirdSubtitle)) + static_cast<int>(44 * scaleFactor);
    const int boxH = fmT.height() + fmS.height() + static_cast<int>(16 * scaleFactor);

    const int lx = targetRect.left() + static_cast<int>(m_lowerThirdPos.x() * targetRect.width());
    const int ly = targetRect.top() + static_cast<int>(m_lowerThirdPos.y() * targetRect.height());
    m_lastLowerThirdRect = QRect(lx, ly, boxW, boxH);

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(QColor(16, 16, 24, 215));
    painter.setPen(QPen(m_lowerThirdAccentColor, 2));
    painter.drawRoundedRect(m_lastLowerThirdRect, 6, 6);

    painter.setBrush(m_lowerThirdAccentColor);
    painter.setPen(Qt::NoPen);
    painter.drawRect(lx, ly, static_cast<int>(8 * scaleFactor), boxH);

    painter.setPen(Qt::white);
    painter.setFont(titleFont);
    painter.drawText(lx + static_cast<int>(18 * scaleFactor), ly + fmT.ascent() + static_cast<int>(6 * scaleFactor), m_lowerThirdTitle);

    painter.setPen(QColor(215, 220, 230));
    painter.setFont(subFont);
    painter.drawText(lx + static_cast<int>(18 * scaleFactor), ly + fmT.height() + fmS.ascent() + static_cast<int>(8 * scaleFactor), m_lowerThirdSubtitle);
    painter.restore();
}

void MasterVideoWidget::renderRgbSplashLayer(QPainter& painter, const QRect& targetRect) {
    const double scaleFactor = (targetRect.height() / 720.0) * m_rgbSplashScale;
    QFont font(m_rgbSplashFontFamily, qMax(12, static_cast<int>(24 * scaleFactor)), QFont::Bold);
    QColor rgbColor = QColor::fromHsv(m_rgbPhase, 235, 255);

    painter.save();
    painter.setFont(font);
